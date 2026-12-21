/*
 * test_p7_05_rear_ui.c
 *
 * Comprehensive host C11 ASan+UBSan verification suite for P7-05:
 *   Meizu PRO 7 Rear 1.91" AMOLED (RM67162, 240x536 RGB565) Native iOS 16.5
 *   UI Engine, Touch Gesture FSM, Flip-to-Wake, Burn-In Power Manager & Socket IPC.
 *
 * Build & run (GCC & Clang, ASan+UBSan, ASLR disabled via setarch -R):
 *   gcc   -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined \
 *         -o test_p7_05 test_p7_05_rear_ui.c && setarch $(uname -m) -R ./test_p7_05
 *   clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined \
 *         -o test_p7_05 test_p7_05_rear_ui.c && setarch $(uname -m) -R ./test_p7_05
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#else
#define _DARWIN_C_SOURCE
#endif

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "meizu_rear_ui_logic.h"

static uint32_t g_pass = 0U;
static uint32_t g_fail = 0U;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

/* Static test canvases & camera buffers (zero heap allocation!) */
static uint16_t g_fb_a[MEIZU_REAR_PIXELS];
static uint16_t g_fb_b[MEIZU_REAR_PIXELS];

/* Dual-IMX386 2016x1508 NV12 buffer (static to verify zero-heap downscaling) */
#define CAM_2016_W 2016U
#define CAM_2016_H 1508U
static uint8_t g_nv12_y_2016[CAM_2016_W * CAM_2016_H];
static uint8_t g_nv12_uv_2016[(CAM_2016_W * CAM_2016_H) / 2U];

/* 1920x1080 RGB888 buffer */
#define CAM_1080_W 1920U
#define CAM_1080_H 1080U
static uint8_t g_rgb888_1080[CAM_1080_W * CAM_1080_H * 3U];

static uint32_t
count_nonzero_pixels(const uint16_t *fb)
{
	uint32_t i, n = 0U;
	for (i = 0U; i < MEIZU_REAR_PIXELS; i++) {
		if (fb[i] != 0U) n++;
	}
	return n;
}

static uint32_t
count_diff_pixels(const uint16_t *a, const uint16_t *b)
{
	uint32_t i, n = 0U;
	for (i = 0U; i < MEIZU_REAR_PIXELS; i++) {
		if (a[i] != b[i]) n++;
	}
	return n;
}

static uint32_t
count_nonzero_in_rect(const uint16_t *fb, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
	int32_t y, x;
	uint32_t n = 0U;
	for (y = y0; y < y1; y++) {
		for (x = x0; x < x1; x++) {
			if (x >= 0 && y >= 0 && x < (int32_t)MEIZU_REAR_WIDTH && y < (int32_t)MEIZU_REAR_HEIGHT) {
				if (fb[(uint32_t)y * MEIZU_REAR_WIDTH + (uint32_t)x] != 0U) n++;
			}
		}
	}
	return n;
}

/* 1. ABI & Struct Layout Tests */
static void
test_abi_contracts(void)
{
	/* Verify exact ioctl numbers match Wave-1 mz04 mtk_meizu_display_logic.h */
	CHECK(MEIZU_REAR_WIDTH == 240U && MEIZU_REAR_HEIGHT == 536U, "rear geometry 240x536");
	CHECK(MEIZU_REAR_PIXELS == 128640U, "rear pixel count 128640");
	CHECK(MEIZU_REAR_RGB565_BYTES == 257280U, "rear RGB565 frame 257280 B");
	CHECK(sizeof(mz07_rear_touch_event_t) == 24U, "mz07_rear_touch_event_t exact 24 B");
	CHECK(sizeof(meizu_rear_info_t) == 72U, "meizu_rear_info_t exact 72 B");
	CHECK(sizeof(meizu_rear_blit_req_t) == 24U, "meizu_rear_blit_req_t exact 24 B");
	CHECK(MEIZU_REAR_IOC_INFO == MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_OUT, 1U, 72U), "IOC_INFO matches mz04");
	CHECK(MEIZU_REAR_IOC_SET_BRIGHTNESS == MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN, 4U, 4U), "IOC_SET_BRIGHTNESS");
	CHECK(MEIZU_REAR_IOC_SET_POWER == MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN, 5U, 4U), "IOC_SET_POWER");
	CHECK(sizeof(meizu_rear_ipc_msg_t) == 208U, "meizu_rear_ipc_msg_t 208 B");
	CHECK(meizu_rear_ipc_header_size() == 16U, "IPC header 16 B");
}

/* 2. RGB565 Blending, Clipping & Anti-Aliasing Primitives */
static void
test_graphics_primitives(void)
{
	meizu_rear_canvas_t c = { g_fb_a, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
	uint16_t red   = meizu_ui_rgb565(255U, 0U, 0U);
	uint16_t green = meizu_ui_rgb565(0U, 255U, 0U);
	uint16_t blue  = meizu_ui_rgb565(0U, 0U, 255U);
	uint16_t white = meizu_ui_rgb565(255U, 255U, 255U);
	uint8_t r, g, b;
	uint32_t ring25, ring50, ring100;

	CHECK(red == 0xF800U, "RGB565 pure red");
	CHECK(green == 0x07E0U, "RGB565 pure green");
	CHECK(blue == 0x001FU, "RGB565 pure blue");
	CHECK(white == 0xFFFFU, "RGB565 pure white");

	meizu_ui_rgb565_unpack(meizu_ui_rgb565(200U, 120U, 64U), &r, &g, &b);
	CHECK(r >= 195U && r <= 206U && g >= 116U && g <= 125U && b >= 60U && b <= 68U,
	      "RGB565 pack/unpack accuracy");

	CHECK(meizu_ui_blend565(0U, white, 0U) == 0U, "blend alpha=0 returns bg");
	CHECK(meizu_ui_blend565(0U, white, 255U) == white, "blend alpha=255 returns fg");
	{
		uint16_t mid = meizu_ui_blend565(0U, white, 128U);
		meizu_ui_rgb565_unpack(mid, &r, &g, &b);
		CHECK(r >= 120U && r <= 140U && g >= 120U && g <= 140U && b >= 120U && b <= 140U,
		      "blend alpha=128 yields ~50% gray");
	}

	/* Out-of-bounds clipping stress (ASan catches any OOB write!) */
	meizu_ui_clear(&c, 0U);
	meizu_ui_put_px(&c, -10, -10, white);
	meizu_ui_put_px(&c, 240, 536, white);
	meizu_ui_put_px(&c, 9999, -9999, white);
	meizu_ui_fill_rect(&c, -50, -50, 40, 40, red);
	meizu_ui_fill_rect(&c, 250, 540, 100, 100, blue);
	CHECK(count_nonzero_pixels(g_fb_a) == 0U, "fully offscreen draws write 0 pixels");

	/* Partially offscreen AA rounded rect & circle clipping */
	meizu_ui_draw_aa_rounded_rect(&c, -20, -20, 60, 60, 16, green, white, true);
	meizu_ui_draw_aa_circle(&c, 235, 530, 30, red, 255U);
	CHECK(count_nonzero_pixels(g_fb_a) > 500U, "clipped corner primitives render safely");

	/* Anti-aliased battery ring monotonicity (25% < 50% < 100%) */
	meizu_ui_clear(&c, 0U);
	meizu_ui_draw_aa_ring(&c, 120, 260, 60, 10, 25U, 0U, green);
	ring25 = count_nonzero_pixels(g_fb_a);
	meizu_ui_clear(&c, 0U);
	meizu_ui_draw_aa_ring(&c, 120, 260, 60, 10, 50U, 0U, green);
	ring50 = count_nonzero_pixels(g_fb_a);
	meizu_ui_clear(&c, 0U);
	meizu_ui_draw_aa_ring(&c, 120, 260, 60, 10, 100U, 0U, green);
	ring100 = count_nonzero_pixels(g_fb_a);
	CHECK(ring25 > 400U && ring50 > ring25 + 400U && ring100 > ring50 + 800U,
	      "AA battery ring pixel area grows monotonically 25% < 50% < 100%");

	/* Integer angle helper sanity */
	CHECK(meizu_ui_angle_cw_from_top(0, -100) <= 1U, "top = 0 deg");
	CHECK(meizu_ui_angle_cw_from_top(100, 0) >= 89U && meizu_ui_angle_cw_from_top(100, 0) <= 91U, "right = 90 deg");
	CHECK(meizu_ui_angle_cw_from_top(0, 100) >= 179U && meizu_ui_angle_cw_from_top(0, 100) <= 181U, "bottom = 180 deg");
	CHECK(meizu_ui_angle_cw_from_top(-100, 0) >= 269U && meizu_ui_angle_cw_from_top(-100, 0) <= 271U, "left = 270 deg");
}

/* 3. Mode 1 (StandBy), Mode 2 (Notification), Mode 3 (Incoming Call), Mode 5 (Now Playing) */
static void
test_ui_modes_1_2_3_5(void)
{
	meizu_rear_canvas_t ca = { g_fb_a, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
	meizu_rear_canvas_t cb = { g_fb_b, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
	meizu_rear_ui_state_t st;

	/* --- Mode 1: StandBy Always-On Clock + Battery Ring + Charging Bolt + Pixel-Shift --- */
	meizu_rear_ui_state_init(&st);
	st.mode               = MEIZU_UI_MODE_STANDBY;
	st.hour               = 14U;
	st.minute             = 35U;
	st.second             = 0U;
	st.status.battery_pct = 78U;
	st.status.charging    = 0U;
	st.status.cell_bars   = 4U;
	st.status.wifi_bars   = 3U;
	st.tick               = 0U;
	meizu_rear_ui_render(&ca, &st, NULL);

	{
		uint32_t nz = count_nonzero_pixels(g_fb_a);
		uint32_t apl = meizu_ui_compute_apl(&ca);
		CHECK(nz > 6000U && nz < (MEIZU_REAR_PIXELS / 2U), "StandBy renders crisp UI on AMOLED black");
		CHECK(apl > 5U && apl < 100U, "StandBy APL stays AMOLED burn-in safe");
	}

	/* Toggle charging bolt -> visible change in battery ring interior */
	st.status.charging = 1U;
	meizu_rear_ui_render(&cb, &st, NULL);
	CHECK(count_diff_pixels(g_fb_a, g_fb_b) > 50U, "StandBy charging bolt visibly alters battery ring");

	/* Advance tick by 20 -> burn-in pixel-shift shifts rendered elements */
	st.tick = 20U;
	meizu_rear_ui_render(&cb, &st, NULL);
	CHECK(st.last_shift_x != 0 || st.last_shift_y != -6, "StandBy pixel-shift advances");
	CHECK(count_diff_pixels(g_fb_a, g_fb_b) > 1000U, "StandBy pixel-shift shifts framebuffer pixels");

	/* --- Mode 2: Notification Dynamic Island Pill + Card --- */
	st.mode = MEIZU_UI_MODE_NOTIFICATION;
	st.tick = 0U;
	meizu_ui_strlcpy(st.notif.app_badge, "Messages", sizeof(st.notif.app_badge));
	meizu_ui_strlcpy(st.notif.title, "Alice", sizeof(st.notif.title));
	meizu_ui_strlcpy(st.notif.preview, "Meet at 6pm near central station plaza!", sizeof(st.notif.preview));
	meizu_ui_strlcpy(st.notif.timestamp, "NOW", sizeof(st.notif.timestamp));
	st.notif.badge_rgb565 = meizu_ui_rgb565(48U, 209U, 88U);
	meizu_rear_ui_render(&ca, &st, NULL);
	CHECK(count_nonzero_in_rect(g_fb_a, 20, 20, 220, 70) > 2000U, "Notification Dynamic Island pill drawn");
	CHECK(count_nonzero_in_rect(g_fb_a, 12, 94, 228, 380) > 20000U, "Notification card drawn");

	/* --- Mode 3: Incoming Call + Pulsing Answer/Decline Buttons --- */
	st.mode       = MEIZU_UI_MODE_INCOMING_CALL;
	st.call.state = MEIZU_CALL_RINGING;
	st.call.call_id = 42U;
	meizu_ui_strlcpy(st.call.caller, "VLAD", sizeof(st.call.caller));
	meizu_ui_strlcpy(st.call.subtitle, "IPHONE", sizeof(st.call.subtitle));
	st.tick = 0U;
	meizu_rear_ui_render(&ca, &st, NULL);
	{
		uint8_t r, g, b;
		/* Sample solid green inside Answer button (offset from text) */
		uint16_t ans_px = g_fb_a[(uint32_t)(MEIZU_UI_CALL_ANSWER_CY - 22) * MEIZU_REAR_WIDTH + (uint32_t)MEIZU_UI_CALL_ANSWER_CX];
		uint16_t dec_px = g_fb_a[(uint32_t)(MEIZU_UI_CALL_DECLINE_CY - 22) * MEIZU_REAR_WIDTH + (uint32_t)MEIZU_UI_CALL_DECLINE_CX];
		meizu_ui_rgb565_unpack(ans_px, &r, &g, &b);
		CHECK(g > 180U && g > r + 80U, "Call Answer button is vivid green at hitbox");
		meizu_ui_rgb565_unpack(dec_px, &r, &g, &b);
		CHECK(r > 200U && r > g + 100U, "Call Decline button is vivid red at hitbox");
	}
	st.tick = 2U;
	meizu_rear_ui_render(&cb, &st, NULL);
	CHECK(count_diff_pixels(g_fb_a, g_fb_b) > 200U, "Call pulsing halo animates across ticks");

	/* --- Mode 5: Now Playing + Progress Bar + Touch Zones --- */
	st.mode = MEIZU_UI_MODE_NOW_PLAYING;
	st.tick = 0U;
	st.now_playing.is_playing   = 1U;
	st.now_playing.elapsed_sec  = 30U;
	st.now_playing.duration_sec = 200U;
	meizu_ui_strlcpy(st.now_playing.title, "STARLIGHT", sizeof(st.now_playing.title));
	meizu_ui_strlcpy(st.now_playing.artist, "SYNTHWAVE", sizeof(st.now_playing.artist));
	meizu_rear_ui_render(&ca, &st, NULL);

	st.now_playing.elapsed_sec = 160U;
	meizu_rear_ui_render(&cb, &st, NULL);
	CHECK(count_diff_pixels(g_fb_a, g_fb_b) > 300U, "Now Playing progress bar updates with elapsed_sec");
	CHECK(count_nonzero_in_rect(g_fb_a, MEIZU_UI_MEDIA_PREV_X0, MEIZU_UI_MEDIA_BTN_Y0,
	                            MEIZU_UI_MEDIA_NEXT_X1, MEIZU_UI_MEDIA_BTN_Y1) > 8000U,
	      "Now Playing Prev/Play/Next button zones rendered");
}

/* 4. Mode 4: High-Speed Mirrored NV12 (2016x1508) & RGB888 (1920x1080) Selfie Viewfinder */
static void
test_selfie_viewfinder(void)
{
	meizu_rear_canvas_t ca = { g_fb_a, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
	meizu_rear_canvas_t cb = { g_fb_b, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
	meizu_rear_ui_state_t st;
	meizu_rear_selfie_frame_t sf;
	uint32_t y, x;

	/* Fill 2016x1508 NV12: left half RED (Y=76, U=84, V=255), right half BLUE (Y=29, U=255, V=107) */
	for (y = 0U; y < CAM_2016_H; y++) {
		uint8_t *yr = &g_nv12_y_2016[y * CAM_2016_W];
		for (x = 0U; x < CAM_2016_W; x++) {
			yr[x] = (x < CAM_2016_W / 2U) ? 76U : 29U;
		}
	}
	for (y = 0U; y < CAM_2016_H / 2U; y++) {
		uint8_t *uvr = &g_nv12_uv_2016[y * CAM_2016_W];
		for (x = 0U; x < CAM_2016_W; x += 2U) {
			if (x < CAM_2016_W / 2U) {
				uvr[x]      = 84U;  /* U for red */
				uvr[x + 1U] = 255U; /* V for red */
			} else {
				uvr[x]      = 255U; /* U for blue */
				uvr[x + 1U] = 107U; /* V for blue */
			}
		}
	}

	meizu_rear_ui_state_init(&st);
	st.mode                 = MEIZU_UI_MODE_SELFIE_VIEWFINDER;
	st.selfie.active        = 1U;
	st.selfie.mirror_x      = 1U;
	st.selfie.countdown_sec = 0U;

	sf.fmt     = MEIZU_SELFIE_FMT_NV12;
	sf.plane0  = g_nv12_y_2016;
	sf.plane1  = g_nv12_uv_2016;
	sf.width   = CAM_2016_W;
	sf.height  = CAM_2016_H;
	sf.stride0 = CAM_2016_W;
	sf.stride1 = CAM_2016_W;

	meizu_rear_ui_render(&ca, &st, &sf);
	{
		uint8_t lr, lg, lb, rr, rg, rb;
		/* Because mirror_x=1: source left=RED & right=BLUE -> output left=BLUE & right=RED! */
		meizu_ui_rgb565_unpack(g_fb_a[240U * MEIZU_REAR_WIDTH + 40U], &lr, &lg, &lb);
		meizu_ui_rgb565_unpack(g_fb_a[240U * MEIZU_REAR_WIDTH + 200U], &rr, &rg, &rb);
		CHECK(lb > 180U && lb > lr + 100U, "NV12 2016x1508 mirrored selfie: left side is BLUE");
		CHECK(rr > 180U && rr > rb + 100U, "NV12 2016x1508 mirrored selfie: right side is RED");
	}

	/* Countdown timer 3-2-1 renders visible centered overlay */
	st.selfie.countdown_sec = 3U;
	meizu_rear_ui_render(&cb, &st, &sf);
	CHECK(count_diff_pixels(g_fb_a, g_fb_b) > 2000U, "Selfie countdown '3' renders overlay");

	/* Full 240x536 aspect-crop from 1920x1080 RGB888 (left=GREEN, right=RED, mirrored) */
	for (y = 0U; y < CAM_1080_H; y++) {
		uint8_t *row = &g_rgb888_1080[y * CAM_1080_W * 3U];
		for (x = 0U; x < CAM_1080_W; x++) {
			if (x < CAM_1080_W / 2U) {
				row[x * 3U + 0U] = 10U;
				row[x * 3U + 1U] = 240U;
				row[x * 3U + 2U] = 10U;
			} else {
				row[x * 3U + 0U] = 240U;
				row[x * 3U + 1U] = 10U;
				row[x * 3U + 2U] = 10U;
			}
		}
	}
	meizu_ui_clear(&ca, 0U);
	meizu_ui_selfie_blit_rgb888(&ca, g_rgb888_1080, CAM_1080_W, CAM_1080_H,
	                            CAM_1080_W * 3U, 0, 0, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT, true);
	{
		uint8_t lr, lg, lb, rr, rg, rb;
		meizu_ui_rgb565_unpack(g_fb_a[268U * MEIZU_REAR_WIDTH + 30U], &lr, &lg, &lb);
		meizu_ui_rgb565_unpack(g_fb_a[268U * MEIZU_REAR_WIDTH + 210U], &rr, &rg, &rb);
		CHECK(lr > 200U && lr > lg + 150U, "RGB888 1920x1080->240x536 mirrored: left is RED");
		CHECK(rg > 200U && rg > rr + 150U, "RGB888 1920x1080->240x536 mirrored: right is GREEN");
	}
}

/* Helper to emit normalized touch event */
static mz07_rear_touch_event_t
mk_touch(uint32_t type, uint32_t finger, uint32_t px_x, uint32_t px_y, bool norm)
{
	mz07_rear_touch_event_t ev;
	ev.time   = 0ULL;
	ev.type   = type;
	ev.finger = finger;
	ev.x      = norm ? (uint32_t)(((uint64_t)px_x * 65535ULL) / (MEIZU_REAR_WIDTH - 1U)) : px_x;
	ev.y      = norm ? (uint32_t)(((uint64_t)px_y * 65535ULL) / (MEIZU_REAR_HEIGHT - 1U)) : px_y;
	return ev;
}

/* 5. FocalTech Gesture Recognizer, Hitboxes & Pocket/Palm Rejection */
static void
test_touch_gestures_and_palm_rejection(void)
{
	meizu_rear_gesture_fsm_t fsm;
	meizu_rear_ui_state_t st;
	meizu_rear_pm_t pm;
	meizu_rear_gesture_t g;
	mz07_rear_touch_event_t ev;

	meizu_rear_gesture_init(&fsm, true);
	meizu_rear_ui_state_init(&st);
	meizu_rear_pm_init(&pm, 140U);

	/* Coordinate normalization roundtrip */
	CHECK(meizu_rear_touch_x_to_px(0U, true) == 0, "norm x=0 -> 0");
	CHECK(meizu_rear_touch_x_to_px(65535U, true) == 239, "norm x=65535 -> 239");
	CHECK(meizu_rear_touch_y_to_px(65535U, true) == 535, "norm y=65535 -> 535");
	CHECK(meizu_rear_touch_x_to_px(120U, false) == 120, "raw x=120 -> 120");

	/* Sleeping panel: single tap ignored, 0xD3 double-tap wakes! */
	pm.power_state = MEIZU_REAR_POWER_OFF;
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_DOWN, 0U, 120U, 260U, true);
	(void)meizu_rear_gesture_feed(&fsm, &ev, 1000ULL);
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_UP, 0U, 120U, 260U, true);
	g = meizu_rear_gesture_feed(&fsm, &ev, 1060ULL);
	CHECK(g.type == MEIZU_GESTURE_SINGLE_TAP, "single tap recognized");
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_NONE && pm.power_state == MEIZU_REAR_POWER_OFF,
	      "single tap does NOT wake sleeping AMOLED");

	/* Second quick tap within 380ms -> software DOUBLE_TAP wakes! */
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_DOWN, 0U, 124U, 262U, true);
	(void)meizu_rear_gesture_feed(&fsm, &ev, 1200ULL);
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_UP, 0U, 124U, 262U, true);
	g = meizu_rear_gesture_feed(&fsm, &ev, 1260ULL);
	CHECK(g.type == MEIZU_GESTURE_DOUBLE_TAP, "software double-tap recognized");
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_WAKE && pm.power_state == MEIZU_REAR_POWER_ON,
	      "double-tap wakes sleeping AMOLED");

	/* Hardware 0xD3 double-tap wake */
	pm.power_state = MEIZU_REAR_POWER_OFF;
	ev.type = MZ07_REAR_EVT_DOUBLE_TAP; ev.finger = 0x24U; ev.x = 0U; ev.y = 0U;
	g = meizu_rear_gesture_feed(&fsm, &ev, 2000ULL);
	CHECK(g.type == MEIZU_GESTURE_DOUBLE_TAP, "0xD3 HW double-tap recognized");
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_WAKE && pm.power_state == MEIZU_REAR_POWER_ON,
	      "0xD3 HW double-tap wakes AMOLED");

	/* Swipe UP cycles StandBy -> Now Playing -> Selfie -> StandBy */
	st.mode = MEIZU_UI_MODE_STANDBY;
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_DOWN, 0U, 120U, 420U, true);
	(void)meizu_rear_gesture_feed(&fsm, &ev, 3000ULL);
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_MOVE, 0U, 120U, 260U, true);
	(void)meizu_rear_gesture_feed(&fsm, &ev, 3080ULL);
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_UP, 0U, 120U, 260U, true);
	g = meizu_rear_gesture_feed(&fsm, &ev, 3100ULL);
	CHECK(g.type == MEIZU_GESTURE_SWIPE_UP, "swipe up recognized");
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_MODE_CYCLED &&
	      st.mode == MEIZU_UI_MODE_NOW_PLAYING, "swipe up: StandBy -> Now Playing");
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_MODE_CYCLED &&
	      st.mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER, "swipe up: Now Playing -> Selfie");
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_MODE_CYCLED &&
	      st.mode == MEIZU_UI_MODE_STANDBY, "swipe up: Selfie -> StandBy");

	/* Swipe LEFT dismisses Notification and restores return_mode */
	st.return_mode = MEIZU_UI_MODE_STANDBY;
	st.mode        = MEIZU_UI_MODE_NOTIFICATION;
	st.has_notif   = true;
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_DOWN, 0U, 200U, 250U, true);
	(void)meizu_rear_gesture_feed(&fsm, &ev, 4000ULL);
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_MOVE, 0U, 80U, 255U, true);
	(void)meizu_rear_gesture_feed(&fsm, &ev, 4080ULL);
	ev = mk_touch(MZ07_REAR_EVT_TOUCH_UP, 0U, 80U, 255U, true);
	g = meizu_rear_gesture_feed(&fsm, &ev, 4100ULL);
	CHECK(g.type == MEIZU_GESTURE_SWIPE_LEFT, "swipe left recognized");
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_DISMISS_NOTIF &&
	      st.mode == MEIZU_UI_MODE_STANDBY && !st.has_notif,
	      "swipe left dismisses notification");

	/* Incoming Call Answer & Decline hitboxes */
	st.mode       = MEIZU_UI_MODE_INCOMING_CALL;
	st.call.state = MEIZU_CALL_RINGING;
	g.type = MEIZU_GESTURE_SINGLE_TAP;
	g.x    = MEIZU_UI_CALL_ANSWER_CX;
	g.y    = MEIZU_UI_CALL_ANSWER_CY;
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_CALL_ANSWER &&
	      st.call.state == MEIZU_CALL_ACTIVE, "tap Answer hitbox answers call");
	g.x = MEIZU_UI_CALL_DECLINE_CX;
	g.y = MEIZU_UI_CALL_DECLINE_CY;
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_CALL_DECLINE &&
	      st.call.state == MEIZU_CALL_ENDED, "tap Decline/End hitbox ends call");

	/* Selfie tap anywhere fires shutter */
	st.mode = MEIZU_UI_MODE_SELFIE_VIEWFINDER;
	g.type = MEIZU_GESTURE_SINGLE_TAP; g.x = 110; g.y = 200;
	CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_SELFIE_SHUTTER &&
	      st.shutter_flash_ticks > 0U, "tap in Selfie mode fires shutter + flash");

	/* Now Playing Prev / Play-Pause / Next zones */
	st.mode = MEIZU_UI_MODE_NOW_PLAYING;
	st.now_playing.is_playing = 0U;
	g.type = MEIZU_GESTURE_SINGLE_TAP; g.y = 445;
	g.x = 45;  CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_MEDIA_PREV, "Prev touch zone");
	g.x = 120; CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_MEDIA_PLAY_PAUSE &&
	                 st.now_playing.is_playing == 1U, "Play/Pause touch zone toggles playback");
	g.x = 195; CHECK(meizu_rear_ui_handle_gesture(&st, &pm, g) == MEIZU_ACTION_MEDIA_NEXT, "Next touch zone");

	/* Accidental Pocket-Palm Rejection #1: 3 simultaneous fingers */
	{
		uint32_t rej_before = fsm.palm_rejects;
		ev = mk_touch(MZ07_REAR_EVT_TOUCH_DOWN, 0U, 60U, 200U, true);
		(void)meizu_rear_gesture_feed(&fsm, &ev, 5000ULL);
		ev = mk_touch(MZ07_REAR_EVT_TOUCH_DOWN, 1U, 120U, 240U, true);
		(void)meizu_rear_gesture_feed(&fsm, &ev, 5010ULL);
		ev = mk_touch(MZ07_REAR_EVT_TOUCH_DOWN, 2U, 180U, 280U, true);
		(void)meizu_rear_gesture_feed(&fsm, &ev, 5020ULL);
		ev = mk_touch(MZ07_REAR_EVT_TOUCH_UP, 0U, 60U, 200U, true);
		g = meizu_rear_gesture_feed(&fsm, &ev, 5060ULL);
		CHECK(g.type == MEIZU_GESTURE_NONE, "3-finger palm suppresses primary tap");
		CHECK(fsm.palm_rejects == rej_before + 1U, "3-finger palm increments palm_rejects");
		ev = mk_touch(MZ07_REAR_EVT_TOUCH_UP, 1U, 120U, 240U, true);
		(void)meizu_rear_gesture_feed(&fsm, &ev, 5070ULL);
		ev = mk_touch(MZ07_REAR_EVT_TOUCH_UP, 2U, 180U, 280U, true);
		(void)meizu_rear_gesture_feed(&fsm, &ev, 5080ULL);
		CHECK(!fsm.palm_latched, "palm latch clears once all fingers lift");
	}

	/* Accidental Pocket-Palm Rejection #2: proximity near (in pocket) */
	fsm.prox_near = true;
	{
		uint32_t rej_before = fsm.palm_rejects;
		ev.type = MZ07_REAR_EVT_DOUBLE_TAP; ev.finger = 0x24U; ev.x = 0U; ev.y = 0U;
		g = meizu_rear_gesture_feed(&fsm, &ev, 6000ULL);
		CHECK(g.type == MEIZU_GESTURE_NONE && fsm.palm_rejects > rej_before,
		      "pocket proximity suppresses 0xD3 double-tap wake");
	}
	fsm.prox_near = false;
}

/* 6. Burn-In Pixel-Shift, Power Manager (15s dim -> 45s sleep) & Flip-to-Wake */
static void
test_burnin_pm_and_flip_wake(void)
{
	meizu_rear_pm_t pm;
	meizu_rear_flip_det_t fd;
	meizu_rear_sensor_sample_t s;
	int32_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
	uint32_t step;

	for (step = 0U; step < 16U; step++) {
		int32_t dx = 0, dy = 0;
		meizu_ui_pixel_shift(step, &dx, &dy);
		CHECK(dx >= -4 && dx <= 4, "pixel-shift dx in [-4, +4]");
		CHECK(dy >= -6 && dy <= 6, "pixel-shift dy in [-6, +6]");
		if (dx < min_x) min_x = dx;
		if (dx > max_x) max_x = dx;
		if (dy < min_y) min_y = dy;
		if (dy > max_y) max_y = dy;
	}
	CHECK(min_x == -4 && max_x == 4 && min_y == -6 && max_y == 6,
	      "pixel-shift orbit spans full +/-4x6 px bounds");

	meizu_rear_pm_init(&pm, 220U);
	CHECK(meizu_rear_pm_step(&pm, 0U, 40U, false) == MEIZU_REAR_POWER_ON && pm.effective_bl == 220U,
	      "active low-APL keeps full brightness 220");
	CHECK(meizu_rear_pm_step(&pm, 5U, 180U, false) == MEIZU_REAR_POWER_ON && pm.effective_bl == 180U,
	      "high-APL (>140) caps AMOLED brightness at 180");
	CHECK(meizu_rear_pm_step(&pm, 15U, 40U, false) == MEIZU_REAR_POWER_IDLE_DIM && pm.effective_bl == 20U,
	      "15s idle transitions to IDLE_DIM (bl=20)");
	CHECK(meizu_rear_pm_step(&pm, 45U, 40U, false) == MEIZU_REAR_POWER_OFF && pm.effective_bl == 0U,
	      "45s idle transitions to POWER_OFF (bl=0)");
	CHECK(meizu_rear_pm_step(&pm, 60U, 40U, true) == MEIZU_REAR_POWER_ON,
	      "keep_awake (call/selfie) prevents sleep");

	/* Flip-to-wake sensor FSM */
	meizu_rear_flip_init(&fd);
	meizu_ui_memzero(&s, sizeof(s));
	s.magic = MEIZU_SENSOR_MAGIC;
	s.flags = MEIZU_SENSOR_FLAG_ACCEL | MEIZU_SENSOR_FLAG_PROX;
	s.prox_near = 0U;

	/* Single brief sample must NOT trigger flip wake */
	s.accel_z_mg = -950;
	CHECK(!meizu_rear_flip_update(&fd, &s), "single face-down sample does not false-wake");
	s.accel_z_mg = +980;
	(void)meizu_rear_flip_update(&fd, &s);

	/* Sustained 3 face-down samples -> clean flip wake! */
	s.accel_z_mg = -980;
	CHECK(!meizu_rear_flip_update(&fd, &s), "flip sample 1/3");
	CHECK(!meizu_rear_flip_update(&fd, &s), "flip sample 2/3");
	CHECK(meizu_rear_flip_update(&fd, &s), "flip sample 3/3 triggers wake");
	CHECK(!meizu_rear_flip_update(&fd, &s), "staying face-down does not re-trigger");

	/* Return face-up, then flip face-down WITH prox_near=1 (pocket) -> suppressed! */
	s.accel_z_mg = +980;
	(void)meizu_rear_flip_update(&fd, &s);
	(void)meizu_rear_flip_update(&fd, &s);
	(void)meizu_rear_flip_update(&fd, &s);
	s.prox_near  = 1U;
	s.accel_z_mg = -980;
	CHECK(!meizu_rear_flip_update(&fd, &s), "pocket flip 1/3 suppressed");
	CHECK(!meizu_rear_flip_update(&fd, &s), "pocket flip 2/3 suppressed");
	CHECK(!meizu_rear_flip_update(&fd, &s), "pocket flip 3/3 suppressed by proximity");
	CHECK(fd.flip_wake_count == 1U, "only uncovered flip incremented flip_wake_count");
}

/* 7. Unix Domain Socket IPC Validation & Real AF_UNIX SOCK_DGRAM Loopback */
static void
test_ipc_framing_and_socket_loopback(void)
{
	meizu_rear_ipc_msg_t tx, rx;
	meizu_rear_ui_state_t st;
	char sock_path[96];
	struct sockaddr_un addr;
	int srv, cli;
	ssize_t n;

	/* Negative validation tests */
	meizu_ui_memzero(&tx, sizeof(tx));
	CHECK(!meizu_rear_ipc_validate(&tx, 4U, &rx), "reject truncated IPC packet");
	CHECK(!meizu_rear_ipc_validate(&tx, sizeof(tx), &rx), "reject zero magic");
	tx.magic = MEIZU_REAR_IPC_MAGIC;
	tx.version = 99U;
	tx.msg_type = MEIZU_IPC_PING;
	CHECK(!meizu_rear_ipc_validate(&tx, meizu_rear_ipc_header_size(), &rx), "reject bad version");
	tx.version = MEIZU_REAR_IPC_VERSION;
	tx.payload_len = 9999U;
	CHECK(!meizu_rear_ipc_validate(&tx, sizeof(tx), &rx), "reject oversized payload_len");

	/* Unterminated string sanitization */
	meizu_ui_memzero(&tx, sizeof(tx));
	tx.magic       = MEIZU_REAR_IPC_MAGIC;
	tx.version     = MEIZU_REAR_IPC_VERSION;
	tx.msg_type    = MEIZU_IPC_NOTIFICATION;
	tx.payload_len = (uint32_t)sizeof(meizu_ipc_notification_t);
	memset(tx.u.notif.title, 'A', sizeof(tx.u.notif.title));
	CHECK(meizu_rear_ipc_validate(&tx, meizu_rear_ipc_header_size() + tx.payload_len, &rx),
	      "valid notification passes validation");
	CHECK(rx.u.notif.title[sizeof(rx.u.notif.title) - 1U] == '\0',
	      "IPC validator forces NUL termination on unterminated strings");

	/* Live AF_UNIX SOCK_DGRAM loopback test */
	snprintf(sock_path, sizeof(sock_path), "/tmp/p7_05_test_%d.sock", (int)getpid());
	(void)unlink(sock_path);

	srv = socket(AF_UNIX, SOCK_DGRAM, 0);
	cli = socket(AF_UNIX, SOCK_DGRAM, 0);
	CHECK(srv >= 0 && cli >= 0, "create AF_UNIX SOCK_DGRAM pair");
	if (srv >= 0 && cli >= 0) {
		memset(&addr, 0, sizeof(addr));
		addr.sun_family = AF_UNIX;
		meizu_ui_strlcpy(addr.sun_path, sock_path, sizeof(addr.sun_path));
		CHECK(bind(srv, (const struct sockaddr *)&addr, sizeof(addr)) == 0, "bind AF_UNIX socket");

		meizu_rear_ui_state_init(&st);

		/* Send NOTIFICATION over socket -> switches to NOTIFICATION & requests wake */
		meizu_ui_memzero(&tx, sizeof(tx));
		tx.magic       = MEIZU_REAR_IPC_MAGIC;
		tx.version     = MEIZU_REAR_IPC_VERSION;
		tx.msg_type    = MEIZU_IPC_NOTIFICATION;
		tx.seq         = 1U;
		tx.payload_len = (uint32_t)sizeof(meizu_ipc_notification_t);
		meizu_ui_strlcpy(tx.u.notif.app_badge, "Mail", sizeof(tx.u.notif.app_badge));
		meizu_ui_strlcpy(tx.u.notif.title, "Release Ready", sizeof(tx.u.notif.title));
		meizu_ui_strlcpy(tx.u.notif.preview, "PRO 7 iOS 16.5 rear screen online", sizeof(tx.u.notif.preview));

		n = sendto(cli, &tx, meizu_rear_ipc_header_size() + tx.payload_len, 0,
		           (const struct sockaddr *)&addr, sizeof(addr));
		CHECK(n == (ssize_t)(meizu_rear_ipc_header_size() + tx.payload_len), "sendto NOTIFICATION");
		{
			uint8_t buf[sizeof(meizu_rear_ipc_msg_t)];
			n = recv(srv, buf, sizeof(buf), 0);
			CHECK(n > 0 && meizu_rear_ipc_validate(buf, (size_t)n, &rx), "recv & validate NOTIFICATION");
			CHECK(meizu_rear_ui_apply_ipc(&st, &rx) && st.mode == MEIZU_UI_MODE_NOTIFICATION,
			      "IPC NOTIFICATION wakes & switches UI mode");
		}

		/* Send INCOMING_CALL over socket -> preempts NOTIFICATION! */
		meizu_ui_memzero(&tx, sizeof(tx));
		tx.magic       = MEIZU_REAR_IPC_MAGIC;
		tx.version     = MEIZU_REAR_IPC_VERSION;
		tx.msg_type    = MEIZU_IPC_INCOMING_CALL;
		tx.seq         = 2U;
		tx.payload_len = (uint32_t)sizeof(meizu_ipc_call_t);
		tx.u.call.call_id = 7U;
		tx.u.call.state   = MEIZU_CALL_RINGING;
		meizu_ui_strlcpy(tx.u.call.caller, "OPERATOR", sizeof(tx.u.call.caller));

		n = sendto(cli, &tx, meizu_rear_ipc_header_size() + tx.payload_len, 0,
		           (const struct sockaddr *)&addr, sizeof(addr));
		CHECK(n > 0, "sendto INCOMING_CALL");
		{
			uint8_t buf[sizeof(meizu_rear_ipc_msg_t)];
			n = recv(srv, buf, sizeof(buf), 0);
			CHECK(n > 0 && meizu_rear_ipc_validate(buf, (size_t)n, &rx), "recv & validate INCOMING_CALL");
			CHECK(meizu_rear_ui_apply_ipc(&st, &rx) && st.mode == MEIZU_UI_MODE_INCOMING_CALL,
			      "IPC INCOMING_CALL preempts Notification");
		}

		/* Send SELFIE_CTRL active=1 -> switches to SELFIE_VIEWFINDER */
		meizu_ui_memzero(&tx, sizeof(tx));
		tx.magic       = MEIZU_REAR_IPC_MAGIC;
		tx.version     = MEIZU_REAR_IPC_VERSION;
		tx.msg_type    = MEIZU_IPC_SELFIE_CTRL;
		tx.seq         = 3U;
		tx.payload_len = (uint32_t)sizeof(meizu_ipc_selfie_ctrl_t);
		tx.u.selfie.active        = 1U;
		tx.u.selfie.countdown_sec = 3U;
		tx.u.selfie.mirror_x      = 1U;
		tx.u.selfie.src_width     = 2016U;
		tx.u.selfie.src_height    = 1508U;
		n = sendto(cli, &tx, meizu_rear_ipc_header_size() + tx.payload_len, 0,
		           (const struct sockaddr *)&addr, sizeof(addr));
		CHECK(n > 0, "sendto SELFIE_CTRL");
		{
			uint8_t buf[sizeof(meizu_rear_ipc_msg_t)];
			n = recv(srv, buf, sizeof(buf), 0);
			CHECK(n > 0 && meizu_rear_ipc_validate(buf, (size_t)n, &rx), "recv & validate SELFIE_CTRL");
			CHECK(meizu_rear_ui_apply_ipc(&st, &rx) && st.mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER &&
			      st.selfie.countdown_sec == 3U, "IPC SELFIE_CTRL activates selfie viewfinder");
		}
	}
	if (cli >= 0) close(cli);
	if (srv >= 0) close(srv);
	(void)unlink(sock_path);
}

int
main(void)
{
	test_abi_contracts();
	test_graphics_primitives();
	test_ui_modes_1_2_3_5();
	test_selfie_viewfinder();
	test_touch_gestures_and_palm_rejection();
	test_burnin_pm_and_flip_wake();
	test_ipc_framing_and_socket_loopback();

	printf("test_p7_05_rear_ui: %u passed, %u failed\n", g_pass, g_fail);
	return g_fail == 0U ? 0 : 1;
}

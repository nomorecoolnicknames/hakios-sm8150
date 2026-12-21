/*
 * test_f44_05.c -- C11 ASan+UBSan host test suite for F44-05:
 *   1. Display EDID/ColorSync gating, HiDPI 2x mode math & scale-resolutions
 *   2. PM8150L WLED brightness slider normalization, readback & 15% stepping
 *   3. Touchpad bugfix helpers (scroll sign, zoom Q8->IOFixed / Cmd+-, fallback)
 *   4. Hardware button chords FSM (VolUp+VolDown -> LALT+LGUI+F5; Power+Vol -> WLED)
 *   5. Optional direct verification of patched iokit/Kernel/vayu_mac_trackpad.h
 *      when compiled with -DF44_TEST_PATCHED_TRACKPAD -I<patched_iokit_Kernel>
 *
 * Build & run:
 *   cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g \
 *      test_f44_05.c -o test_f44_05 && ./test_f44_05
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_mac13_input_disp_f44_logic.h"

#ifdef F44_TEST_PATCHED_TRACKPAD
#include "vayu_mac_trackpad.h"
#endif

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

/* Build a minimal 128-byte EDID matching MiniIOMobileFramebuffer.cpp::vayuEDID */
static void
build_test_edid(uint8_t e[128], uint32_t width, uint32_t height, uint32_t hz)
{
	static const uint8_t head[8] = { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
	static const uint8_t srgb[10] = { 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54 };
	const uint32_t hblank = 160, vblank = 40;
	const uint32_t hmm = VAYU_F44_PANEL_W_MM, vmm = VAYU_F44_PANEL_H_MM;
	uint32_t clock = (uint32_t)(((uint64_t)(width + hblank) * (height + vblank) * hz) / 10000ULL);
	uint8_t *d = e + 54;
	uint8_t sum = 0;

	memset(e, 0, 128);
	memcpy(e, head, 8);
	e[8] = (uint8_t)(VAYU_F44_DISP_VENDOR_ID >> 8);
	e[9] = (uint8_t)(VAYU_F44_DISP_VENDOR_ID & 0xffu);
	e[10] = (uint8_t)(VAYU_F44_DISP_PRODUCT_ID & 0xffu);
	e[11] = (uint8_t)(VAYU_F44_DISP_PRODUCT_ID >> 8);
	e[17] = 2021 - 1990;
	e[18] = 1;
	e[19] = 4;
	e[20] = 0xa0;
	e[21] = (uint8_t)((hmm + 5u) / 10u);
	e[22] = (uint8_t)((vmm + 5u) / 10u);
	e[23] = 120;
	e[24] = 0x06;
	memcpy(e + 25, srgb, 10);
	for (int i = 38; i < 54; i++) {
		e[i] = 0x01;
	}
	if (clock > 0xffffu) {
		clock = 0xffffu;
	}
	d[0] = (uint8_t)(clock & 0xffu);
	d[1] = (uint8_t)((clock >> 8) & 0xffu);
	d[2] = (uint8_t)(width & 0xffu);
	d[3] = (uint8_t)(hblank & 0xffu);
	d[4] = (uint8_t)(((width >> 8) << 4) | (hblank >> 8));
	d[5] = (uint8_t)(height & 0xffu);
	d[6] = (uint8_t)(vblank & 0xffu);
	d[7] = (uint8_t)(((height >> 8) << 4) | (vblank >> 8));
	d[12] = (uint8_t)(hmm & 0xffu);
	d[13] = (uint8_t)(vmm & 0xffu);
	d[14] = (uint8_t)(((hmm >> 8) << 4) | (vmm >> 8));
	d[17] = 0x1e;
	for (int i = 0; i < 127; i++) {
		sum = (uint8_t)(sum + e[i]);
	}
	e[127] = (uint8_t)(0x100u - sum);
}

static void
test_display_edid_and_hidpi(void)
{
	/* Strict default-off opt-in gating */
	CHECK(!vayu_f44_should_publish_display(0, 1, 1), "iOS (macos_abi=0) must never publish macOS display child");
	CHECK(!vayu_f44_should_publish_display(1, 0, 0), "default-off (fix=0, slider=0) must not publish display child");
	CHECK(vayu_f44_should_publish_display(1, 1, 0), "macos_display_fix=1 MUST publish IODisplay/EDID");
	CHECK(vayu_f44_should_publish_display(1, 2, 0), "macos_display_fix=2 publishes IODisplay/EDID");
	CHECK(vayu_f44_should_publish_display(1, 0, 1), "macos_wled_slider=1 publishes IODisplay");

	CHECK(!vayu_f44_should_enable_wled_slider(0, 1, 1), "WLED slider off on iOS");
	CHECK(!vayu_f44_should_enable_wled_slider(1, 0, 0), "WLED slider default off");
	CHECK(vayu_f44_should_enable_wled_slider(1, 1, 0), "WLED slider active under macos_display_fix=1");
	CHECK(vayu_f44_should_enable_wled_slider(1, 0, 1), "WLED slider active under macos_wled_slider=1");

	CHECK(!vayu_f44_should_publish_hidpi(0, 1), "HiDPI off on iOS");
	CHECK(!vayu_f44_should_publish_hidpi(1, 0), "HiDPI default off");
	CHECK(vayu_f44_should_publish_hidpi(1, 1), "HiDPI active under macos_hidpi=1");

	/* EDID validation */
	uint8_t edid[128];
	build_test_edid(edid, 1080, 2400, 120);
	CHECK(vayu_f44_edid_checksum_valid(edid), "1080x2400@120 EDID checksum valid");
	edid[24] ^= 0x01;
	CHECK(!vayu_f44_edid_checksum_valid(edid), "corrupted EDID detected");
	CHECK(!vayu_f44_edid_checksum_valid(NULL), "NULL EDID rejected");

	/* HiDPI 2x portrait 1080x2400 -> 540x1200@2x (rot90: 1200x540@2x) */
	struct vayu_f44_hidpi_mode hm;
	CHECK(vayu_f44_compute_hidpi_mode(1080, 2400, false, &hm), "portrait HiDPI valid");
	CHECK(hm.valid && hm.scale == 2u, "portrait scale == 2");
	CHECK(hm.logical_w == 540u && hm.logical_h == 1200u, "portrait logical 540x1200");
	CHECK(hm.rot90_logical_w == 1200u && hm.rot90_logical_h == 540u, "portrait rot90 logical 1200x540");
	CHECK(hm.backing_w == 1080u && hm.backing_h == 2400u, "portrait backing 1080x2400");

	/* HiDPI 2x landscape turned 2400x1080 -> 1200x540@2x */
	CHECK(vayu_f44_compute_hidpi_mode(2400, 1080, true, &hm), "landscape HiDPI valid");
	CHECK(hm.logical_w == 1200u && hm.logical_h == 540u, "landscape logical 1200x540");
	CHECK(hm.backing_w == 2400u && hm.backing_h == 1080u, "landscape backing 2400x1080");

	/* Invalid dimensions */
	CHECK(!vayu_f44_compute_hidpi_mode(0, 2400, false, &hm), "zero width rejected");
	CHECK(!vayu_f44_compute_hidpi_mode(1080, 1, false, &hm), "1px height rejected");

	/* scale-resolutions big-endian encoding */
	uint8_t sr[16];
	CHECK(vayu_f44_encode_scale_res(sr, 540, 1200, true) == 16u, "HiDPI scale-res 16 bytes");
	CHECK(sr[0] == 0x00 && sr[1] == 0x00 && sr[2] == 0x02 && sr[3] == 0x1c, "540 BE32");
	CHECK(sr[4] == 0x00 && sr[5] == 0x00 && sr[6] == 0x04 && sr[7] == 0xb0, "1200 BE32");
	CHECK(sr[11] == 0x01 && sr[13] == 0x20, "HiDPI flags 0x00000001 0x00200000");

	CHECK(vayu_f44_encode_scale_res(sr, 1080, 2400, false) == 8u, "1x scale-res 8 bytes");
	CHECK(sr[2] == 0x04 && sr[3] == 0x38, "1080 BE32");
	CHECK(sr[6] == 0x09 && sr[7] == 0x60, "2400 BE32");
}

static void
test_wled_brightness_and_slider(void)
{
	struct vayu_f44_bl_conversion conv;

	/* Standard 16-bit brightness (0..65536) */
	CHECK(vayu_f44_bl_convert(VAYU_F44_BL_KEY_BRIGHTNESS, 32768, 0, &conv), "brightness 50%");
	CHECK(conv.valid && conv.power_on, "brightness 50% power on");
	CHECK(conv.raw_12bit == 2048u, "brightness 32768/65536 -> 2048/4095");
	CHECK(conv.permille == 500u, "brightness 50% -> 500 permille");
	CHECK(conv.norm_16bit >= 32760u && conv.norm_16bit <= 32784u, "readback roundtrip ~32768");

	/* Full brightness & overflow clamping */
	CHECK(vayu_f44_bl_convert(VAYU_F44_BL_KEY_BRIGHTNESS, 99999, 65536, &conv), "brightness clamp");
	CHECK(conv.raw_12bit == 4095u && conv.norm_16bit == 65536u && conv.permille == 1000u, "clamped max");

	/* Zero turns off */
	CHECK(vayu_f44_bl_convert(VAYU_F44_BL_KEY_BRIGHTNESS, 0, 65536, &conv), "brightness 0");
	CHECK(conv.valid && !conv.power_on && conv.raw_12bit == 0u, "brightness 0 powers off");

	/* linear-brightness 12-bit (0..4095) */
	CHECK(vayu_f44_bl_convert(VAYU_F44_BL_KEY_LINEAR_BRIGHTNESS, 1024, 0, &conv), "linear-brightness 1024");
	CHECK(conv.raw_12bit == 1024u && conv.power_on, "linear-brightness 1024 exact");

	/* linear-brightness 16-bit auto-scale (>4095 without explicit max) */
	CHECK(vayu_f44_bl_convert(VAYU_F44_BL_KEY_LINEAR_BRIGHTNESS, 49152, 0, &conv), "linear-brightness 16-bit 75%");
	CHECK(conv.raw_12bit == 3071u, "linear-brightness 49152/65536 -> 3071/4095");

	/* linear-brightness with explicit max */
	CHECK(vayu_f44_bl_convert(VAYU_F44_BL_KEY_LINEAR_BRIGHTNESS, 500, 1000, &conv), "linear-brightness explicit max");
	CHECK(conv.raw_12bit == 2048u, "500/1000 -> 2048");

	/* rawBrightness 1..4095 */
	CHECK(vayu_f44_bl_convert(VAYU_F44_BL_KEY_RAW_BRIGHTNESS, 1, 0, &conv), "rawBrightness min=1");
	CHECK(conv.raw_12bit == 1u && conv.power_on && conv.permille == 1u, "min raw stays >=1 permille");

	/* HW scaling: 12-bit exact, 15-bit proportional */
	CHECK(vayu_f44_wled_raw_to_hw(491, 0xfff) == 491u, "12-bit 491 exact");
	CHECK(vayu_f44_wled_raw_to_hw(0, 0xfff) == 1u, "12-bit 0 clamps to 1");
	CHECK(vayu_f44_wled_raw_to_hw(9999, 0xfff) == 4095u, "12-bit overflow clamps to 4095");
	CHECK(vayu_f44_wled_raw_to_hw(4095, 0x7fff) == 0x7fffu, "15-bit max == 0x7fff");
	CHECK(vayu_f44_wled_raw_to_hw(2048, 0x7fff) == 16388u, "15-bit midpoint");

	/* Hardware chord 15% stepping clamped [128..3600] */
	uint32_t lvl = 491u; /* UEFI default */
	lvl = vayu_f44_wled_chord_step(lvl, +1);
	CHECK(lvl == 491u + VAYU_F44_WLED_CHORD_STEP, "first +15% step from 491");
	for (int i = 0; i < 10; i++) {
		lvl = vayu_f44_wled_chord_step(lvl, +1);
	}
	CHECK(lvl == 3600u, "repeated +15% clamps safely at 3600");
	for (int i = 0; i < 10; i++) {
		lvl = vayu_f44_wled_chord_step(lvl, -1);
	}
	CHECK(lvl == 128u, "repeated -15% clamps safely at 128 (never dark)");
	CHECK(vayu_f44_wled_chord_step(50u, +1) == 128u + VAYU_F44_WLED_CHORD_STEP, "below-min up starts from 128");
	CHECK(vayu_f44_wled_chord_step(4095u, -1) == 3600u - VAYU_F44_WLED_CHORD_STEP, "above-max down starts from 3600");
}

static void
test_touchpad_helpers(void)
{
	/* Natural scroll sign matches VayuTouchGesture.h:525-531 */
	CHECK(vayu_f44_scroll_sign(true) == -1, "natural scroll negates dy (finger up -> +scroll)");
	CHECK(vayu_f44_scroll_sign(false) == 1, "non-natural scroll keeps dy");

	/* Zoom Q8 -> 16.16 IOFixed (zero UB on negatives/extremes) */
	CHECK(vayu_f44_zoom_q8_to_fixed16(256) == 65536, "+1.0 Q8 -> +1.0 fixed16");
	CHECK(vayu_f44_zoom_q8_to_fixed16(-256) == -65536, "-1.0 Q8 -> -1.0 fixed16");
	CHECK(vayu_f44_zoom_q8_to_fixed16(100000) == (32767 << 8), "positive clamp safe");
	CHECK(vayu_f44_zoom_q8_to_fixed16(-100000) == (int32_t)((uint32_t)(-32768) << 8), "negative clamp safe");

	/* Zoom key combo mapping */
	uint16_t mod = 0, key = 0;
	CHECK(vayu_f44_zoom_to_key_combo(18, 18, &mod, &key) && mod == VAYU_F44_HID_LGUI && key == VAYU_F44_HID_EQUAL,
	    "pinch out -> Cmd+'='");
	CHECK(vayu_f44_zoom_to_key_combo(-18, 18, &mod, &key) && mod == VAYU_F44_HID_LGUI && key == VAYU_F44_HID_MINUS,
	    "pinch in -> Cmd+'-'");
	CHECK(!vayu_f44_zoom_to_key_combo(10, 18, &mod, &key), "below threshold emits no key");

	/* Safe relative fallback when trackpad enabled */
	CHECK(vayu_f44_trackpad_fallback_relative(true, false) == true, "trackpad enabled -> forces relative fallback");
	CHECK(vayu_f44_trackpad_fallback_relative(false, false) == false, "trackpad disabled -> preserves absolute");
}

struct mock_kbd {
	uint32_t usages[16];
	bool     downs[16];
	int      count;
	int      calls;
	int      fail_at; /* -1 = never fail */
};

static bool
mock_send_key(void *ctx, uint32_t usage, bool down)
{
	struct mock_kbd *k = (struct mock_kbd *)ctx;
	int call_idx = k->calls++;
	if (k->fail_at >= 0 && call_idx == k->fail_at) {
		return false;
	}
	if (k->count < 16) {
		k->usages[k->count] = usage;
		k->downs[k->count] = down;
		k->count++;
	}
	return true;
}

static void
test_button_chords(void)
{
	struct vayu_f44_btn_chord st;
	struct vayu_f44_chord_result r;

	/* 1. Default-off (macos_btn_chords=0): every press/release forwarded untouched */
	vayu_f44_btn_chord_init(&st, false);
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && r.forward_to_hid, "disabled: VolUp down forwarded");
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_DOWN, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && r.forward_to_hid, "disabled: VolDown down forwarded");
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_LOCK, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && r.forward_to_hid && !r.cancel_power_hold, "disabled: Power forwarded");

	/* 2. Enabled: VolUp + VolDown -> AssistiveControl (LALT + LGUI + F5), zero stuck keys */
	vayu_f44_btn_chord_init(&st, true);
	int down_balance[3] = { 0, 0, 0 };

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && r.forward_to_hid, "VolUp first press forwarded");
	if (r.forward_to_hid) down_balance[1]++;

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_DOWN, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_ACCESSIBILITY_KBD && !r.forward_to_hid, "VolUp+VolDown fires AssistiveControl & suppresses VolDown");
	if (r.forward_to_hid) down_balance[2]++;

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_DOWN, false, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && !r.forward_to_hid, "suppressed VolDown release also suppressed");
	if (r.forward_to_hid) down_balance[2]--;

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, false, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && r.forward_to_hid, "forwarded VolUp release balanced");
	if (r.forward_to_hid) down_balance[1]--;
	CHECK(down_balance[0] == 0 && down_balance[1] == 0 && down_balance[2] == 0, "zero stuck HID buttons after VolUp+VolDown");

	/* Reverse order: VolDown + VolUp */
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_DOWN, true, &r);
	if (r.forward_to_hid) down_balance[2]++;
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_ACCESSIBILITY_KBD && !r.forward_to_hid, "VolDown+VolUp fires AssistiveControl");
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, false, &r);
	CHECK(!r.forward_to_hid, "suppressed VolUp release suppressed");
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_DOWN, false, &r);
	if (r.forward_to_hid) down_balance[2]--;
	CHECK(down_balance[2] == 0 && st.kbd_chord_count == 2u, "reverse VolDown+VolUp balanced & counted");

	/* 3. Power + VolUp (twice) + Power + VolDown -> WLED +/-15% & cancel_power_hold */
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_LOCK, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && r.forward_to_hid, "Power down forwarded");
	down_balance[0]++;

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_WLED_UP && !r.forward_to_hid && r.cancel_power_hold, "Power+VolUp -> WLED_UP + cancel hold");
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, false, &r);
	CHECK(!r.forward_to_hid, "Power+VolUp release suppressed");

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_WLED_UP && !r.forward_to_hid && r.cancel_power_hold, "Power+VolUp repeat -> WLED_UP");
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_UP, false, &r);
	CHECK(!r.forward_to_hid, "Power+VolUp repeat release suppressed");

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_DOWN, true, &r);
	CHECK(r.action == VAYU_F44_CHORD_WLED_DOWN && !r.forward_to_hid && r.cancel_power_hold, "Power+VolDown -> WLED_DOWN");
	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_VOL_DOWN, false, &r);
	CHECK(!r.forward_to_hid, "Power+VolDown release suppressed");

	vayu_f44_btn_chord_feed(&st, VAYU_F44_BTN_LOCK, false, &r);
	CHECK(r.action == VAYU_F44_CHORD_NONE && r.forward_to_hid, "Power up closes paired Power down");
	down_balance[0]--;
	CHECK(down_balance[0] == 0 && down_balance[1] == 0 && down_balance[2] == 0, "zero stuck HID buttons after Power chords");
	CHECK(st.wled_up_count == 2u && st.wled_down_count == 1u, "WLED chord counters exact");

	/* 4. Accessibility keyboard key sequence: LALT down, LGUI down, F5 down, F5 up, LGUI up, LALT up */
	struct mock_kbd mk;
	memset(&mk, 0, sizeof(mk));
	mk.fail_at = -1;
	CHECK(vayu_f44_dispatch_accessibility_kbd(mock_send_key, &mk), "accessibility kbd dispatch succeeds");
	CHECK(mk.count == 6, "6 key edges sent");
	CHECK(mk.usages[0] == VAYU_F44_HID_LALT && mk.downs[0] == true, "edge 0: LALT down");
	CHECK(mk.usages[1] == VAYU_F44_HID_LGUI && mk.downs[1] == true, "edge 1: LGUI down");
	CHECK(mk.usages[2] == VAYU_F44_HID_F5   && mk.downs[2] == true, "edge 2: F5 down");
	CHECK(mk.usages[3] == VAYU_F44_HID_F5   && mk.downs[3] == false, "edge 3: F5 up");
	CHECK(mk.usages[4] == VAYU_F44_HID_LGUI && mk.downs[4] == false, "edge 4: LGUI up");
	CHECK(mk.usages[5] == VAYU_F44_HID_LALT && mk.downs[5] == false, "edge 5: LALT up");

	/* Failure on LGUI still releases LALT cleanly */
	memset(&mk, 0, sizeof(mk));
	mk.fail_at = 1;
	CHECK(!vayu_f44_dispatch_accessibility_kbd(mock_send_key, &mk), "LGUI failure returns false");
	CHECK(mk.count == 2 && mk.usages[0] == VAYU_F44_HID_LALT && mk.downs[0] == true &&
	      mk.usages[1] == VAYU_F44_HID_LALT && mk.downs[1] == false, "LALT released on LGUI failure");
	CHECK(!vayu_f44_dispatch_accessibility_kbd(NULL, NULL), "NULL callback rejected safely");
}

#ifdef F44_TEST_PATCHED_TRACKPAD
/* Convert portrait panel px (rot=0) to raw 0..65535 */
static uint32_t
px_to_raw(int32_t px, uint32_t dim)
{
	return (uint32_t)(((uint64_t)px * 65535ULL) / (uint64_t)(dim - 1u));
}

static void
test_patched_trackpad_fsm(void)
{
	struct vmt_config cfg;
	struct vmt_state st;
	struct vmt_out out[VMT_OUT_MAX];

	vmt_default_config(&cfg);
	cfg.enabled = true;
	cfg.natural_scroll = true;
	cfg.pinch_key_mode = true;
	cfg.rotation = 0u; /* portrait 1080x2400 */
	cfg.panel_w = 1080u;
	cfg.panel_h = 2400u;
	cfg.tap_slop_px = 12;

	/* Bug 1: Natural scroll sign (finger moves UP: dy < 0 -> scroll sy > 0) */
	vmt_init(&st, &cfg);
	uint64_t t = 1000000ULL;
	vmt_touch(&st, VMT_TOUCH_DOWN, 0, px_to_raw(400, 1080), px_to_raw(1200, 2400), t, out, VMT_OUT_MAX);
	vmt_touch(&st, VMT_TOUCH_DOWN, 1, px_to_raw(600, 1080), px_to_raw(1200, 2400), t + 4000, out, VMT_OUT_MAX);
	int n = vmt_touch(&st, VMT_TOUCH_MOVE, 0, px_to_raw(400, 1080), px_to_raw(1140, 2400), t + 12000, out, VMT_OUT_MAX);
	int scroll_y_sum = 0;
	for (int i = 0; i < n; i++) {
		if (out[i].kind == VMT_OUT_SCROLL) scroll_y_sum += out[i].b;
	}
	n = vmt_touch(&st, VMT_TOUCH_MOVE, 1, px_to_raw(600, 1080), px_to_raw(1140, 2400), t + 20000, out, VMT_OUT_MAX);
	for (int i = 0; i < n; i++) {
		if (out[i].kind == VMT_OUT_SCROLL) scroll_y_sum += out[i].b;
	}
	CHECK(scroll_y_sum > 0, "patched vayu_mac_trackpad.h: natural_scroll=1 finger UP produces POSITIVE scroll sy");

	/* Non-natural scroll flips sign */
	cfg.natural_scroll = false;
	vmt_init(&st, &cfg);
	vmt_touch(&st, VMT_TOUCH_DOWN, 0, px_to_raw(400, 1080), px_to_raw(1200, 2400), t, out, VMT_OUT_MAX);
	vmt_touch(&st, VMT_TOUCH_DOWN, 1, px_to_raw(600, 1080), px_to_raw(1200, 2400), t + 4000, out, VMT_OUT_MAX);
	n = vmt_touch(&st, VMT_TOUCH_MOVE, 0, px_to_raw(400, 1080), px_to_raw(1140, 2400), t + 12000, out, VMT_OUT_MAX);
	int non_nat_y = 0;
	for (int i = 0; i < n; i++) {
		if (out[i].kind == VMT_OUT_SCROLL) non_nat_y += out[i].b;
	}
	CHECK(non_nat_y < 0, "patched vayu_mac_trackpad.h: natural_scroll=0 finger UP produces NEGATIVE scroll sy");

	/* Bug 3: Preserve initial displacement on VMT_ONE_PENDING -> VMT_ONE_MOVE */
	cfg.natural_scroll = true;
	vmt_init(&st, &cfg);
	vmt_touch(&st, VMT_TOUCH_DOWN, 0, px_to_raw(500, 1080), px_to_raw(1000, 2400), t, out, VMT_OUT_MAX);
	/* Creep 1 px at a time from 500..511 (below 12 px slop) */
	for (int dx = 1; dx <= 11; dx++) {
		n = vmt_touch(&st, VMT_TOUCH_MOVE, 0, px_to_raw(500 + dx, 1080), px_to_raw(1000, 2400),
		    t + (uint64_t)dx * 4000ULL, out, VMT_OUT_MAX);
		CHECK(n == 0, "below tap_slop_px emits no premature move");
	}
	/* Crossing 12 px at dx=12 must emit initial displacement (~7..12 px with Q8 accel), NOT 0 or 1 px */
	n = vmt_touch(&st, VMT_TOUCH_MOVE, 0, px_to_raw(512, 1080), px_to_raw(1000, 2400),
	    t + 12ULL * 4000ULL, out, VMT_OUT_MAX);
	CHECK(n == 1 && out[0].kind == VMT_OUT_REL && out[0].a >= 7,
	    "patched vayu_mac_trackpad.h: initial 12px displacement preserved on VMT_ONE_PENDING->VMT_ONE_MOVE");

	/* Bug 4: vmt_set_mode() refuses while finger is down, succeeds when idle */
	CHECK(!vmt_set_mode(&st, false), "vmt_set_mode refuses while finger is down");
	vmt_touch(&st, VMT_TOUCH_UP, 0, px_to_raw(512, 1080), px_to_raw(1000, 2400), t + 60000ULL, out, VMT_OUT_MAX);
	CHECK(vmt_set_mode(&st, false) && !vmt_is_trackpad_mode(&st), "vmt_set_mode(false) succeeds when idle");
	CHECK(vmt_set_mode(&st, true) && vmt_is_trackpad_mode(&st), "vmt_set_mode(true) re-enables cleanly");
}
#endif

int
main(void)
{
	test_display_edid_and_hidpi();
	test_wled_brightness_and_slider();
	test_touchpad_helpers();
	test_button_chords();
#ifdef F44_TEST_PATCHED_TRACKPAD
	test_patched_trackpad_fsm();
#endif

	printf("F44-05 test suite: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

/*
 * test_f43_01.c — Host C11 ASan+UBSan unit test suite for HakiOS F43-01
 * (iOS 16.5 Camera [0.5x | 1x] DualWide Pill, Native PM8150L Flash/Torch,
 *  AVFlashlight/AVGestalt/FigCaptureSource, AE Dark-Frame Fix, NV12->RGB24 PPM).
 *
 * Build & run (standalone):
 *   clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       test_f43_01.c -lm -o test_f43_01 && ./test_f43_01
 * Build & run (with patched cam_05x_f42_logic.h cross-check):
 *   clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -DVAYU_TEST_WITH_F42_HDR -I. -I<patched_src_dir> test_f43_01.c -lm -o test_f43_01 && ./test_f43_01
 */
#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef VAYU_TEST_WITH_F42_HDR
#include "cam_05x_f42_logic.h"
#endif
#include "cam_flash_f43_logic.h"

static unsigned g_pass = 0;
static unsigned g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

#define CHECK_NEAR(a, b, eps, msg) CHECK(fabs((double)(a) - (double)(b)) <= (eps), (msg))

/* ---- 1. Boot-arg parser tests ------------------------------------------------------------ */
static void
test_bootarg_parser(void)
{
	struct vayu_cam_f43_cfg c;

	vayu_cam_f43_cfg_parse(NULL, &c);
	CHECK(!c.cam_flash && !c.cam_05x && !c.umbrella_f41 && !c.umbrella_f42 && !c.zoom_ctrl_hook,
	    "NULL bootargs -> all default off");

	vayu_cam_f43_cfg_parse("", &c);
	CHECK(!c.cam_flash && !c.cam_05x && !c.zoom_ctrl_hook, "empty bootargs -> all default off");

	/* Token-boundary rejection */
	vayu_cam_f43_cfg_parse("xvayu_cam_flash=1 vayu_cam_flash=1x foo_vayu_cam_05x=1", &c);
	CHECK(!c.cam_flash && !c.cam_05x && !c.zoom_ctrl_hook, "token boundary rejects prefix/suffix junk");

	/* Independent one-variable-per-run: vayu_cam_flash=1 alone */
	vayu_cam_f43_cfg_parse("cam=5 torch=3 vayu_cam_flash=1", &c);
	CHECK(c.cam_flash && !c.cam_05x && !c.umbrella_f42 && !c.zoom_ctrl_hook,
	    "vayu_cam_flash=1 does not enable 05x");

	/* Explicit off */
	vayu_cam_f43_cfg_parse("vayu_cam_flash=0 vayu_cam_05x=0 vayu_cam_05x_f42=0", &c);
	CHECK(!c.cam_flash && !c.cam_05x && !c.umbrella_f42 && !c.zoom_ctrl_hook,
	    "explicit =0 disables all");

	/* f42 umbrella + cam_05x enables zoom_ctrl_hook, keeps cam_flash off */
	vayu_cam_f43_cfg_parse("cam=5 vayu_cam_05x=1 vayu_cam_05x_f42=1", &c);
	CHECK(!c.cam_flash && c.cam_05x && c.umbrella_f42 && c.zoom_ctrl_hook,
	    "vayu_cam_05x=1 + f42=1 enables zoomctl, keeps flash off");

	/* Explicit zoomctl=0 overrides umbrella */
	vayu_cam_f43_cfg_parse("vayu_cam_05x=1 vayu_cam_05x_f42=1 vayu_cam_05x_zoomctl=0", &c);
	CHECK(c.cam_05x && c.umbrella_f42 && !c.zoom_ctrl_hook,
	    "explicit zoomctl=0 overrides umbrella");

	/* Explicit zoomctl=1 works standalone */
	vayu_cam_f43_cfg_parse("vayu_cam_05x_zoomctl=1", &c);
	CHECK(c.zoom_ctrl_hook && !c.umbrella_f42 && !c.cam_flash,
	    "explicit zoomctl=1 enables zoom_ctrl_hook");

	/* Long >2.5 KB bootargs line (typical live i16 cmdline) */
	char big[3600];
	memset(big, 'a', 2600);
	memcpy(big + 2600, " vayu_cam_flash=1 vayu_cam_05x=1 vayu_cam_05x_f42=1", 52);
	big[2652] = '\0';
	vayu_cam_f43_cfg_parse(big, &c);
	CHECK(c.cam_flash && c.cam_05x && c.umbrella_f42 && c.zoom_ctrl_hook,
	    "long 2.6KB bootargs parsed accurately");
}

/* ---- 2. Bug 1: Umbrella gate, DualWide disp_mult, defaultZoom, 2-stop pill --------------- */
static void
test_bug1_dualwide_pill(void)
{
	/* 2a. Full 8-row truth table for inject_app.c:2762 umbrella gate */
	for (int p = 0; p <= 1; p++) {
		for (int f42 = 0; f42 <= 1; f42++) {
			for (int c05 = 0; c05 <= 1; c05++) {
				bool got = vayu_f43_should_install_05x_hooks(p != 0, f42 != 0, c05 != 0);
				bool exp = ((p != 0) || (f42 != 0)) && (c05 != 0);
				CHECK(got == exp, "umbrella gate truth table exact match");
			}
		}
	}
	/* Specifically verify the live bug case: f41 platter=0, f42=1, cam_05x=1 -> TRUE */
	CHECK(vayu_f43_should_install_05x_hooks(false, true, true),
	    "f42=1 && cam_05x=1 fires without f41 platter");

	/* 2b. D22 & DualWide AVCaptureFigVideoDevice matching */
	CHECK(vayu_f43_is_dualwide_back_avdevice(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:6",
	    "AVCaptureDeviceTypeBuiltInDualWideCamera", VAYU_F43_AVPOS_BACK, false),
	    "DualWide :6 matched even with f42=0");
	CHECK(vayu_f43_is_dualwide_back_avdevice(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:2",
	    "AVCaptureDeviceTypeBuiltInDualCamera", VAYU_F43_AVPOS_BACK, true),
	    "D22 DualCamera :2 matched when f42=1");
	CHECK(!vayu_f43_is_dualwide_back_avdevice(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:2",
	    "AVCaptureDeviceTypeBuiltInDualCamera", VAYU_F43_AVPOS_BACK, false),
	    "D22 DualCamera :2 NOT matched when f42=0");
	CHECK(!vayu_f43_is_dualwide_back_avdevice(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:0",
	    "AVCaptureDeviceTypeBuiltInWideAngleCamera", VAYU_F43_AVPOS_BACK, true),
	    "single Wide :0 NOT falsely treated as DualWide");
	CHECK(!vayu_f43_is_dualwide_back_avdevice(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:1",
	    "AVCaptureDeviceTypeBuiltInWideAngleCamera", VAYU_F43_AVPOS_FRONT, true),
	    "Front :1 strictly rejected");
	CHECK(!vayu_f43_is_dualwide_back_avdevice(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:6",
	    "AVCaptureDeviceTypeBuiltInDualWideCamera", VAYU_F43_AVPOS_FRONT, true),
	    "Front position strictly overrides even :6");
	CHECK(!vayu_f43_is_dualwide_back_avdevice(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:6",
	    "AVCaptureDeviceTypeBuiltInTrueDepthCamera", VAYU_F43_AVPOS_BACK, true),
	    "TrueDepth deviceType strictly rejected");

	/* 2c. vayu_f42_dualwide_mult_active tracking */
	bool mult_active = false, ovr = false;
	double m = vayu_f43_resolve_disp_mult(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:0",
	    "AVCaptureDeviceTypeBuiltInWideAngleCamera", VAYU_F43_AVPOS_BACK, true,
	    1.0, &mult_active, &ovr);
	CHECK_NEAR(m, 1.0, 1e-6, "single Wide dispMult stays 1.0");
	CHECK(!mult_active && !ovr, "single Wide keeps mult_active=false");

	/* D22 DualCamera aggregate back camera -> overrides 1.0 -> 0.5 and sets mult_active=true */
	m = vayu_f43_resolve_disp_mult(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:2",
	    "AVCaptureDeviceTypeBuiltInDualCamera", VAYU_F43_AVPOS_BACK, true,
	    1.0, &mult_active, &ovr);
	CHECK_NEAR(m, 0.5, 1e-6, "D22 DualCamera dispMult overridden to 0.5");
	CHECK(mult_active && ovr, "D22 DualCamera sets mult_active=true & ovr=true");

	/* Native DualWide already returning 0.5 -> keeps 0.5 and mult_active=true (ovr=false) */
	mult_active = false;
	m = vayu_f43_resolve_disp_mult(
	    "com.apple.avfoundation.avcapturedevice.built-in_video:6",
	    "AVCaptureDeviceTypeBuiltInDualWideCamera", VAYU_F43_AVPOS_BACK, true,
	    0.5, &mult_active, &ovr);
	CHECK_NEAR(m, 0.5, 1e-6, "DualWide native 0.5 preserved");
	CHECK(mult_active && !ovr, "DualWide native 0.5 sets mult_active=true, ovr=false");

	/* 2d. defaultZoomFactor gated strictly on dualwide_mult_active (eliminates rogue 2x!) */
#ifdef VAYU_TEST_WITH_F42_HDR
	CHECK_NEAR(vayu_f42_cap_default_zoom_for_mode_device(0, 0, false), 1.0, 1e-6,
	    "f42 header defaultZoom=1.0 when mult_active=false (Photo BackAuto)");
	CHECK_NEAR(vayu_f42_cap_default_zoom_for_mode_device(0, 6, false), 1.0, 1e-6,
	    "f42 header defaultZoom=1.0 when mult_active=false (Photo WideDual)");
	CHECK_NEAR(vayu_f42_cap_default_zoom_for_mode_device(0, 0, true), 2.0, 1e-6,
	    "f42 header defaultZoom=2.0 when mult_active=true (Photo BackAuto)");
	CHECK_NEAR(vayu_f42_cap_default_zoom_for_mode_device(1, 6, true), 2.0, 1e-6,
	    "f42 header defaultZoom=2.0 when mult_active=true (Video WideDual)");
	CHECK_NEAR(vayu_f42_cap_default_zoom_for_mode_device(0, 1, true), 1.0, 1e-6,
	    "f42 header defaultZoom=1.0 for Front even when mult_active=true");
	CHECK_NEAR(vayu_f42_cap_default_zoom_for_mode_device(3, 0, true), 1.0, 1e-6,
	    "f42 header defaultZoom=1.0 for Pano even when mult_active=true");
#endif
	CHECK_NEAR(vayu_f43_resolve_default_zoom(0, 0, false, 1.0), 1.0, 1e-6,
	    "defaultZoom=1.0 when mult_active=false (Photo BackAuto)");
	CHECK_NEAR(vayu_f43_resolve_default_zoom(0, 6, false, 1.0), 1.0, 1e-6,
	    "defaultZoom=1.0 when mult_active=false (Photo WideDual)");
	CHECK_NEAR(vayu_f43_resolve_default_zoom(1, 6, true, 1.0), 2.0, 1e-6,
	    "defaultZoom=2.0 when mult_active=true (Video WideDual)");
	CHECK_NEAR(vayu_f43_resolve_default_zoom(0, 1, true, 1.0), 1.0, 1e-6,
	    "defaultZoom=1.0 for Front even when mult_active=true");
	CHECK_NEAR(vayu_f43_resolve_default_zoom(3, 0, true, 1.0), 1.0, 1e-6,
	    "defaultZoom=1.0 for Pano even when mult_active=true");

	/* Rogue 2.0 orig clamped down to 1.0 when mult_active=false */
	CHECK_NEAR(vayu_f43_resolve_default_zoom(0, 0, false, 2.0), 1.0, 1e-6,
	    "rogue orig=2.0 clamped to 1.0 when mult_active=false");
	CHECK_NEAR(vayu_f43_resolve_default_zoom(0, 0, true, 1.0), 2.0, 1e-6,
	    "orig=1.0 promoted to 2.0 when mult_active=true -> 1.0x display");

	/* 2e. 2-stop _setZoomFactors {1.0, 2.0} / {0.5, 1.0} promotion */
	struct vayu_f43_pill_stops ps;
	CHECK(!vayu_f43_promote_pill_2stop(false, false, 1UL, 1.0, 1.0, &ps),
	    "gate=false does not promote");
	CHECK(!vayu_f43_promote_pill_2stop(true, true, 1UL, 1.0, 1.0, &ps),
	    "front camera never promotes");
	CHECK(!vayu_f43_promote_pill_2stop(true, false, 2UL, 0.5, 2.0, &ps),
	    "already clean 2-stop [0.5x|1x] is left alone");

	CHECK(vayu_f43_promote_pill_2stop(true, false, 1UL, 1.0, 1.0, &ps),
	    "single-stop [1x] promotes to 2-stop [0.5x|1x]");
	CHECK(ps.promoted, "ps.promoted=true");
	CHECK_NEAR(ps.dev_z[0], 1.0, 1e-6, "dev_z[0]=1.0");
	CHECK_NEAR(ps.dev_z[1], 2.0, 1e-6, "dev_z[1]=2.0");
	CHECK_NEAR(ps.disp_z[0], 0.5, 1e-6, "disp_z[0]=0.5");
	CHECK_NEAR(ps.disp_z[1], 1.0, 1e-6, "disp_z[1]=1.0");
	CHECK_NEAR(ps.cur_z, 2.0, 1e-6, "cur_z promoted 1.0 -> 2.0 (1x)");

	/* D22 [1x | 2x] (cnt=2, d0=1.0) promotes to clean [0.5x | 1x] */
	CHECK(vayu_f43_promote_pill_2stop(true, false, 2UL, 1.0, 1.0, &ps),
	    "D22 [1x|2x] promotes to [0.5x|1x]");
	CHECK_NEAR(ps.cur_z, 2.0, 1e-6, "D22 cur_z 1.0 -> 2.0");

	/* Legacy 3-stop [0.5x | 1x | 5x] (cnt=3, d0=0.5) cleans up to 2-stop [0.5x | 1x] */
	CHECK(vayu_f43_promote_pill_2stop(true, false, 3UL, 0.5, 2.0, &ps),
	    "3-stop [0.5x|1x|5x] cleaned to 2-stop [0.5x|1x]");
	CHECK_NEAR(ps.cur_z, 2.0, 1e-6, "3-stop cur_z preserved at 2.0");

	/* NaN / extreme cur_z sanitized */
	CHECK(vayu_f43_promote_pill_2stop(true, false, 1UL, 1.0, (double)NAN, &ps),
	    "NaN cur_z safely promoted");
	CHECK_NEAR(ps.cur_z, 2.0, 1e-6, "NaN cur_z -> 2.0");
	CHECK(vayu_f43_promote_pill_2stop(true, false, 1UL, 1.0, 99.0, &ps),
	    "excessive cur_z safely clamped");
	CHECK_NEAR(ps.cur_z, 10.0, 1e-6, "cur_z=99.0 -> 10.0");
}

/* ---- 3. Bug 2: Native PM8150L Flash/Torch + AVFlashlight / AVGestalt / FCS --------------- */
static void
test_bug2_flash_and_avflashlight(void)
{
	/* FlashMode clamping 0..2 */
	CHECK(vayu_f43_clamp_flash_mode(-100) == 0, "clamp -100 -> 0");
	CHECK(vayu_f43_clamp_flash_mode(-1) == 0, "clamp -1 -> 0");
	CHECK(vayu_f43_clamp_flash_mode(0) == 0, "clamp 0 -> 0");
	CHECK(vayu_f43_clamp_flash_mode(1) == 1, "clamp 1 -> 1");
	CHECK(vayu_f43_clamp_flash_mode(2) == 2, "clamp 2 -> 2");
	CHECK(vayu_f43_clamp_flash_mode(3) == 2, "clamp 3 -> 2");
	CHECK(vayu_f43_clamp_flash_mode(999) == 2, "clamp 999 -> 2");

	/* Hardware safety caps: permille <= 1000, hold_ms <= 500 */
	CHECK(vayu_f43_clamp_flash_permille(0u) == 0u, "permille 0 -> 0");
	CHECK(vayu_f43_clamp_flash_permille(500u) == 500u, "permille 500 -> 500");
	CHECK(vayu_f43_clamp_flash_permille(1000u) == 1000u, "permille 1000 -> 1000");
	CHECK(vayu_f43_clamp_flash_permille(1001u) == 1000u, "permille 1001 -> 1000");
	CHECK(vayu_f43_clamp_flash_permille(UINT32_MAX) == 1000u, "permille UINT32_MAX -> 1000");

	CHECK(vayu_f43_clamp_flash_hold_ms(0u) == 0u, "hold_ms 0 -> 0");
	CHECK(vayu_f43_clamp_flash_hold_ms(250u) == 250u, "hold_ms 250 -> 250");
	CHECK(vayu_f43_clamp_flash_hold_ms(500u) == 500u, "hold_ms 500 -> 500");
	CHECK(vayu_f43_clamp_flash_hold_ms(501u) == 500u, "hold_ms 501 capped at 500");
	CHECK(vayu_f43_clamp_flash_hold_ms(5000u) == 500u, "hold_ms 5000 capped at 500");
	CHECK(vayu_f43_clamp_flash_hold_ms(UINT32_MAX) == 500u, "hold_ms UINT32_MAX capped at 500");

	/* Sensor gating (only rear 1=IMX582 and 3=OV8856) */
	CHECK(!vayu_f43_is_rear_sensor(0u), "sensor 0 (macro) is not flash rear");
	CHECK(vayu_f43_is_rear_sensor(1u), "sensor 1 (IMX582) is rear");
	CHECK(!vayu_f43_is_rear_sensor(2u), "sensor 2 (S5K3T2 front) is NOT rear");
	CHECK(vayu_f43_is_rear_sensor(3u), "sensor 3 (OV8856 uw) is rear");
	CHECK(!vayu_f43_is_rear_sensor(4u), "sensor 4 out of range");

	/* StillImageCaptureNow flash trigger policy */
	CHECK(!vayu_f43_should_fire_flash(false, 1u, 1, 5.0), "cam_flash=0 never fires");
	CHECK(!vayu_f43_should_fire_flash(true, 2u, 1, 5.0), "front sensor never fires flash");
	CHECK(!vayu_f43_should_fire_flash(true, 0u, 1, 5.0), "macro sensor never fires flash");
	CHECK(!vayu_f43_should_fire_flash(true, 1u, 0, 5.0), "FlashMode=Off never fires");
	CHECK(vayu_f43_should_fire_flash(true, 1u, 1, 250.0), "FlashMode=On fires on IMX582 even when bright");
	CHECK(vayu_f43_should_fire_flash(true, 3u, 1, 250.0), "FlashMode=On fires on OV8856 even when bright");
	CHECK(vayu_f43_should_fire_flash(true, 1u, 2, 0.0), "FlashMode=Auto fires at green=0.0");
	CHECK(vayu_f43_should_fire_flash(true, 1u, 2, 34.99), "FlashMode=Auto fires at green=34.99");
	CHECK(vayu_f43_should_fire_flash(true, 3u, 2, 20.0), "FlashMode=Auto fires on OV8856 at green=20.0");
	CHECK(!vayu_f43_should_fire_flash(true, 1u, 2, 35.0), "FlashMode=Auto does NOT fire at green=35.0");
	CHECK(!vayu_f43_should_fire_flash(true, 1u, 2, 120.0), "FlashMode=Auto does NOT fire at green=120.0");
	CHECK(!vayu_f43_should_fire_flash(true, 1u, 2, (double)NAN), "FlashMode=Auto rejects NaN green mean");
	CHECK(!vayu_f43_should_fire_flash(true, 1u, 2, (double)INFINITY), "FlashMode=Auto rejects +Inf green mean");

	/* Deadline expiry */
	CHECK(!vayu_f43_flash_deadline_expired(false, 2000ULL, 1500ULL), "inactive never expires");
	CHECK(!vayu_f43_flash_deadline_expired(true, 2000ULL, 0ULL), "off_at=0 never expires");
	CHECK(!vayu_f43_flash_deadline_expired(true, 1499ULL, 1500ULL), "before deadline not expired");
	CHECK(vayu_f43_flash_deadline_expired(true, 1500ULL, 1500ULL), "at deadline expired");
	CHECK(vayu_f43_flash_deadline_expired(true, 1600ULL, 1500ULL), "after deadline expired");

	/* stream_stop_locked unconditional torch-off truth table */
	CHECK(!vayu_f43_stream_stop_needs_torch_off(0u, false), "torch=0 flash=false -> no off needed");
	CHECK(vayu_f43_stream_stop_needs_torch_off(500u, false), "torch>0 flash=false -> MUST turn off");
	CHECK(vayu_f43_stream_stop_needs_torch_off(0u, true), "torch=0 flash=true -> MUST turn off");
	CHECK(vayu_f43_stream_stop_needs_torch_off(500u, true), "torch>0 flash=true -> MUST turn off");

	/* AVGestalt / MobileGestalt flashlight key matching */
	bool v = false;
	CHECK(vayu_f43_avgq_match_flash_bool_cstr("AVGQHasFlashlight", true, &v) && v,
	    "AVGQHasFlashlight -> true when torch present");
	CHECK(vayu_f43_avgq_match_flash_bool_cstr("AVGQHasFlashlight", false, &v) && !v,
	    "AVGQHasFlashlight -> false when torch absent");
	CHECK(vayu_f43_avgq_match_flash_bool_cstr("HasFlashlight", true, &v) && v,
	    "HasFlashlight -> true when torch present");
	CHECK(vayu_f43_avgq_match_flash_bool_cstr("camera-flash", true, &v) && v,
	    "camera-flash -> true when torch present");
	CHECK(vayu_f43_avgq_match_flash_bool_cstr("FlashlightCapability", true, &v) && v,
	    "FlashlightCapability -> true when torch present");
	CHECK(vayu_f43_avgq_match_flash_bool_cstr("AVGQRearFacingCameraFlashCapability", true, &v) && v,
	    "AVGQRearFacingCameraFlashCapability -> true when torch present");
	CHECK(!vayu_f43_avgq_match_flash_bool_cstr("AVGQDeviceHasAggregateCamera", true, &v),
	    "unrelated AVGQ key not matched by flash matcher");
	CHECK(!vayu_f43_avgq_match_flash_bool_cstr(NULL, true, &v), "NULL key rejected");
	CHECK(!vayu_f43_avgq_match_flash_bool_cstr("", true, &v), "empty key rejected");

	/* FigCaptureSourceBackings rear source matching */
	CHECK(vayu_f43_is_rear_fcs_source("com.apple.avfoundation.avcapturedevice.built-in_video:0", 1),
	    "FCS back wide :0 matched");
	CHECK(vayu_f43_is_rear_fcs_source("com.apple.avfoundation.avcapturedevice.built-in_video:5", 1),
	    "FCS back uw :5 matched");
	CHECK(vayu_f43_is_rear_fcs_source("com.apple.avfoundation.avcapturedevice.built-in_video:6", 0),
	    "FCS back dualwide :6 matched even with pos=0");
	CHECK(!vayu_f43_is_rear_fcs_source("com.apple.avfoundation.avcapturedevice.built-in_video:1", 2),
	    "FCS front :1 rejected");
	CHECK(!vayu_f43_is_rear_fcs_source("com.apple.avfoundation.avcapturedevice.built-in_video:0", 2),
	    "FCS pos=2 rejected even with :0");
	CHECK(!vayu_f43_is_rear_fcs_source("com.apple.avfoundation.avcapturedevice.built-in_video:1", 1),
	    "FCS :1 rejected even with pos=1");
}

/* ---- 4. Bug 3: AE dark-frame collapse fix ------------------------------------------------ */
static void
test_bug3_ae_dark_recovery(void)
{
	const uint32_t fast = 2496u;
	CHECK_NEAR(vayu_f43_ae_sanitize_want(0.0, fast), (double)fast, 1e-6, "want=0.0 -> (double)fast");
	CHECK_NEAR(vayu_f43_ae_sanitize_want(-0.0, fast), (double)fast, 1e-6, "want=-0.0 -> (double)fast");
	CHECK_NEAR(vayu_f43_ae_sanitize_want(-42.5, fast), (double)fast, 1e-6, "want=-42.5 -> (double)fast");
	CHECK_NEAR(vayu_f43_ae_sanitize_want((double)NAN, fast), (double)fast, 1e-6, "want=NaN -> (double)fast");
	CHECK_NEAR(vayu_f43_ae_sanitize_want((double)INFINITY, fast), (double)fast, 1e-6, "want=+Inf -> (double)fast");
	CHECK_NEAR(vayu_f43_ae_sanitize_want(-(double)INFINITY, fast), (double)fast, 1e-6, "want=-Inf -> (double)fast");
	CHECK_NEAR(vayu_f43_ae_sanitize_want(12.5, fast), 12.5, 1e-6, "positive finite want preserved");
	CHECK_NEAR(vayu_f43_ae_sanitize_want(5e9, fast), 4e9, 1e-6, "want > 4e9 capped at 4e9");
}

/* ---- 5. Bug 4: NV12 -> RGB24 + PPM writer ------------------------------------------------ */
static void
test_bug4_nv12_ppm(void)
{
	/* 5a. Parameter validation */
	uint8_t y4[16], uv4[8], rgb4[48];
	memset(y4, 128, sizeof(y4));
	memset(uv4, 128, sizeof(uv4));
	CHECK(!vayu_f43_nv12_to_rgb24(NULL, 4, uv4, 4, 4, 4, rgb4, sizeof(rgb4)), "NULL y rejected");
	CHECK(!vayu_f43_nv12_to_rgb24(y4, 4, NULL, 4, 4, 4, rgb4, sizeof(rgb4)), "NULL uv rejected");
	CHECK(!vayu_f43_nv12_to_rgb24(y4, 4, uv4, 4, 4, 4, NULL, sizeof(rgb4)), "NULL rgb rejected");
	CHECK(!vayu_f43_nv12_to_rgb24(y4, 4, uv4, 4, 3, 4, rgb4, sizeof(rgb4)), "odd width rejected");
	CHECK(!vayu_f43_nv12_to_rgb24(y4, 4, uv4, 4, 4, 3, rgb4, sizeof(rgb4)), "odd height rejected");
	CHECK(!vayu_f43_nv12_to_rgb24(y4, 2, uv4, 4, 4, 4, rgb4, sizeof(rgb4)), "y_stride < width rejected");
	CHECK(!vayu_f43_nv12_to_rgb24(y4, 4, uv4, 2, 4, 4, rgb4, sizeof(rgb4)), "uv_stride < width rejected");
	CHECK(!vayu_f43_nv12_to_rgb24(y4, 4, uv4, 4, 4, 4, rgb4, sizeof(rgb4) - 1u), "small rgb_cap rejected");

	/* 5b. Color accuracy with padded stride (width=6, height=4, y_stride=16, uv_stride=16) */
	uint8_t yp[4 * 16];
	uint8_t uvp[2 * 16];
	uint8_t rgb[6 * 4 * 3];
	memset(yp, 0xAA, sizeof(yp));
	memset(uvp, 0x55, sizeof(uvp));

	/* 6 pixels per row in 3 chroma pairs:
	 *   cols 0..1: black (Y=0, Cb=128, Cr=128) on rows 0..1; red (Y=76, Cb=85, Cr=255) on rows 2..3
	 *   cols 2..3: white (Y=255, Cb=128, Cr=128) on rows 0..1; green (Y=150, Cb=44, Cr=21) on rows 2..3
	 *   cols 4..5: grey (Y=128, Cb=128, Cr=128) on rows 0..1; blue (Y=29, Cb=255, Cr=107) on rows 2..3
	 */
	for (int r = 0; r < 2; r++) {
		yp[r * 16 + 0] = 0;   yp[r * 16 + 1] = 0;
		yp[r * 16 + 2] = 255; yp[r * 16 + 3] = 255;
		yp[r * 16 + 4] = 128; yp[r * 16 + 5] = 128;
	}
	uvp[0] = 128; uvp[1] = 128;
	uvp[2] = 128; uvp[3] = 128;
	uvp[4] = 128; uvp[5] = 128;

	for (int r = 2; r < 4; r++) {
		yp[r * 16 + 0] = 76;  yp[r * 16 + 1] = 76;
		yp[r * 16 + 2] = 150; yp[r * 16 + 3] = 150;
		yp[r * 16 + 4] = 29;  yp[r * 16 + 5] = 29;
	}
	uvp[16 + 0] = 85;  uvp[16 + 1] = 255; /* Red */
	uvp[16 + 2] = 44;  uvp[16 + 3] = 21;  /* Green */
	uvp[16 + 4] = 255; uvp[16 + 5] = 107; /* Blue */

	CHECK(vayu_f43_nv12_to_rgb24(yp, 16, uvp, 16, 6, 4, rgb, sizeof(rgb)),
	    "padded-stride 6x4 NV12 -> RGB24 succeeds");

	/* Row 0: black, white, mid-grey */
	CHECK(rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0, "black pixel exact (0,0,0)");
	CHECK(rgb[6] == 255 && rgb[7] == 255 && rgb[8] == 255, "white pixel exact (255,255,255)");
	CHECK(rgb[12] == 128 && rgb[13] == 128 && rgb[14] == 128, "grey pixel exact (128,128,128)");

	/* Row 2: red, green, blue */
	const uint8_t *r2 = rgb + 2 * 6 * 3;
	CHECK(r2[0] >= 250 && r2[1] <= 5 && r2[2] <= 5, "red pixel (~255,0,0)");
	CHECK(r2[6] <= 5 && r2[7] >= 250 && r2[8] <= 5, "green pixel (~0,255,0)");
	CHECK(r2[12] <= 5 && r2[13] <= 5 && r2[14] >= 250, "blue pixel (~0,0,255)");

	/* 5c. Binary PPM P6 file write & readback verification */
	const char *ppm_path = "/tmp/vayu_f43_01_test.ppm";
	size_t wrote = vayu_f43_write_nv12_ppm(ppm_path, yp, 16, uvp, 16, 6, 4);
	const char *exp_hdr = "P6\n6 4\n255\n";
	size_t exp_total = strlen(exp_hdr) + sizeof(rgb);
	CHECK(wrote == exp_total, "PPM file total bytes match header + RGB24 payload");

	FILE *fp = fopen(ppm_path, "rb");
	CHECK(fp != NULL, "PPM file readable");
	if (fp != NULL) {
		uint8_t fbuf[128];
		size_t rd = fread(fbuf, 1, sizeof(fbuf), fp);
		fclose(fp);
		CHECK(rd == exp_total, "PPM file readback length exact");
		CHECK(memcmp(fbuf, exp_hdr, strlen(exp_hdr)) == 0, "PPM P6 header exact");
		CHECK(memcmp(fbuf + strlen(exp_hdr), rgb, sizeof(rgb)) == 0, "PPM RGB24 payload byte-exact");
	}
	remove(ppm_path);

	CHECK(vayu_f43_write_nv12_ppm(NULL, yp, 16, uvp, 16, 6, 4) == 0u, "PPM NULL path rejected");
	CHECK(vayu_f43_write_nv12_ppm(ppm_path, yp, 16, uvp, 16, 5, 4) == 0u, "PPM odd width rejected");
}

/* ---- 6. End-to-end Flash State Machine Simulation ---------------------------------------- */
static void
test_flash_lifecycle_sim(void)
{
	/* Scenario A: StillImageCaptureNow (Auto, dark) -> pulse 500/500 -> still dispatched -> flash OFF + AE reset */
	bool cam_flash = true;
	int flash_mode = vayu_f43_clamp_flash_mode(2);
	double last_green = 12.0;
	bool flash_active = false;
	uint64_t flash_off_at = 0;
	uint32_t stills_wanted = 0;
	unsigned ae_resets = 0;
	uint32_t hw_level = 0, hw_hold = 0;
	uint64_t t = 10000ULL;

	if (vayu_f43_should_fire_flash(cam_flash, 1u, flash_mode, last_green)) {
		hw_level = vayu_f43_clamp_flash_permille(VAYU_F43_FLASH_PERMILLE_DEFAULT);
		hw_hold = vayu_f43_clamp_flash_hold_ms(VAYU_F43_FLASH_HOLD_CAP_MS);
		flash_active = true;
		flash_off_at = t + hw_hold;
	}
	stills_wanted++;
	CHECK(flash_active && hw_level == 500u && hw_hold == 500u && flash_off_at == 10500ULL,
	    "sim A: flash pulsed 500 permille / 500 ms");

	/* Still frame arrives at t + 60 ms */
	t += 60ULL;
	stills_wanted--;
	if (flash_active && (stills_wanted == 0 || vayu_f43_flash_deadline_expired(flash_active, t, flash_off_at))) {
		hw_level = 0u;
		hw_hold = 0u;
		flash_active = false;
		flash_off_at = 0ULL;
		ae_resets++;
	}
	CHECK(!flash_active && hw_level == 0u && ae_resets == 1u,
	    "sim A: flash turned OFF right after still dispatch + isp_mode_changed fired");

	/* Scenario B: StillImageCaptureNow (On) -> still delayed -> deadline expiry at +500 ms -> flash OFF + AE reset */
	flash_mode = vayu_f43_clamp_flash_mode(1);
	if (vayu_f43_should_fire_flash(cam_flash, 3u, flash_mode, 200.0)) {
		hw_level = 500u;
		hw_hold = vayu_f43_clamp_flash_hold_ms(9999u); /* capped to 500 */
		flash_active = true;
		flash_off_at = t + hw_hold;
	}
	stills_wanted++;
	CHECK(flash_active && hw_hold == 500u, "sim B: over-long hold capped at 500 ms");
	t += 499ULL;
	CHECK(!vayu_f43_flash_deadline_expired(flash_active, t, flash_off_at), "sim B: still active at 499 ms");
	t += 1ULL;
	if (flash_active && (stills_wanted == 0 || vayu_f43_flash_deadline_expired(flash_active, t, flash_off_at))) {
		hw_level = 0u;
		flash_active = false;
		flash_off_at = 0ULL;
		ae_resets++;
	}
	CHECK(!flash_active && hw_level == 0u && ae_resets == 2u,
	    "sim B: flash forced OFF at exact 500 ms deadline + isp_mode_changed fired");

	/* Scenario C: stream_stop_locked while torch_level=300 or flash_active=true */
	uint32_t torch_level = 300u;
	flash_active = true;
	hw_level = 300u;
	if (vayu_f43_stream_stop_needs_torch_off(torch_level, flash_active)) {
		hw_level = 0u;
		torch_level = 0u;
		flash_active = false;
		flash_off_at = 0ULL;
	}
	CHECK(hw_level == 0u && torch_level == 0u && !flash_active,
	    "sim C: stream_stop_locked unconditionally turns torch OFF");
}

int
main(void)
{
	test_bootarg_parser();
	test_bug1_dualwide_pill();
	test_bug2_flash_and_avflashlight();
	test_bug3_ae_dark_recovery();
	test_bug4_nv12_ppm();
	test_flash_lifecycle_sim();

	printf("test_f43_01: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

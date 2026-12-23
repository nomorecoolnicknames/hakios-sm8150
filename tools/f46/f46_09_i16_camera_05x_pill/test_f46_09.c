/*
 * test_f46_09.c: Host C11 ASan+UBSan unit test suite for F46-09 iOS 16.5 Camera.app
 * [0.5x | 1x] DualWide Zoom Pill & Physical Sensor-Switching Fix (vayu, SM8150).
 *
 * Build & run with BOTH GCC and Clang (zero warnings, zero fails):
 *   gcc   -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined test_f46_09.c -o test_f46_09_gcc && ./test_f46_09_gcc
 *   clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined test_f46_09.c -o test_f46_09_clang && setarch $(uname -m) -R ./test_f46_09_clang
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef VAYU_TEST_COINCS
#define CAMERA_ISP_NO_NEON 1
#include "cam_05x_ui_logic.h"
#include "cam_05x_f42_logic.h"
#include "cam_flash_f43_logic.h"
#endif

#include "vayu_cam_05x_f46_logic.h"

static unsigned g_checks = 0u;
static unsigned g_fails = 0u;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

#define CHECK_NEAR(a, b, eps, msg) CHECK(fabs((double)(a) - (double)(b)) <= (eps), (msg))

static void
test_capabilities_and_telephoto_no_invariant(void)
{
	struct vayu_f46_capabilities cap = vayu_f46_get_capabilities();

	CHECK(cap.dual_wide == true, "DualWide capability MUST be YES");
	CHECK(cap.ultra_wide == true, "UltraWide capability MUST be YES");
	CHECK(cap.telephoto == false, "Telephoto capability MUST be NO (prevents 1x|2x)");
	CHECK(cap.dual_tele == false, "D22 DualCamera (Wide+Tele) MUST be NO");
	CHECK(cap.triple_camera == false, "TripleCamera MUST be NO");
	CHECK(cap.zoom_platter == true, "isZoomPlatterSupported MUST be YES");
	CHECK(cap.zoom_dial_style == 1L, "zoomDialStyle MUST be 1 (modern platter dial)");
	CHECK_NEAR(cap.switchover_zoom, 2.0, 1e-9, "switchOver zoom MUST be 2.0 (@[@2])");
	CHECK_NEAR(cap.display_mult, 0.5, 1e-9, "displayVideoZoomFactorMultiplier MUST be 0.5");
	CHECK_NEAR(cap.launch_zoom, 2.0, 1e-9, "launch logical zoom MUST be 2.0 (1x Wide)");
	CHECK_NEAR(cap.max_zoom_photo, 10.0, 1e-9, "Photo max logical zoom MUST be 10.0 (5x disp)");
	CHECK_NEAR(cap.max_zoom_video, 6.0, 1e-9, "Video max logical zoom MUST be 6.0 (3x disp)");

	/* isCameraSupportedForDevice: DualWide & SuperWide YES, Telephoto/Dual/Triple NO */
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_BACK_AUTO) == true, "BACK_AUTO supported");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_BACK_WIDE) == true, "BACK_WIDE supported");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_BACK_SUPERWIDE) == true, "BACK_SUPERWIDE supported");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_BACK_WIDEDUAL) == true, "BACK_WIDEDUAL supported");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_FRONT_AUTO) == true, "FRONT_AUTO supported");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_FRONT_WIDE) == true, "FRONT_WIDE supported");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_BACK_TELEPHOTO) == false, "BACK_TELEPHOTO MUST be NO");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_BACK_DUAL) == false, "BACK_DUAL (Wide+Tele) MUST be NO");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_BACK_TRIPLE) == false, "BACK_TRIPLE MUST be NO");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_FRONT_PEARL) == false, "FRONT_PEARL MUST be NO");
	CHECK(vayu_f46_is_camera_supported_for_device(VAYU_F46_UI_DEV_FRONT_SUPERWIDE) == false, "FRONT_SUPERWIDE MUST be NO");

	/* AVGestalt bool & float keys */
	bool bval = false;
	CHECK(vayu_f46_avgq_match_bool("AVGQDeviceHasAggregateCamera", &bval) && bval == true, "AVGQ Aggregate=YES");
	bval = false;
	CHECK(vayu_f46_avgq_match_bool("AVGQRearFacingCameraSuperWideCameraCapability", &bval) && bval == true, "AVGQ SuperWide=YES");
	bval = true;
	CHECK(vayu_f46_avgq_match_bool("AVGQRearFacingTelephotoCameraCapability", &bval) && bval == false, "AVGQ Telephoto=NO");
	CHECK(vayu_f46_avgq_match_bool("AVGQUnrelatedKey", &bval) == false, "AVGQ unrelated bool passthrough");

	float fval = 0.0f;
	CHECK(vayu_f46_avgq_match_float("AVGQSuperWideCameraToWideCameraRelativeZoomFactor", &fval) &&
	    fabs((double)fval - 2.0) < 1e-5, "AVGQ SW->W rel zoom == 2.0");
	CHECK(vayu_f46_avgq_match_float("AVGQAggregateDevicePhotoZoomFactor", &fval) &&
	    fabs((double)fval - 10.0) < 1e-5, "AVGQ AggregatePhotoZoom == 10.0");
	CHECK(vayu_f46_avgq_match_float("AVGQAggregateDeviceVideoZoomFactor", &fval) &&
	    fabs((double)fval - 6.0) < 1e-5, "AVGQ AggregateVideoZoom == 6.0");
	CHECK(vayu_f46_avgq_match_float("AVGQOtherFloat", &fval) == false, "AVGQ unrelated float passthrough");
}

static void
test_platter_3point_invariant_and_pill_labels(void)
{
	struct vayu_f46_platter_plan photo, video, front;

	/* Photo mode -> 3 zoom points -> Continuous mode (0) -> 2 platter buttons ("0.5x" & "1x") */
	CHECK(vayu_f46_build_platter_plan(VAYU_F46_UI_MODE_PHOTO, VAYU_F46_UI_DEV_BACK_WIDEDUAL, &photo) == true,
	    "Photo DualWide builds platter plan");
	CHECK(photo.point_count == 3u, "Photo DualWide MUST have 3 zoom points (NOT 2!)");
	CHECK(photo.control_mode == VAYU_F46_ZC_MODE_CONTINUOUS, "3 points -> CAMZoomControlModeContinuous (0)");
	CHECK(photo.platter_buttons == 2u, "3 - 1 = 2 platter buttons");
	CHECK(strcmp(photo.pill_labels[0], "0.5x") == 0, "Pill 0 label is 0.5x");
	CHECK(strcmp(photo.pill_labels[1], "1x") == 0, "Pill 1 label is 1x");
	CHECK_NEAR(photo.zoom_factors[0], 1.0, 1e-9, "Photo zoom[0] == 1.0");
	CHECK_NEAR(photo.zoom_factors[1], 2.0, 1e-9, "Photo zoom[1] == 2.0");
	CHECK_NEAR(photo.zoom_factors[2], 10.0, 1e-9, "Photo zoom[2] == 10.0");
	CHECK_NEAR(photo.display_factors[0], 0.5, 1e-9, "Photo disp[0] == 0.5");
	CHECK_NEAR(photo.display_factors[1], 1.0, 1e-9, "Photo disp[1] == 1.0");
	CHECK_NEAR(photo.display_factors[2], 5.0, 1e-9, "Photo disp[2] == 5.0");
	CHECK_NEAR(photo.initial_zoom, 2.0, 1e-9, "Photo initial logical zoom == 2.0");

	/* Piecewise linear display value check: logical 2.0 -> 1.0x (NOT 2x!), logical 1.0 -> 0.5x */
	CHECK_NEAR(vayu_f46_piecewise_linear_map(2.0, photo.zoom_factors, photo.display_factors, photo.point_count),
	    1.0, 1e-9, "Logical 2.0 maps to 1.0x display (eliminates 2x bug!)");
	CHECK_NEAR(vayu_f46_piecewise_linear_map(1.0, photo.zoom_factors, photo.display_factors, photo.point_count),
	    0.5, 1e-9, "Logical 1.0 maps to 0.5x display");
	CHECK_NEAR(vayu_f46_piecewise_linear_map(4.0, photo.zoom_factors, photo.display_factors, photo.point_count),
	    2.0, 1e-9, "Logical 4.0 maps to 2.0x display");
	CHECK_NEAR(vayu_f46_piecewise_linear_map(10.0, photo.zoom_factors, photo.display_factors, photo.point_count),
	    5.0, 1e-9, "Logical 10.0 maps to 5.0x display");

	/* Platter visibility invariant: 3 points -> visible; 2 points -> HIDDEN (proves why F43 failed!) */
	long mode3 = vayu_f46_control_mode_for_zoom_point_count(3u);
	unsigned btns3 = vayu_f46_platter_buttons_for_mode_count(mode3, 3u);
	CHECK(mode3 == VAYU_F46_ZC_MODE_CONTINUOUS && btns3 == 2u, "3 points -> Continuous + 2 buttons");
	CHECK(vayu_f46_is_platter_visible(true, mode3, 3u, btns3) == true, "3 points -> platter VISIBLE");

	long mode2 = vayu_f46_control_mode_for_zoom_point_count(2u);
	unsigned btns2 = vayu_f46_platter_buttons_for_mode_count(mode2, 2u);
	CHECK(mode2 == VAYU_F46_ZC_MODE_SINGLE_CAMERA && btns2 == 0u, "2 points -> SingleCamera + 0 buttons (F43 bug!)");
	CHECK(vayu_f46_is_platter_visible(true, mode2, 2u, btns2) == false, "2 points -> platter HIDDEN");
	CHECK(vayu_f46_is_platter_visible(false, mode3, 3u, btns3) == false, "nil _buttonPlatter -> platter HIDDEN");

	/* Video mode -> {1.0, 2.0, 6.0} / {0.5, 1.0, 3.0} */
	CHECK(vayu_f46_build_platter_plan(VAYU_F46_UI_MODE_VIDEO, VAYU_F46_UI_DEV_BACK_WIDEDUAL, &video) == true,
	    "Video DualWide builds platter plan");
	CHECK(video.point_count == 3u && video.platter_buttons == 2u, "Video has 3 points / 2 buttons");
	CHECK_NEAR(video.zoom_factors[2], 6.0, 1e-9, "Video max logical zoom == 6.0");
	CHECK_NEAR(video.display_factors[2], 3.0, 1e-9, "Video max display zoom == 3.0");

	/* Front camera & Pano & Portrait NEVER get DualWide platter */
	CHECK(vayu_f46_build_platter_plan(VAYU_F46_UI_MODE_PHOTO, VAYU_F46_UI_DEV_FRONT_AUTO, &front) == false,
	    "Front camera MUST NOT get DualWide platter");
	CHECK(vayu_f46_build_platter_plan(VAYU_F46_UI_MODE_PORTRAIT, VAYU_F46_UI_DEV_BACK_WIDEDUAL, &front) == false,
	    "Portrait mode MUST NOT get DualWide platter");
	CHECK(vayu_f46_build_platter_plan(VAYU_F46_UI_MODE_PANO, VAYU_F46_UI_DEV_BACK_WIDEDUAL, &front) == false,
	    "Pano mode MUST NOT get DualWide platter");
}

static void
test_zoom_point_promotion(void)
{
	struct vayu_f46_platter_plan plan;
	double fixed_z = 0.0;

	/* D22 Wide+Tele [1.0, 2.0, 10.0] / [1.0, 2.0, 10.0] -> MUST promote to [0.5, 1.0, 5.0] */
	CHECK(vayu_f46_should_promote_zoom_points(false, 3u, 1.0, 2.0, 10.0, 1.0, &plan, &fixed_z) == true,
	    "D22 Wide+Tele [1x|2x] MUST promote to DualWide [0.5x|1x]");
	CHECK(plan.point_count == 3u && plan.platter_buttons == 2u, "Promoted D22 has 3 points / 2 buttons");
	CHECK_NEAR(plan.display_factors[0], 0.5, 1e-9, "Promoted disp[0] == 0.5");
	CHECK_NEAR(plan.display_factors[1], 1.0, 1e-9, "Promoted disp[1] == 1.0");
	CHECK_NEAR(fixed_z, 2.0, 1e-9, "D22 1.0 launch zoom remapped to 2.0 (1x Wide)");

	/* Single-camera 2-point [1.0, 10.0] / [1.0, 10.0] -> MUST promote to 3-point DualWide */
	CHECK(vayu_f46_should_promote_zoom_points(false, 2u, 1.0, 10.0, 10.0, 1.0, &plan, &fixed_z) == true,
	    "Single-camera 2-point MUST promote to 3-point DualWide");
	CHECK(plan.point_count == 3u && fixed_z == 2.0, "Promoted 2-point -> 3-point at 2.0");

	/* Broken F43 2-point {1.0, 2.0} / {0.5, 1.0} -> MUST promote to 3-point DualWide */
	CHECK(vayu_f46_should_promote_zoom_points(false, 2u, 0.5, 1.0, 10.0, 2.0, &plan, &fixed_z) == true,
	    "Broken 2-point {0.5,1.0} MUST promote to 3-point DualWide");
	CHECK(plan.point_count == 3u && fixed_z == 2.0, "Promoted F43 2-point -> 3-point preserving 2.0");

	/* Video 2-point [1.0, 6.0] -> promotes with video max 6.0 / 3.0 */
	CHECK(vayu_f46_should_promote_zoom_points(false, 2u, 1.0, 6.0, 6.0, 1.0, &plan, &fixed_z) == true,
	    "Video 2-point promotes to 3-point Video DualWide");
	CHECK_NEAR(plan.zoom_factors[2], 6.0, 1e-9, "Video promoted maxZoom == 6.0");
	CHECK_NEAR(plan.display_factors[2], 3.0, 1e-9, "Video promoted maxDisp == 3.0");

	/* Already-valid 3-point DualWide [0.5, 1.0, 5.0] -> NO redundant promotion */
	CHECK(vayu_f46_should_promote_zoom_points(false, 3u, 0.5, 1.0, 10.0, 2.0, &plan, &fixed_z) == false,
	    "Valid 3-point DualWide passes through untouched");

	/* Front camera -> NEVER promoted */
	CHECK(vayu_f46_should_promote_zoom_points(true, 1u, 1.0, 1.0, 1.0, 1.0, &plan, &fixed_z) == false,
	    "Front camera MUST NEVER be promoted");
}

static void
test_sensor_switching_and_launch_default(void)
{
	/* Launch default MUST be 1x Wide (IMX582), NOT stuck on 0.5x! */
	struct vayu_f46_sensor_switch def = vayu_f46_launch_default();
	CHECK(def.role_index == VAYU_F46_ROLE_WIDE, "Launch default role == 0 (IMX582 Wide)");
	CHECK(def.hw_sensor_id == VAYU_F46_HW_IMX582, "Launch default hw_sensor == 1 (IMX582)");
	CHECK_NEAR(def.logical_zoom, 2.0, 1e-9, "Launch default logical zoom == 2.0");
	CHECK_NEAR(def.display_zoom, 1.0, 1e-9, "Launch default display zoom == 1.0x");
	CHECK_NEAR(def.digital_zoom, 1.0f, 1e-6, "Launch default digital zoom == 1.0x");

	/* Tap 0.5x pill (logical 1.0 / display 0.5) -> OV8856 (role 1, hw 3) */
	struct vayu_f46_sensor_switch s05 = vayu_f46_map_display_zoom(0.5, 10.0);
	CHECK(s05.role_index == VAYU_F46_ROLE_ULTRAWIDE, "Tap 0.5x -> role 1 (OV8856)");
	CHECK(s05.hw_sensor_id == VAYU_F46_HW_OV8856, "Tap 0.5x -> hw sensor 3 (OV8856)");
	CHECK_NEAR(s05.logical_zoom, 1.0, 1e-9, "Tap 0.5x -> logical 1.0");
	CHECK_NEAR(s05.display_zoom, 0.5, 1e-9, "Tap 0.5x -> display 0.5");
	CHECK_NEAR(s05.digital_zoom, 1.0f, 1e-6, "Tap 0.5x -> dig 1.0x");

	/* Tap 1x pill (logical 2.0 / display 1.0) -> IMX582 (role 0, hw 1) */
	struct vayu_f46_sensor_switch s1 = vayu_f46_map_display_zoom(1.0, 10.0);
	CHECK(s1.role_index == VAYU_F46_ROLE_WIDE, "Tap 1x -> role 0 (IMX582)");
	CHECK(s1.hw_sensor_id == VAYU_F46_HW_IMX582, "Tap 1x -> hw sensor 1 (IMX582)");
	CHECK_NEAR(s1.logical_zoom, 2.0, 1e-9, "Tap 1x -> logical 2.0");
	CHECK_NEAR(s1.display_zoom, 1.0, 1e-9, "Tap 1x -> display 1.0");
	CHECK_NEAR(s1.digital_zoom, 1.0f, 1e-6, "Tap 1x -> dig 1.0x");

	/* Exact boundary tests around 1.95 */
	struct vayu_f46_sensor_switch below = vayu_f46_map_logical_zoom(1.949, 10.0);
	CHECK(below.role_index == VAYU_F46_ROLE_ULTRAWIDE && below.hw_sensor_id == VAYU_F46_HW_OV8856,
	    "logical 1.949 (< 1.95) -> OV8856 (0.5x)");
	CHECK_NEAR(below.digital_zoom, 1.949f, 1e-3, "logical 1.949 -> UW digital 1.949x");

	struct vayu_f46_sensor_switch at_thr = vayu_f46_map_logical_zoom(1.95, 10.0);
	CHECK(at_thr.role_index == VAYU_F46_ROLE_WIDE && at_thr.hw_sensor_id == VAYU_F46_HW_IMX582,
	    "logical 1.95 (>= 1.95) -> IMX582 (1x)");
	CHECK_NEAR(at_thr.digital_zoom, 1.0f, 1e-6, "logical 1.95 -> Wide digital clamped to >= 1.0x");

	/* Pinch zoom 2.0x display (logical 4.0) -> IMX582 with 2.0x digital crop */
	struct vayu_f46_sensor_switch z2x = vayu_f46_map_display_zoom(2.0, 10.0);
	CHECK(z2x.role_index == VAYU_F46_ROLE_WIDE && z2x.hw_sensor_id == VAYU_F46_HW_IMX582,
	    "2.0x display -> IMX582 Wide");
	CHECK_NEAR(z2x.logical_zoom, 4.0, 1e-9, "2.0x display -> logical 4.0");
	CHECK_NEAR(z2x.digital_zoom, 2.0f, 1e-6, "2.0x display -> IMX582 2.0x digital zoom");

	/* Pinch zoom 5.0x display (logical 10.0) and clamping above max */
	struct vayu_f46_sensor_switch zmax = vayu_f46_map_logical_zoom(25.0, 10.0);
	CHECK(zmax.hw_sensor_id == VAYU_F46_HW_IMX582, "Over-max stays IMX582");
	CHECK_NEAR(zmax.logical_zoom, 10.0, 1e-9, "Over-max clamped to 10.0");
	CHECK_NEAR(zmax.display_zoom, 5.0, 1e-9, "Over-max display clamped to 5.0x");
	CHECK_NEAR(zmax.digital_zoom, 5.0f, 1e-6, "Over-max digital zoom == 5.0x");

	/* Non-finite / negative / zero inputs -> safe launch default 1x IMX582 */
	struct vayu_f46_sensor_switch snan = vayu_f46_map_logical_zoom(NAN, 10.0);
	CHECK(snan.hw_sensor_id == VAYU_F46_HW_IMX582 && fabs(snan.logical_zoom - 2.0) < 1e-9, "NaN -> safe 1x IMX582");
	struct vayu_f46_sensor_switch sinf = vayu_f46_map_logical_zoom(INFINITY, 10.0);
	CHECK(sinf.hw_sensor_id == VAYU_F46_HW_IMX582 && fabs(sinf.logical_zoom - 2.0) < 1e-9, "Inf -> safe 1x IMX582");
	struct vayu_f46_sensor_switch sneg = vayu_f46_map_logical_zoom(-3.0, 10.0);
	CHECK(sneg.hw_sensor_id == VAYU_F46_HW_IMX582 && fabs(sneg.logical_zoom - 2.0) < 1e-9, "Neg -> safe 1x IMX582");

	/* Repeated rapid 1x -> 0.5x -> 1x -> 0.5x -> 1x toggle transitions */
	for (int i = 0; i < 16; i++) {
		struct vayu_f46_sensor_switch uw = vayu_f46_map_display_zoom(0.5, 10.0);
		struct vayu_f46_sensor_switch w  = vayu_f46_map_display_zoom(1.0, 10.0);
		CHECK(uw.hw_sensor_id == VAYU_F46_HW_OV8856 && w.hw_sensor_id == VAYU_F46_HW_IMX582,
		    "Repeated 0.5x <-> 1x transitions deterministic");
	}

	/* Role <-> HW sensor bijection (0<->1, 1<->3, 2<->2) */
	CHECK(vayu_f46_role_to_hw_sensor(VAYU_F46_ROLE_WIDE) == VAYU_F46_HW_IMX582, "role 0 -> hw 1 (IMX582)");
	CHECK(vayu_f46_role_to_hw_sensor(VAYU_F46_ROLE_ULTRAWIDE) == VAYU_F46_HW_OV8856, "role 1 -> hw 3 (OV8856)");
	CHECK(vayu_f46_role_to_hw_sensor(VAYU_F46_ROLE_FRONT) == VAYU_F46_HW_S5K3T2, "role 2 -> hw 2 (S5K3T2)");
	CHECK(vayu_f46_hw_sensor_to_role(VAYU_F46_HW_IMX582) == VAYU_F46_ROLE_WIDE, "hw 1 -> role 0");
	CHECK(vayu_f46_hw_sensor_to_role(VAYU_F46_HW_OV8856) == VAYU_F46_ROLE_ULTRAWIDE, "hw 3 -> role 1");
	CHECK(vayu_f46_hw_sensor_to_role(VAYU_F46_HW_S5K3T2) == VAYU_F46_ROLE_FRONT, "hw 2 -> role 2");

	/* Front camera mapping */
	struct vayu_f46_sensor_switch fr = vayu_f46_map_front_camera();
	CHECK(fr.role_index == VAYU_F46_ROLE_FRONT && fr.hw_sensor_id == VAYU_F46_HW_S5K3T2 &&
	    fabs(fr.logical_zoom - 1.0) < 1e-9, "Front S5K3T2 isolated at 1.0x");
}

static void
test_opt_in_and_seatbelt_eperm_fallback(void)
{
	struct vayu_cam_05x_f46_cfg cfg;

	/* Default OFF when empty or unrelated bootargs */
	vayu_cam_05x_f46_cfg_resolve("", false, NULL, 0u, &cfg);
	CHECK(cfg.enabled == false, "Empty bootargs -> default OFF");

	vayu_cam_05x_f46_cfg_resolve("cam=5 vayu_camera=6 xvayu_cam_05x=1 vayu_cam_05x_f46=10", false, NULL, 0u, &cfg);
	CHECK(cfg.enabled == false, "Token boundary rejects xvayu_cam_05x=1");

	/* Enabled under vayu_cam_05x=1 + vayu_cam_05x_f46=1 (or f42=1 / f41=1) */
	vayu_cam_05x_f46_cfg_resolve("cam=5 vayu_cam_05x=1 vayu_cam_05x_f46=1", false, NULL, 0u, &cfg);
	CHECK(cfg.enabled == true && cfg.from_eperm_plist == false, "vayu_cam_05x=1 + f46=1 -> ON");

	vayu_cam_05x_f46_cfg_resolve("cam=5 vayu_cam_05x=1 vayu_cam_05x_f42=1", false, NULL, 0u, &cfg);
	CHECK(cfg.enabled == true && cfg.umbrella_f46 == true, "vayu_cam_05x=1 + f42=1 -> ON (backwards compat)");

	/* Explicit vayu_cam_05x_f46=0 disables even when f42=1 is present */
	vayu_cam_05x_f46_cfg_resolve("vayu_cam_05x=1 vayu_cam_05x_f42=1 vayu_cam_05x_f46=0", false, NULL, 0u, &cfg);
	CHECK(cfg.enabled == false && cfg.force_off == true, "Explicit vayu_cam_05x_f46=0 overrides f42=1");

	/* Last occurrence wins */
	vayu_cam_05x_f46_cfg_resolve("vayu_cam_05x=1 vayu_cam_05x_f46=1 vayu_cam_05x=0", false, NULL, 0u, &cfg);
	CHECK(cfg.enabled == false, "Last vayu_cam_05x=0 wins");

	/* Seatbelt EPERM fallback: stock D22 plist (no built-in_video:6) -> stays OFF! */
	const char *stock_plist =
	    "bplist00...com.apple.avfoundation.avcapturedevice.built-in_video:0...Back Camera..."
	    "com.apple.avfoundation.avcapturedevice.built-in_video:3...Back Dual Camera...";
	vayu_cam_05x_f46_cfg_resolve(NULL, true, (const uint8_t *)stock_plist, strlen(stock_plist), &cfg);
	CHECK(cfg.enabled == false, "Seatbelt EPERM + stock D22 plist -> MUST stay OFF");

	/* Seatbelt EPERM fallback: vayu_cam_05x=1 bind-mounted plist (has built-in_video:6 + Back Dual Wide Camera) -> ON! */
	const char *dw_plist =
	    "bplist00...com.apple.avfoundation.avcapturedevice.built-in_video:5...Back Ultra Wide Camera..."
	    "com.apple.avfoundation.avcapturedevice.built-in_video:6...Back Dual Wide Camera...";
	vayu_cam_05x_f46_cfg_resolve(NULL, true, (const uint8_t *)dw_plist, strlen(dw_plist), &cfg);
	CHECK(cfg.enabled == true && cfg.from_eperm_plist == true,
	    "Seatbelt EPERM + init.c DualWide plist -> opt-in ON!");

	/* Non-EPERM empty bootargs with DualWide plist -> stays OFF */
	vayu_cam_05x_f46_cfg_resolve(NULL, false, (const uint8_t *)dw_plist, strlen(dw_plist), &cfg);
	CHECK(cfg.enabled == false, "Without EPERM, plist alone does not activate hooks");
}

static void
test_mode_device_zoom_policy(void)
{
	CHECK(vayu_f46_is_zoom_allowed(VAYU_F46_UI_MODE_PHOTO, VAYU_F46_UI_DEV_BACK_WIDEDUAL) == true, "Photo DualWide zoom allowed");
	CHECK(vayu_f46_is_zoom_allowed(VAYU_F46_UI_MODE_VIDEO, VAYU_F46_UI_DEV_BACK_WIDEDUAL) == true, "Video DualWide zoom allowed");
	CHECK(vayu_f46_is_zoom_allowed(VAYU_F46_UI_MODE_PHOTO, VAYU_F46_UI_DEV_FRONT_AUTO) == false, "Front zoom disabled");
	CHECK(vayu_f46_is_zoom_allowed(VAYU_F46_UI_MODE_PANO, VAYU_F46_UI_DEV_BACK_WIDEDUAL) == false, "Pano zoom disabled");
	CHECK(vayu_f46_is_zoom_allowed(VAYU_F46_UI_MODE_PORTRAIT, VAYU_F46_UI_DEV_BACK_WIDEDUAL) == false, "Portrait zoom disabled");
	CHECK_NEAR(vayu_f46_default_zoom_for_mode_device(VAYU_F46_UI_MODE_PHOTO, VAYU_F46_UI_DEV_BACK_WIDEDUAL),
	    2.0, 1e-9, "Default zoom Photo DualWide == 2.0 (1x Wide)");
	CHECK_NEAR(vayu_f46_default_zoom_for_mode_device(VAYU_F46_UI_MODE_VIDEO, VAYU_F46_UI_DEV_BACK_WIDEDUAL),
	    2.0, 1e-9, "Default zoom Video DualWide == 2.0 (1x Wide)");
	CHECK_NEAR(vayu_f46_default_zoom_for_mode_device(VAYU_F46_UI_MODE_PHOTO, VAYU_F46_UI_DEV_FRONT_AUTO),
	    1.0, 1e-9, "Default zoom Front == 1.0");
	CHECK_NEAR(vayu_f46_default_zoom_for_mode_device(VAYU_F46_UI_MODE_PORTRAIT, VAYU_F46_UI_DEV_BACK_WIDEDUAL),
	    1.0, 1e-9, "Default zoom Portrait == 1.0");
}

int
main(void)
{
	test_capabilities_and_telephoto_no_invariant();
	test_platter_3point_invariant_and_pill_labels();
	test_zoom_point_promotion();
	test_sensor_switching_and_launch_default();
	test_opt_in_and_seatbelt_eperm_fallback();
	test_mode_device_zoom_policy();

	printf("[test_f46_09] checks=%u fails=%u\n", g_checks, g_fails);
	return g_fails == 0u ? 0 : 1;
}

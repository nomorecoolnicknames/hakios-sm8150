/*
 * test_f47_07.c: Host C11 ASan+UBSan unit test suite for Track F47-07
 * (iOS 27 24A446 Camera.app [0.5x | 1x] DualWide Zoom Pill & cameracaptured FigCaptureSource).
 *
 * Build & run with GCC + Clang:
 *   gcc   -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined \
 *         -I. test_f47_07.c -o /tmp/test_f47_07_gcc && /tmp/test_f47_07_gcc
 *   clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined \
 *         -I. test_f47_07.c -o /tmp/test_f47_07_clang && setarch $(uname -m) -R /tmp/test_f47_07_clang
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_cam27_05x_f47_logic.h"

#ifdef VAYU_TEST_VEIM
#include "vayu_exec_inject_merge.f43.h"
#endif

static unsigned g_checks;
static unsigned g_fails;

#define CHK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

static bool
near_d(double a, double b, double eps)
{
	return fabs(a - b) <= eps;
}

static void
test_opt_in_and_seatbelt_eperm(void)
{
	struct vayu_cam27_05x_cfg c;

	/* Default OFF when empty or vayu_cam27=1 alone (strict one-variable-per-run) */
	vayu_cam27_05x_cfg_resolve(NULL, false, NULL, 0u, &c);
	CHK(!c.enabled && !c.cam27_05x && !c.from_eperm_plist, "NULL bootargs -> OFF");

	vayu_cam27_05x_cfg_resolve("vayu_cam27=1 vayu_camera=6 vayu_cam27_f39=1", false, NULL, 0u, &c);
	CHK(!c.enabled && c.cam27_present && !c.cam27_05x, "vayu_cam27=1 without vayu_cam27_05x=1 -> OFF");

	/* Opt-in ON with vayu_cam27_05x=1 */
	vayu_cam27_05x_cfg_resolve("vayu_cam27=1 vayu_cam27_05x=1", false, NULL, 0u, &c);
	CHK(c.enabled && c.cam27_05x && c.cam27_present && !c.from_eperm_plist, "vayu_cam27_05x=1 -> ON");

	/* Explicit kill-switch last-wins */
	vayu_cam27_05x_cfg_resolve("vayu_cam27=1 vayu_cam27_05x=1 vayu_cam27_05x=0", false, NULL, 0u, &c);
	CHK(!c.enabled && c.force_off, "later vayu_cam27_05x=0 wins -> OFF");

	vayu_cam27_05x_cfg_resolve("vayu_cam27=1 vayu_cam27_05x=1 vayu_cam27=0", false, NULL, 0u, &c);
	CHK(!c.enabled && c.force_off, "vayu_cam27=0 kill-switch -> OFF");

	/* Token-boundary safety: prefix/suffix never matches */
	vayu_cam27_05x_cfg_resolve("foo_vayu_cam27_05x=1 vayu_cam27_05x=1bar", false, NULL, 0u, &c);
	CHK(!c.enabled, "prefix/suffix token boundary rejected");

	/* Diag flag */
	vayu_cam27_05x_cfg_resolve("vayu_cam27=1 vayu_cam27_05x=1 vayu_cam27_05x_diag=1", false, NULL, 0u, &c);
	CHK(c.enabled && c.diag, "diag flag parsed");

	/* Seatbelt EPERM fallback: MUST NOT trigger on stock Apple N104 AVCaptureSession.plist! */
	const char *stock_n104 = "<plist><dict><key>UniqueID</key><string>built-in_video:6</string>"
	                         "<string>Back Dual Wide Camera</string></dict></plist>";
	vayu_cam27_05x_cfg_resolve(NULL, true, (const uint8_t *)stock_n104, strlen(stock_n104), &c);
	CHK(!c.enabled && !c.from_eperm_plist, "stock Apple N104 plist MUST NOT falsely trigger opt-in!");

	/* Seatbelt EPERM fallback: <false/> key fails closed */
	const char *false_plist = "<plist><dict><key>VayuCam27DualWideEnabled</key><false/></dict></plist>";
	vayu_cam27_05x_cfg_resolve(NULL, true, (const uint8_t *)false_plist, strlen(false_plist), &c);
	CHK(!c.enabled, "explicit <false/> plist fails closed");

	/* Seatbelt EPERM fallback: HakiOS root-written opt-in plist enables */
	const char *ok_plist = VAYU_C27_OPTIN_PLIST_XML;
	vayu_cam27_05x_cfg_resolve(NULL, true, (const uint8_t *)ok_plist, strlen(ok_plist), &c);
	CHK(c.enabled && c.from_eperm_plist && c.cam27_05x, "EPERM + HakiOS opt-in plist -> ON");

	/* Non-EPERM with valid bootargs overrides plist (kill-switch works even if stale plist passed) */
	vayu_cam27_05x_cfg_resolve("vayu_cam27_05x=0", false, (const uint8_t *)ok_plist, strlen(ok_plist), &c);
	CHK(!c.enabled, "readable bootargs vayu_cam27_05x=0 ignores plist");
}

static void
test_proc_classification(void)
{
	CHK(vayu_cam27_05x_classify_proc("Camera") == VAYU_C27_PROC_CAMERA, "Camera -> CAMERA");
	CHK(vayu_cam27_05x_classify_proc("cameracaptured") == VAYU_C27_PROC_CAMERACAPTURED, "cameracaptured -> DAEMON");
	CHK(vayu_cam27_05x_classify_proc("SpringBoard") == VAYU_C27_PROC_NONE, "SpringBoard -> NONE");
	CHK(vayu_cam27_05x_classify_proc("mediaserverd") == VAYU_C27_PROC_NONE, "mediaserverd -> NONE on i27");
	CHK(vayu_cam27_05x_classify_proc("Camera2") == VAYU_C27_PROC_NONE, "Camera2 -> NONE");
	CHK(vayu_cam27_05x_classify_proc(NULL) == VAYU_C27_PROC_NONE, "NULL -> NONE");
}

static void
test_capabilities_and_avgq(void)
{
	struct vayu_cam27_05x_caps caps = vayu_cam27_05x_get_caps();
	CHK(caps.dual_wide && caps.ultra_wide && caps.zoom_platter, "DualWide+UW+Platter YES");
	CHK(!caps.telephoto && !caps.dual_tele && !caps.triple_camera, "Tele/DualTele/Triple NO");
	CHK(near_d(caps.super_wide_display_zoom, 0.5, 1e-9), "superWideDisplayZoomFactor=0.5");
	CHK(near_d(caps.wide_display_zoom, 1.0, 1e-9), "wideDisplayZoomFactor=1.0");
	CHK(near_d(caps.switchover_zoom, 2.0, 1e-9), "switchover=2.0");
	CHK(near_d(caps.launch_zoom, 2.0, 1e-9), "launch=2.0 (1x Wide)");

	CHK(vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_BACK_AUTO), "BackAuto YES");
	CHK(vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_BACK_WIDE), "BackWide YES");
	CHK(vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_BACK_SUPERWIDE), "BackSuperWide YES");
	CHK(vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_BACK_WIDEDUAL), "BackWideDual YES");
	CHK(vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_FRONT_AUTO), "FrontAuto YES");
	CHK(vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_FRONT_WIDE), "FrontWide YES");
	CHK(!vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_BACK_TELEPHOTO), "BackTele NO");
	CHK(!vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_BACK_DUAL), "BackDual NO");
	CHK(!vayu_cam27_05x_is_camera_supported_for_device(VAYU_C27_UI_DEV_BACK_TRIPLE), "BackTriple NO");

	CHK(near_d(vayu_cam27_05x_max_zoom_for_mode_device(VAYU_C27_UI_MODE_PHOTO, VAYU_C27_UI_DEV_BACK_WIDEDUAL), 10.0, 1e-9), "Photo max=10.0");
	CHK(near_d(vayu_cam27_05x_max_zoom_for_mode_device(VAYU_C27_UI_MODE_VIDEO, VAYU_C27_UI_DEV_BACK_WIDEDUAL), 6.0, 1e-9), "Video max=6.0");
	CHK(near_d(vayu_cam27_05x_max_zoom_for_mode_device(VAYU_C27_UI_MODE_PHOTO, VAYU_C27_UI_DEV_FRONT_WIDE), 1.0, 1e-9), "Front max=1.0");
	CHK(near_d(vayu_cam27_05x_default_zoom_for_mode_device(VAYU_C27_UI_MODE_PHOTO, VAYU_C27_UI_DEV_BACK_WIDEDUAL), 2.0, 1e-9), "Back Photo default=2.0 (1x)");
	CHK(near_d(vayu_cam27_05x_default_zoom_for_mode_device(VAYU_C27_UI_MODE_PHOTO, VAYU_C27_UI_DEV_FRONT_AUTO), 1.0, 1e-9), "Front Photo default=1.0");

	bool bv = false;
	float fv = 0.0f;
	CHK(vayu_cam27_05x_avgq_match_bool("AVGQDeviceHasAggregateCamera", &bv) && bv, "AVGQ aggregate=true");
	CHK(vayu_cam27_05x_avgq_match_bool("AVGQDeviceSupportsWideBravoCamera", &bv) && bv, "AVGQ wideBravo=true");
	CHK(vayu_cam27_05x_avgq_match_bool("AVGQRearFacingCameraSuperWideCameraCapability", &bv) && bv, "AVGQ superWide=true");
	CHK(vayu_cam27_05x_avgq_match_bool("AVGQRearFacingTelephotoCameraCapability", &bv) && !bv, "AVGQ tele=false");
	CHK(vayu_cam27_05x_avgq_match_float("AVGQSuperWideCameraToWideCameraRelativeZoomFactor", &fv) && near_d((double)fv, 2.0, 1e-5), "AVGQ relZoom=2.0");
	CHK(vayu_cam27_05x_avgq_match_float("AVGQAggregateDevicePhotoZoomFactor", &fv) && near_d((double)fv, 10.0, 1e-5), "AVGQ photoMax=10.0");
	CHK(vayu_cam27_05x_avgq_match_float("AVGQAggregateDeviceVideoZoomFactor", &fv) && near_d((double)fv, 6.0, 1e-5), "AVGQ videoMax=6.0");
}

static void
test_ios27_platter_invariants(void)
{
	/* Exact 24A446 disassembly checks @ 0x1befad9c0 & 0x1befb1e2c */
	CHK(vayu_cam27_05x_control_mode_i27(3u, false) == VAYU_C27_ZC_MODE_CONTINUOUS, "3 pts, maxBtn=NO -> Continuous(0)");
	CHK(vayu_cam27_05x_control_mode_i27(2u, false) == VAYU_C27_ZC_MODE_SINGLE_CAMERA, "2 pts, maxBtn=NO -> SingleCamera(2) [HIDDEN]");
	CHK(vayu_cam27_05x_platter_buttons_i27(VAYU_C27_ZC_MODE_CONTINUOUS, 3u, false) == 2u, "3 pts, maxBtn=NO -> 2 buttons [0.5|1x]");
	CHK(vayu_cam27_05x_platter_buttons_i27(VAYU_C27_ZC_MODE_CONTINUOUS, 3u, true) == 3u, "3 pts, maxBtn=YES -> 3 buttons (unwanted 5x)");
	CHK(vayu_cam27_05x_platter_buttons_i27(VAYU_C27_ZC_MODE_SINGLE_CAMERA, 2u, false) == 0u, "SingleCamera -> 0 buttons");

	struct vayu_cam27_05x_platter_plan plan;
	CHK(vayu_cam27_05x_build_platter_plan(VAYU_C27_UI_MODE_PHOTO, VAYU_C27_UI_DEV_BACK_WIDEDUAL, &plan), "Photo DualWide plan");
	CHK(plan.point_count == 3u && !plan.create_button_for_max_zoom, "Photo plan 3pt maxBtn=false");
	CHK(plan.control_mode == VAYU_C27_ZC_MODE_CONTINUOUS && plan.platter_buttons == 2u, "Photo plan Continuous 2 pills");
	CHK(near_d(plan.zoom_factors[0], 1.0, 1e-9) && near_d(plan.zoom_factors[1], 2.0, 1e-9) && near_d(plan.zoom_factors[2], 10.0, 1e-9), "Photo zoomFactors [1,2,10]");
	CHK(near_d(plan.display_factors[0], 0.5, 1e-9) && near_d(plan.display_factors[1], 1.0, 1e-9) && near_d(plan.display_factors[2], 5.0, 1e-9), "Photo displayFactors [0.5,1,5]");
	CHK(vayu_cam27_05x_is_platter_visible(true, plan.control_mode, plan.point_count, plan.platter_buttons), "Photo platter visible");
	CHK(near_d(vayu_cam27_05x_piecewise_linear_map(2.0, plan.zoom_factors, plan.display_factors, 3u), 1.0, 1e-9), "launch 2.0 -> 1.0x");
	CHK(near_d(vayu_cam27_05x_piecewise_linear_map(1.0, plan.zoom_factors, plan.display_factors, 3u), 0.5, 1e-9), "min 1.0 -> 0.5x");

	CHK(vayu_cam27_05x_build_platter_plan(VAYU_C27_UI_MODE_VIDEO, VAYU_C27_UI_DEV_BACK_WIDEDUAL, &plan), "Video DualWide plan");
	CHK(near_d(plan.zoom_factors[2], 6.0, 1e-9) && near_d(plan.display_factors[2], 3.0, 1e-9), "Video [1,2,6]/[0.5,1,3]");
	CHK(!vayu_cam27_05x_build_platter_plan(VAYU_C27_UI_MODE_PHOTO, VAYU_C27_UI_DEV_FRONT_WIDE, &plan), "Front never gets DualWide plan");

	/* Promotion logic */
	double fz = 0.0;
	CHK(!vayu_cam27_05x_should_promote_zoom_points(true, 2u, 1.0, 2.0, 10.0, false, 1.0, &plan, &fz), "Front NEVER promoted");
	CHK(!vayu_cam27_05x_should_promote_zoom_points(false, 3u, 0.5, 1.0, 10.0, false, 2.0, &plan, &fz), "Valid 3pt [0.5|1x] maxBtn=NO kept");
	CHK(vayu_cam27_05x_should_promote_zoom_points(false, 3u, 0.5, 1.0, 10.0, true, 2.0, &plan, &fz), "3pt with maxBtn=YES promoted to maxBtn=NO");
	CHK(!plan.create_button_for_max_zoom && plan.platter_buttons == 2u, "Promoted plan has maxBtn=NO & 2 pills");
	CHK(vayu_cam27_05x_should_promote_zoom_points(false, 2u, 0.5, 1.0, 10.0, false, 1.0, &plan, &fz), "2pt SingleCamera trap promoted");
	CHK(near_d(fz, 2.0, 1e-9), "incoming 1.0 -> launch 2.0 (1x Wide)");
	CHK(vayu_cam27_05x_should_promote_zoom_points(false, 3u, 1.0, 2.0, 6.0, false, 1.0, &plan, &fz), "Wide+Tele [1x|2x] Video promoted");
	CHK(near_d(plan.zoom_factors[2], 6.0, 1e-9), "Video promotion keeps max=6.0");
}

static void
test_sensor_switching_and_ipc(void)
{
	struct vayu_cam27_05x_sensor_switch sw;

	sw = vayu_cam27_05x_launch_default();
	CHK(sw.hw_sensor_id == VAYU_C27_HW_IMX582 && sw.role_index == VAYU_C27_ROLE_WIDE, "Launch default = IMX582 (1x)");
	CHK(near_d(sw.logical_zoom, 2.0, 1e-9) && near_d(sw.display_zoom, 1.0, 1e-9) && near_d((double)sw.digital_zoom, 1.0, 1e-5), "Launch zoom 2.0/1.0/dig=1.0");

	sw = vayu_cam27_05x_map_display_zoom(0.5, 10.0);
	CHK(sw.hw_sensor_id == VAYU_C27_HW_OV8856 && sw.role_index == VAYU_C27_ROLE_ULTRAWIDE, "0.5x pill -> OV8856 (sensor 3)");
	CHK(near_d(sw.logical_zoom, 1.0, 1e-9) && near_d((double)sw.digital_zoom, 1.0, 1e-5), "0.5x logical=1.0 dig=1.0");

	sw = vayu_cam27_05x_map_logical_zoom(1.949, 10.0);
	CHK(sw.hw_sensor_id == VAYU_C27_HW_OV8856, "1.949 < 1.95 -> OV8856");
	sw = vayu_cam27_05x_map_logical_zoom(1.950, 10.0);
	CHK(sw.hw_sensor_id == VAYU_C27_HW_IMX582, "1.950 >= 1.95 -> IMX582");

	sw = vayu_cam27_05x_map_display_zoom(2.0, 10.0);
	CHK(sw.hw_sensor_id == VAYU_C27_HW_IMX582 && near_d((double)sw.digital_zoom, 2.0, 1e-4), "2x display -> IMX582 dig=2.0");

	/* NaN / Inf / negative safety */
	sw = vayu_cam27_05x_map_logical_zoom(NAN, 10.0);
	CHK(sw.hw_sensor_id == VAYU_C27_HW_IMX582 && near_d(sw.logical_zoom, 2.0, 1e-9), "NaN -> safe 1x Wide");
	sw = vayu_cam27_05x_map_logical_zoom(INFINITY, 10.0);
	CHK(sw.hw_sensor_id == VAYU_C27_HW_IMX582, "Inf -> safe 1x Wide");
	sw = vayu_cam27_05x_map_front_camera();
	CHK(sw.hw_sensor_id == VAYU_C27_HW_S5K3T2 && sw.role_index == VAYU_C27_ROLE_FRONT, "Front = S5K3T2 (2)");

	/* cameracaptured FigCaptureSource classifiers */
	CHK(vayu_cam27_05x_is_dualwide_fcs_dict("com.apple.avfoundation.avcapturedevice.built-in_video:6", 2), "uid built-in_video:6 -> DualWide");
	CHK(vayu_cam27_05x_is_dualwide_fcs_dict("other", VAYU_C27_FCS_DEVTYPE_DUAL_WIDE), "devType 8 -> DualWide");
	CHK(!vayu_cam27_05x_is_dualwide_fcs_dict("com.apple.avfoundation.avcapturedevice.built-in_video:1", 2), "front video:1 -> not DualWide");
	CHK(vayu_cam27_05x_is_rear_fcs_source("built-in_video:6", (int)VAYU_C27_AVPOS_BACK), "rear video:6 -> rear");
	CHK(!vayu_cam27_05x_is_rear_fcs_source("built-in_video:1", (int)VAYU_C27_AVPOS_FRONT), "front video:1 -> not rear");

	/* Lens IPC round-trip */
	char ipc[32];
	size_t n = vayu_cam27_05x_format_lens_ipc(VAYU_C27_HW_OV8856, 1.25f, ipc, sizeof(ipc));
	CHK(n > 0u && strcmp(ipc, "3 125\n") == 0, "IPC format OV8856 1.25");
	uint32_t hw = 0u;
	float dz = 0.0f;
	CHK(vayu_cam27_05x_parse_lens_ipc(ipc, n, &hw, &dz) && hw == 3u && near_d((double)dz, 1.25, 1e-4), "IPC parse round-trip");
	CHK(!vayu_cam27_05x_parse_lens_ipc("9 100\n", 6u, &hw, &dz), "Invalid sensor id rejected");
}

static void
test_cmdline_cost_and_veim(void)
{
	struct vayu_cam27_cmdline_cost cc = vayu_cam27_05x_cmdline_cost_info();
	CHK(cc.cam27_05x_token_bytes == 17u, "vayu_cam27_05x=1 delta = 17 B");
	CHK(cc.sweetinject_delta_bytes == 0u, "sweetinject delta = 0 B (preboot exec_inject)");
	CHK(cc.full_cam27_group_bytes == 155u, "full 9-token group = 155 B");
	CHK(cc.savings_drop_camera6 == 14u, "dropping redundant vayu_camera=6 saves 14 B");

#ifdef VAYU_TEST_VEIM
	const char *existing =
	    "/private/bootstrap/lib/libprefs27.dylib Preferences; "
	    "/private/bootstrap/lib/libhakios.ruca.dylib MobileSafari";
	char out1[4096], out2[4096];
	size_t len1 = 0u, len2 = 0u;
	int ch1 = 0, ch2 = 0;

	int rc1 = veim_merge_cam05x_only(existing, out1, sizeof(out1), VEIM_CAP_PATCHED_4K, &len1, &ch1);
	CHK(rc1 == VEIM_OK && ch1 == 1 && veim_is_valid_output(out1, VEIM_CAP_PATCHED_4K), "veim_merge_cam05x_only Pass 1 OK");
	CHK(veim_would_inject(out1, VEIM_BASE_CAM05X, "Camera"), "injects into Camera");
	CHK(veim_would_inject(out1, VEIM_BASE_CAM05X, "cameracaptured"), "injects into cameracaptured");
	CHK(!veim_would_inject(out1, VEIM_BASE_CAM05X, "SpringBoard"), "NEVER injects into SpringBoard");
	CHK(veim_would_inject(out1, VEIM_BASE_PREFS27, "Preferences"), "preserves libprefs27");
	CHK(veim_would_inject(out1, VEIM_BASE_RUCA, "MobileSafari"), "preserves libhakios.ruca");

	int rc2 = veim_merge_cam05x_only(out1, out2, sizeof(out2), VEIM_CAP_PATCHED_4K, &len2, &ch2);
	CHK(rc2 == VEIM_OK && ch2 == 0 && len1 == len2 && strcmp(out1, out2) == 0, "veim_merge_cam05x_only Pass 2 idempotent");
#endif
}

int
main(void)
{
	test_opt_in_and_seatbelt_eperm();
	test_proc_classification();
	test_capabilities_and_avgq();
	test_ios27_platter_invariants();
	test_sensor_switching_and_ipc();
	test_cmdline_cost_and_veim();

	printf("test_f47_07: checks=%u fails=%u\n", g_checks, g_fails);
	return g_fails == 0u ? 0 : 1;
}

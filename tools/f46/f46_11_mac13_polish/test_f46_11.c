/*
 * test_f46_11.c -- Host C11 ASan+UBSan unit & integration test suite for F46-11
 * (macOS 13.4 LaunchDaemons, bluetoothd interposer, Camera DAL, CoreAudio HAL, Trackpad polish).
 *
 * Build & run:
 *   gcc   -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined test_f46_11.c -o test_f46_11_gcc && ./test_f46_11_gcc
 *   clang -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined test_f46_11.c -o test_f46_11_clang && setarch $(uname -m) -R ./test_f46_11_clang
 *
 * Optional patched trackpad FSM test:
 *   Add -DF46_TEST_PATCHED_TRACKPAD -I<dir-containing-patched-vayu_mac_trackpad.h>
 */
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_mac13_polish_f46_logic.h"

#ifdef F46_TEST_PATCHED_TRACKPAD
#include "vayu_mac_trackpad.h"
#endif

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                        \
	do {                                                                        \
		if (cond) {                                                             \
			g_pass++;                                                           \
		} else {                                                                \
			g_fail++;                                                           \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));   \
		}                                                                       \
	} while (0)

/* ---- Test 1: Slot geometry bounds (sda35@3686399 MUST NEVER be touched) ---------------------- */

static void
test_slot_bounds(void)
{
	uint64_t total = 0, payload = 0, last_lba = 0;

	/* Exact mac13-f45 live slot size: 61,677,568 B = 15,058 blocks */
	CHECK(vayu_f46_slot_blocks_valid(61677568ULL, &total, &payload, &last_lba),
	    "live mac13-f45 slot size valid");
	CHECK(total == 15058ULL && payload == 15057ULL && last_lba == 3685073ULL,
	    "live mac13-f45 block math exact");

	/* Exact upper limit: 16,383 total blocks (1 header + 16,382 payload) -> last_lba = 3686398 */
	CHECK(vayu_f46_slot_blocks_valid(16383ULL * 4096ULL, &total, &payload, &last_lba),
	    "max 16383 total blocks valid");
	CHECK(payload == 16382ULL && last_lba == 3686398ULL && last_lba < VAYU_F46_HKLAYOUT_LBA,
	    "max slot ends strictly before HKLAYOUT@3686399");

	/* Off-by-one overflow: 16,384 blocks would overwrite sda35@3686399 -> MUST FAIL */
	CHECK(!vayu_f46_slot_blocks_valid(16384ULL * 4096ULL, &total, &payload, &last_lba),
	    "16384 blocks rejected (would touch HKLAYOUT@3686399)");
	CHECK(last_lba == VAYU_F46_HKLAYOUT_LBA, "overflow hits exact HKLAYOUT LBA");

	/* Misaligned / tiny slot sizes rejected */
	CHECK(!vayu_f46_slot_blocks_valid(0ULL, NULL, NULL, NULL), "0 bytes rejected");
	CHECK(!vayu_f46_slot_blocks_valid(4096ULL, NULL, NULL, NULL), "header-only slot rejected");
	CHECK(!vayu_f46_slot_blocks_valid(4096ULL * 100ULL + 1ULL, NULL, NULL, NULL), "unaligned slot rejected");
}

/* ---- Test 2: Opt-in boot-arg parser (`macos_f46_polish=1`, default 0) ------------------------ */

static void
test_bootarg_parser(void)
{
	uint32_t v = 99u;

	CHECK(!vayu_f46_polish_enabled(NULL), "NULL bootargs -> polish OFF");
	CHECK(!vayu_f46_polish_enabled(""), "empty bootargs -> polish OFF");
	CHECK(!vayu_f46_polish_enabled("macos_wifi_native=1 sweetd=1"), "omitted -> polish OFF");
	CHECK(!vayu_f46_polish_enabled("macos_f46_polish=0"), "explicit =0 -> polish OFF");
	CHECK(!vayu_f46_polish_enabled("xmacos_f46_polish=1"), "prefix mismatch rejected");
	CHECK(!vayu_f46_polish_enabled("macos_f46_polish_extra=1"), "suffix mismatch rejected");
	CHECK(!vayu_f46_polish_enabled("macos_f46_polish=abc"), "non-numeric value rejected");

	CHECK(vayu_f46_polish_enabled("macos_f46_polish=1"), "exact =1 -> polish ON");
	CHECK(vayu_f46_polish_enabled("foo=1 macos_f46_polish=1 bar=2"), "middle token =1 -> polish ON");
	CHECK(vayu_f46_polish_enabled("macos_f46_polish"), "bare token -> polish ON");
	CHECK(!vayu_f46_polish_enabled("macos_f46_polish=1 macos_f46_polish=0"), "last occurrence =0 wins");
	CHECK(vayu_f46_polish_enabled("macos_f46_polish=0 macos_f46_polish=1"), "last occurrence =1 wins");

	CHECK(vayu_f46_bootarg_u32("a=1 macos_f46_polish=42", "macos_f46_polish", &v) && v == 42u,
	    "multi-digit value parsed");
	CHECK(vayu_f46_bootarg_u32("big=999999999999", "big", &v) && v == 0xFFFFFFFFu,
	    "overflow clamped to UINT32_MAX");
	CHECK(!vayu_f46_bootarg_u32("a=1", "", &v), "empty key rejected");
}

/* ---- Test 3: LaunchDaemon & `vayu-wifi-up` Overlay Invariants (Bug #1) ----------------------- */

static void
test_launchd_wifi_invariants(void)
{
	CHECK(vayu_f46_classify_launchd_exec("/redwood/bin/vayu-wifi-up") == VAYU_F46_EXEC_REDWOOD_STAGED,
	    "/redwood/bin/vayu-wifi-up classified as staged");
	CHECK(vayu_f46_classify_launchd_exec("/redwood/bin/sweetd") == VAYU_F46_EXEC_REDWOOD_STAGED,
	    "/redwood/bin/sweetd classified as staged");
	CHECK(vayu_f46_classify_launchd_exec("/usr/sbin/bluetoothd") == VAYU_F46_EXEC_SYSTEM_NATIVE,
	    "/usr/sbin/bluetoothd classified as system native");
	CHECK(vayu_f46_classify_launchd_exec("/System/Library/Frameworks/CoreMediaIO.framework/Resources/VDC.plugin/Contents/Resources/VDCAssistant") == VAYU_F46_EXEC_SYSTEM_NATIVE,
	    "/System/... classified as system native");
	CHECK(vayu_f46_classify_launchd_exec("/Library/HakiOS/bin/vayu-wifi-up") == VAYU_F46_EXEC_LEGACY_LIB_HAKIOS,
	    "legacy /Library/HakiOS/bin/vayu-wifi-up flagged");

	/* Invalid / unsafe paths */
	CHECK(vayu_f46_classify_launchd_exec(NULL) == VAYU_F46_EXEC_INVALID, "NULL exec invalid");
	CHECK(vayu_f46_classify_launchd_exec("redwood/bin/vayu-wifi-up") == VAYU_F46_EXEC_INVALID, "relative path invalid");
	CHECK(vayu_f46_classify_launchd_exec("/redwood/bin/../etc/passwd") == VAYU_F46_EXEC_INVALID, "dotdot traversal invalid");
	CHECK(vayu_f46_classify_launchd_exec("/redwood/bin/vayu wifi") == VAYU_F46_EXEC_INVALID, "whitespace path invalid");
	CHECK(vayu_f46_classify_launchd_exec("/tmp/evil") == VAYU_F46_EXEC_INVALID, "/tmp exec invalid");

	const char *stale_plist =
	    "<plist><dict><key>Label</key><string>com.hakios.wifi-native</string>"
	    "<key>ProgramArguments</key><array><string>/Library/HakiOS/bin/vayu-wifi-up</string></array></dict></plist>";
	const char *clean_plist =
	    "<plist><dict><key>Label</key><string>com.hakios.wifi-up</string>"
	    "<key>ProgramArguments</key><array><string>/redwood/bin/vayu-wifi-up</string></array></dict></plist>";

	CHECK(vayu_f46_plist_references_legacy_wifi_up(stale_plist, strlen(stale_plist)),
	    "stale plist legacy path detected");
	CHECK(!vayu_f46_plist_references_legacy_wifi_up(clean_plist, strlen(clean_plist)),
	    "clean plist has no legacy path");

	/* Prune policy: opt-in only! */
	CHECK(!vayu_f46_should_prune_stale_wifi_native(false, true, true, true),
	    "polish OFF -> never prunes");
	CHECK(!vayu_f46_should_prune_stale_wifi_native(true, true, false, true),
	    "no data plist -> nothing to prune");
	CHECK(vayu_f46_should_prune_stale_wifi_native(true, true, true, false),
	    "polish ON + f44 wifi-up active -> prunes duplicate wifi-native");
	CHECK(vayu_f46_should_prune_stale_wifi_native(true, false, true, true),
	    "polish ON + stale legacy path -> prunes broken plist");
	CHECK(!vayu_f46_should_prune_stale_wifi_native(true, false, true, false),
	    "polish ON + sole clean wifi-native -> kept");

	/* Compatibility symlink policy */
	CHECK(!vayu_f46_should_create_legacy_wifi_symlink(false, true, false), "polish OFF -> no symlink");
	CHECK(!vayu_f46_should_create_legacy_wifi_symlink(true, false, false), "missing redwood bin -> no symlink");
	CHECK(!vayu_f46_should_create_legacy_wifi_symlink(true, true, true), "already valid -> idempotent skip");
	CHECK(vayu_f46_should_create_legacy_wifi_symlink(true, true, false), "missing legacy link -> create");
}

/* ---- Test 4: `bluetoothd` `libbt_mac_kc.dylib` Safety Invariant (Bug #2) --------------------- */

static void
test_bt_kc_safety(void)
{
	CHECK(!vayu_f46_bt_kc_ctor_allow_security_fw(),
	    "SecKeychainSetUserInteractionAllowed MUST NEVER run in dyld ctor");
	CHECK(vayu_f46_bt_kc_should_run_lazy_ui_disable(false), "lazy ui disable runs on first SecItem*");
	CHECK(!vayu_f46_bt_kc_should_run_lazy_ui_disable(true), "lazy ui disable is single-shot");
}

/* ---- Test 5: Camera DAL (`HakiosCamera.plugin`) CMIO Properties (Bug #3) --------------------- */

static void
test_cmio_dal_policy(void)
{
	/* Verify exact FourCC values matching MacOSX13.3.sdk CMIOHardware*.h */
	CHECK(VAYU_F46_CMIO_SEL_LISTENER_ADDED == 0x6C697361u, "'lisa' exact");
	CHECK(VAYU_F46_CMIO_SEL_LISTENER_REMOVED == 0x6C697372u, "'lisr' exact");
	CHECK(VAYU_F46_CMIO_ERR_ILLEGAL_OP == 0x6E6F7065, "'nope' == 1852797029 exact");

	CHECK(vayu_f46_cmio_is_listener_selector(VAYU_F46_CMIO_SEL_LISTENER_ADDED), "lisa recognized");
	CHECK(vayu_f46_cmio_is_listener_selector(VAYU_F46_CMIO_SEL_LISTENER_REMOVED), "lisr recognized");
	CHECK(!vayu_f46_cmio_is_listener_selector(VAYU_F46_CMIO_SEL_HOG_MODE), "oink not listener");

	/* Listener properties settable on plugin, device, and stream (eliminates all 153 ControlCenter errors) */
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_PLUGIN, VAYU_F46_CMIO_SEL_LISTENER_ADDED),
	    "plugin lisa settable");
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_DEVICE, VAYU_F46_CMIO_SEL_LISTENER_ADDED),
	    "device lisa settable");
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_STREAM, VAYU_F46_CMIO_SEL_LISTENER_REMOVED),
	    "stream lisr settable");
	CHECK(!vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_UNKNOWN, VAYU_F46_CMIO_SEL_LISTENER_ADDED),
	    "unknown object rejected");

	/* Device & stream settable properties */
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_DEVICE, VAYU_F46_CMIO_SEL_DEVICE_MASTER),
	    "device master settable");
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_DEVICE, VAYU_F46_CMIO_SEL_HOG_MODE),
	    "device hog mode settable");
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_DEVICE, VAYU_F46_CMIO_SEL_EXCLUDE_NONDAL),
	    "device exclude non-DAL settable");
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_STREAM, VAYU_F46_CMIO_SEL_FORMAT_DESC),
	    "stream format desc settable");
	CHECK(vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_STREAM, VAYU_F46_CMIO_SEL_FRAME_RATE),
	    "stream frame rate settable");
	CHECK(!vayu_f46_cmio_is_settable_selector(VAYU_F46_CMIO_OBJ_PLUGIN, VAYU_F46_CMIO_SEL_FRAME_RATE),
	    "plugin cannot set stream frame rate");

	/* HogMode state machine */
	int32_t next_hog = 0;
	CHECK(vayu_f46_cmio_hog_transition(-1, 191, &next_hog) && next_hog == 191, "free -> claim by pid 191");
	CHECK(!vayu_f46_cmio_hog_transition(191, 200, &next_hog) && next_hog == 191, "busy -> reject pid 200");
	CHECK(vayu_f46_cmio_hog_transition(191, 191, &next_hog) && next_hog == -1, "owner toggle -> free");
	CHECK(vayu_f46_cmio_hog_transition(191, -1, &next_hog) && next_hog == -1, "explicit -1 -> free");
	CHECK(vayu_f46_cmio_hog_transition(-1, -1, &next_hog) && next_hog == -1, "free -> stays free");
}

/* ---- Test 6: CoreAudio HAL (`HakiosAudio.driver`) Format & Clock Seed (Bug #4) --------------- */

static void
test_audio_hal_invariants(void)
{
	/* Valid formats: S16 stereo/mono, S24-in-32 stereo, F32 stereo */
	CHECK(vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_SIGNED_INT, 16u, 4u, 2u),
	    "S16 stereo LE interleaved valid");
	CHECK(vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_SIGNED_INT, 16u, 2u, 1u),
	    "S16 mono LE interleaved valid");
	CHECK(vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_SIGNED_INT, 24u, 8u, 2u),
	    "S24-in-32 stereo LE interleaved valid");
	CHECK(vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_FLOAT, 32u, 8u, 2u),
	    "F32 stereo LE interleaved valid");

	/* Invalid formats: big-endian, non-interleaved, mixed flags, bad stride/channels */
	CHECK(!vayu_f46_audio_format_flags_valid(
	    VAYU_F46_CA_FMT_FLAG_SIGNED_INT | VAYU_F46_CA_FMT_FLAG_BIG_ENDIAN, 16u, 4u, 2u),
	    "big-endian S16 rejected");
	CHECK(!vayu_f46_audio_format_flags_valid(
	    VAYU_F46_CA_FMT_FLAG_SIGNED_INT | VAYU_F46_CA_FMT_FLAG_NON_INTERLEAVED, 16u, 4u, 2u),
	    "non-interleaved S16 rejected");
	CHECK(!vayu_f46_audio_format_flags_valid(
	    VAYU_F46_CA_FMT_FLAG_FLOAT | VAYU_F46_CA_FMT_FLAG_SIGNED_INT, 32u, 8u, 2u),
	    "both float & signed int rejected");
	CHECK(!vayu_f46_audio_format_flags_valid(0u, 16u, 4u, 2u), "neither float nor int rejected");
	CHECK(!vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_FLOAT, 16u, 4u, 2u), "16-bit float rejected");
	CHECK(!vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_SIGNED_INT, 16u, 8u, 2u), "wrong stride rejected");
	CHECK(!vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_SIGNED_INT, 16u, 0u, 0u), "0 channels rejected");
	CHECK(!vayu_f46_audio_format_flags_valid(VAYU_F46_CA_FMT_FLAG_SIGNED_INT, 16u, 6u, 3u), "3 channels rejected");

	/* Monotonic clock seed on StartIO 0 -> 1 */
	CHECK(vayu_f46_audio_next_clock_seed(0ULL, 0u) == 1ULL, "initial 0->1 seed = 1");
	CHECK(vayu_f46_audio_next_clock_seed(1ULL, 1u) == 1ULL, "second client keeps seed = 1");
	CHECK(vayu_f46_audio_next_clock_seed(1ULL, 0u) == 2ULL, "restart 0->1 bumps seed to 2");
	CHECK(vayu_f46_audio_next_clock_seed(UINT64_MAX, 0u) == 1ULL, "UINT64_MAX wrap stays non-zero");

	/* ZeroTimeStamp math */
	uint64_t sf = 99ULL, ht = 99ULL;
	vayu_f46_audio_calc_zero_ts(500ULL, 1000ULL, 240000ULL, 480u, &sf, &ht);
	CHECK(sf == 0ULL && ht == 1000ULL, "now < anchor clamps to 0 periods");
	vayu_f46_audio_calc_zero_ts(1000ULL + 5ULL * 240000ULL + 999ULL, 1000ULL, 240000ULL, 480u, &sf, &ht);
	CHECK(sf == 2400ULL && ht == 1000ULL + 5ULL * 240000ULL, "5 periods exact sample & host time");
	vayu_f46_audio_calc_zero_ts(5000ULL, 1000ULL, 0ULL, 480u, &sf, &ht);
	CHECK(sf == 0ULL && ht == 1000ULL, "period_ticks == 0 safe (no div0)");
}

/* ---- Test 7: Trackpad (`VayuTouchPointer` + `vayu_mac_trackpad.h`) Edge Cases (Bug #5) ------- */

static void
test_trackpad_polish(void)
{
	/* Ghost inertia pause guard (>80 ms pause before lift -> no inertia) */
	CHECK(vayu_f46_tp_should_launch_inertia(1050000ULL, 1000000ULL, 0, 512, 256),
	    "50 ms gap with velocity >= 2 px/tick -> launches inertia");
	CHECK(vayu_f46_tp_should_launch_inertia(1080000ULL, 1000000ULL, -256, 0, 256),
	    "exact 80 ms boundary -> launches inertia");
	CHECK(!vayu_f46_tp_should_launch_inertia(1080001ULL, 1000000ULL, 0, 2048, 256),
	    "80.001 ms pause -> suppresses ghost inertia");
	CHECK(!vayu_f46_tp_should_launch_inertia(1500000ULL, 1000000ULL, 0, 4096, 256),
	    "500 ms pause -> suppresses ghost inertia");
	CHECK(!vayu_f46_tp_should_launch_inertia(1010000ULL, 1000000ULL, 100, -100, 256),
	    "sub-pixel velocity -> no inertia");
	CHECK(vayu_f46_tp_should_launch_inertia(1010000ULL, 1000000ULL, INT32_MIN, 0, 256),
	    "INT32_MIN handled with zero UB");

	/* Late inertia timer rebase / cancel guard */
	bool cancel = true;
	uint64_t next = vayu_f46_tp_rearm_inertia_deadline(1000000ULL, 1016000ULL, 16000ULL, &cancel);
	CHECK(!cancel && next == 1016000ULL, "future deadline preserved");

	next = vayu_f46_tp_rearm_inertia_deadline(1200000ULL, 1100000ULL, 16000ULL, &cancel);
	CHECK(!cancel && next == 1216000ULL, "100 ms late deadline rebased to now + 16 ms (no hot loop)");

	next = vayu_f46_tp_rearm_inertia_deadline(1500000ULL, 1100000ULL, 16000ULL, &cancel);
	CHECK(cancel && next == 0ULL, "400 ms stall cancels stale inertia cleanly");

	/* Pinch-vs-scroll dominance filter */
	CHECK(vayu_f46_tp_two_finger_prefers_pinch(200, 25, 4, 18, 12),
	    "clean pinch (d0=200, dd=25, cdisp=4) -> pinch wins");
	CHECK(vayu_f46_tp_two_finger_prefers_pinch(200, -30, 10, 18, 12),
	    "clean pinch-in (dd=-30) -> pinch wins");
	CHECK(!vayu_f46_tp_two_finger_prefers_pinch(200, 10, 20, 18, 12),
	    "below pinch threshold -> scroll wins");
	CHECK(!vayu_f46_tp_two_finger_prefers_pinch(30, 20, 15, 18, 12),
	    "close fingers (d0=30 < 40) + scrolling -> scroll wins (no accidental zoom)");
	CHECK(!vayu_f46_tp_two_finger_prefers_pinch(180, 18, 40, 18, 12),
	    "dominant parallel scroll (cdisp=40 > 1.5*18) -> scroll wins");
	CHECK(vayu_f46_tp_two_finger_prefers_pinch(180, INT32_MIN, 0, 18, 12),
	    "INT32_MIN dist_delta safe (zero UB)");

	/* Accurate startup banner mode string */
	CHECK(strcmp(vayu_f46_tp_banner_mode_str(true, true, false), "virtual-trackpad") == 0,
	    "vmt active -> virtual-trackpad");
	CHECK(strcmp(vayu_f46_tp_banner_mode_str(false, false, true), "trackpad") == 0,
	    "vtg relative -> trackpad");
	CHECK(strcmp(vayu_f46_tp_banner_mode_str(false, false, false), "absolute") == 0,
	    "absolute -> absolute");
}

#ifdef F46_TEST_PATCHED_TRACKPAD
/* ---- Test 8: End-to-end patched `vayu_mac_trackpad.h` FSM verification ----------------------- */

static void
test_patched_trackpad_fsm(void)
{
	struct vmt_config cfg;
	struct vmt_state st;
	struct vmt_out out[VMT_OUT_MAX];

	vmt_default_config(&cfg);
	cfg.enabled = true;
	cfg.natural_scroll = true;
	cfg.rotation = 0u; /* direct panel coords for crisp test geometry */
	vmt_init(&st, &cfg);

	/* 1. Fast 2-finger scroll followed by 500 ms pause -> lift MUST NOT launch ghost inertia */
	uint32_t f0_x = 15000u, f0_y = 30000u;
	uint32_t f1_x = 40000u, f1_y = 30000u;
	(void)vmt_touch(&st, VMT_TOUCH_DOWN, 0u, f0_x, f0_y, 1000000ULL, out, VMT_OUT_MAX);
	(void)vmt_touch(&st, VMT_TOUCH_DOWN, 1u, f1_x, f1_y, 1002000ULL, out, VMT_OUT_MAX);
	/* Scroll rapidly up over 40 ms */
	for (int i = 1; i <= 5; i++) {
		uint64_t t = 1002000ULL + (uint64_t)i * 8000ULL;
		uint32_t dy = (uint32_t)(i * 800);
		(void)vmt_touch(&st, VMT_TOUCH_MOVE, 0u, f0_x, f0_y - dy, t, out, VMT_OUT_MAX);
		(void)vmt_touch(&st, VMT_TOUCH_MOVE, 1u, f1_x, f1_y - dy, t + 1000ULL, out, VMT_OUT_MAX);
	}
	CHECK(st.state == VMT_SCROLL, "entered VMT_SCROLL");
	/* Pause 400 ms before lifting */
	(void)vmt_touch(&st, VMT_TOUCH_UP, 0u, f0_x, f0_y - 4000u, 1450000ULL, out, VMT_OUT_MAX);
	(void)vmt_touch(&st, VMT_TOUCH_UP, 1u, f1_x, f1_y - 4000u, 1455000ULL, out, VMT_OUT_MAX);
	CHECK(st.state == VMT_IDLE, "paused 2-finger lift returns directly to VMT_IDLE (no ghost inertia)");
	CHECK(vmt_deadline(&st) == 0ULL, "no inertia timer armed after paused lift");

	/* 2. Fast 2-finger flick with immediate lift -> DOES launch inertia, and late timer rebases cleanly */
	vmt_init(&st, &cfg);
	(void)vmt_touch(&st, VMT_TOUCH_DOWN, 0u, f0_x, f0_y, 2000000ULL, out, VMT_OUT_MAX);
	(void)vmt_touch(&st, VMT_TOUCH_DOWN, 1u, f1_x, f1_y, 2002000ULL, out, VMT_OUT_MAX);
	for (int i = 1; i <= 5; i++) {
		uint64_t t = 2002000ULL + (uint64_t)i * 8000ULL;
		uint32_t dy = (uint32_t)(i * 1200);
		(void)vmt_touch(&st, VMT_TOUCH_MOVE, 0u, f0_x, f0_y - dy, t, out, VMT_OUT_MAX);
		(void)vmt_touch(&st, VMT_TOUCH_MOVE, 1u, f1_x, f1_y - dy, t + 1000ULL, out, VMT_OUT_MAX);
	}
	(void)vmt_touch(&st, VMT_TOUCH_UP, 0u, f0_x, f0_y - 6000u, 2046000ULL, out, VMT_OUT_MAX);
	(void)vmt_touch(&st, VMT_TOUCH_UP, 1u, f1_x, f1_y - 6000u, 2048000ULL, out, VMT_OUT_MAX);
	CHECK(st.state == VMT_INERTIA, "immediate flick launches VMT_INERTIA");

	/* Simulate 500 ms scheduling stall during inertia -> MUST cancel cleanly, never hot-loop */
	int n_late = vmt_tick(&st, 2600000ULL, out, VMT_OUT_MAX);
	(void)n_late;
	CHECK(st.state == VMT_IDLE || vmt_deadline(&st) > 2600000ULL,
	    "late inertia tick never leaves deadline in the past");
}
#endif /* F46_TEST_PATCHED_TRACKPAD */

int
main(void)
{
	test_slot_bounds();
	test_bootarg_parser();
	test_launchd_wifi_invariants();
	test_bt_kc_safety();
	test_cmio_dal_policy();
	test_audio_hal_invariants();
	test_trackpad_polish();
#ifdef F46_TEST_PATCHED_TRACKPAD
	test_patched_trackpad_fsm();
#endif

	printf("F46-11 test suite: %d PASS, %d FAIL\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

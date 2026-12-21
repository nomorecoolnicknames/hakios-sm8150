/*
 * test_p7w3_09_diag_ctl.c
 *
 * Host C11 ASan/UBSan test suite (100+ assertions) for pro7_diag_ctl_logic.h
 * covering sysctl parsing, kern.bootargs (vayu_ruca_scoped=2), 25-subsystem
 * verdict evaluation, RFC 8259 JSON escaping/validity, ANSI & plain table
 * formatting, launchd calm profile (49 hogs / 67 protected), 440 Hz -18 dBFS
 * bounded PCM tone generator, 8-bar 240x536 RGB565 Rear AMOLED test card,
 * and <= 300 ms torch pulse hard cap.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pro7_diag_ctl_logic.h"

static uint32_t g_passed = 0u;
static uint32_t g_failed = 0u;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_passed++; \
	} else { \
		g_failed++; \
		fprintf(stderr, "FAIL [line %d]: %s\n", __LINE__, (msg)); \
	} \
} while (0)

static uint16_t g_test_rear_fb[MEIZU_REAR_PIXELS];
static int16_t  g_test_tone_pcm[PRO7_TONE_MAX_FRAMES * PRO7_TONE_CHANNELS];
static char     g_test_buf[32768];

/* Minimal structural validator for generated JSON (checks quotes, escapes, braces, brackets, control chars) */
static bool
validate_json_structure(const char *json, size_t len)
{
	int depth_brace = 0;
	int depth_brack = 0;
	bool in_str = false;
	bool esc = false;
	size_t i;

	if (json == NULL || len < 2u || json[0] != '{') {
		return false;
	}
	for (i = 0u; i < len; i++) {
		unsigned char c = (unsigned char)json[i];
		if (in_str) {
			if (c < 0x20u) {
				return false; /* Unescaped control character in string! */
			}
			if (esc) {
				if (c != '"' && c != '\\' && c != '/' && c != 'b' &&
				    c != 'f' && c != 'n' && c != 'r' && c != 't' && c != 'u') {
					return false;
				}
				esc = false;
			} else if (c == '\\') {
				esc = true;
			} else if (c == '"') {
				in_str = false;
			}
		} else {
			if (c == '"') {
				in_str = true;
			} else if (c == '{') {
				depth_brace++;
			} else if (c == '}') {
				depth_brace--;
				if (depth_brace < 0) return false;
			} else if (c == '[') {
				depth_brack++;
			} else if (c == ']') {
				depth_brack--;
				if (depth_brack < 0) return false;
			}
		}
	}
	return (!in_str) && (!esc) && (depth_brace == 0) && (depth_brack == 0);
}

static void
test_kv_and_bootargs_parsing(void)
{
	pro7_bootargs_parsed_t ba;
	pro7_status_parsed_t st;
	char val[64];
	int64_t s64 = 0;
	uint64_t u64 = 0u;

	/* Numeric parser edge cases */
	CHECK(pro7_parse_i64("0", 1u, &s64) && s64 == 0, "parse_i64 zero");
	CHECK(pro7_parse_i64("-42", 3u, &s64) && s64 == -42, "parse_i64 negative");
	CHECK(pro7_parse_i64("0x0880", 6u, &s64) && s64 == 0x0880, "parse_i64 hex");
	CHECK(pro7_parse_u64("0x1f47ff", 8u, &u64) && u64 == 0x1f47ffULL, "parse_u64 hex");
	CHECK(!pro7_parse_u64("", 0u, &u64), "parse_u64 rejects empty");
	CHECK(!pro7_parse_i64("abc", 3u, &s64), "parse_i64 rejects alpha");

	/* Key=value token boundary isolation */
	CHECK(pro7_kv_find("not_vayu_ruca_scoped=2 vayu_ruca_scoped=1", "vayu_ruca_scoped", val, sizeof(val)) &&
	      strcmp(val, "1") == 0, "kv_find ignores prefix substring");
	CHECK(!pro7_kv_find("foo_bar=1 baz=2", "bar", val, sizeof(val)), "kv_find exact key match only");

	/* Valid bootargs with vayu_ruca_scoped=2 */
	pro7_parse_bootargs("meizu_mtk=1 meizu_fb=1 meizu_mali=2 meizu_mali_sync=1 "
	                    "rwm_async=0 rwm_finish=1 osmesa_ext=1 jetsam_mem_mb=4096 "
	                    "vayu_ruca_scoped=2", &ba);
	CHECK(ba.present, "bootargs present");
	CHECK(ba.has_vayu_ruca_scoped, "has vayu_ruca_scoped");
	CHECK(ba.vayu_ruca_scoped == 2, "vayu_ruca_scoped == 2");
	CHECK(ba.ruca_scoped_valid, "ruca_scoped_valid == true");
	CHECK(ba.meizu_mtk == 1u && ba.meizu_fb == 1u && ba.meizu_mali == 2u, "meizu bootargs parsed");
	CHECK(ba.has_rwm_async && ba.rwm_async == 0u, "rwm_async=0 parsed");
	CHECK(ba.has_rwm_finish && ba.rwm_finish == 1u, "rwm_finish=1 parsed");
	CHECK(ba.osmesa_ext == 1u && ba.jetsam_mem_mb == 4096u, "osmesa_ext & jetsam_mem_mb parsed");
	CHECK(ba.token_count == 9u, "bootargs token_count == 9");

	/* Invalid vayu_ruca_scoped values */
	pro7_parse_bootargs("meizu_mtk=1 vayu_ruca_scoped=1", &ba);
	CHECK(ba.has_vayu_ruca_scoped && ba.vayu_ruca_scoped == 1 && !ba.ruca_scoped_valid,
	      "vayu_ruca_scoped=1 rejected as invalid");
	pro7_parse_bootargs("meizu_mtk=1 vayu_ruca_scoped=0", &ba);
	CHECK(ba.has_vayu_ruca_scoped && ba.vayu_ruca_scoped == 0 && !ba.ruca_scoped_valid,
	      "vayu_ruca_scoped=0 rejected as invalid");
	pro7_parse_bootargs("meizu_mtk=1", &ba);
	CHECK(!ba.has_vayu_ruca_scoped && !ba.ruca_scoped_valid,
	      "missing vayu_ruca_scoped flagged");

	/* kern.meizu.pro7_status parser */
	CHECK(pro7_parse_status_sysctl(
	      "board=pro7 mask=0x1fffff core=1 fb=1 rear=1 usb=1 emmc=1 i2c=1 touch=1 "
	      "keys=1 batt=1 audio=1 mali=1 cam=1 torch=1 ccci=1 bt=1 wifi=1 wifi_g2=1 "
	      "cpufreq=1 sens=1 spi=1 mback=1", &st), "pro7_status parses cleanly");
	CHECK(st.valid && strcmp(st.board, "pro7") == 0, "pro7_status board == pro7");
	CHECK(st.active_mask == 0x1fffffu, "pro7_status mask == 0x1fffff");
	CHECK(st.core == 1u && st.fb == 1u && st.rear == 1u && st.usb == 1u && st.emmc == 1u,
	      "pro7_status bits 0..4");
	CHECK(st.i2c == 1u && st.touch == 1u && st.keys == 1u && st.batt == 1u && st.audio == 1u,
	      "pro7_status bits 5..9");
	CHECK(st.mali == 1u && st.cam == 1u && st.torch == 1u && st.ccci == 1u && st.bt == 1u,
	      "pro7_status bits 10..14");
	CHECK(st.wifi == 1u && st.wifi_g2 == 1u && st.cpufreq == 1u && st.sens == 1u &&
	      st.spi == 1u && st.mback == 1u, "pro7_status bits 15..20");
	CHECK(!pro7_parse_status_sysctl("invalid_garbage", &st) && !st.valid,
	      "pro7_status rejects malformed input");
}

static void
test_25_subsystem_evaluator(void)
{
	pro7_diag_raw_t raw;
	pro7_diag_report_t rep;

	CHECK((uint32_t)PRO7_SUB_COUNT == 25u, "evaluator covers 25 (>= 23) PRO 7 subsystems");

	/* 1. Healthy dry-run daily-driver snapshot */
	pro7_fill_dryrun_snapshot(&raw);
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.overall == PRO7_VERDICT_PASS, "dry-run snapshot overall PASS");
	CHECK(rep.count_fail == 0u, "dry-run count_fail == 0");
	CHECK(rep.count_warn == 0u, "dry-run count_warn == 0");
	CHECK(rep.count_pass == 22u, "dry-run count_pass == 22");
	CHECK(rep.count_opt_off == 3u, "dry-run count_opt_off == 3 (cam/torch/ccci)");
	CHECK(rep.count_pass + rep.count_opt_off + rep.count_warn + rep.count_fail == PRO7_SUB_COUNT,
	      "summary totals equal PRO7_SUB_COUNT");
	CHECK(rep.items[PRO7_SUB_MALI_GPU].verdict == PRO7_VERDICT_PASS, "dry-run Mali-T880 0x0880 PASS");
	CHECK(rep.items[PRO7_SUB_MESA_OSMESA].verdict == PRO7_VERDICT_PASS, "dry-run OSMesa PASS");
	CHECK(rep.items[PRO7_SUB_RUCA_POLICY].verdict == PRO7_VERDICT_PASS, "dry-run RUCA=2 PASS");
	CHECK(rep.items[PRO7_SUB_IOS_DAEMONS].verdict == PRO7_VERDICT_PASS, "dry-run iOS daemons PASS");

	/* 2. Inert / host empty snapshot -> all OPT-OFF, 0 FAIL */
	pro7_memzero(&raw, sizeof(raw));
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.overall == PRO7_VERDICT_OPT_OFF, "empty snapshot overall OPT-OFF");
	CHECK(rep.count_opt_off == PRO7_SUB_COUNT, "empty snapshot all 25 OPT-OFF");
	CHECK(rep.count_fail == 0u, "empty snapshot 0 FAIL");

	/* 3. Mali GPU ID mismatch (Bifrost 0x7212 instead of T880 0x0880) -> FAIL */
	pro7_fill_dryrun_snapshot(&raw);
	raw.redwood_mali_gpu_id = 0x7212ULL;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_MALI_GPU].verdict == PRO7_VERDICT_FAIL, "wrong Mali GPU ID -> FAIL");
	CHECK(rep.overall == PRO7_VERDICT_FAIL, "overall becomes FAIL on Mali ID mismatch");

	/* 4. Mali T880 full 32-bit GPU_ID register format (0x08802000) accepted */
	CHECK(pro7_mali_id_is_t880(0x0880ULL), "mali_id_is_t880 accepts 0x0880");
	CHECK(pro7_mali_id_is_t880(0x08802000ULL), "mali_id_is_t880 accepts 0x08802000");
	CHECK(!pro7_mali_id_is_t880(0x08200000ULL), "mali_id_is_t880 rejects 0x0820");
	CHECK(!pro7_mali_id_is_t880(0x72120000ULL), "mali_id_is_t880 rejects 0x7212");

	/* 5. Mali rwm_async=1 anti-tearing violation -> WARN */
	pro7_fill_dryrun_snapshot(&raw);
	pro7_strlcpy(raw.bootargs, "meizu_mtk=1 meizu_mali=2 rwm_async=1 vayu_ruca_scoped=2", sizeof(raw.bootargs));
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_MALI_GPU].verdict == PRO7_VERDICT_WARN, "rwm_async=1 -> WARN");

	/* 6. libOSMesa missing rwa_finish -> FAIL */
	pro7_fill_dryrun_snapshot(&raw);
	raw.osmesa_has_rwa_finish = false;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_MESA_OSMESA].verdict == PRO7_VERDICT_FAIL, "missing rwa_finish -> FAIL");

	/* 7. RUCA policy failure modes */
	pro7_fill_dryrun_snapshot(&raw);
	pro7_strlcpy(raw.bootargs, "meizu_mtk=1 vayu_ruca_scoped=1", sizeof(raw.bootargs));
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_RUCA_POLICY].verdict == PRO7_VERDICT_FAIL, "vayu_ruca_scoped=1 -> FAIL");

	pro7_fill_dryrun_snapshot(&raw);
	raw.ruca_global_truststore_clean = false;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_RUCA_POLICY].verdict == PRO7_VERDICT_FAIL, "global TrustStore polluted -> FAIL");

	pro7_fill_dryrun_snapshot(&raw);
	raw.ruca_dylib_exists = false;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_RUCA_POLICY].verdict == PRO7_VERDICT_WARN, "missing ruca dylib -> WARN");

	/* 8. Thermal WARN / FAIL thresholds */
	pro7_fill_dryrun_snapshot(&raw);
	raw.temp_mc = 78000;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_THERMAL].verdict == PRO7_VERDICT_WARN, "temp 78C -> WARN");

	raw.temp_mc = 91500;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_THERMAL].verdict == PRO7_VERDICT_FAIL, "temp 91.5C -> FAIL");

	/* 9. VPROC11 out-of-envelope -> FAIL */
	pro7_fill_dryrun_snapshot(&raw);
	raw.vproc_mv = 1400;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_CPUFREQ_DVFS].verdict == PRO7_VERDICT_FAIL, "vproc 1400mV -> FAIL");

	/* 10. Critical mediaserverd without mediaremoted hazard -> FAIL */
	pro7_fill_dryrun_snapshot(&raw);
	raw.proc_mediaserverd = true;
	raw.proc_mediaremoted = false;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_IOS_DAEMONS].verdict == PRO7_VERDICT_FAIL,
	      "mediaserverd without mediaremoted -> FAIL (220% SB spin)");

	/* 11. Running A53 disabled hog -> WARN */
	pro7_fill_dryrun_snapshot(&raw);
	raw.launchd_running_hogs = 1u;
	pro7_strlcpy(raw.launchd_first_hog, "com.apple.photoanalysisd", sizeof(raw.launchd_first_hog));
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_IOS_DAEMONS].verdict == PRO7_VERDICT_WARN, "running A53 hog -> WARN");

	/* 12. Rear AMOLED missing /dev/meizu-rear-fb when rear=1 -> FAIL */
	pro7_fill_dryrun_snapshot(&raw);
	raw.dev_rear_fb = false;
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_REAR_AMOLED].verdict == PRO7_VERDICT_FAIL,
	      "rear=1 without /dev/meizu-rear-fb -> FAIL");

	/* 13. eMMC err>0 -> FAIL; Wi-Fi status<0 -> FAIL; clks_status err>0 -> FAIL */
	pro7_fill_dryrun_snapshot(&raw);
	pro7_strlcpy(raw.emmc, "meizu-emmc: part=userdata mode=ro+ramcow err=3 retry=1", sizeof(raw.emmc));
	pro7_strlcpy(raw.wifi, "enabled=1 fw_up=0 status=-5", sizeof(raw.wifi));
	pro7_strlcpy(raw.clks_status, "ready=0 err=2", sizeof(raw.clks_status));
	pro7_evaluate_all(&raw, &rep);
	CHECK(rep.items[PRO7_SUB_EMMC].verdict == PRO7_VERDICT_FAIL, "eMMC err=3 -> FAIL");
	CHECK(rep.items[PRO7_SUB_WIFI_MT6625L].verdict == PRO7_VERDICT_FAIL, "Wi-Fi status=-5 -> FAIL");
	CHECK(rep.items[PRO7_SUB_CLKS_PINS].verdict == PRO7_VERDICT_FAIL, "clks_status err=2 -> FAIL");
}

static void
test_launchd_calm_catalog(void)
{
	const char *lbl = NULL;
	size_t i, j;
	bool overlap = false;

	CHECK(PRO7_LAUNCHD_DISABLED_HOG_COUNT == 49u, "49 disabled hogs in calm catalog");
	CHECK(PRO7_LAUNCHD_PROTECTED_COUNT == 67u, "67 protected daemons in calm catalog");

	for (i = 0u; i < PRO7_LAUNCHD_DISABLED_HOG_COUNT; i++) {
		CHECK(pro7_launchd_disabled_hog(i) != NULL, "disabled hog entry non-NULL");
	}
	CHECK(pro7_launchd_disabled_hog(49u) == NULL, "disabled hog OOB returns NULL");

	for (i = 0u; i < PRO7_LAUNCHD_PROTECTED_COUNT; i++) {
		const char *p = pro7_launchd_protected_daemon(i);
		CHECK(p != NULL, "protected daemon entry non-NULL");
		if (pro7_is_disabled_hog_proc(p, NULL)) {
			overlap = true;
		}
		for (j = 0u; j < PRO7_LAUNCHD_DISABLED_HOG_COUNT; j++) {
			if (pro7_streq(p, pro7_label_basename(pro7_launchd_disabled_hog(j)))) {
				overlap = true;
			}
		}
	}
	CHECK(!overlap, "ZERO overlap between 67 protected daemons and 49 disabled hogs");

	/* Specific match checks including Darwin 15-char p_comm truncation */
	CHECK(pro7_is_disabled_hog_proc("photoanalysisd", &lbl) &&
	      strcmp(lbl, "com.apple.photoanalysisd") == 0, "photoanalysisd flagged as hog");
	CHECK(pro7_is_disabled_hog_proc("spotlightknowle", &lbl) &&
	      strcmp(lbl, "com.apple.spotlightknowledged") == 0, "15-char truncated spotlightknowledged flagged");
	CHECK(pro7_is_disabled_hog_proc("biomed", &lbl), "biomed flagged as hog");
	CHECK(!pro7_is_disabled_hog_proc("biometrickitd", NULL), "biometrickitd NOT flagged as hog");
	CHECK(!pro7_is_disabled_hog_proc("mediaremoted", NULL), "mediaremoted NOT flagged as hog");
	CHECK(!pro7_is_disabled_hog_proc("SpringBoard", NULL), "SpringBoard NOT flagged as hog");
	CHECK(!pro7_is_disabled_hog_proc("meizu_rear_iosd", NULL), "meizu_rear_iosd NOT flagged as hog");
	CHECK(!pro7_is_disabled_hog_proc("sweetd", NULL), "sweetd NOT flagged as hog");
}

static void
test_json_and_table_formatters(void)
{
	pro7_diag_raw_t raw;
	pro7_diag_report_t rep;
	pro7_strbuf_t sb;
	char small_buf[32];
	size_t n;

	/* JSON string escaping edge cases */
	pro7_sb_init(&sb, g_test_buf, sizeof(g_test_buf));
	pro7_sb_put_json_str(&sb, "a\"b\\c\nd\te\rf\x01\x1f");
	CHECK(strcmp(g_test_buf, "\"a\\\"b\\\\c\\nd\\te\\rf\\u0001\\u001f\"") == 0,
	      "JSON string escaping handles quotes, backslashes, and control chars");

	/* Full JSON formatting with hostile characters inside a sysctl detail */
	pro7_fill_dryrun_snapshot(&raw);
	pro7_strlcpy(raw.fb_stats, "w=1080 \"h\"=1920\\ok\tline\nerr=0", sizeof(raw.fb_stats));
	pro7_evaluate_all(&raw, &rep);

	n = pro7_format_json(&raw, &rep, true, g_test_buf, sizeof(g_test_buf));
	CHECK(n > 1000u && n < sizeof(g_test_buf), "JSON output fits comfortably in 32 KiB");
	CHECK(validate_json_structure(g_test_buf, n), "JSON output is structurally valid RFC 8259");
	CHECK(strstr(g_test_buf, "\"schema_version\": \"p7w3_09.pro7_diag.v1\"") != NULL,
	      "JSON contains schema_version");
	CHECK(strstr(g_test_buf, "\"vayu_ruca_scoped\": 2") != NULL, "JSON contains vayu_ruca_scoped=2");
	CHECK(strstr(g_test_buf, "\"mali_gpu_id\": 2176") != NULL, "JSON contains mali_gpu_id=0x0880 (2176)");
	CHECK(strstr(g_test_buf, "\"key\": \"rear_amoled\"") != NULL, "JSON contains rear_amoled entry");
	CHECK(strstr(g_test_buf, "\"key\": \"ios_daemons\"") != NULL, "JSON contains ios_daemons entry");
	CHECK(strstr(g_test_buf, "\\\"h\\\"=1920\\\\ok\\tline\\nerr=0") != NULL,
	      "JSON properly escaped hostile sysctl string");

	/* Truncation safety on tiny buffer (must remain NUL-terminated and never overrun) */
	n = pro7_format_json(&raw, &rep, true, small_buf, sizeof(small_buf));
	CHECK(n == sizeof(small_buf) - 1u && small_buf[sizeof(small_buf) - 1u] == '\0',
	      "tiny buffer truncation stays NUL-terminated without OOB");

	/* Plain table formatter (use_ansi = false -> zero ESC bytes) */
	n = pro7_format_table(&rep, false, g_test_buf, sizeof(g_test_buf));
	CHECK(n > 500u, "plain table output non-empty");
	CHECK(memchr(g_test_buf, '\x1b', n) == NULL, "plain table has zero ANSI ESC bytes");
	CHECK(strstr(g_test_buf, "OVERALL=PASS") != NULL, "plain table contains OVERALL=PASS");
	CHECK(strstr(g_test_buf, "Mali-T880 MP2 (0x0880)") != NULL, "plain table lists Mali-T880");
	CHECK(strstr(g_test_buf, "RUCA Scoped Policy (=2)") != NULL, "plain table lists RUCA policy");

	/* ANSI table formatter (use_ansi = true -> contains ANSI green escape) */
	n = pro7_format_table(&rep, true, g_test_buf, sizeof(g_test_buf));
	CHECK(memchr(g_test_buf, '\x1b', n) != NULL, "ANSI table contains ESC color codes");
	CHECK(strstr(g_test_buf, "\x1b[32mPASS") != NULL, "ANSI table colors PASS green");
}

static void
test_audio_tone_generator(void)
{
	pro7_tone_stats_t st;
	uint32_t frames;
	uint32_t i;
	bool stereo_match = true;
	bool bounds_ok = true;

	/* Standard 250 ms 440 Hz -18 dBFS generation */
	frames = pro7_generate_test_tone_s16le(g_test_tone_pcm, PRO7_TONE_MAX_FRAMES, 250u, &st);
	CHECK(frames == 12000u, "250 ms @ 48 kHz generates exactly 12000 stereo frames");
	CHECK(st.frames_generated == 12000u && st.duration_ms == 250u, "tone stats report 250 ms");
	CHECK(st.peak_abs >= 4050 && st.peak_abs <= PRO7_TONE_PEAK_HARD_CAP,
	      "tone peak within -18 dBFS bounds [4050..4130]");
	CHECK(g_test_tone_pcm[0] == 0 && g_test_tone_pcm[1] == 0, "fade-in starts cleanly at 0");
	CHECK(g_test_tone_pcm[(frames - 1u) * 2u] == 0 && g_test_tone_pcm[(frames - 1u) * 2u + 1u] == 0,
	      "fade-out ends cleanly at 0");
	/* 440 Hz over 0.25 s = 110 full cycles = ~220 zero crossings */
	CHECK(st.zero_crossings >= 216u && st.zero_crossings <= 224u,
	      "440 Hz tone zero-crossing count matches 110 cycles (~220)");

	for (i = 0u; i < frames; i++) {
		int16_t l = g_test_tone_pcm[i * 2u];
		int16_t r = g_test_tone_pcm[i * 2u + 1u];
		if (l != r) {
			stereo_match = false;
		}
		if (l > PRO7_TONE_PEAK_HARD_CAP || l < -PRO7_TONE_PEAK_HARD_CAP) {
			bounds_ok = false;
		}
	}
	CHECK(stereo_match, "tone Left == Right across all 12000 frames");
	CHECK(bounds_ok, "every PCM sample strictly within [-4130, +4130]");

	/* Duration hard-cap enforcement (requesting 5000 ms clamps to 250 ms / 12000 frames) */
	frames = pro7_generate_test_tone_s16le(g_test_tone_pcm, PRO7_TONE_MAX_FRAMES, 5000u, &st);
	CHECK(frames == PRO7_TONE_MAX_FRAMES && st.duration_ms == 250u,
	      "excessive tone duration clamped to 250 ms hard cap");

	/* NULL / zero safety */
	CHECK(pro7_generate_test_tone_s16le(NULL, 100u, 250u, &st) == 0u, "NULL PCM pointer rejected safely");
	CHECK(pro7_generate_test_tone_s16le(g_test_tone_pcm, 0u, 250u, &st) == 0u, "zero max_frames rejected safely");
}

static void
test_rear_amoled_8bar_card(void)
{
	static const uint16_t expected[8] = {
		0xC618u, 0xC600u, 0x0618u, 0x0600u,
		0xC018u, 0xC000u, 0x0018u, 0x0000u
	};
	static const uint32_t sample_rows[3] = { 0u, 268u, 535u };
	uint32_t luma;
	uint32_t b, r;

	/* Exact ABI size & ioctl encoding verification */
	CHECK(MEIZU_REAR_WIDTH == 240u && MEIZU_REAR_HEIGHT == 536u, "rear AMOLED geometry 240x536");
	CHECK(MEIZU_REAR_PIXELS == 128640u && MEIZU_REAR_RGB565_BYTES == 257280u, "rear AMOLED 257,280 B RGB565");
	CHECK(sizeof(pro7_rear_info_t) == 72u, "pro7_rear_info_t exact 72 B kernel ABI");
	CHECK(sizeof(pro7_rear_blit_req_t) == 24u, "pro7_rear_blit_req_t exact 24 B kernel ABI");
	CHECK(MEIZU_REAR_IOC_BLIT_RGB565 == 0x80185202u, "MEIZU_REAR_IOC_BLIT_RGB565 exact encoding");

	/* Undersized buffer rejected safely */
	CHECK(pro7_generate_rear_test_card_rgb565(g_test_rear_fb, MEIZU_REAR_PIXELS - 1u) == 0u,
	      "undersized rear FB rejected");
	CHECK(pro7_generate_rear_test_card_rgb565(NULL, MEIZU_REAR_PIXELS) == 0u,
	      "NULL rear FB rejected");

	luma = pro7_generate_rear_test_card_rgb565(g_test_rear_fb, MEIZU_REAR_PIXELS);
	CHECK(luma >= 60u && luma <= 130u, "8-bar 75% EBU test card APL is AMOLED burn-in safe (<140)");

	/* Verify all 8 vertical 30-px bars across top, middle, bottom rows */
	for (r = 0u; r < 3u; r++) {
		uint32_t y = sample_rows[r];
		for (b = 0u; b < 8u; b++) {
			uint32_t x_left  = b * 30u;
			uint32_t x_right = b * 30u + 29u;
			uint16_t px_l = g_test_rear_fb[y * MEIZU_REAR_WIDTH + x_left];
			uint16_t px_r = g_test_rear_fb[y * MEIZU_REAR_WIDTH + x_right];
			CHECK(px_l == expected[b] && px_r == expected[b], "rear 8-bar RGB565 pixel matches palette");
		}
	}
}

static void
test_torch_pulse_hard_cap_and_abis(void)
{
	pro7_torch_pulse_plan_t plan;

	/* Normal pulse */
	pro7_plan_torch_pulse(200u, 150u, &plan);
	CHECK(plan.active && plan.effective_ms == 200u && plan.effective_level == 150u &&
	      !plan.clamped_ms && !plan.clamped_level, "200 ms @ 150 passes unclamped");

	/* Exact ceiling */
	pro7_plan_torch_pulse(300u, 250u, &plan);
	CHECK(plan.active && plan.effective_ms == 300u && plan.effective_level == 250u &&
	      !plan.clamped_ms && !plan.clamped_level, "300 ms @ 250 boundary passes unclamped");

	/* Just over ceiling -> hard clamped to <= 300 ms & <= 250 */
	pro7_plan_torch_pulse(301u, 251u, &plan);
	CHECK(plan.active && plan.effective_ms == 300u && plan.effective_level == 250u &&
	      plan.clamped_ms && plan.clamped_level, "301 ms @ 251 clamped to 300 ms @ 250");

	/* Extreme over-request -> hard clamped to 300 ms */
	pro7_plan_torch_pulse(999999u, 1000u, &plan);
	CHECK(plan.active && plan.effective_ms == 300u && plan.effective_level == 250u &&
	      plan.clamped_ms && plan.clamped_level, "999999 ms @ 1000 clamped to 300 ms @ 250");

	/* Zero duration / zero level -> inactive no-op */
	pro7_plan_torch_pulse(0u, 150u, &plan);
	CHECK(!plan.active && plan.effective_ms == 0u, "0 ms torch request is safe no-op");
	pro7_plan_torch_pulse(200u, 0u, &plan);
	CHECK(!plan.active && plan.effective_level == 0u, "0 level torch request is safe no-op");

	/* Sensor & Mali ABI struct size checks */
	CHECK(sizeof(pro7_mali_get_param_t) == 16u, "pro7_mali_get_param_t exact 16 B ABI");
	CHECK(sizeof(pro7_sensors_caps_t) == 48u, "pro7_sensors_caps_t exact 48 B ABI");
	CHECK(MEIZU_SENSOR_IOC_GET_CAPS != 0UL && MEIZU_SENSOR_IOC_GET_SNAPSHOT != 0UL,
	      "sensor ioctl commands non-zero");
}

int
main(void)
{
	test_kv_and_bootargs_parsing();
	test_25_subsystem_evaluator();
	test_launchd_calm_catalog();
	test_json_and_table_formatters();
	test_audio_tone_generator();
	test_rear_amoled_8bar_card();
	test_torch_pulse_hard_cap_and_abis();

	printf("test_p7w3_09_diag_ctl: %u passed, %u failed\n", g_passed, g_failed);
	return (g_failed == 0u) ? 0 : 1;
}

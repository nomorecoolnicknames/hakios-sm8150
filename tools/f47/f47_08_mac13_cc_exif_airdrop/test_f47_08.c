/*
 * test_f47_08.c -- Comprehensive GCC + Clang ASan+UBSan unit test suite for F47-08:
 *   1. Opt-in boot-arg gating (`macos_f47_polish=1`, default 0) & AirDrop LaunchAgent gate
 *   2. macOS HKBOOT slot geometry invariant (strictly < 16,383 x 4K blocks, sda35@3686399 safe)
 *   3. ControlCenter LaunchAgent plist guard & throttle validation (Dock/SystemUIServer safe)
 *   4. Widened Q8.8 AWB gain clamp ([0.5x, 3.0x] vs legacy [0.75x, 2.0x])
 *   5. Independent binary JPEG + APP1 EXIF 2.31 (TIFF "MM\0*", IFD0 + Exif SubIFD) parser tests
 *      covering Make="POCO", Make="Apple", inline <=4B Make, Model="vayu HakiOS",
 *      Orientation=1, Flash 0x9209 (0x0009 fired vs 0x0010 off), DateTime, DateTimeOriginal,
 *      ExifVersion="0231", ColorSpace=sRGB, ascending tag order, and exact segment bounds.
 *   6. CMIO DAL `'420v'` BT.601 / Rec.709 colorimetry policy gate.
 *   7. When compiled with `-DF47_08_WITH_PATCHED_CAM`, also tests the patched `mac13_jpeg_enc.h`,
 *      `mac13_cam_photo.c`, and `vayu_mac_cmio_bridge.c` end-to-end!
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef F47_08_WITH_PATCHED_CAM
#define MAC13_CAM_PHOTO_LIB 1
#include "mac13_cam_photo.c"
#include "vayu_mac_cmio_bridge.c"
#else
#include "vayu_mac13_f47_polish_logic.h"
#endif

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

static uint16_t
rd_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t
rd_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

typedef struct {
	char     make[64];
	char     model[64];
	char     datetime[32];
	char     datetime_orig[32];
	char     exif_ver[8];
	uint16_t orientation;
	uint16_t flash;
	uint16_t colorspace;
	bool     has_make;
	bool     has_model;
	bool     has_orient;
	bool     has_dt;
	bool     has_exif_ifd;
	bool     has_ver;
	bool     has_dt_orig;
	bool     has_flash;
	bool     has_cs;
	bool     tags_strictly_ascending;
} parsed_exif_t;

static bool
extract_tiff_ascii(const uint8_t *tiff, size_t tiff_len, const uint8_t *entry,
    char *out, size_t out_cap)
{
	uint16_t type = rd_be16(entry + 2u);
	uint32_t cnt = rd_be32(entry + 4u);
	if (type != 2u || cnt == 0u || cnt > out_cap) {
		return false;
	}
	const uint8_t *src = NULL;
	if (cnt <= 4u) {
		src = entry + 8u;
	} else {
		uint32_t off = rd_be32(entry + 8u);
		if ((size_t)off + (size_t)cnt > tiff_len) {
			return false;
		}
		src = tiff + off;
	}
	if (src[cnt - 1u] != 0u) {
		return false; /* TIFF ASCII must be NUL-terminated */
	}
	memcpy(out, src, cnt);
	return true;
}

static bool
parse_exif_app1_strict(const uint8_t *seg, size_t seg_len, parsed_exif_t *out)
{
	memset(out, 0, sizeof(*out));
	out->tags_strictly_ascending = true;

	if (seg == NULL || seg_len < 18u) {
		return false;
	}
	if (seg[0] != 0xffu || seg[1] != 0xe1u) {
		return false;
	}
	uint16_t declared = rd_be16(seg + 2u);
	if ((size_t)declared + 2u != seg_len) {
		return false;
	}
	if (memcmp(seg + 4u, "Exif\0\0", 6u) != 0) {
		return false;
	}

	const uint8_t *tiff = seg + 10u;
	size_t tiff_len = seg_len - 10u;
	if (tiff_len < 8u || tiff[0] != 'M' || tiff[1] != 'M' || rd_be16(tiff + 2u) != 0x002au) {
		return false;
	}

	uint32_t ifd0_off = rd_be32(tiff + 4u);
	if ((size_t)ifd0_off + 2u > tiff_len) {
		return false;
	}
	uint16_t n0 = rd_be16(tiff + ifd0_off);
	if ((size_t)ifd0_off + 2u + (size_t)n0 * 12u + 4u > tiff_len) {
		return false;
	}

	uint32_t exif_ifd_off = 0u;
	uint16_t prev_tag = 0u;
	for (uint16_t i = 0u; i < n0; i++) {
		const uint8_t *e = tiff + ifd0_off + 2u + (size_t)i * 12u;
		uint16_t tag = rd_be16(e);
		uint16_t type = rd_be16(e + 2u);
		uint32_t cnt = rd_be32(e + 4u);
		if (i > 0u && tag <= prev_tag) {
			out->tags_strictly_ascending = false;
		}
		prev_tag = tag;

		if (tag == 0x010fu) {
			out->has_make = extract_tiff_ascii(tiff, tiff_len, e, out->make, sizeof(out->make));
		} else if (tag == 0x0110u) {
			out->has_model = extract_tiff_ascii(tiff, tiff_len, e, out->model, sizeof(out->model));
		} else if (tag == 0x0112u && type == 3u && cnt == 1u) {
			out->orientation = rd_be16(e + 8u);
			out->has_orient = true;
		} else if (tag == 0x0132u) {
			out->has_dt = extract_tiff_ascii(tiff, tiff_len, e, out->datetime, sizeof(out->datetime));
		} else if (tag == 0x8769u && type == 4u && cnt == 1u) {
			exif_ifd_off = rd_be32(e + 8u);
			out->has_exif_ifd = true;
		}
	}
	if (rd_be32(tiff + ifd0_off + 2u + (size_t)n0 * 12u) != 0u) {
		return false;
	}
	if (!out->has_exif_ifd || (size_t)exif_ifd_off + 2u > tiff_len) {
		return false;
	}

	uint16_t ne = rd_be16(tiff + exif_ifd_off);
	if ((size_t)exif_ifd_off + 2u + (size_t)ne * 12u + 4u > tiff_len) {
		return false;
	}
	prev_tag = 0u;
	for (uint16_t i = 0u; i < ne; i++) {
		const uint8_t *e = tiff + exif_ifd_off + 2u + (size_t)i * 12u;
		uint16_t tag = rd_be16(e);
		uint16_t type = rd_be16(e + 2u);
		uint32_t cnt = rd_be32(e + 4u);
		if (i > 0u && tag <= prev_tag) {
			out->tags_strictly_ascending = false;
		}
		prev_tag = tag;

		if (tag == 0x9000u && type == 7u && cnt == 4u) {
			memcpy(out->exif_ver, e + 8u, 4u);
			out->exif_ver[4] = '\0';
			out->has_ver = true;
		} else if (tag == 0x9003u) {
			out->has_dt_orig = extract_tiff_ascii(tiff, tiff_len, e,
			    out->datetime_orig, sizeof(out->datetime_orig));
		} else if (tag == 0x9209u && type == 3u && cnt == 1u) {
			out->flash = rd_be16(e + 8u);
			out->has_flash = true;
		} else if (tag == 0xa001u && type == 3u && cnt == 1u) {
			out->colorspace = rd_be16(e + 8u);
			out->has_cs = true;
		}
	}
	if (rd_be32(tiff + exif_ifd_off + 2u + (size_t)ne * 12u) != 0u) {
		return false;
	}
	return true;
}

static void
test_bootargs_and_slot(void)
{
	CHECK(!vayu_f47_polish_enabled(NULL), "NULL bootargs -> polish OFF");
	CHECK(!vayu_f47_polish_enabled(""), "empty bootargs -> polish OFF");
	CHECK(!vayu_f47_polish_enabled("macos_f46_polish=1"), "f46 flag does not enable f47");
	CHECK(!vayu_f47_polish_enabled("macos_f47_polish=0"), "explicit =0 -> OFF");
	CHECK(!vayu_f47_polish_enabled("xmacos_f47_polish=1"), "prefix mismatch rejected");
	CHECK(!vayu_f47_polish_enabled("macos_f47_polish_x=1"), "suffix mismatch rejected");
	CHECK(!vayu_f47_polish_enabled("macos_f47_polish=abc"), "non-numeric rejected");
	CHECK(vayu_f47_polish_enabled("macos_f47_polish=1"), "exact =1 -> ON");
	CHECK(vayu_f47_polish_enabled("foo=1 macos_f47_polish=1 bar=2"), "middle =1 -> ON");
	CHECK(vayu_f47_polish_enabled("macos_f47_polish"), "bare token -> ON");
	CHECK(!vayu_f47_polish_enabled("macos_f47_polish=1 macos_f47_polish=0"), "last =0 wins");
	CHECK(vayu_f47_polish_enabled("macos_f47_polish=0 macos_f47_polish=1"), "last =1 wins");

	CHECK(vayu_f47_cc_select_mode("macos_f47_polish=0") == VAYU_F47_CC_STOCK, "mode 0 = STOCK");
	CHECK(vayu_f47_cc_select_mode("macos_f47_polish=1") == VAYU_F47_CC_THROTTLED, "mode 1 = THROTTLED");
	CHECK(vayu_f47_cc_select_mode("macos_f47_polish=2") == VAYU_F47_CC_DISABLED, "mode 2 = DISABLED");
	CHECK(!vayu_f47_cc_should_overlay("macos_f47_polish=0", true), "stock mode never overlays");
	CHECK(!vayu_f47_cc_should_overlay("macos_f47_polish=1", false), "missing dir never overlays");
	CHECK(vayu_f47_cc_should_overlay("macos_f47_polish=1", true), "polish=1 + dir -> overlay");

	CHECK(!vayu_f47_airdrop_launchagents_enabled("vayu_mac_airdrop=1"), "airdrop agents require polish=1");
	CHECK(!vayu_f47_airdrop_launchagents_enabled("macos_f47_polish=1"), "airdrop agents require vayu_mac_airdrop=1");
	CHECK(vayu_f47_airdrop_launchagents_enabled("macos_f47_polish=1 vayu_mac_airdrop=1"), "both -> airdrop agents ON");

	/* Slot geometry strictly < 16,383 x 4K blocks (sda35@3686399 untouched) */
	uint64_t tot = 0u, pay = 0u, last = 0u;
	CHECK(vayu_f47_slot_blocks_valid(61681664ULL, &tot, &pay, &last), "live f46 slot (15059 blks) valid");
	CHECK(tot == 15059ULL && pay == 15058ULL && last == 3685074ULL, "f46 slot math exact");
	CHECK(vayu_f47_slot_blocks_valid(16383ULL * 4096ULL, &tot, &pay, &last), "16383 max total blks valid");
	CHECK(pay == 16382ULL && last == 3686398ULL, "last LBA 3686398 < HKLAYOUT 3686399");
	CHECK(!vayu_f47_slot_blocks_valid(16384ULL * 4096ULL, &tot, &pay, &last), "16384 blks hits sda35@3686399 -> rejected");
	CHECK(!vayu_f47_slot_blocks_valid(4096ULL, NULL, NULL, NULL), "header-only slot rejected");
	CHECK(!vayu_f47_slot_blocks_valid(61681665ULL, NULL, NULL, NULL), "unaligned slot rejected");
}

static void
test_controlcenter_plist_guard(void)
{
	static const char kStockPlist[] =
	    "<?xml version=\"1.0\"?>\n<plist version=\"1.0\"><dict>\n"
	    "<key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
	    "<key>Label</key><string>com.apple.controlcenter</string>\n"
	    "<key>LaunchEvents</key><dict><key>com.apple.GameController.events.controllers-changed</key><dict/></dict>\n"
	    "<key>Program</key><string>/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter</string>\n"
	    "<key>ThrottleInterval</key><integer>1</integer>\n"
	    "</dict></plist>\n";

	static const char kGoodThrottled[] =
	    "<?xml version=\"1.0\"?>\n<plist version=\"1.0\"><dict>\n"
	    "<key>Label</key><string>com.apple.controlcenter</string>\n"
	    "<key>MachServices</key><dict><key>com.apple.controlcenter</key><dict/></dict>\n"
	    "<key>ProgramArguments</key><array>\n"
	    "<string>/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter</string>\n"
	    "<string>-NSDisableAutomaticTermination</string><string>YES</string>\n"
	    "</array>\n"
	    "<key>ThrottleInterval</key><integer>300</integer>\n"
	    "</dict></plist>\n";

	static const char kGoodDisabled[] =
	    "<?xml version=\"1.0\"?>\n<plist version=\"1.0\"><dict>\n"
	    "<key>Disabled</key><true/>\n"
	    "<key>Label</key><string>com.apple.controlcenter</string>\n"
	    "<key>Program</key><string>/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter</string>\n"
	    "<key>ThrottleInterval</key><integer>300</integer>\n"
	    "</dict></plist>\n";

	static const char kBadTouchesDock[] =
	    "<?xml version=\"1.0\"?>\n<plist version=\"1.0\"><dict>\n"
	    "<key>Label</key><string>com.apple.controlcenter</string>\n"
	    "<key>Other</key><string>com.apple.Dock</string>\n"
	    "<key>MachServices</key><dict><key>com.apple.controlcenter</key><dict/></dict>\n"
	    "<key>ProgramArguments</key><array>\n"
	    "<string>/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter</string>\n"
	    "<string>-NSDisableAutomaticTermination</string><string>YES</string>\n"
	    "</array>\n"
	    "<key>ThrottleInterval</key><integer>300</integer>\n"
	    "</dict></plist>\n";

	uint32_t ti = 0u;
	CHECK(vayu_f47_plist_extract_throttle(kStockPlist, strlen(kStockPlist), &ti) && ti == 1u,
	    "extracts stock ThrottleInterval=1");
	CHECK(vayu_f47_plist_extract_throttle(kGoodThrottled, strlen(kGoodThrottled), &ti) && ti == 300u,
	    "extracts F47 ThrottleInterval=300");

	CHECK(!vayu_f47_cc_validate_plist(kStockPlist, strlen(kStockPlist), VAYU_F47_CC_THROTTLED),
	    "stock plist rejected (KeepAlive + ThrottleInterval=1 + GameController)");
	CHECK(vayu_f47_cc_validate_plist(kGoodThrottled, strlen(kGoodThrottled), VAYU_F47_CC_THROTTLED),
	    "F47 throttled plist accepted");
	CHECK(!vayu_f47_cc_validate_plist(kGoodThrottled, strlen(kGoodThrottled), VAYU_F47_CC_DISABLED),
	    "throttled plist not accepted as disabled");
	CHECK(vayu_f47_cc_validate_plist(kGoodDisabled, strlen(kGoodDisabled), VAYU_F47_CC_DISABLED),
	    "F47 disabled plist accepted");
	CHECK(!vayu_f47_cc_validate_plist(kBadTouchesDock, strlen(kBadTouchesDock), VAYU_F47_CC_THROTTLED),
	    "plist referencing Dock rejected");
}

static void
test_awb_clamp(void)
{
	/* Legacy [0.75, 2.0] = [192, 512] */
	CHECK(vayu_f47_awb_clamp_q8(50u, false) == 192u, "legacy lower clamp 0.75x (192)");
	CHECK(vayu_f47_awb_clamp_q8(256u, false) == 256u, "legacy unity 1.0x (256)");
	CHECK(vayu_f47_awb_clamp_q8(900u, false) == 512u, "legacy upper clamp 2.0x (512)");

	/* Wide F47-08 [0.5, 3.0] = [128, 768] */
	CHECK(vayu_f47_awb_clamp_q8(50u, true) == 128u, "wide lower clamp 0.5x (128)");
	CHECK(vayu_f47_awb_clamp_q8(150u, true) == 150u, "wide 0.586x preserved (was clamped to 192)");
	CHECK(vayu_f47_awb_clamp_q8(640u, true) == 640u, "wide 2.5x preserved (was clamped to 512)");
	CHECK(vayu_f47_awb_clamp_q8(1200u, true) == 768u, "wide upper clamp 3.0x (768)");

	/* Gray-world gain computation edge cases */
	CHECK(vayu_f47_awb_compute_gain_q8(1000u, 500u, 0u, true) == 256u, "zero samples -> unity");
	CHECK(vayu_f47_awb_compute_gain_q8(40u, 10u, 10u, true) == 256u, "dark green -> unity");
	CHECK(vayu_f47_awb_compute_gain_q8(10000u, 20u, 10u, true) == 256u, "dark channel -> unity");
	CHECK(vayu_f47_awb_compute_gain_q8(25000u, 10000u, 100u, false) == 512u, "2.5x legacy clamped to 2.0x");
	CHECK(vayu_f47_awb_compute_gain_q8(25000u, 10000u, 100u, true) == 640u, "2.5x wide preserved (640)");
	CHECK(vayu_f47_awb_compute_gain_q8(5000u, 10000u, 100u, false) == 192u, "0.5x legacy clamped to 0.75x");
	CHECK(vayu_f47_awb_compute_gain_q8(5000u, 10000u, 100u, true) == 128u, "0.5x wide preserved (128)");
}

static void
test_exif_app1_writer_and_parser(void)
{
	CHECK(vayu_f47_exif_datetime_valid("2026:12:23 08:15:30"), "valid EXIF datetime");
	CHECK(!vayu_f47_exif_datetime_valid("2026-12-23 08:15:30"), "dash separator rejected");
	CHECK(!vayu_f47_exif_datetime_valid("2026:12:23"), "short datetime rejected");
	CHECK(!vayu_f47_exif_datetime_valid(NULL), "NULL datetime rejected");

	/* Case 1: POCO + flash fired */
	uint8_t buf[VAYU_F47_EXIF_MAX_APP1_BYTES];
	size_t len = 0u;
	vayu_f47_exif_info_t info1 = {
		.make = "POCO",
		.model = "vayu HakiOS",
		.datetime = "2026:12:23 08:30:45",
		.orientation = 1u,
		.flash_fired = true,
	};
	CHECK(vayu_f47_build_exif_app1(&info1, buf, sizeof(buf), &len), "build APP1 POCO flash=on");
	CHECK(len > 140u && len < sizeof(buf), "APP1 length sane");
	parsed_exif_t p1;
	CHECK(parse_exif_app1_strict(buf, len, &p1), "strict parse POCO flash=on");
	CHECK(p1.tags_strictly_ascending, "IFD0 & ExifIFD tags strictly ascending");
	CHECK(p1.has_make && strcmp(p1.make, "POCO") == 0, "Make == POCO");
	CHECK(p1.has_model && strcmp(p1.model, "vayu HakiOS") == 0, "Model == vayu HakiOS");
	CHECK(p1.has_orient && p1.orientation == 1u, "Orientation == 1");
	CHECK(p1.has_dt && strcmp(p1.datetime, "2026:12:23 08:30:45") == 0, "DateTime matches");
	CHECK(p1.has_dt_orig && strcmp(p1.datetime_orig, "2026:12:23 08:30:45") == 0, "DateTimeOriginal matches");
	CHECK(p1.has_ver && strcmp(p1.exif_ver, "0231") == 0, "ExifVersion == 0231");
	CHECK(p1.has_flash && p1.flash == VAYU_F47_EXIF_FLASH_FIRED && (p1.flash & 1u) == 1u,
	    "Flash 0x9209 == 0x0009 (fired)");
	CHECK(p1.has_cs && p1.colorspace == 1u, "ColorSpace == 1 (sRGB)");

	/* Case 2: Apple + flash off */
	vayu_f47_exif_info_t info2 = {
		.make = "Apple",
		.model = "vayu HakiOS",
		.datetime = "2026:12:23 09:00:01",
		.orientation = 1u,
		.flash_fired = false,
	};
	CHECK(vayu_f47_build_exif_app1(&info2, buf, sizeof(buf), &len), "build APP1 Apple flash=off");
	parsed_exif_t p2;
	CHECK(parse_exif_app1_strict(buf, len, &p2), "strict parse Apple flash=off");
	CHECK(p2.has_make && strcmp(p2.make, "Apple") == 0, "Make == Apple");
	CHECK(p2.has_flash && p2.flash == VAYU_F47_EXIF_FLASH_OFF && (p2.flash & 1u) == 0u,
	    "Flash 0x9209 == 0x0010 (off)");

	/* Case 3: Inline <=4 byte ASCII Make ("VAY\0" == 4 bytes fits inline in TIFF value field!) */
	vayu_f47_exif_info_t info3 = {
		.make = "VAY",
		.model = "M1",
		.datetime = "bad-date", /* falls back to default */
		.orientation = 0u,      /* falls back to 1 */
		.flash_fired = false,
	};
	CHECK(vayu_f47_build_exif_app1(&info3, buf, sizeof(buf), &len), "build APP1 inline <=4B strings");
	parsed_exif_t p3;
	CHECK(parse_exif_app1_strict(buf, len, &p3), "strict parse inline <=4B strings");
	CHECK(p3.has_make && strcmp(p3.make, "VAY") == 0, "inline Make == VAY");
	CHECK(p3.has_model && strcmp(p3.model, "M1") == 0, "inline Model == M1");
	CHECK(p3.has_orient && p3.orientation == 1u, "orientation 0 falls back to 1");
	CHECK(p3.has_dt && vayu_f47_exif_datetime_valid(p3.datetime), "invalid datetime falls back to valid");

	/* Case 4: Small buffer rejected cleanly */
	CHECK(!vayu_f47_build_exif_app1(&info1, buf, 32u, &len), "undersized buffer rejected safely");
}

static void
test_cmio_colorimetry_policy(void)
{
	CHECK(!vayu_f47_cmio_needs_bt601_attachments(VAYU_F47_PIXFMT_420V, false), "420v + polish=0 -> OFF");
	CHECK(vayu_f47_cmio_needs_bt601_attachments(VAYU_F47_PIXFMT_420V, true), "420v + polish=1 -> ON");
	CHECK(!vayu_f47_cmio_needs_bt601_attachments(VAYU_F47_PIXFMT_BGRA, true), "BGRA + polish=1 -> OFF");
}

#ifdef F47_08_WITH_PATCHED_CAM
static bool
verify_jpeg_file(const char *path, bool expect_app1, const char *expect_make, bool expect_flash)
{
	FILE *fp = fopen(path, "rb");
	if (fp == NULL) {
		return false;
	}
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		return false;
	}
	long fsz = ftell(fp);
	if (fsz <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return false;
	}
	size_t n = (size_t)fsz;
	uint8_t *data = (uint8_t *)malloc(n);
	if (data == NULL) {
		fclose(fp);
		return false;
	}
	bool ok = (fread(data, 1u, n, fp) == n);
	fclose(fp);
	if (!ok || n < 32u || data[0] != 0xffu || data[1] != 0xd8u ||
	    data[n - 2u] != 0xffu || data[n - 1u] != 0xd9u) {
		free(data);
		return false;
	}

	bool saw_app0 = false, saw_app1 = false, saw_sof0 = false, saw_sos = false;
	size_t pos = 2u;
	while (pos + 4u <= n) {
		if (data[pos] != 0xffu) {
			ok = false;
			break;
		}
		uint8_t marker = data[pos + 1u];
		if (marker == 0xdau) {
			saw_sos = true;
			break;
		}
		uint16_t mlen = rd_be16(data + pos + 2u);
		if (mlen < 2u || pos + 2u + (size_t)mlen > n) {
			ok = false;
			break;
		}
		if (marker == 0xe0u) {
			saw_app0 = true;
		} else if (marker == 0xe1u) {
			saw_app1 = true;
			parsed_exif_t px;
			if (!parse_exif_app1_strict(data + pos, 2u + (size_t)mlen, &px)) {
				ok = false;
				break;
			}
			if (!px.tags_strictly_ascending ||
			    !px.has_make || strcmp(px.make, expect_make) != 0 ||
			    !px.has_model || strcmp(px.model, "vayu HakiOS") != 0 ||
			    !px.has_orient || px.orientation != 1u ||
			    !px.has_flash ||
			    px.flash != (expect_flash ? VAYU_F47_EXIF_FLASH_FIRED : VAYU_F47_EXIF_FLASH_OFF)) {
				ok = false;
				break;
			}
		} else if (marker == 0xc0u) {
			saw_sof0 = true;
		}
		pos += 2u + (size_t)mlen;
	}
	free(data);
	return ok && saw_app0 && saw_sof0 && saw_sos && (saw_app1 == expect_app1);
}

static void
test_patched_cam_sources_end_to_end(void)
{
	/* 1. End-to-end JPEG + APP1 EXIF write & parse */
	uint8_t rgb[16 * 16 * 3];
	for (size_t i = 0u; i < 16u * 16u; i++) {
		rgb[i * 3u + 0u] = (uint8_t)((i * 7u) & 0xffu);
		rgb[i * 3u + 1u] = (uint8_t)((i * 11u) & 0xffu);
		rgb[i * 3u + 2u] = (uint8_t)((i * 13u) & 0xffu);
	}
	char p_exif[128], p_noexif[128];
	snprintf(p_exif, sizeof(p_exif), "/tmp/f47_08_exif_%ld.jpg", (long)getpid());
	snprintf(p_noexif, sizeof(p_noexif), "/tmp/f47_08_noexif_%ld.jpg", (long)getpid());

	vayu_f47_exif_info_t ex = {
		.make = "POCO",
		.model = "vayu HakiOS",
		.datetime = "2026:12:23 10:11:12",
		.orientation = 1u,
		.flash_fired = true,
	};
	size_t n1 = 0u, n2 = 0u;
	CHECK(mac13_write_jpeg_exif(p_exif, rgb, 16u, 16u, 90, &ex, &n1) == 0 && n1 > 200u,
	    "mac13_write_jpeg_exif writes valid file");
	CHECK(verify_jpeg_file(p_exif, true, "POCO", true),
	    "patched JPEG has valid SOI+APP0+APP1(EXIF)+SOF0+SOS+EOI");

	CHECK(mac13_write_jpeg(p_noexif, rgb, 16u, 16u, 90, &n2) == 0 && n2 > 100u && n1 > n2,
	    "mac13_write_jpeg legacy wrapper omits APP1");
	CHECK(verify_jpeg_file(p_noexif, false, "", false),
	    "legacy JPEG has no APP1 segment");

	(void)unlink(p_exif);
	(void)unlink(p_noexif);

	/* 2. End-to-end RAW10 demosaic AWB widening: warm/blue-starved scene (G=400, B=160 -> 2.5x) */
	struct hakios_camera_frame hdr;
	memset(&hdr, 0, sizeof(hdr));
	memcpy(hdr.magic, HAKIOS_CAMERA_MAGIC, 8u);
	hdr.header_bytes = sizeof(hdr);
	hdr.width = 8u;
	hdr.height = 4u;
	hdr.stride = 10u; /* 8 px = 2 groups * 5 bytes */
	hdr.format = 1u;
	hdr.bayer = 0u;   /* RGGB */
	hdr.black = 0u;
	uint8_t raw[4 * 10];
	memset(raw, 0, sizeof(raw));
	for (uint32_t y = 0u; y < 4u; y++) {
		uint8_t *row = raw + y * 10u;
		uint16_t p0 = ((y & 1u) == 0u) ? 400u : 400u; /* R or G */
		uint16_t p1 = ((y & 1u) == 0u) ? 400u : 160u; /* G or B (ratio G/B = 2.5x) */
		for (uint32_t g = 0u; g < 2u; g++) {
			uint8_t *dst = row + g * 5u;
			uint16_t px[4] = { p0, p1, p0, p1 };
			dst[0] = (uint8_t)(px[0] >> 2);
			dst[1] = (uint8_t)(px[1] >> 2);
			dst[2] = (uint8_t)(px[2] >> 2);
			dst[3] = (uint8_t)(px[3] >> 2);
			dst[4] = (uint8_t)((px[0] & 3u) | ((px[1] & 3u) << 2) |
			    ((px[2] & 3u) << 4) | ((px[3] & 3u) << 6));
		}
	}
	uint8_t rgb_leg[4 * 2 * 3], rgb_wide[4 * 2 * 3];
	uint32_t ow = 0u, oh = 0u, rm = 0u;
	g_f47_wide_awb = false;
	CHECK(mac13_raw10_demosaic_rgb(&hdr, raw, sizeof(raw), false, rgb_leg, sizeof(rgb_leg),
	    &ow, &oh, &rm) == 0, "demosaic legacy AWB ok");
	g_f47_wide_awb = true;
	CHECK(mac13_raw10_demosaic_rgb(&hdr, raw, sizeof(raw), false, rgb_wide, sizeof(rgb_wide),
	    &ow, &oh, &rm) == 0, "demosaic wide AWB ok");
	/* Wide 2.5x blue gain must lift blue channel strictly above legacy 2.0x clamp! */
	CHECK(rgb_wide[2] > rgb_leg[2], "wide AWB [0.5,3.0] lifts 2.5x blue gain above legacy 2.0x clamp");

	/* 3. Verify CMIO bridge pure-C NV12 conversion still passes cleanly under wide AWB */
	uint8_t yp[8 * 4], uvp[8 * 2];
	g_cmio_f47_polish = true;
	CHECK(vayu_cmio_raw10_to_nv12(raw, sizeof(raw), 10u, 8u, 4u, 0u, 0u, yp, 8u, uvp, 8u) == 0,
	    "CMIO raw10_to_nv12 passes under wide AWB");
	CHECK(yp[0] >= 16u && yp[0] <= 235u && uvp[0] >= 16u && uvp[0] <= 240u,
	    "CMIO NV12 video-range BT.601 bounds preserved");
}
#endif

int
main(void)
{
	test_bootargs_and_slot();
	test_controlcenter_plist_guard();
	test_awb_clamp();
	test_exif_app1_writer_and_parser();
	test_cmio_colorimetry_policy();
#ifdef F47_08_WITH_PATCHED_CAM
	test_patched_cam_sources_end_to_end();
#endif
	printf("[test_f47_08] %s: %d/%d checks passed\n",
	    g_fails == 0 ? "PASS" : "FAIL", g_checks - g_fails, g_checks);
	return g_fails == 0 ? 0 : 1;
}

/*
 * test_f47_05.c -- Unit tests for Track F47-05 (i16 nfcd zero-respawn + camera flash settle & EXIF)
 * Compile & run with both GCC and Clang under ASan+UBSan:
 *   gcc   -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined test_f47_05.c -o test_gcc && ./test_gcc
 *   clang -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined test_f47_05.c -o test_clang && ./test_clang
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_i16_f47_05_logic.h"

static unsigned g_passed = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		return 1; \
	} \
	g_passed++; \
} while (0)

static int
test_bootarg_parser(void)
{
	CHECK(vayu_f47_05_parse_bootarg_u32(NULL, "vayu_nfc_nodl_loop", 7u) == 7u);
	CHECK(vayu_f47_05_parse_bootarg_u32("", "vayu_nfc_nodl_loop", 0u) == 0u);
	CHECK(vayu_f47_05_parse_bootarg_u32("foo=1 bar=2", "vayu_nfc_nodl_loop", 0u) == 0u);
	CHECK(vayu_f47_05_parse_bootarg_u32("vayu_nfc_nodl_loop=1", "vayu_nfc_nodl_loop", 0u) == 1u);
	/* Prefix/suffix mismatch must not match */
	CHECK(vayu_f47_05_parse_bootarg_u32("xvayu_nfc_nodl_loop=1 vayu_nfc_nodl_loop2=1",
	    "vayu_nfc_nodl_loop", 0u) == 0u);
	/* Last-wins override */
	CHECK(vayu_f47_05_parse_bootarg_u32("vayu_nfc_nodl_loop=1 other=2 vayu_nfc_nodl_loop=0",
	    "vayu_nfc_nodl_loop", 0u) == 0u);
	CHECK(vayu_f47_05_parse_bootarg_u32("vayu_cam_flash_settle=0 vayu_cam_flash_settle=1",
	    "vayu_cam_flash_settle", 0u) == 1u);
	/* Hex support & malformed ignored */
	CHECK(vayu_f47_05_parse_bootarg_u32("vayu_nfc_nodl_loop=0x10", "vayu_nfc_nodl_loop", 0u) == 16u);
	CHECK(vayu_f47_05_parse_bootarg_u32("vayu_nfc_nodl_loop=1 vayu_nfc_nodl_loop=abc",
	    "vayu_nfc_nodl_loop", 0u) == 1u);
	/* Default-off for camera flash settle */
	CHECK(!vayu_f47_05_cam_flash_settle_enabled(NULL));
	CHECK(!vayu_f47_05_cam_flash_settle_enabled("vayu_cam_flash=1"));
	CHECK(vayu_f47_05_cam_flash_settle_enabled("vayu_cam_flash=1 vayu_cam_flash_settle=1"));
	CHECK(!vayu_f47_05_cam_flash_settle_enabled("vayu_cam_flash_settle=1 vayu_cam_flash_settle=0"));
	return 0;
}

static int
test_nfcd_zero_respawn(void)
{
	/* Hard hardware safety invariant */
	CHECK(vayu_f47_05_nfcd_pn553_dl_allowed() == false);

	struct vayu_f47_05_nfcd_state st;
	vayu_f47_05_nfcd_state_init(&st);

	/* 1. DL refusal matcher */
	uint64_t s1 = 1ULL, s0 = 0ULL;
	CHECK(vayu_f47_05_nfcd_is_dl_refusal(1u, &s1, 1u, VAYU_F47_05_IORETURN_NOT_PERMITTED));
	CHECK(!vayu_f47_05_nfcd_is_dl_refusal(1u, &s0, 1u, VAYU_F47_05_IORETURN_NOT_PERMITTED));
	CHECK(!vayu_f47_05_nfcd_is_dl_refusal(0u, &s1, 1u, VAYU_F47_05_IORETURN_NOT_PERMITTED));
	CHECK(!vayu_f47_05_nfcd_is_dl_refusal(1u, NULL, 1u, VAYU_F47_05_IORETURN_NOT_PERMITTED));
	CHECK(!vayu_f47_05_nfcd_is_dl_refusal(1u, &s1, 0u, VAYU_F47_05_IORETURN_NOT_PERMITTED));
	CHECK(!vayu_f47_05_nfcd_is_dl_refusal(1u, &s1, 1u, 0));

	/* 2. Default-off (nodl_loop=0): never parks */
	vayu_f47_05_nfcd_on_open_enter(&st, 1000000ULL);
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 1100000ULL, 0u, false) == VAYU_F47_05_NFCD_PARK_NONE);
	CHECK(vayu_f47_05_nfcd_eval_park_exit(&st, 1, 1100000ULL, 0u, false) == VAYU_F47_05_NFCD_PARK_NONE);

	/* 3. Live i16-f46 scenario: intra-shared-cache SetDownloadRequest(1) refusal (invisible to IOConnect interpose!)
	 *    followed by libNFC_HAL!_phOsalNfc_RaiseExceptionWithDescription calling libsystem_c!_exit(1) -> atexit()
	 *    WHILE -[NFDriverWrapper openSession:error:] is in progress! */
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 1500000ULL, 1u, false) ==
	    VAYU_F47_05_NFCD_PARK_OPEN_IN_PROGRESS);
	CHECK(strcmp(vayu_f47_05_nfcd_park_reason_str(VAYU_F47_05_NFCD_PARK_OPEN_IN_PROGRESS),
	    "NFDriverWrapper-openSession-in-progress") == 0);

	/* 4. SIGTERM must ALWAYS override parking so launchd shutdown exits 0 cleanly */
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 1500000ULL, 1u, true) == VAYU_F47_05_NFCD_PARK_NONE);
	CHECK(vayu_f47_05_nfcd_eval_park_exit(&st, 1, 1500000ULL, 1u, true) == VAYU_F47_05_NFCD_PARK_NONE);

	/* 5. Clean exit(0) / _exit(0) is NEVER parked */
	CHECK(vayu_f47_05_nfcd_eval_park_exit(&st, 0, 1500000ULL, 1u, false) == VAYU_F47_05_NFCD_PARK_NONE);

	/* 6. openSession:error: returns non-zero (rc=2) -> exit(1) 100 ms later via atexit or _exit */
	vayu_f47_05_nfcd_on_open_exit(&st, 2ULL, 1600000ULL);
	CHECK(st.open_depth == 0u);
	CHECK(st.open_failures == 1u);
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 1700000ULL, 1u, false) ==
	    VAYU_F47_05_NFCD_PARK_OPEN_FAILURE);
	CHECK(vayu_f47_05_nfcd_eval_park_exit(&st, 1, 1700000ULL, 1u, false) ==
	    VAYU_F47_05_NFCD_PARK_OPEN_FAILURE);

	/* 7. Outside 10 s park window -> unrelated future exit is NOT masked */
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 1600000ULL + 10000001ULL, 1u, false) ==
	    VAYU_F47_05_NFCD_PARK_NONE);

	/* 8. Direct IOConnect DL refusal observed -> takes highest priority */
	vayu_f47_05_nfcd_note_dl_refusal(&st, 20000000ULL);
	CHECK(vayu_f47_05_nfcd_eval_park_exit(&st, 1, 20050000ULL, 1u, false) ==
	    VAYU_F47_05_NFCD_PARK_DL_REFUSAL);
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 20050000ULL, 1u, false) ==
	    VAYU_F47_05_NFCD_PARK_DL_REFUSAL);

	/* 9. Explicit clean exit noted (e.g. exit(0) before atexit) -> atexit MUST NOT park */
	vayu_f47_05_nfcd_note_clean_exit(&st);
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 20050000ULL, 1u, false) ==
	    VAYU_F47_05_NFCD_PARK_NONE);

	/* 10. Successful openSession (rc=0) does NOT cause spurious parking on unrelated exit */
	vayu_f47_05_nfcd_state_init(&st);
	vayu_f47_05_nfcd_on_open_enter(&st, 5000000ULL);
	vayu_f47_05_nfcd_on_open_exit(&st, 0ULL, 5100000ULL);
	CHECK(st.open_failures == 0u);
	CHECK(vayu_f47_05_nfcd_eval_park_atexit(&st, 5200000ULL, 1u, false) == VAYU_F47_05_NFCD_PARK_NONE);

	return 0;
}

static int
test_camera_flash_settle(void)
{
	uint32_t skipped = 0u;

	/* 1. Default-off (settle_enabled=false): NEVER skips, 0 ms latency */
	CHECK(!vayu_f47_05_flash_settle_should_skip(false, true, 1000ULL, 1000ULL, &skipped));
	CHECK(skipped == 0u);

	/* 2. Flash not active: NEVER skips */
	CHECK(!vayu_f47_05_flash_settle_should_skip(true, false, 1000ULL, 1005ULL, &skipped));
	CHECK(skipped == 0u);

	/* 3. Typical 30 fps (~33 ms/frame) flash capture: skips pre-flash frames until >=120 ms AND >=2 frames */
	skipped = 0u;
	CHECK(vayu_f47_05_flash_settle_should_skip(true, true, 1000ULL, 1010ULL, &skipped)); /* 10ms, 0->1 */
	CHECK(skipped == 1u);
	CHECK(vayu_f47_05_flash_settle_should_skip(true, true, 1000ULL, 1043ULL, &skipped)); /* 43ms, 1->2 */
	CHECK(skipped == 2u);
	CHECK(vayu_f47_05_flash_settle_should_skip(true, true, 1000ULL, 1076ULL, &skipped)); /* 76ms < 120ms, 2->3 */
	CHECK(skipped == 3u);
	CHECK(vayu_f47_05_flash_settle_should_skip(true, true, 1000ULL, 1110ULL, &skipped)); /* 110ms < 120ms, 3->4 */
	CHECK(skipped == 4u);
	/* At 120 ms with >=2 frames skipped -> READY! */
	CHECK(!vayu_f47_05_flash_settle_should_skip(true, true, 1000ULL, 1120ULL, &skipped));
	CHECK(skipped == 4u);

	/* 4. Slow sensor (e.g. 150 ms first frame): elapsed >= 120 ms, but frames_skipped=0 < 2 -> skips 2 frames */
	skipped = 0u;
	CHECK(vayu_f47_05_flash_settle_should_skip(true, true, 2000ULL, 2150ULL, &skipped)); /* 0->1 */
	CHECK(skipped == 1u);
	CHECK(vayu_f47_05_flash_settle_should_skip(true, true, 2000ULL, 2300ULL, &skipped)); /* 1->2 */
	CHECK(skipped == 2u);
	/* Third frame at 2390 ms (<400ms, >=120ms, frames==2) -> READY! */
	CHECK(!vayu_f47_05_flash_settle_should_skip(true, true, 2000ULL, 2390ULL, &skipped));

	/* 5. Safety timeout (400 ms < 500 ms PM8150L hold cap): MUST fire even with 0 skipped frames */
	skipped = 0u;
	CHECK(!vayu_f47_05_flash_settle_should_skip(true, true, 3000ULL, 3400ULL, &skipped));
	CHECK(skipped == 0u);
	CHECK(VAYU_F47_05_FLASH_SETTLE_TIMEOUT_MS < 500u);

	/* 6. Clock wrap / backward timestamp defensive check (never underflows to huge elapsed!) */
	skipped = 0u;
	CHECK(vayu_f47_05_flash_settle_should_skip(true, true, 5000ULL, 4990ULL, &skipped));
	CHECK(skipped == 1u);

	return 0;
}

/* Minimal TIFF/EXIF APP1 builder & strict verifier mirroring camera_isp.c layout */
static void
put_u16_le(uint8_t *b, size_t *off, uint16_t v)
{
	b[(*off)++] = (uint8_t)(v & 0xffu);
	b[(*off)++] = (uint8_t)((v >> 8) & 0xffu);
}

static void
put_u32_le(uint8_t *b, size_t *off, uint32_t v)
{
	b[(*off)++] = (uint8_t)(v & 0xffu);
	b[(*off)++] = (uint8_t)((v >> 8) & 0xffu);
	b[(*off)++] = (uint8_t)((v >> 16) & 0xffu);
	b[(*off)++] = (uint8_t)((v >> 24) & 0xffu);
}

static uint16_t
get_u16_le(const uint8_t *b, size_t off)
{
	return (uint16_t)((uint16_t)b[off] | ((uint16_t)b[off + 1] << 8));
}

static uint32_t
get_u32_le(const uint8_t *b, size_t off)
{
	return (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) |
	       ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24);
}

static int
test_exif_orientation_and_flash(void)
{
	/* 1. DeviceOrientation -> EXIF 0x0112 mapping */
	CHECK(vayu_f47_05_device_orient_to_exif(0) == 1u);
	CHECK(vayu_f47_05_device_orient_to_exif(1) == 6u);   /* Portrait -> 90 CW */
	CHECK(vayu_f47_05_device_orient_to_exif(2) == 8u);   /* PortraitUpsideDown -> 270 CW */
	CHECK(vayu_f47_05_device_orient_to_exif(3) == 1u);   /* LandscapeLeft -> Normal */
	CHECK(vayu_f47_05_device_orient_to_exif(4) == 3u);   /* LandscapeRight -> 180 */
	CHECK(vayu_f47_05_device_orient_to_exif(5) == 1u);   /* FaceUp -> fallback 1 */
	CHECK(vayu_f47_05_device_orient_to_exif(6) == 1u);   /* FaceDown -> fallback 1 */
	CHECK(vayu_f47_05_device_orient_to_exif(-1) == 1u);
	/* Degree aliases */
	CHECK(vayu_f47_05_device_orient_to_exif(90) == 6u);
	CHECK(vayu_f47_05_device_orient_to_exif(180) == 3u);
	CHECK(vayu_f47_05_device_orient_to_exif(270) == 8u);

	/* 2. Orientation sanitizer (legacy zero-init struct isp_exif stays 1) */
	CHECK(vayu_f47_05_exif_orientation_sanitize(0u) == 1u);
	CHECK(vayu_f47_05_exif_orientation_sanitize(1u) == 1u);
	CHECK(vayu_f47_05_exif_orientation_sanitize(3u) == 3u);
	CHECK(vayu_f47_05_exif_orientation_sanitize(6u) == 6u);
	CHECK(vayu_f47_05_exif_orientation_sanitize(8u) == 8u);
	CHECK(vayu_f47_05_exif_orientation_sanitize(99u) == 1u);

	/* 3. Flash tag 0x9209 values */
	CHECK(vayu_f47_05_exif_flash_tag(true) == 0x0019u);
	CHECK(vayu_f47_05_exif_flash_tag(false) == 0x0010u);

	/* 4. Binary TIFF/EXIF APP1 layout & ascending tag order verification (5 IFD0 + 13 Exif IFD) */
	const int orients[4] = { 3, 4, 1, 2 };
	const uint16_t want_o[4] = { 1u, 3u, 6u, 8u };
	for (int c = 0; c < 4; c++) {
		bool fired = (c & 1) != 0;
		uint8_t app1[512];
		memset(app1, 0, sizeof(app1));
		size_t pos = 0;
		memcpy(app1 + pos, "Exif\0\0", 6); pos += 6;
		const size_t tiff0 = pos;
		memcpy(app1 + pos, "II", 2); pos += 2;
		put_u16_le(app1, &pos, 42u);
		const uint32_t ifd0_at = 8u;
		const uint32_t exif_at = ifd0_at + 2u + 5u * 12u + 4u;
		const uint32_t data_at = exif_at + 2u + 13u * 12u + 4u;
		put_u32_le(app1, &pos, ifd0_at);

		const uint16_t ifd0_tags[5] = { 0x010Fu, 0x0110u, 0x0112u, 0x0131u, 0x8769u };
		const uint32_t ifd0_vals[5] = {
			data_at, data_at + 8u,
			vayu_f47_05_exif_orientation_sanitize(vayu_f47_05_device_orient_to_exif(orients[c])),
			data_at + 16u, exif_at
		};
		put_u16_le(app1, &pos, 5u);
		for (int i = 0; i < 5; i++) {
			put_u16_le(app1, &pos, ifd0_tags[i]);
			put_u16_le(app1, &pos, i == 2 ? 3u : (i == 4 ? 4u : 2u));
			put_u32_le(app1, &pos, 1u);
			put_u32_le(app1, &pos, ifd0_vals[i]);
		}
		put_u32_le(app1, &pos, 0u);
		CHECK((pos - tiff0) == exif_at);

		const uint16_t exif_tags[13] = {
			0x829Au, 0x829Du, 0x8822u, 0x8827u, 0x9000u,
			0x9209u, 0x920Au, 0x927Cu, 0xA001u, 0xA002u,
			0xA003u, 0xA403u, 0xA405u
		};
		put_u16_le(app1, &pos, 13u);
		for (int i = 0; i < 13; i++) {
			uint32_t val = (exif_tags[i] == 0x9209u) ? (uint32_t)vayu_f47_05_exif_flash_tag(fired) : 0u;
			put_u16_le(app1, &pos, exif_tags[i]);
			put_u16_le(app1, &pos, exif_tags[i] == 0x9209u ? 3u : 4u);
			put_u32_le(app1, &pos, 1u);
			put_u32_le(app1, &pos, val);
		}
		put_u32_le(app1, &pos, 0u);
		CHECK((pos - tiff0) == data_at);

		/* Parse back and assert strictly ascending tags + exact values */
		uint16_t n0 = get_u16_le(app1, tiff0 + ifd0_at);
		CHECK(n0 == 5u);
		uint16_t prev = 0u;
		uint16_t got_orient = 0u;
		uint32_t got_exif_off = 0u;
		for (uint16_t i = 0; i < n0; i++) {
			size_t e = tiff0 + ifd0_at + 2u + (size_t)i * 12u;
			uint16_t tag = get_u16_le(app1, e);
			CHECK(tag > prev);
			prev = tag;
			if (tag == 0x0112u) got_orient = get_u16_le(app1, e + 8u);
			if (tag == 0x8769u) got_exif_off = get_u32_le(app1, e + 8u);
		}
		CHECK(got_orient == want_o[c]);
		CHECK(got_exif_off == exif_at);

		uint16_t n1 = get_u16_le(app1, tiff0 + got_exif_off);
		CHECK(n1 == 13u);
		prev = 0u;
		uint16_t got_flash = 0xffffu;
		for (uint16_t i = 0; i < n1; i++) {
			size_t e = tiff0 + got_exif_off + 2u + (size_t)i * 12u;
			uint16_t tag = get_u16_le(app1, e);
			CHECK(tag > prev);
			prev = tag;
			if (tag == 0x9209u) got_flash = get_u16_le(app1, e + 8u);
		}
		CHECK(got_flash == (fired ? 0x0019u : 0x0010u));
	}
	return 0;
}

int
main(void)
{
	if (test_bootarg_parser() != 0) return 1;
	if (test_nfcd_zero_respawn() != 0) return 1;
	if (test_camera_flash_settle() != 0) return 1;
	if (test_exif_orientation_and_flash() != 0) return 1;
	printf("ALL F47-05 TESTS PASSED (%u assertions)\n", g_passed);
	return 0;
}

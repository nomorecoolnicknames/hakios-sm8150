/*
 * test_f46_07.c -- Host C11 ASan+UBSan unit test suite for Task F46-07
 * (macOS 13.4 Black Wallpaper & Metal VTMTSComputeFunction 202 > 64 Fix).
 *
 * Build & run:
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g test_f46_07.c -o test_f46_07_gcc && ./test_f46_07_gcc
 *   clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g test_f46_07.c -o test_f46_07_clang && setarch $(uname -m) -R ./test_f46_07_clang
 */
#include "vayu_mac13_wallpaper_f46_logic.h"

#include <stdio.h>
#include <stdlib.h>

static unsigned g_pass = 0;
static unsigned g_fail = 0;

#define CHECK(expr) do { \
	if (expr) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

static void
test_u32_parser(void)
{
	uint32_t v = 0xDEADBEEFu;

	CHECK(vayu_f46_parse_u32_slice("0", 1, &v) && v == 0u);
	CHECK(vayu_f46_parse_u32_slice("220", 3, &v) && v == 220u);
	CHECK(vayu_f46_parse_u32_slice("255", 3, &v) && v == 255u);
	CHECK(vayu_f46_parse_u32_slice("0xdc", 4, &v) && v == 0xDCu);
	CHECK(vayu_f46_parse_u32_slice("0XFF", 4, &v) && v == 0xFFu);
	CHECK(vayu_f46_parse_u32_slice("0xffffffff", 10, &v) && v == 0xFFFFFFFFu);

	/* Reject empty, prefix-only, trailing junk, negative, overflow */
	CHECK(!vayu_f46_parse_u32_slice("", 0, &v));
	CHECK(!vayu_f46_parse_u32_slice(NULL, 1, &v));
	CHECK(!vayu_f46_parse_u32_slice("0x", 2, &v));
	CHECK(!vayu_f46_parse_u32_slice("255xyz", 6, &v));
	CHECK(!vayu_f46_parse_u32_slice("-1", 2, &v));
	CHECK(!vayu_f46_parse_u32_slice("0x100000000", 11, &v));
	CHECK(!vayu_f46_parse_u32_slice("4294967296", 10, &v));
}

static void
test_bootargs_parsing_and_env_policy(void)
{
	vayu_f46_metal_bootargs_t ba;
	uint32_t val = 0;

	/* 1. Empty / NULL -> default-0 opt-in: KEEP existing process env */
	vayu_f46_parse_metal_bootargs(NULL, &ba);
	CHECK(!ba.has_metal_cc && !ba.has_rt_barrier && !ba.has_fb_fetch_null);
	CHECK(vayu_f46_resolve_metal_cc_env(&ba, &val) == VAYU_F46_ENV_KEEP);
	CHECK(vayu_f46_resolve_rt_barrier_env(&ba) == VAYU_F46_ENV_KEEP);

	vayu_f46_parse_metal_bootargs("", &ba);
	CHECK(!ba.has_metal_cc && !ba.has_rt_barrier);

	/* 2. Exact mac13-f45 live cmdline shape (with metal_cc=255, metal_rt_barrier=1, macos_fb_fetch_null=1) */
	const char *live_f45 =
		"bootcpu=7 cpus=8 vtimer_intid=19 gpu=1 vayu_gpu=1 macos_gpu=1 "
		"macos_metal_clients=WindowServer,Dock,VTDecoderXPCService,Finder "
		"metal_rt_barrier=1 macos_display_area=1 metal_cc=255 "
		"macos_gpu_plugin=../../../redwood/lib/HakiosMetal macos_fb_fetch_null=1 "
		"vayu_bt_hb_fix=1 vayu_bt_hb_ms=10000 macos_syskc_init=1";
	vayu_f46_parse_metal_bootargs(live_f45, &ba);
	CHECK(ba.has_metal_cc && ba.metal_cc == 255u);
	CHECK(ba.has_rt_barrier && ba.rt_barrier);
	CHECK(ba.has_fb_fetch_null && ba.fb_fetch_null == 1u);
	CHECK(vayu_f46_resolve_metal_cc_env(&ba, &val) == VAYU_F46_ENV_SET && val == 255u);
	CHECK(vayu_f46_resolve_rt_barrier_env(&ba) == VAYU_F46_ENV_SET);

	/* 3. Last-token-wins override (e.g. /private/var/tmp/HakiosMetal.args appended after kern.bootargs) */
	vayu_f46_parse_metal_bootargs("metal_cc=255 metal_rt_barrier=1 metal_cc=220 metal_rt_barrier=0", &ba);
	CHECK(ba.has_metal_cc && ba.metal_cc == 220u);
	CHECK(ba.has_rt_barrier && !ba.rt_barrier);
	CHECK(vayu_f46_resolve_metal_cc_env(&ba, &val) == VAYU_F46_ENV_SET && val == 220u);
	CHECK(vayu_f46_resolve_rt_barrier_env(&ba) == VAYU_F46_ENV_UNSET);

	/* 4. Explicit metal_cc=0 overrides earlier metal_cc=255 -> UNSET */
	vayu_f46_parse_metal_bootargs("metal_cc=255 metal_cc=0", &ba);
	CHECK(ba.has_metal_cc && ba.metal_cc == 0u);
	CHECK(vayu_f46_resolve_metal_cc_env(&ba, &val) == VAYU_F46_ENV_UNSET && val == 0u);

	/* 5. Hex metal_cc=0xdc (aq60 proven) and bare metal_rt_barrier flag */
	vayu_f46_parse_metal_bootargs("foo=1\tmetal_cc=0xdc\nmetal_rt_barrier metal_fb_null=2", &ba);
	CHECK(ba.has_metal_cc && ba.metal_cc == 220u);
	CHECK(ba.has_rt_barrier && ba.rt_barrier);
	CHECK(ba.has_fb_fetch_null && ba.fb_fetch_null == 2u);

	/* 6. Prefix / substring / invalid token rejection */
	vayu_f46_parse_metal_bootargs("xmetal_cc=255 metal_cc=255bad my_metal_rt_barrier=1 metal_rt_barrier=2", &ba);
	CHECK(!ba.has_metal_cc);
	CHECK(!ba.has_rt_barrier);
}

static void
test_function_constants_and_vtmts_202(void)
{
	/* Legacy (metal_cc=0 or bit 3 off): capped at 64 -> truncates VTMTSComputeFunction (202) */
	CHECK(!vayu_f46_full_fc_enabled(0u));
	CHECK(!vayu_f46_full_fc_enabled(7u));
	CHECK(!vayu_f46_wallpaper_cc_ready(0u));
	CHECK(!vayu_f46_wallpaper_cc_ready(7u));
	CHECK(!vayu_f46_wallpaper_cc_ready(0x08u)); /* needs 0x40 + 0x80 too */
	CHECK(vayu_f46_fc_capacity(0u, VAYU_F46_VTMTS_DECLARED_FC, false) == 64u);
	CHECK(vayu_f46_fc_truncation_detected(202u, 64u, 64u));

	/* T5 minimum (0xC8=200), aq60 proven (0xDC=220), Ventura full (0xFF=255) */
	CHECK(vayu_f46_wallpaper_cc_ready(VAYU_F46_CC_WALLPAPER_MIN));
	CHECK(vayu_f46_wallpaper_cc_ready(VAYU_F46_CC_AQ60_PROVEN));
	CHECK(vayu_f46_wallpaper_cc_ready(VAYU_F46_CC_VENTURA_FULL));
	CHECK(VAYU_F46_CC_AQ60_PROVEN == 220u);
	CHECK(VAYU_F46_CC_VENTURA_FULL == 255u);

	CHECK(vayu_f46_fc_capacity(220u, 202u, false) == 202u);
	CHECK(vayu_f46_fc_capacity(255u, 202u, false) == 202u);
	CHECK(!vayu_f46_fc_truncation_detected(202u, 202u, 202u));
	CHECK(vayu_f46_fc_capacity(255u, 0u, false) == 0u);
	CHECK(vayu_f46_fc_capacity(255u, 0u, true) == 1024u);
	CHECK(vayu_f46_fc_capacity(255u, 1500u, false) == 1024u);
	CHECK(vayu_f46_fc_truncation_detected(1500u, 1024u, 1024u));

	/* Sorted uniqueness check for 205 constants (simulating VTMTSComputeFunction + headroom) */
	uint32_t idx[205];
	for (uint32_t i = 0; i < 205u; i++) {
		idx[i] = i;
	}
	CHECK(vayu_f46_fc_validate_sorted(idx, 205u, 1024u));
	CHECK(!vayu_f46_fc_validate_sorted(idx, 205u, 64u));
	idx[100] = 99u; /* duplicate */
	CHECK(!vayu_f46_fc_validate_sorted(idx, 205u, 1024u));
	idx[100] = 100u;
	idx[10] = 12u; /* unsorted */
	CHECK(!vayu_f46_fc_validate_sorted(idx, 205u, 1024u));
	CHECK(vayu_f46_fc_validate_sorted(NULL, 0u, 1024u));
	CHECK(!vayu_f46_fc_validate_sorted(NULL, 1u, 1024u));

	/* MTLDataType widths */
	CHECK(vayu_f46_mtl_data_type_bytes(53u) == 1u);  /* Bool */
	CHECK(vayu_f46_mtl_data_type_bytes(16u) == 2u);  /* Half */
	CHECK(vayu_f46_mtl_data_type_bytes(29u) == 4u);  /* Int */
	CHECK(vayu_f46_mtl_data_type_bytes(33u) == 4u);  /* UInt */
	CHECK(vayu_f46_mtl_data_type_bytes(3u) == 4u);   /* Float */
	CHECK(vayu_f46_mtl_data_type_bytes(18u) == 6u);  /* Half3 */
	CHECK(vayu_f46_mtl_data_type_bytes(103u) == 8u); /* Long */
	CHECK(vayu_f46_mtl_data_type_bytes(107u) == 8u); /* ULong */
	CHECK(vayu_f46_mtl_data_type_bytes(6u) == 0u);   /* Float4 > 8B */
}

static void
test_wallpaper_pixel_formats_and_summary(void)
{
	/* Every pixel format observed in Dock + WindowServer during DefaultDesktop.heic pipeline */
	const uint32_t ok_fmts[] = { 10u, 20u, 25u, 30u, 53u, 65u, 70u, 71u, 80u, 81u, 90u, 115u, 123u, 125u };
	for (size_t i = 0; i < sizeof(ok_fmts) / sizeof(ok_fmts[0]); i++) {
		CHECK(vayu_f46_wallpaper_pixel_format_supported(ok_fmts[i]));
	}
	CHECK(!vayu_f46_wallpaper_pixel_format_supported(0u));
	CHECK(!vayu_f46_wallpaper_pixel_format_supported(9999u));

	/* Bit summary formatting + truncation safety */
	char buf[160];
	size_t n = vayu_f46_format_metal_cc_bits(0u, buf, sizeof(buf));
	CHECK(n == 4u && strcmp(buf, "none") == 0);

	n = vayu_f46_format_metal_cc_bits(220u, buf, sizeof(buf));
	CHECK(strcmp(buf, "scratch_ssa,full_fc_1024,scratch_objects,resource_constants,fc_defined_cast") == 0);
	CHECK(n == strlen(buf));

	n = vayu_f46_format_metal_cc_bits(255u, buf, sizeof(buf));
	CHECK(strcmp(buf, "null_sample,dead_scratch,scratch_ssa,full_fc_1024,scratch_objects,compute_wave128,resource_constants,fc_defined_cast") == 0);
	CHECK(n == strlen(buf));

	/* Tiny buffer truncation safety (ASan verifies zero OOB writes) */
	char tiny[12];
	size_t full_len = vayu_f46_format_metal_cc_bits(255u, tiny, sizeof(tiny));
	CHECK(full_len == n);
	CHECK(tiny[sizeof(tiny) - 1u] == '\0');
	CHECK(strcmp(tiny, "null_sample") == 0);

	/* NULL dst length query */
	CHECK(vayu_f46_format_metal_cc_bits(220u, NULL, 0u) == strlen("scratch_ssa,full_fc_1024,scratch_objects,resource_constants,fc_defined_cast"));
}

int
main(void)
{
	test_u32_parser();
	test_bootargs_parsing_and_env_policy();
	test_function_constants_and_vtmts_202();
	test_wallpaper_pixel_formats_and_summary();

	printf("test_f46_07: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

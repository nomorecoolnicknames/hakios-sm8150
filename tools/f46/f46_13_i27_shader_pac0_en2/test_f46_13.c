/*
 * test_f46_13.c -- Host C11 ASan+UBSan unit test suite for Track F46-13.
 *
 * Build & run:
 *   gcc   -std=c11 -O2 -Wall -Wextra -Werror -Wshadow -Wconversion -Wpedantic \
 *         -fsanitize=address,undefined test_f46_13.c -o /tmp/test_f46_13_gcc && /tmp/test_f46_13_gcc
 *   clang -std=c11 -O2 -Wall -Wextra -Werror -Wshadow -Wconversion -Wpedantic \
 *         -fsanitize=address,undefined test_f46_13.c -o /tmp/test_f46_13_clang && \
 *         setarch $(uname -m) -R /tmp/test_f46_13_clang
 */
#include "vayu_i27_f46_13_logic.h"

#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

static void
test_shader_cache_key_divergence(void)
{
	/* Simulate HakiosMetal stageCacheName() for VfxXgh / A3Xghfc with identical
	 * kCacheBuild, layout, bitcode, and function constants, differing ONLY in metal_cc. */
	static const char k_build[] = "eab2906ca0b22d3b7893ccac";
	static const uint32_t layout[3] = { 128u, 64u, 0u };
	static const uint8_t bitcode[] = { 0x42u, 0x43u, 0xc0u, 0xdeu, 0x11u, 0x22u, 0x33u, 0x44u };

	struct vayu_f46_13_stage_key k_cc0, k_cc3_a, k_cc3_b, k_cc1;

	vayu_f46_13_stage_key_init(&k_cc0);
	vayu_f46_13_stage_key_mix(&k_cc0, k_build, sizeof(k_build) - 1u);
	vayu_f46_13_stage_key_mix(&k_cc0, layout, sizeof(layout));
	vayu_f46_13_stage_key_mix(&k_cc0, bitcode, sizeof(bitcode));
	vayu_f46_13_stage_key_mix_metal_cc(&k_cc0, 0u);

	vayu_f46_13_stage_key_init(&k_cc3_a);
	vayu_f46_13_stage_key_mix(&k_cc3_a, k_build, sizeof(k_build) - 1u);
	vayu_f46_13_stage_key_mix(&k_cc3_a, layout, sizeof(layout));
	vayu_f46_13_stage_key_mix(&k_cc3_a, bitcode, sizeof(bitcode));
	vayu_f46_13_stage_key_mix_metal_cc(&k_cc3_a, 3u);

	vayu_f46_13_stage_key_init(&k_cc3_b);
	vayu_f46_13_stage_key_mix(&k_cc3_b, k_build, sizeof(k_build) - 1u);
	vayu_f46_13_stage_key_mix(&k_cc3_b, layout, sizeof(layout));
	vayu_f46_13_stage_key_mix(&k_cc3_b, bitcode, sizeof(bitcode));
	vayu_f46_13_stage_key_mix_metal_cc(&k_cc3_b, VAYU_F46_13_METAL_CC_I27_CACHE);

	vayu_f46_13_stage_key_init(&k_cc1);
	vayu_f46_13_stage_key_mix(&k_cc1, k_build, sizeof(k_build) - 1u);
	vayu_f46_13_stage_key_mix(&k_cc1, layout, sizeof(layout));
	vayu_f46_13_stage_key_mix(&k_cc1, bitcode, sizeof(bitcode));
	vayu_f46_13_stage_key_mix_metal_cc(&k_cc1, 1u);

	/* Core proof of R46-02 P0-1: dropping metal_cc=3 -> metal_cc=0 changes BOTH halves of the hash! */
	CHECK(!vayu_f46_13_stage_keys_equal(k_cc0, k_cc3_a));
	CHECK(k_cc0.h0 != k_cc3_a.h0);
	CHECK(k_cc0.h1 != k_cc3_a.h1);
	CHECK(vayu_f46_13_stage_keys_equal(k_cc3_a, k_cc3_b));
	CHECK(!vayu_f46_13_stage_keys_equal(k_cc1, k_cc3_a));
	CHECK(!vayu_f46_13_stage_keys_equal(k_cc0, k_cc1));
}

static void
test_i27_metal_cmdline_audit(void)
{
	/* Live i27-f44c cmdline excerpt (had metal_cc=3 -> 198 hits / 0.91 ms) */
	const char *f44c = "vayu27=1 metal=4 metal_cc=3 vayu_i27_f43=1 metal_fps=1";
	struct vayu_f46_13_metal_audit a44c = vayu_f46_13_audit_i27_metal_cmdline(f44c);
	CHECK(a44c.has_metal_cc);
	CHECK(a44c.metal_cc == 3u);
	CHECK(a44c.wb_fast_effective);
	CHECK(a44c.cache_key_matches_917_seed);
	CHECK(a44c.status == VAYU_METAL_CACHE_OK);

	/* Live i27-f45 regression (metal_cc=3 stripped -> 0 hits / 58.48 s stall!) */
	const char *f45 = "vayu27=1 metal=4 vayu_i27_f43=1 vayu_fluency27=1 vayu_i27_power_save=1";
	struct vayu_f46_13_metal_audit a45 = vayu_f46_13_audit_i27_metal_cmdline(f45);
	CHECK(!a45.has_metal_cc);
	CHECK(a45.metal_cc == 0u);
	CHECK(!a45.cache_key_matches_917_seed);
	CHECK(a45.status == VAYU_METAL_CACHE_ERR_MISSING_CC3);

	/* Fixed i27-f46 cmdline with metal_cc=3 + turbo + spec_halve + wb_fast via f43 */
	const char *f46 = "vayu27=1 metal=4 metal_cc=3 vayu_i27_f43=1 vayu_metal_turbo=1 metal_spec_halve=1 vayu_metal_fg_prio=1";
	struct vayu_f46_13_metal_audit a46 = vayu_f46_13_audit_i27_metal_cmdline(f46);
	CHECK(a46.status == VAYU_METAL_CACHE_OK);
	CHECK(a46.cache_key_matches_917_seed);
	CHECK(a46.wb_fast_effective);
	CHECK(a46.turbo_on);
	CHECK(a46.spec_halve_on);
	CHECK(a46.fg_prio_on);

	/* Safety guard: turbo=1 with explicit vayu_metal_wb_fast=0 must be rejected */
	const char *bad_turbo = "vayu27=1 metal=4 metal_cc=3 vayu_i27_f43=1 vayu_metal_wb_fast=0 vayu_metal_turbo=1";
	struct vayu_f46_13_metal_audit ab = vayu_f46_13_audit_i27_metal_cmdline(bad_turbo);
	CHECK(ab.status == VAYU_METAL_CACHE_ERR_TURBO_NO_WB_FAST);
	CHECK(!ab.wb_fast_effective);
	CHECK(ab.turbo_on);

	/* Whole-token boundary check: foo_metal_cc=3 must NOT match metal_cc= */
	const char *prefix_trap = "vayu27=1 foo_metal_cc=3 vayu_i27_f43=1";
	struct vayu_f46_13_metal_audit ap = vayu_f46_13_audit_i27_metal_cmdline(prefix_trap);
	CHECK(!ap.has_metal_cc);
	CHECK(ap.status == VAYU_METAL_CACHE_ERR_MISSING_CC3);

	/* Hex parsing & NULL safety */
	const char *hex_cc = "vayu27=1 metal_cc=0x3 vayu_metal_wb_fast=1";
	struct vayu_f46_13_metal_audit ah = vayu_f46_13_audit_i27_metal_cmdline(hex_cc);
	CHECK(ah.status == VAYU_METAL_CACHE_OK);
	CHECK(ah.metal_cc == 3u);

	struct vayu_f46_13_metal_audit an = vayu_f46_13_audit_i27_metal_cmdline(NULL);
	CHECK(an.status == VAYU_METAL_CACHE_ERR_BAD_CMDLINE);

	uint32_t out = 99u;
	CHECK(!vayu_f46_13_find_u32_arg("metal_cc=abc", "metal_cc", &out));
	CHECK(out == 99u);
	CHECK(!vayu_f46_13_find_u32_arg("metal_cc=", "metal_cc", &out));
	CHECK(!vayu_f46_13_find_u32_arg("metal_cc=3", "", &out));
}

static void
test_pac_zero_gate(void)
{
	/* Return-PAC instructions */
	CHECK(vayu_f46_13_classify_pac_mnemonic("pacibsp") == VAYU_PAC_RET);
	CHECK(vayu_f46_13_classify_pac_mnemonic("paciasp") == VAYU_PAC_RET);
	CHECK(vayu_f46_13_classify_pac_mnemonic("retab")   == VAYU_PAC_RET);
	CHECK(vayu_f46_13_classify_pac_mnemonic("retaa")   == VAYU_PAC_RET);
	CHECK(vayu_f46_13_classify_pac_mnemonic("pacia")   == VAYU_PAC_RET);
	CHECK(vayu_f46_13_classify_pac_mnemonic("autibsp") == VAYU_PAC_RET);

	/* Call / branch / data PAC instructions */
	CHECK(vayu_f46_13_classify_pac_mnemonic("blraa")   == VAYU_PAC_CALL);
	CHECK(vayu_f46_13_classify_pac_mnemonic("blrabz")  == VAYU_PAC_CALL);
	CHECK(vayu_f46_13_classify_pac_mnemonic("braa")    == VAYU_PAC_CALL);
	CHECK(vayu_f46_13_classify_pac_mnemonic("pacda")   == VAYU_PAC_CALL);
	CHECK(vayu_f46_13_classify_pac_mnemonic("autda")   == VAYU_PAC_CALL);
	CHECK(vayu_f46_13_classify_pac_mnemonic("xpaci")   == VAYU_PAC_CALL);
	CHECK(vayu_f46_13_classify_pac_mnemonic("ldraa")   == VAYU_PAC_CALL);

	/* Normal AArch64 instructions */
	CHECK(vayu_f46_13_classify_pac_mnemonic("ret")     == VAYU_PAC_NONE);
	CHECK(vayu_f46_13_classify_pac_mnemonic("blr")     == VAYU_PAC_NONE);
	CHECK(vayu_f46_13_classify_pac_mnemonic("br")      == VAYU_PAC_NONE);
	CHECK(vayu_f46_13_classify_pac_mnemonic("stp")     == VAYU_PAC_NONE);
	CHECK(vayu_f46_13_classify_pac_mnemonic(NULL)      == VAYU_PAC_NONE);

	/* Binary gate */
	CHECK(vayu_f46_13_pac_binary_pass(true, 0u, 0u, true));
	CHECK(!vayu_f46_13_pac_binary_pass(false, 0u, 0u, true));
	CHECK(!vayu_f46_13_pac_binary_pass(true, 1u, 0u, true));
	CHECK(!vayu_f46_13_pac_binary_pass(true, 0u, 1u, true));
	CHECK(!vayu_f46_13_pac_binary_pass(true, 0u, 0u, false));
}

static void
test_en2_isolate_policy(void)
{
	/* Default 0 -> legacy behavior (adds default route via 10.11.0.1) */
	CHECK(!vayu_f46_13_en2_isolate_active(0u));
	CHECK(vayu_f46_13_en2_should_add_default_route(0u));

	/* Opt-in =1 -> isolated (10.11.0.0/24 stays local, NO default route) */
	CHECK(vayu_f46_13_en2_isolate_active(1u));
	CHECK(!vayu_f46_13_en2_should_add_default_route(1u));
	CHECK(!vayu_f46_13_en2_should_add_default_route(2u));
}

static void
test_ipa_fw_and_qmi_policy(void)
{
	/* Legacy default (f46=false): 3 dirs, 0 ms wait, 5000 ms SMP2P wait */
	CHECK(vayu_f46_13_ipa_fw_dir_count(false) == 3u);
	CHECK(strcmp(vayu_f46_13_ipa_fw_dir_at(0u, false), "/fw") == 0);
	CHECK(strcmp(vayu_f46_13_ipa_fw_dir_at(1u, false), "/private/bootstrap/fw") == 0);
	CHECK(strcmp(vayu_f46_13_ipa_fw_dir_at(2u, false), "/redwood/fw") == 0);
	CHECK(vayu_f46_13_ipa_fw_dir_at(3u, false) == NULL);
	CHECK(vayu_f46_13_ipa_fw_wait_ms(false, false, 0u) == 0u);
	CHECK(vayu_f46_13_ipa_fw_wait_ms(false, true, 9000u) == 0u);
	CHECK(vayu_f46_13_ipa_qmi_smp2p_wait_ms(false) == 5000u);

	/* Opt-in f46=true: 5 dirs, 5000 ms default wait (clamped <= 30000), 15000 ms SMP2P wait */
	CHECK(vayu_f46_13_ipa_fw_dir_count(true) == 5u);
	CHECK(strcmp(vayu_f46_13_ipa_fw_dir_at(3u, true), "/private/var/hakios/fw") == 0);
	CHECK(strcmp(vayu_f46_13_ipa_fw_dir_at(4u, true), "/private/bootstrap/share/fw") == 0);
	CHECK(vayu_f46_13_ipa_fw_dir_at(5u, true) == NULL);
	CHECK(vayu_f46_13_ipa_fw_wait_ms(true, false, 0u) == 5000u);
	CHECK(vayu_f46_13_ipa_fw_wait_ms(true, true, 0u) == 0u);
	CHECK(vayu_f46_13_ipa_fw_wait_ms(true, true, 12000u) == 12000u);
	CHECK(vayu_f46_13_ipa_fw_wait_ms(true, true, 99999u) == 30000u);
	CHECK(vayu_f46_13_ipa_qmi_smp2p_wait_ms(true) == 15000u);
}

static void
test_venus_say_dedup_policy(void)
{
	/* Legacy default (dedup=false, not leaving): BOTH loader_log_putc + printf */
	CHECK(vayu_f46_13_venus_log_sink_pick(false, false) == VAYU_VENUS_LOG_LEGACY_BOTH);

	/* Opt-in dedup (dedup=true, not leaving): printf ONLY (sweet_log_append handles loader_log once) */
	CHECK(vayu_f46_13_venus_log_sink_pick(false, true) == VAYU_VENUS_LOG_PRINTF_ONLY);

	/* Loader-return quiesce path (g_leaving=true): loader_log_line ONLY regardless of dedup */
	CHECK(vayu_f46_13_venus_log_sink_pick(true, false) == VAYU_VENUS_LOG_LOADER_ONLY);
	CHECK(vayu_f46_13_venus_log_sink_pick(true, true)  == VAYU_VENUS_LOG_LOADER_ONLY);
}

int
main(void)
{
	test_shader_cache_key_divergence();
	test_i27_metal_cmdline_audit();
	test_pac_zero_gate();
	test_en2_isolate_policy();
	test_ipa_fw_and_qmi_policy();
	test_venus_say_dedup_policy();

	printf("test_f46_13: checks=%d fails=%d\n", g_checks, g_fails);
	return g_fails == 0 ? 0 : 1;
}

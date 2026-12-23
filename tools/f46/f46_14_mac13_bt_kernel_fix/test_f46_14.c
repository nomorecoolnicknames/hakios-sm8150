/*
 * test_f46_14.c -- Host C11 unit test suite for F46-14 (ASan + UBSan, GCC & Clang)
 *
 * Build & run:
 *   gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g -fsanitize=address,undefined \
 *       -I. test_f46_14.c -o test_f46_14_gcc && ./test_f46_14_gcc
 *   clang -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g -fsanitize=address,undefined \
 *       -I. test_f46_14.c -o test_f46_14_clang && setarch $(uname -m) -R ./test_f46_14_clang
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_mac13_f46_14_logic.h"

static unsigned g_checks = 0U;
static unsigned g_fails = 0U;

#define CHECK(expr) do { \
	g_checks++; \
	if (!(expr)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
		g_fails++; \
	} \
} while (0)

static void
test_bt_kc_lazy_ui_and_transport(void)
{
	/* Constructor MUST NEVER call SecKeychainSetUserInteractionAllowed */
	CHECK(!vayu_f46_14_bt_kc_should_disable_ui(true, false));
	CHECK(!vayu_f46_14_bt_kc_should_disable_ui(true, true));
	/* First post-main SecItem* call runs it once */
	CHECK(vayu_f46_14_bt_kc_should_disable_ui(false, false));
	/* Subsequent SecItem* calls skip it (dispatch_once semantics) */
	CHECK(!vayu_f46_14_bt_kc_should_disable_ui(false, true));

	/* BT_HCI_TRANSPORT rewrite logic */
	CHECK(vayu_f46_14_bt_transport_needs_rewrite(NULL));
	CHECK(vayu_f46_14_bt_transport_needs_rewrite(""));
	CHECK(vayu_f46_14_bt_transport_needs_rewrite("H4:POSIX:com.vayu.bt.uart,115200"));
	CHECK(vayu_f46_14_bt_transport_needs_rewrite("PCIE:0"));
	CHECK(!vayu_f46_14_bt_transport_needs_rewrite("H4:POSIX:/dev/cu.bluetooth,115200"));

	/* Fallback OSStatus classification */
	CHECK(!vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_OK));
	CHECK(!vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_ITEM_NOT_FOUND));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_IO));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_PARAM));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_USER_CANCELED));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_NOT_AVAILABLE));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_AUTH_FAILED));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_NO_SUCH_KEYCHAIN));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_INVALID_KEYCHAIN));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_NO_DEFAULT_KEYCHAIN));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_INTERACTION_NOT_ALW));
	CHECK(vayu_f46_14_bt_kc_is_fallback_error(VAYU_F46_14_KC_ERR_MISSING_ENTITLEMENT));
	CHECK(!vayu_f46_14_bt_kc_is_fallback_error(-25299)); /* errSecDuplicateItem */

	/* Control & match-ignored keys */
	CHECK(vayu_f46_14_bt_kc_key_is_control(NULL));
	CHECK(vayu_f46_14_bt_kc_key_is_control(""));
	CHECK(vayu_f46_14_bt_kc_key_is_control("r_Data"));
	CHECK(vayu_f46_14_bt_kc_key_is_control("m_Limit"));
	CHECK(vayu_f46_14_bt_kc_key_is_control("u_AuthUI"));
	CHECK(vayu_f46_14_bt_kc_key_is_control("nleg"));
	CHECK(vayu_f46_14_bt_kc_key_is_control("accc"));
	CHECK(!vayu_f46_14_bt_kc_key_is_control("svce"));
	CHECK(!vayu_f46_14_bt_kc_key_is_control("acct"));
	CHECK(vayu_f46_14_bt_kc_key_ignored_for_match("v_Data"));
	CHECK(vayu_f46_14_bt_kc_key_ignored_for_match("agrp"));
	CHECK(vayu_f46_14_bt_kc_key_ignored_for_match("pdmn"));
	CHECK(!vayu_f46_14_bt_kc_key_ignored_for_match("svce"));
}

static void
test_bt_kc_macho_audit(void)
{
	/* Good f46 Mach-O layout (matches native macbuild clang/ld64 output) */
	struct vayu_f46_14_macho_audit good = {
		.is_arm64 = true,
		.is_dylib = true,
		.has_chained_fixups = true,
		.has_exports_trie = true,
		.has_legacy_dyld_info = false,
		.has_la_symbol_ptr = false,
		.has_init_offsets = true,
		.has_code_signature = true,
		.ctor_calls_sec_kc_ui = false,
		.cs_page_size = 4096U,
		.file_size = 58768U,
		.minos_major = 13U,
		.minos_minor = 0U,
	};
	CHECK(vayu_f46_14_macho_audit_ok(&good));
	CHECK(!vayu_f46_14_macho_audit_ok(NULL));

	/* Broken f45 Linux xnu-clang/ld64.lld layout MUST FAIL */
	struct vayu_f46_14_macho_audit bad_f45 = {
		.is_arm64 = true,
		.is_dylib = true,
		.has_chained_fixups = false,
		.has_exports_trie = false,
		.has_legacy_dyld_info = true,
		.has_la_symbol_ptr = true,
		.has_init_offsets = false,
		.has_code_signature = true,
		.ctor_calls_sec_kc_ui = true,
		.cs_page_size = 4096U,
		.file_size = 58975U,
		.minos_major = 13U,
		.minos_minor = 4U,
	};
	CHECK(!vayu_f46_14_macho_audit_ok(&bad_f45));

	/* Single-defect rejections */
	struct vayu_f46_14_macho_audit m = good;
	m.ctor_calls_sec_kc_ui = true;
	CHECK(!vayu_f46_14_macho_audit_ok(&m));

	m = good;
	m.cs_page_size = 16384U; /* 16 KiB codesign breaks 4 KiB XNU */
	CHECK(!vayu_f46_14_macho_audit_ok(&m));

	m = good;
	m.file_size = 58975U; /* non-16-byte aligned */
	CHECK(!vayu_f46_14_macho_audit_ok(&m));

	m = good;
	m.has_legacy_dyld_info = true;
	CHECK(!vayu_f46_14_macho_audit_ok(&m));

	m = good;
	m.has_la_symbol_ptr = true;
	CHECK(!vayu_f46_14_macho_audit_ok(&m));

	m = good;
	m.minos_major = 14U;
	CHECK(!vayu_f46_14_macho_audit_ok(&m));
}

static void
test_symbolset_bcm2837_fix(void)
{
	CHECK(vayu_f46_14_symbolset_use_sect("BCM2837"));
	CHECK(!vayu_f46_14_symbolset_use_sect("T6000"));
	CHECK(!vayu_f46_14_symbolset_use_sect("T8101"));
	CHECK(!vayu_f46_14_symbolset_use_sect("T8103"));
	CHECK(!vayu_f46_14_symbolset_use_sect("VMAPPLE"));
	CHECK(!vayu_f46_14_symbolset_use_sect(""));
	CHECK(!vayu_f46_14_symbolset_use_sect(NULL));

	CHECK(vayu_f46_14_streq(
	    vayu_f46_14_check_exports_output_path("BCM2837"),
	    "$(TARGET)/check_all_exports.tmp"));
	CHECK(vayu_f46_14_streq(
	    vayu_f46_14_check_exports_output_path("T8103"),
	    "/dev/null"));

	/* BCM2837 (-sect => require_imports=false): missing uncompiled symbols OK, duplicates STILL FAIL */
	CHECK(!vayu_f46_14_kextsymbol_should_fail(false, 131U, 0U));
	CHECK(vayu_f46_14_kextsymbol_should_fail(false, 0U, 1U));
	CHECK(vayu_f46_14_kextsymbol_should_fail(false, 131U, 2U));

	/* Non-BCM2837 (require_imports=true): missing symbols FAIL */
	CHECK(vayu_f46_14_kextsymbol_should_fail(true, 1U, 0U));
	CHECK(!vayu_f46_14_kextsymbol_should_fail(true, 0U, 0U));
	CHECK(vayu_f46_14_kextsymbol_should_fail(true, 0U, 1U));
}

static void
test_en2_isolate(void)
{
	/* Default 0 keeps legacy default route via 10.11.0.1 */
	CHECK(vayu_f46_14_en2_install_default_route(0U));
	/* Opt-in 1 (or any non-zero) suppresses en2 default route */
	CHECK(!vayu_f46_14_en2_install_default_route(1U));
	CHECK(!vayu_f46_14_en2_install_default_route(2U));
	/* Gateway computation: 10.11.0.2 -> 10.11.0.1 */
	CHECK(vayu_f46_14_en2_gateway_ipv4(0x0a0b0002U) == 0x0a0b0001U);
	CHECK(vayu_f46_14_en2_gateway_ipv4(0x0a0b00feU) == 0x0a0b0001U);
}

static void
test_chg_sdp_cap(void)
{
	/* Default sdp_cap=false NEVER caps any APSD code */
	for (uint32_t apsd = 0U; apsd <= 0xFFU; apsd++) {
		CHECK(!vayu_f46_14_chg_is_sdp_capped(false, (uint8_t)apsd));
	}

	/* Opt-in sdp_cap=true: caps PC USB 2.0 SDP (0x01) and unsettled (0x00) */
	CHECK(vayu_f46_14_chg_is_sdp_capped(true, 0x00U));
	CHECK(vayu_f46_14_chg_is_sdp_capped(true, 0x01U));
	/* Float (0x10) alone has neither SDP nor high-power, not capped unless bit 0 set */
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x10U));
	CHECK(vayu_f46_14_chg_is_sdp_capped(true, 0x11U)); /* SDP + float -> capped */

	/* High-power adapters (CDP 0x04, DCP 0x08, QC2 0x20, QC3 0x40) NEVER capped */
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x04U));
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x08U));
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x20U));
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x40U));
	/* Even if SDP bit 0 is sticky alongside a high-power bit, high-power wins */
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x05U));
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x09U));
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x21U));
	CHECK(!vayu_f46_14_chg_is_sdp_capped(true, 0x41U));

	/* Clamp / 50 mA step rounding */
	CHECK(vayu_f46_14_chg_clamp_ma(0U) == 900U);
	CHECK(vayu_f46_14_chg_clamp_ma(50U) == 100U);
	CHECK(vayu_f46_14_chg_clamp_ma(100U) == 100U);
	CHECK(vayu_f46_14_chg_clamp_ma(500U) == 500U);
	CHECK(vayu_f46_14_chg_clamp_ma(900U) == 900U);
	CHECK(vayu_f46_14_chg_clamp_ma(925U) == 950U);
	CHECK(vayu_f46_14_chg_clamp_ma(1500U) == 1500U);
	CHECK(vayu_f46_14_chg_clamp_ma(3000U) == 1500U);
}

static void
test_cpufreq_parse_order_and_screen_off(void)
{
	/* Previously mac-f12 logged 0 ms when boost_ms=1200 & boost_fix=1! */
	struct vayu_f46_14_cpufreq_init_out cfg =
	    vayu_f46_14_cpufreq_init_resolve(1200U, 1U, 0U, 5000U);
	CHECK(cfg.touch_boost_ms == 1200U);
	CHECK(cfg.boost_fix_enabled);
	CHECK(cfg.logged_boost_fix_ms == 1200U);
	CHECK(!cfg.screen_off_enabled);
	CHECK(cfg.screen_off_ms == 5000U);

	/* Default 300 ms with boost_fix=1 */
	cfg = vayu_f46_14_cpufreq_init_resolve(300U, 1U, 1U, 5000U);
	CHECK(cfg.touch_boost_ms == 300U);
	CHECK(cfg.logged_boost_fix_ms == 300U);
	CHECK(cfg.screen_off_enabled);

	/* Clamps: boost_ms <= 5000, screen_off_ms <= 600000 */
	cfg = vayu_f46_14_cpufreq_init_resolve(9999U, 1U, 1U, 999999U);
	CHECK(cfg.touch_boost_ms == 5000U);
	CHECK(cfg.logged_boost_fix_ms == 5000U);
	CHECK(cfg.screen_off_ms == 600000U);

	/* boost_fix=0 */
	cfg = vayu_f46_14_cpufreq_init_resolve(350U, 0U, 0U, 5000U);
	CHECK(cfg.touch_boost_ms == 350U);
	CHECK(!cfg.boost_fix_enabled);
	CHECK(cfg.logged_boost_fix_ms == 0U);

	/* screen_off hold transitions (opt-in default 0) */
	const uint64_t t0 = 10000000000ULL;
	CHECK(!vayu_f46_14_cpufreq_screen_hold_active(false, true, t0 + 10000000000ULL, t0, 5000U));
	CHECK(!vayu_f46_14_cpufreq_screen_hold_active(true, false, t0 + 10000000000ULL, t0, 5000U));
	CHECK(!vayu_f46_14_cpufreq_screen_hold_active(true, true, t0 + 4999999999ULL, t0, 5000U));
	CHECK(vayu_f46_14_cpufreq_screen_hold_active(true, true, t0 + 5000000000ULL, t0, 5000U));
	CHECK(!vayu_f46_14_cpufreq_screen_hold_active(true, true, t0 - 1ULL, t0, 5000U));
}

static void
test_desktoppicture_and_launchpad_ownership(void)
{
	/* Existing root:wheel dir under user home (501:20) MUST trigger repair */
	CHECK(vayu_f46_14_owner_needs_repair(true, 0U, 0U, 501U, 20U));
	CHECK(vayu_f46_14_owner_needs_repair(true, 501U, 0U, 501U, 20U));
	CHECK(vayu_f46_14_owner_needs_repair(true, 0U, 20U, 501U, 20U));
	/* Already correctly owned -> no repair needed */
	CHECK(!vayu_f46_14_owner_needs_repair(true, 501U, 20U, 501U, 20U));
	/* System dir (set_owner=false) -> never touched */
	CHECK(!vayu_f46_14_owner_needs_repair(false, 0U, 0U, 501U, 20U));

	/* Dock DB & SQLite sidecar names */
	CHECK(vayu_f46_14_is_dock_db_filename("desktoppicture.db"));
	CHECK(vayu_f46_14_is_dock_db_filename("desktoppicture.db-wal"));
	CHECK(vayu_f46_14_is_dock_db_filename("desktoppicture.db-shm"));
	CHECK(vayu_f46_14_is_dock_db_filename("desktoppicture.db-journal"));
	CHECK(!vayu_f46_14_is_dock_db_filename("other.db"));
	CHECK(!vayu_f46_14_is_dock_db_filename(NULL));

	/* Launchpad DB & SQLite sidecar names */
	CHECK(vayu_f46_14_is_launchpad_db_filename("db"));
	CHECK(vayu_f46_14_is_launchpad_db_filename("db-wal"));
	CHECK(vayu_f46_14_is_launchpad_db_filename("db-shm"));
	CHECK(vayu_f46_14_is_launchpad_db_filename("db-journal"));
	CHECK(!vayu_f46_14_is_launchpad_db_filename("db2"));
	CHECK(!vayu_f46_14_is_launchpad_db_filename(NULL));

	/* Desktop user UID guard & /var/folders bucket validation */
	CHECK(!vayu_f46_14_is_desktop_user_uid(0U));
	CHECK(!vayu_f46_14_is_desktop_user_uid(262U));
	CHECK(!vayu_f46_14_is_desktop_user_uid(499U));
	CHECK(vayu_f46_14_is_desktop_user_uid(500U));
	CHECK(vayu_f46_14_is_desktop_user_uid(501U));
	CHECK(!vayu_f46_14_is_desktop_user_uid(65534U));

	CHECK(vayu_f46_14_valid_var_folder_bucket("wp"));
	CHECK(vayu_f46_14_valid_var_folder_bucket("a1"));
	CHECK(vayu_f46_14_valid_var_folder_bucket("x"));
	CHECK(!vayu_f46_14_valid_var_folder_bucket("zz"));
	CHECK(!vayu_f46_14_valid_var_folder_bucket("."));
	CHECK(!vayu_f46_14_valid_var_folder_bucket(".."));
	CHECK(!vayu_f46_14_valid_var_folder_bucket("abc"));
	CHECK(!vayu_f46_14_valid_var_folder_bucket("WP"));
	CHECK(!vayu_f46_14_valid_var_folder_bucket(""));
	CHECK(!vayu_f46_14_valid_var_folder_bucket(NULL));
}

int
main(void)
{
	test_bt_kc_lazy_ui_and_transport();
	test_bt_kc_macho_audit();
	test_symbolset_bcm2837_fix();
	test_en2_isolate();
	test_chg_sdp_cap();
	test_cpufreq_parse_order_and_screen_off();
	test_desktoppicture_and_launchpad_ownership();

	printf("test_f46_14: %u checks, %u fails\n", g_checks, g_fails);
	return (g_fails == 0U) ? 0 : 1;
}

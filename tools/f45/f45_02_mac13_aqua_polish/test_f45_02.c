/*
 * test_f45_02.c -- Host ASan+UBSan unit test suite for Task F45-02
 *
 * Tests all 3 macOS 13.4 Ventura Aqua Desktop polish logic components in
 * vayu_mac13_polish_f45_logic.h under strict -std=c11 -Wall -Wextra -Werror
 * (and C++17 header compatibility).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_mac13_polish_f45_logic.h"

static unsigned g_pass = 0;
static unsigned g_fail = 0;

#define CHECK(cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

static void
test_bug1_wallpaper_metal_t5_t6(void)
{
	/* Legacy mac13-f44b metal_cc=7 (0x07) lacks T5 bits -> black wallpaper */
	CHECK(!vayu_f45_metal_cc_wallpaper_ready(0x00u));
	CHECK(!vayu_f45_metal_cc_wallpaper_ready(0x07u));
	CHECK(!vayu_f45_metal_cc_wallpaper_ready(VAYU_F45_METAL_CC_FULL_FC | VAYU_F45_METAL_CC_RESOURCE_CONSTANTS));
	CHECK(vayu_f45_metal_cc_wallpaper_ready(VAYU_F45_METAL_CC_WALLPAPER_MIN));
	CHECK(vayu_f45_metal_cc_wallpaper_ready(0xFCu));
	CHECK(vayu_f45_metal_cc_wallpaper_ready(VAYU_F45_METAL_CC_VENTURA_FULL));

	/* VTMTSComputeFunction declares 202 function constants */
	CHECK(vayu_f45_fc_capacity(0x07u, 202u, false) == 64u);
	CHECK(vayu_f45_fc_capacity(0x07u, 202u, true) == 64u);
	CHECK(vayu_f45_fc_capacity(VAYU_F45_METAL_CC_VENTURA_FULL, 202u, false) == 202u);
	CHECK(vayu_f45_fc_capacity(VAYU_F45_METAL_CC_VENTURA_FULL, 202u, true) == 1024u);
	CHECK(vayu_f45_fc_capacity(VAYU_F45_METAL_CC_VENTURA_FULL, 1500u, false) == 1024u);
	CHECK(vayu_f45_fc_capacity(VAYU_F45_METAL_CC_VENTURA_FULL, 0u, false) == 0u);

	/* Sorted function constant index validation for 202 VTMTS constants */
	uint32_t vtmts_idx[202];
	for (uint32_t i = 0; i < 202u; i++) {
		vtmts_idx[i] = i;
	}
	CHECK(vayu_f45_fc_validate_sorted(vtmts_idx, 202u, 1024u));
	CHECK(!vayu_f45_fc_validate_sorted(vtmts_idx, 202u, 64u)); /* legacy 64 cap fails */
	CHECK(vayu_f45_fc_validate_sorted(NULL, 0u, 64u));
	CHECK(!vayu_f45_fc_validate_sorted(NULL, 1u, 64u));

	/* Duplicate and out-of-order rejection */
	uint32_t dup_idx[4] = { 0u, 5u, 5u, 9u };
	uint32_t unsort_idx[4] = { 0u, 7u, 6u, 9u };
	CHECK(!vayu_f45_fc_validate_sorted(dup_idx, 4u, 1024u));
	CHECK(!vayu_f45_fc_validate_sorted(unsort_idx, 4u, 1024u));

	/* T6 compute wave128 eligibility */
	CHECK(!vayu_f45_compute_double_eligible(0x07u, true, false, false, false));
	CHECK(vayu_f45_compute_double_eligible(VAYU_F45_METAL_CC_VENTURA_FULL, true, false, false, false));
	CHECK(!vayu_f45_compute_double_eligible(VAYU_F45_METAL_CC_VENTURA_FULL, false, false, false, false));
	CHECK(!vayu_f45_compute_double_eligible(VAYU_F45_METAL_CC_VENTURA_FULL, true, true, false, false));
	CHECK(!vayu_f45_compute_double_eligible(VAYU_F45_METAL_CC_VENTURA_FULL, true, false, true, false));
	CHECK(!vayu_f45_compute_double_eligible(VAYU_F45_METAL_CC_VENTURA_FULL, true, false, false, true));
}

static void
test_bug2_keychain_bootstrap_and_shim(void)
{
	/* Whole-token boot-arg parsing (default 0) */
	CHECK(vayu_f45_parse_syskc_init(NULL) == 0u);
	CHECK(vayu_f45_parse_syskc_init("") == 0u);
	CHECK(vayu_f45_parse_syskc_init("serial=3 macos_bt_kc=1") == 0u);
	CHECK(vayu_f45_parse_syskc_init("xmacos_syskc_init=1") == 0u);
	CHECK(vayu_f45_parse_syskc_init("macos_syskc_init=0") == 0u);
	CHECK(vayu_f45_parse_syskc_init("macos_syskc_init=1") == 1u);
	CHECK(vayu_f45_parse_syskc_init("foo=1 macos_syskc_init=0x1 bar=2") == 1u);
	CHECK(vayu_f45_parse_syskc_init("macos_syskc_init=1 macos_syskc_init=0") == 0u);
	CHECK(vayu_f45_parse_syskc_init("macos_syskc_init=abc") == 0u);

	/* Native System.keychain creation gating */
	CHECK(!vayu_f45_should_create_system_keychain(0u, false, 0));
	CHECK(vayu_f45_should_create_system_keychain(1u, false, 0));
	CHECK(vayu_f45_should_create_system_keychain(1u, true, 0));
	CHECK(vayu_f45_should_create_system_keychain(1u, true, -1));
	CHECK(!vayu_f45_should_create_system_keychain(1u, true, 24576));

	/* Expanded libbt_mac_kc fallback error classifier */
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_PARAM));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_NOT_AVAILABLE));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_MISSING_ENT));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_NO_SUCH_KEYCHAIN));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_INVALID_KEYCHAIN));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_NO_DEFAULT_KC));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_INTERACTION_DENIED));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_AUTH_FAILED));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_USER_CANCELED));
	CHECK(vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_IO));

	/* Must NOT classify success, not-found, or duplicate as fallback errors */
	CHECK(!vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_SUCCESS));
	CHECK(!vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_ITEM_NOT_FOUND));
	CHECK(!vayu_f45_kc_is_fallback_error(VAYU_F45_SEC_ERR_DUPLICATE_ITEM));
}

static void
test_bug3_bt_heartbeat_and_dataqueue(void)
{
	/* Timing clamping */
	CHECK(vayu_f45_bt_hb_clamp_init_ms(0u) == 1000u);
	CHECK(vayu_f45_bt_hb_clamp_init_ms(10u) == 100u);
	CHECK(vayu_f45_bt_hb_clamp_init_ms(2500u) == 2500u);
	CHECK(vayu_f45_bt_hb_clamp_init_ms(99999u) == 15000u);

	CHECK(vayu_f45_bt_hb_clamp_period_ms(0u) == 10000u);
	CHECK(vayu_f45_bt_hb_clamp_period_ms(100u) == 1000u);
	CHECK(vayu_f45_bt_hb_clamp_period_ms(15000u) == 15000u);
	CHECK(vayu_f45_bt_hb_clamp_period_ms(99999u) == 30000u);

	/* Wire format checks (specifically verifying fixed mode 3 OSNotificationHeader64!) */
	vayu_f45_bt_hb_wire_t w;
	vayu_f45_bt_hb_format_wire(VAYU_F45_BT_HB_MODE_DQ_NOTIFY, 0x1122334455667788ull, &w);
	CHECK(!w.uses_os_notify_header && !w.enqueues_dq_entry);
	CHECK(w.msgh_id == 0u && w.msg_size == 24u);

	vayu_f45_bt_hb_format_wire(VAYU_F45_BT_HB_MODE_BLUT_ID, 0x1122334455667788ull, &w);
	CHECK(!w.uses_os_notify_header && w.msgh_id == VAYU_F45_BT_NOTIFY_TYPE_BLUT && w.msg_size == 24u);

	vayu_f45_bt_hb_format_wire(VAYU_F45_BT_HB_MODE_OS_NOTIFY, 0xdeadbeefcafebabeull, &w);
	CHECK(w.uses_os_notify_header);
	CHECK(w.msgh_id == VAYU_F45_OS_NOTIFICATION_MSG_ID);
	CHECK(w.notify_type == VAYU_F45_IOSERVICE_MSG_TYPE);
	CHECK(w.ref_func == 0u); /* reference[1] MUST NOT be refCon */
	CHECK(w.ref_con == 0xdeadbeefcafebabeull); /* reference[2] = refCon */

	vayu_f45_bt_hb_format_wire(VAYU_F45_BT_HB_MODE_DQ_ENQUEUE, 0u, &w);
	CHECK(!w.uses_os_notify_header && w.enqueues_dq_entry && w.msgh_id == 0u);

	/* IODataQueueMemory init + ring enqueue + wrap + full safety */
	uint8_t *dq_buf = (uint8_t *)calloc(1u, VAYU_F45_BT_SHMEM_SIZE);
	CHECK(dq_buf != NULL);
	CHECK(!vayu_f45_bt_dq_init(NULL, VAYU_F45_BT_SHMEM_SIZE));
	CHECK(!vayu_f45_bt_dq_init(dq_buf, 32u));
	CHECK(vayu_f45_bt_dq_init(dq_buf, VAYU_F45_BT_SHMEM_SIZE));

	vayu_f45_dq_header_t hdr;
	memcpy(&hdr, dq_buf, sizeof(hdr));
	CHECK(hdr.queueSize == VAYU_F45_BT_SHMEM_SIZE - VAYU_F45_DQ_OVERHEAD);
	CHECK(hdr.head == 0u && hdr.tail == 0u);

	uint32_t seq1 = 1u, seq2 = 2u;
	CHECK(vayu_f45_bt_dq_enqueue(dq_buf, VAYU_F45_BT_SHMEM_SIZE, &seq1, sizeof(seq1)));
	CHECK(vayu_f45_bt_dq_enqueue(dq_buf, VAYU_F45_BT_SHMEM_SIZE, &seq2, sizeof(seq2)));
	memcpy(&hdr, dq_buf, sizeof(hdr));
	CHECK(hdr.tail == 16u); /* 2 * (4 header + 4 data) */

	/* Small ring wrap-around & full test */
	uint8_t small_ring[64]; /* 64 - 40 = 24 bytes queueSize */
	CHECK(vayu_f45_bt_dq_init(small_ring, sizeof(small_ring)));
	memcpy(&hdr, small_ring, sizeof(hdr));
	CHECK(hdr.queueSize == 24u);
	CHECK(vayu_f45_bt_dq_enqueue(small_ring, sizeof(small_ring), &seq1, sizeof(seq1))); /* tail=8 */
	CHECK(vayu_f45_bt_dq_enqueue(small_ring, sizeof(small_ring), &seq2, sizeof(seq2))); /* tail=16 */
	/* Third 8-byte entry would hit tail==24==queueSize with head==0 -> refused */
	CHECK(!vayu_f45_bt_dq_enqueue(small_ring, sizeof(small_ring), &seq2, sizeof(seq2)));
	/* Advance consumer head to 16 -> wrap-around succeeds and writes sentinel at old tail */
	hdr.head = 16u;
	hdr.tail = 20u; /* simulate 4 bytes remaining at end -> forces wrap */
	memcpy(small_ring, &hdr, sizeof(hdr));
	uint32_t seq3 = 3u;
	CHECK(vayu_f45_bt_dq_enqueue(small_ring, sizeof(small_ring), &seq3, sizeof(seq3)));
	memcpy(&hdr, small_ring, sizeof(hdr));
	CHECK(hdr.tail == 8u);
	/* Next entry: tail=8, head=16, head-tail=8 <= entry_size(8) -> refused cleanly */
	CHECK(!vayu_f45_bt_dq_enqueue(small_ring, sizeof(small_ring), &seq3, sizeof(seq3)));
	free(dq_buf);

	/* thread_call generation-guarded heartbeat state machine */
	vayu_f45_bt_hb_state_t st;
	uint32_t gen1 = 0u, gen2 = 0u;

	/* Mode 0 (default off): never arms or sends */
	vayu_f45_bt_hb_init(&st, VAYU_F45_BT_HB_MODE_OFF, 0u, 0u);
	vayu_f45_bt_hb_register_port(&st, 0x1001u, VAYU_F45_BT_NOTIFY_TYPE_BLUT, 0x99u, &gen1);
	CHECK(!st.timer_armed);
	CHECK(!vayu_f45_bt_hb_tick(&st, gen1, 0u, NULL));
	vayu_f45_bt_hb_teardown(&st);
	CHECK(st.ports_retained == 1u && st.ports_released == 1u);

	/* Mode 1 (recommended): fires at +1000ms then every +10000ms (12 ticks in 120s) */
	vayu_f45_bt_hb_init(&st, VAYU_F45_BT_HB_MODE_DQ_NOTIFY, 0u, 0u);
	vayu_f45_bt_hb_register_port(&st, 0x2001u, VAYU_F45_BT_NOTIFY_TYPE_BLUT, 0xabcdu, &gen1);
	CHECK(st.timer_armed && st.next_delay_ms == 1000u);
	CHECK(vayu_f45_bt_hb_tick(&st, gen1, 0u, &w));
	CHECK(st.sent == 1u && st.timer_armed && st.next_delay_ms == 10000u && w.msgh_id == 0u);
	/* MACH_SEND_TIMED_OUT (queue full) still counts and rearms */
	CHECK(vayu_f45_bt_hb_tick(&st, gen1, 0x10000004u, &w));
	CHECK(st.sent == 2u && st.timer_armed && st.consec_errs == 0u);

	/* Port replacement increments generation and releases old port 1:1 */
	vayu_f45_bt_hb_register_port(&st, 0x2002u, VAYU_F45_BT_NOTIFY_TYPE_BLUT, 0xef01u, &gen2);
	CHECK(gen2 != gen1 && st.ports_retained == 2u && st.ports_released == 1u);
	CHECK(st.next_delay_ms == 1000u);
	/* Stale callback from gen1 is rejected cleanly */
	CHECK(!vayu_f45_bt_hb_tick(&st, gen1, 0u, NULL));
	CHECK(st.sent == 2u);
	/* Valid gen2 callback succeeds */
	CHECK(vayu_f45_bt_hb_tick(&st, gen2, 0u, &w));
	CHECK(st.sent == 3u);

	/* MACH_SEND_INVALID_DEST disarms immediately */
	CHECK(vayu_f45_bt_hb_tick(&st, gen2, 0x10000003u, &w));
	CHECK(!st.timer_armed);
	CHECK(!vayu_f45_bt_hb_tick(&st, gen2, 0u, NULL));

	/* Consecutive transient errors stop after 8 */
	vayu_f45_bt_hb_register_port(&st, 0x2003u, VAYU_F45_BT_NOTIFY_TYPE_BLUT, 0x0u, &gen2);
	for (unsigned e = 0; e < 7u; e++) {
		CHECK(vayu_f45_bt_hb_tick(&st, gen2, 0x10000009u, NULL));
		CHECK(st.timer_armed);
	}
	CHECK(vayu_f45_bt_hb_tick(&st, gen2, 0x10000009u, NULL));
	CHECK(!st.timer_armed);

	/* Teardown balances every retained port and blocks future ticks */
	vayu_f45_bt_hb_teardown(&st);
	CHECK(st.ports_retained == st.ports_released);
	CHECK(!vayu_f45_bt_hb_tick(&st, gen2, 0u, NULL));

	/* Tick log cadence: #1..#4 and every 16th tick */
	CHECK(!vayu_f45_bt_hb_should_log_tick(0u));
	CHECK(vayu_f45_bt_hb_should_log_tick(1u));
	CHECK(vayu_f45_bt_hb_should_log_tick(4u));
	CHECK(!vayu_f45_bt_hb_should_log_tick(5u));
	CHECK(vayu_f45_bt_hb_should_log_tick(16u));
	CHECK(!vayu_f45_bt_hb_should_log_tick(17u));
	CHECK(vayu_f45_bt_hb_should_log_tick(32u));
}

int
main(void)
{
	test_bug1_wallpaper_metal_t5_t6();
	test_bug2_keychain_bootstrap_and_shim();
	test_bug3_bt_heartbeat_and_dataqueue();
	printf("test_f45_02: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

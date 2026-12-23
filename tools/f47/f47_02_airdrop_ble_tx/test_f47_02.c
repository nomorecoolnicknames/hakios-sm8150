/*
 * test_f47_02.c -- Host C11 ASan+UBSan unit test suite for Track F47-02 BLE Continuity TX Bridge.
 *
 * Reproduces exact real bluetoothd command sequences captured in i16_f46_airdrop_live2_5140.log
 * and verifies all 0xfd48..0xfd4e multi-instance, Core 5.x ordering, H4 RX boundary filtering,
 * and macOS tty leinit interactions. Zero real MACs or Apple ID hashes used (dummy test bytes).
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_bt_airdrop_f47_logic.h"

static uint32_t g_tests_passed = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

struct parsed_cmd {
	uint16_t opcode;
	uint8_t  plen;
	uint8_t  params[64];
};

static size_t
parse_hci_stream(const uint8_t *buf, uint32_t len, struct parsed_cmd *out, size_t max_cmds)
{
	size_t n = 0;
	uint32_t off = 0;

	while (off < len) {
		CHECK(off + 4U <= len);
		CHECK(buf[off] == VAYU_F47_H4_CMD);
		uint16_t op = (uint16_t)((uint16_t)buf[off + 1] | ((uint16_t)buf[off + 2] << 8));
		uint8_t plen = buf[off + 3];
		CHECK(off + 4U + (uint32_t)plen <= len);
		CHECK(n < max_cmds);
		out[n].opcode = op;
		out[n].plen = plen;
		CHECK(plen <= sizeof(out[n].params));
		if (plen != 0U) {
			memcpy(out[n].params, buf + off + 4U, plen);
		}
		n++;
		off += 4U + (uint32_t)plen;
	}
	return n;
}

static void
make_fd48(uint8_t out[11], uint8_t addr_type, const uint8_t addr[6])
{
	out[0] = 0x01; out[1] = 0x48; out[2] = 0xfd; out[3] = 0x07;
	out[4] = addr_type;
	memcpy(out + 5, addr, 6);
}

static void
make_fd49(uint8_t out[5], uint8_t inst)
{
	out[0] = 0x01; out[1] = 0x49; out[2] = 0xfd; out[3] = 0x01; out[4] = inst;
}

static void
make_fd4a(uint8_t out[12], uint8_t inst, uint16_t imin, uint16_t imax,
    uint8_t atype, uint8_t chmap, uint8_t fp)
{
	out[0] = 0x01; out[1] = 0x4a; out[2] = 0xfd; out[3] = 0x08;
	out[4] = inst;
	out[5] = (uint8_t)(imin & 0xffU);
	out[6] = (uint8_t)(imin >> 8);
	out[7] = (uint8_t)(imax & 0xffU);
	out[8] = (uint8_t)(imax >> 8);
	out[9] = atype;
	out[10] = chmap;
	out[11] = fp;
}

static void
make_fd4b_or_c(uint8_t out[37], uint16_t op, uint8_t inst, const uint8_t *data, uint8_t dlen)
{
	memset(out, 0, 37);
	out[0] = 0x01;
	out[1] = (uint8_t)(op & 0xffU);
	out[2] = (uint8_t)(op >> 8);
	out[3] = 33;
	out[4] = inst;
	out[5] = dlen;
	if (dlen > 0 && data != NULL) {
		memcpy(out + 6, data, dlen <= 31 ? dlen : 31);
	}
}

static void
make_fd4d(uint8_t out[11], uint8_t inst, uint8_t en)
{
	memset(out, 0, 11);
	out[0] = 0x01; out[1] = 0x4d; out[2] = 0xfd; out[3] = 0x07;
	out[4] = inst;
	out[5] = en;
}

static void
make_fd4e(uint8_t out[12], uint8_t inst, uint8_t addr_type, const uint8_t addr[6])
{
	out[0] = 0x01; out[1] = 0x4e; out[2] = 0xfd; out[3] = 0x08;
	out[4] = inst;
	out[5] = addr_type;
	memcpy(out + 6, addr, 6);
}

static void
make_cc(uint8_t out[7], uint16_t op, uint8_t status)
{
	out[0] = 0x04; out[1] = 0x0e; out[2] = 0x04; out[3] = 0x01;
	out[4] = (uint8_t)(op & 0xffU);
	out[5] = (uint8_t)(op >> 8);
	out[6] = status;
}

/* Test 1: Exact live i16-f46 sequence (0xfd48 + 0xfce9/0x32 first_nz_off=50 + scan) */
static void
test_live_i16_f46_sequence(void)
{
	struct vayu_f47_bridge b;
	uint8_t out_hci[VAYU_F47_OUT_MAX];
	struct parsed_cmd cmds[16];

	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV_VERBOSE);

	/* 0x0c03 HCI_Reset */
	const uint8_t reset_cmd[] = { 0x01, 0x03, 0x0c, 0x00 };
	struct vayu_f47_tx_result r = vayu_f47_handle_tx_cmd(&b, reset_cmd, sizeof(reset_cmd), out_hci, sizeof(out_hci));
	CHECK(!r.consumed && r.hci_len == 0U);

	/* Line 10265: 0xfce9/0x01 ENA_FEATURES */
	const uint8_t fce9_01[] = { 0x01, 0xe9, 0xfc, 0x05, 0x01, 0x27, 0x10, 0x10, 0x00 };
	r = vayu_f47_handle_tx_cmd(&b, fce9_01, sizeof(fce9_01), out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.reply_nparams == 0U && r.hci_len == 0U && r.is_rx_filter_noop);

	/* Line 10274: 0xfd48 CreateMultipleAdvInstance (dummy RPA) */
	const uint8_t rpa0[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x46 };
	uint8_t fd48[11];
	make_fd48(fd48, 0x01U, rpa0);
	r = vayu_f47_handle_tx_cmd(&b, fd48, sizeof(fd48), out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_opcode == 0xfd48U && r.reply_status == 0x00U);
	CHECK(r.reply_nparams == 1U && r.reply_param0 == 0x00U && r.inst_id == 0x00U);
	size_t nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 1U && cmds[0].opcode == 0x2005U && cmds[0].plen == 6U);
	CHECK(memcmp(cmds[0].params, rpa0, 6) == 0);
	CHECK(b.pending_2005 == 1U && b.hw_rand_addr_valid);

	/* Line 10392: 0xfce9/0x32 len=54 (slot 2, 50 zeros + 2 flag bytes at off 50..51 = RX matching rule!) */
	uint8_t fce9_32[58];
	memset(fce9_32, 0, sizeof(fce9_32));
	fce9_32[0] = 0x01; fce9_32[1] = 0xe9; fce9_32[2] = 0xfc; fce9_32[3] = 54;
	fce9_32[4] = 0x32; fce9_32[5] = 0x02;
	fce9_32[6 + 50] = 0x01; fce9_32[6 + 51] = 0x04;
	r = vayu_f47_handle_tx_cmd(&b, fce9_32, sizeof(fce9_32), out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.reply_nparams == 0U);
	CHECK(r.hci_len == 0U && r.is_rx_filter_noop);
	CHECK(!b.hw_adv_on);

	/* Lines 10406..10409, 11898, 11901: 0xfce9/0x05, 0x07, 0x1e, 0x35 */
	const uint8_t fce9_05[] = { 0x01, 0xe9, 0xfc, 0x0e, 0x05, 0, 0, 0, 0, 0, 0, 0, 0x02, 0x04, 0, 0, 0, 0 };
	const uint8_t fce9_1e[] = { 0x01, 0xe9, 0xfc, 0x01, 0x1e };
	const uint8_t fce9_35[] = { 0x01, 0xe9, 0xfc, 0x02, 0x35, 0x02 };
	r = vayu_f47_handle_tx_cmd(&b, fce9_05, sizeof(fce9_05), out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.hci_len == 0U);
	r = vayu_f47_handle_tx_cmd(&b, fce9_1e, sizeof(fce9_1e), out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.hci_len == 0U);
	r = vayu_f47_handle_tx_cmd(&b, fce9_35, sizeof(fce9_35), out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.hci_len == 0U);

	/* Line 10469: host enables LE scan 0x200c(1, 1) */
	const uint8_t scan_on[] = { 0x01, 0x0c, 0x20, 0x02, 0x01, 0x01 };
	r = vayu_f47_handle_tx_cmd(&b, scan_on, sizeof(scan_on), out_hci, sizeof(out_hci));
	CHECK(!r.consumed && b.hw_scan_on && b.hw_scan_filter_dup == 1U);

	g_tests_passed++;
}

/* Test 2: Full Continuity NearbyInfo (0x10) + AirDrop (0x05) preemption + fallback */
static void
test_continuity_and_airdrop_preemption(void)
{
	struct vayu_f47_bridge b;
	uint8_t out_hci[VAYU_F47_OUT_MAX];
	struct parsed_cmd cmds[16];

	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV);

	const uint8_t rpa0[6] = { 0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0x41 };
	const uint8_t rpa1[6] = { 0x1a, 0x2b, 0x3c, 0x4d, 0x5e, 0x52 };
	uint8_t pkt[40];

	/* 1. Create inst 0 (Nearby Info 0x10) */
	make_fd48(pkt, 0x01U, rpa0);
	struct vayu_f47_tx_result r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.reply_nparams == 1U && r.reply_param0 == 0U);
	CHECK(parse_hci_stream(out_hci, r.hci_len, cmds, 16) == 1U && cmds[0].opcode == 0x2005U);

	/* 2. Set params for inst 0: ADV_NONCONN_IND with aggressive 0x0030 -> must floor to 0x00a0! */
	make_fd4a(pkt, 0, 0x0030U, 0x0060U, 0x03U, 0x07U, 0x00U);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 12, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.hci_len == 0U);

	/* 3. Set Nearby Info (0x10) payload on inst 0 (not enabled yet -> staged only) */
	const uint8_t nearby_ad[] = {
		0x02, 0x01, 0x1a,
		0x0a, 0xff, 0x4c, 0x00, 0x10, 0x05, 0x0b, 0x1c, 0x00, 0x00, 0x00
	};
	make_fd4b_or_c(pkt, 0xfd4bU, 0, nearby_ad, (uint8_t)sizeof(nearby_ad));
	r = vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.hci_len == 0U);
	CHECK(r.continuity_seen && r.continuity_type == 0x10 && r.ad_len == sizeof(nearby_ad));
	CHECK(strcmp(vayu_f47_continuity_name(r.continuity_type), "NearbyInfo") == 0);

	/* 4. Enable inst 0 -> emits 0x2006 + 0x2008 + 0x200a(1) */
	make_fd4d(pkt, 0, 1);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U);
	size_t nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 3U);
	CHECK(cmds[0].opcode == 0x2006U && cmds[0].plen == 15U);
	CHECK(vayu_f47_le16(cmds[0].params + 0) == 0x00a0U); /* Non-conn floor enforced */
	CHECK(vayu_f47_le16(cmds[0].params + 2) == 0x00a0U);
	CHECK(cmds[0].params[4] == 0x03U && cmds[0].params[5] == 0x01U);
	CHECK(cmds[1].opcode == 0x2008U && cmds[1].plen == 32U);
	CHECK(cmds[1].params[0] == sizeof(nearby_ad));
	CHECK(memcmp(cmds[1].params + 1, nearby_ad, sizeof(nearby_ad)) == 0);
	for (size_t z = 1U + sizeof(nearby_ad); z < 32U; z++) {
		CHECK(cmds[1].params[z] == 0x00U); /* Zero-padded */
	}
	CHECK(cmds[2].opcode == 0x200aU && cmds[2].plen == 1U && cmds[2].params[0] == 0x01U);
	CHECK(b.hw_adv_on && b.hw_active_inst == 0);

	/* 5. Turn LE scan ON (0x200c(1, 1)), then create inst 1 for AirDrop (0x05) */
	const uint8_t scan_on[] = { 0x01, 0x0c, 0x20, 0x02, 0x01, 0x01 };
	(void)vayu_f47_handle_tx_cmd(&b, scan_on, sizeof(scan_on), out_hci, sizeof(out_hci));
	CHECK(b.hw_scan_on);

	make_fd48(pkt, 0x01U, rpa1);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.reply_nparams == 1U && r.reply_param0 == 1U);
	CHECK(r.hci_len == 0U); /* Must NOT disturb active inst 0 until inst 1 is enabled! */

	make_fd4a(pkt, 1, 0x0020U, 0x0030U, 0x00U, 0x07U, 0x00U);
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 12, out_hci, sizeof(out_hci));

	/* Compound Apple 0x004C: Flags (3B) + Nearby Info (0x10, 4B) + AirDrop (0x05, 2+18B) = 31B */
	const uint8_t airdrop_ad[] = {
		0x02, 0x01, 0x1a,
		0x1b, 0xff, 0x4c, 0x00,
		0x10, 0x02, 0x0b, 0x1c,
		0x05, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x11, 0x22, 0x00
	};
	CHECK(sizeof(airdrop_ad) == 31U);
	make_fd4b_or_c(pkt, 0xfd4bU, 1, airdrop_ad, (uint8_t)sizeof(airdrop_ad));
	r = vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.continuity_seen && r.continuity_type == 0x05);
	CHECK(strcmp(vayu_f47_continuity_name(r.continuity_type), "AirDrop") == 0);
	CHECK(b.airdrop_tx == 1U);

	const uint8_t scan_rsp[] = { 0x05, 0x09, 'V', 'a', 'y', 'u' };
	make_fd4b_or_c(pkt, 0xfd4cU, 1, scan_rsp, (uint8_t)sizeof(scan_rsp));
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));

	/* 6. Enable inst 1 -> AirDrop preempts NearbyInfo! Must obey Core 5.x §7.8.4 & §7.8.5 order */
	make_fd4d(pkt, 1, 1);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U);
	nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 8U);
	CHECK(cmds[0].opcode == 0x200aU && cmds[0].params[0] == 0x00U); /* pause adv */
	CHECK(cmds[1].opcode == 0x200cU && cmds[1].params[0] == 0x00U); /* pause scan */
	CHECK(cmds[2].opcode == 0x2005U && memcmp(cmds[2].params, rpa1, 6) == 0); /* new RPA */
	CHECK(cmds[3].opcode == 0x200cU && cmds[3].params[0] == 0x01U && cmds[3].params[1] == 0x01U); /* resume scan */
	CHECK(cmds[4].opcode == 0x2006U && cmds[4].params[4] == 0x00U && vayu_f47_le16(cmds[4].params) == 0x0020U);
	CHECK(cmds[5].opcode == 0x2008U && cmds[5].params[0] == sizeof(airdrop_ad));
	CHECK(cmds[6].opcode == 0x2009U && cmds[6].params[0] == sizeof(scan_rsp));
	CHECK(cmds[7].opcode == 0x200aU && cmds[7].params[0] == 0x01U); /* enable adv */
	CHECK(b.hw_adv_on && b.hw_scan_on && b.hw_active_inst == 1);

	/* 7. Remove inst 1 (0xfd49) -> automatically falls back to inst 0 (NearbyInfo + rpa0)! */
	make_fd49(pkt, 1);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 5, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U);
	nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 8U);
	CHECK(cmds[0].opcode == 0x200aU && cmds[0].params[0] == 0x00U);
	CHECK(cmds[1].opcode == 0x200cU && cmds[1].params[0] == 0x00U);
	CHECK(cmds[2].opcode == 0x2005U && memcmp(cmds[2].params, rpa0, 6) == 0);
	CHECK(cmds[3].opcode == 0x200cU && cmds[3].params[0] == 0x01U);
	CHECK(cmds[4].opcode == 0x2006U && cmds[4].params[4] == 0x03U);
	CHECK(cmds[5].opcode == 0x2008U && cmds[5].params[0] == sizeof(nearby_ad));
	CHECK(cmds[6].opcode == 0x2009U && cmds[6].params[0] == 0x00U); /* clears old scan rsp */
	CHECK(cmds[7].opcode == 0x200aU && cmds[7].params[0] == 0x01U);
	CHECK(b.hw_adv_on && b.hw_active_inst == 0);

	/* 8. Disable inst 0 -> emits ONLY 0x200a(0) */
	make_fd4d(pkt, 0, 0);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 1U && cmds[0].opcode == 0x200aU && cmds[0].params[0] == 0x00U);
	CHECK(!b.hw_adv_on && b.hw_active_inst == -1);

	g_tests_passed++;
}

/* Test 3: Live payload rotation (0xfd4b) & RPA rotation (0xfd4e) while advertising+scanning */
static void
test_live_data_and_rpa_rotation(void)
{
	struct vayu_f47_bridge b;
	uint8_t out_hci[VAYU_F47_OUT_MAX];
	struct parsed_cmd cmds[16];
	uint8_t pkt[40];

	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV);
	const uint8_t rpa0[6] = { 1, 2, 3, 4, 5, 0x41 };
	const uint8_t rpa_new[6] = { 9, 8, 7, 6, 5, 0x42 };
	const uint8_t ad1[] = { 0x08, 0xff, 0x4c, 0x00, 0x10, 0x03, 0x01, 0x02, 0x03 };
	const uint8_t ad2[] = { 0x08, 0xff, 0x4c, 0x00, 0x10, 0x03, 0x04, 0x05, 0x06 };

	make_fd48(pkt, 1, rpa0);
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	make_fd4b_or_c(pkt, 0xfd4bU, 0, ad1, (uint8_t)sizeof(ad1));
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));
	make_fd4d(pkt, 0, 1);
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(b.hw_adv_on);

	/* Live payload update on active instance -> ONLY 0x2008 emitted (zero TX gap!) */
	make_fd4b_or_c(pkt, 0xfd4bU, 0, ad2, (uint8_t)sizeof(ad2));
	struct vayu_f47_tx_result r = vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));
	size_t nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 1U && cmds[0].opcode == 0x2008U && memcmp(cmds[0].params + 1, ad2, sizeof(ad2)) == 0);

	/* Turn scan ON, then rotate RPA via 0xfd4e -> 0x200a(0), 0x200c(0), 0x2005, 0x200c(1), 0x200a(1) */
	const uint8_t scan_on[] = { 0x01, 0x0c, 0x20, 0x02, 0x01, 0x00 };
	(void)vayu_f47_handle_tx_cmd(&b, scan_on, sizeof(scan_on), out_hci, sizeof(out_hci));
	make_fd4e(pkt, 0, 1, rpa_new);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 12, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U);
	nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 5U);
	CHECK(cmds[0].opcode == 0x200aU && cmds[0].params[0] == 0x00U);
	CHECK(cmds[1].opcode == 0x200cU && cmds[1].params[0] == 0x00U && cmds[1].params[1] == 0x00U);
	CHECK(cmds[2].opcode == 0x2005U && memcmp(cmds[2].params, rpa_new, 6) == 0);
	CHECK(cmds[3].opcode == 0x200cU && cmds[3].params[0] == 0x01U && cmds[3].params[1] == 0x00U);
	CHECK(cmds[4].opcode == 0x200aU && cmds[4].params[0] == 0x01U);

	g_tests_passed++;
}

/* Test 4: Exhaustion (8 instances -> 9th returns 0x07), reuse, and AirPods floor + param sanitization */
static void
test_exhaustion_and_sanitization(void)
{
	struct vayu_f47_bridge b;
	uint8_t out_hci[VAYU_F47_OUT_MAX];
	struct parsed_cmd cmds[16];
	uint8_t pkt[40];

	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV);
	b.airpods_floor = true;

	for (uint8_t i = 0; i < VAYU_F47_MAX_INST; i++) {
		uint8_t addr[6] = { i, 0x10, 0x20, 0x30, 0x40, 0x40 };
		make_fd48(pkt, (uint8_t)(i == 0 ? 0x00U : 0x01U), addr);
		struct vayu_f47_tx_result r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
		CHECK(r.consumed && r.reply_status == 0x00U && r.reply_nparams == 1U && r.reply_param0 == i);
	}
	/* 9th fails with 0x07 Memory Capacity Exceeded, 0 params */
	uint8_t extra[6] = { 9, 9, 9, 9, 9, 0x40 };
	make_fd48(pkt, 1, extra);
	struct vayu_f47_tx_result r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == VAYU_F47_HCI_MEM_EXCEEDED && r.reply_nparams == 0U);

	/* Free slot 3, next 0xfd48 reuses slot 3 */
	make_fd49(pkt, 3);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 5, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U);
	make_fd48(pkt, 1, extra);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.reply_nparams == 1U && r.reply_param0 == 3U);

	/* Sanitize directed adv_type=0x01 -> 0x00, chmap=0 -> 0x07, fp=0x7f -> 0x00, airpods floor -> 0x00a0 */
	make_fd4a(pkt, 0, 0x0020U, 0x0020U, 0x01U, 0x00U, 0x7fU);
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 12, out_hci, sizeof(out_hci));
	const uint8_t ad[] = { 0x07, 0xff, 0x4c, 0x00, 0x07, 0x02, 0x01, 0x02 };
	make_fd4b_or_c(pkt, 0xfd4bU, 0, ad, (uint8_t)sizeof(ad));
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));
	make_fd4d(pkt, 0, 1);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	size_t nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 3U && cmds[0].opcode == 0x2006U);
	CHECK(vayu_f47_le16(cmds[0].params) == 0x00a0U);
	CHECK(cmds[0].params[4] == 0x00U); /* coerced from 0x01 */
	CHECK(cmds[0].params[5] == 0x00U); /* public addr_type=0 on inst 0 */
	CHECK(cmds[0].params[13] == 0x07U); /* coerced from 0x00 */
	CHECK(cmds[0].params[14] == 0x00U); /* coerced from 0x7f */

	g_tests_passed++;
}

/* Test 5: Strict H4 packet-boundary RX filter (1-byte chunks, poisoned 0x3e & ACL payloads) */
static void
test_rx_filter_h4_boundary_and_poisoned_payloads(void)
{
	struct vayu_f47_bridge b;
	uint8_t out_hci[VAYU_F47_OUT_MAX];
	uint8_t pkt[40];

	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV);

	/* Emit bridge sequence generating pending 0x2005, 0x2006, 0x2008, 0x200a */
	const uint8_t rpa[6] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x44 };
	const uint8_t ad[] = { 0x07, 0xff, 0x4c, 0x00, 0x10, 0x02, 0x0b, 0x1c };
	make_fd48(pkt, 1, rpa);
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	make_fd4b_or_c(pkt, 0xfd4bU, 0, ad, (uint8_t)sizeof(ad));
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));
	make_fd4d(pkt, 0, 1);
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(b.pending_2005 == 1U && b.pending_2006 == 1U && b.pending_2008 == 1U && b.pending_200a == 1U);

	/* Build RX stream mixing:
	 *  - Host CC for 0x2007 (MUST PASS)
	 *  - Bridge CC for 0x2005 (MUST HIDE)
	 *  - Poisoned 0x3e LE Advertising Report containing literal "04 0e 04 01 06 20 00" inside payload! (MUST PASS UNCHANGED)
	 *  - Bridge CC for 0x2006 (MUST HIDE)
	 *  - Poisoned 0x02 ACL packet (len 20) containing literal "04 0e 04 01 08 20 00"! (MUST PASS UNCHANGED)
	 *  - Bridge CC for 0x2008 (MUST HIDE)
	 *  - Host CC for 0x200b (MUST PASS)
	 *  - Bridge CC for 0x200a (MUST HIDE)
	 *  - Host CC for 0x200c (MUST PASS because pending_200c == 0)
	 */
	uint8_t rx_in[512];
	uint8_t rx_expect[512];
	size_t in_len = 0, exp_len = 0;

	/* 1. Host CC 0x2007 (8 bytes: status + tx_power) */
	const uint8_t cc_2007[] = { 0x04, 0x0e, 0x05, 0x01, 0x07, 0x20, 0x00, 0x09 };
	memcpy(rx_in + in_len, cc_2007, sizeof(cc_2007)); in_len += sizeof(cc_2007);
	memcpy(rx_expect + exp_len, cc_2007, sizeof(cc_2007)); exp_len += sizeof(cc_2007);

	/* 2. Bridge CC 0x2005 (HIDDEN) */
	uint8_t cc[7];
	make_cc(cc, 0x2005U, 0x00U);
	memcpy(rx_in + in_len, cc, 7); in_len += 7;

	/* 3. Poisoned 0x3e LE Advertising Report (contains fake 0x2006 CC inside AD data!) */
	const uint8_t evt_3e[] = {
		0x04, 0x3e, 0x16, 0x02, 0x01, 0x03, 0x01,
		0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
		0x0a,
		0x09, 0xff, 0x4c, 0x04, 0x0e, 0x04, 0x01, 0x06, 0x20, 0x00,
		0xc8
	};
	memcpy(rx_in + in_len, evt_3e, sizeof(evt_3e)); in_len += sizeof(evt_3e);
	memcpy(rx_expect + exp_len, evt_3e, sizeof(evt_3e)); exp_len += sizeof(evt_3e);

	/* 4. Bridge CC 0x2006 (HIDDEN) */
	make_cc(cc, 0x2006U, 0x00U);
	memcpy(rx_in + in_len, cc, 7); in_len += 7;

	/* 5. Poisoned 0x02 ACL packet (contains fake 0x2008 CC inside ACL body!) */
	uint8_t acl_pkt[5 + 16];
	acl_pkt[0] = 0x02; acl_pkt[1] = 0xdc; acl_pkt[2] = 0x2e; acl_pkt[3] = 16; acl_pkt[4] = 0;
	memset(acl_pkt + 5, 0xaa, 16);
	make_cc(acl_pkt + 5 + 4, 0x2008U, 0x00U);
	memcpy(rx_in + in_len, acl_pkt, sizeof(acl_pkt)); in_len += sizeof(acl_pkt);
	memcpy(rx_expect + exp_len, acl_pkt, sizeof(acl_pkt)); exp_len += sizeof(acl_pkt);

	/* 6. Bridge CC 0x2008 (HIDDEN) */
	make_cc(cc, 0x2008U, 0x00U);
	memcpy(rx_in + in_len, cc, 7); in_len += 7;

	/* 7. Host CC 0x200b (MUST PASS) */
	make_cc(cc, 0x200bU, 0x00U);
	memcpy(rx_in + in_len, cc, 7); in_len += 7;
	memcpy(rx_expect + exp_len, cc, 7); exp_len += 7;

	/* 8. Bridge CC 0x200a (HIDDEN) */
	make_cc(cc, 0x200aU, 0x00U);
	memcpy(rx_in + in_len, cc, 7); in_len += 7;

	/* 9. Host CC 0x200c (MUST PASS) */
	make_cc(cc, 0x200cU, 0x00U);
	memcpy(rx_in + in_len, cc, 7); in_len += 7;
	memcpy(rx_expect + exp_len, cc, 7); exp_len += 7;

	/* Feed 1 BYTE AT A TIME to stress split-chunk framing! */
	uint8_t rx_out[512];
	size_t out_total = 0;
	uint8_t all_evts = 0;
	for (size_t i = 0; i < in_len; i++) {
		uint8_t tmp[16];
		uint8_t ev = 0;
		size_t k = vayu_f47_rx_filter(&b, &rx_in[i], 1, tmp, sizeof(tmp), &ev);
		CHECK(out_total + k <= sizeof(rx_out));
		if (k != 0U) {
			memcpy(rx_out + out_total, tmp, k);
			out_total += k;
		}
		all_evts |= ev;
	}

	CHECK(out_total == exp_len);
	CHECK(memcmp(rx_out, rx_expect, exp_len) == 0);
	CHECK(b.rx_cc_hidden == 4U && b.rx_cc_ok == 4U && b.rx_cc_err == 0U);
	CHECK(!vayu_f47_has_pending(&b));
	CHECK((all_evts & (VAYU_F47_RX_EVT_2005 | VAYU_F47_RX_EVT_2006 |
	    VAYU_F47_RX_EVT_2008 | VAYU_F47_RX_EVT_200A)) ==
	    (VAYU_F47_RX_EVT_2005 | VAYU_F47_RX_EVT_2006 |
	     VAYU_F47_RX_EVT_2008 | VAYU_F47_RX_EVT_200A));

	g_tests_passed++;
}

/* Test 6: Controller error reconciliation + expiry safety + macOS tty leinit ordering */
static void
test_error_reconcile_and_macos_leinit_order(void)
{
	struct vayu_f47_bridge b;
	uint8_t out_hci[VAYU_F47_OUT_MAX];
	struct parsed_cmd cmds[16];
	uint8_t pkt[40];

	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV);

	/* macOS tty ordering: leinit sets NVM static-random addr BEFORE 0x200b/0x200c, THEN 0xfd48 arrives */
	const uint8_t nvm_addr[6] = { 0x00, 0x07, 0x74, 0x21, 0x90, 0xf9 };
	const uint8_t btd_rpa[6] = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x45 };
	vayu_f47_note_external_randaddr(&b, nvm_addr);
	CHECK(b.hw_rand_addr_valid && memcmp(b.hw_rand_addr, nvm_addr, 6) == 0);

	const uint8_t scan_on[] = { 0x01, 0x0c, 0x20, 0x02, 0x01, 0x01 };
	(void)vayu_f47_handle_tx_cmd(&b, scan_on, sizeof(scan_on), out_hci, sizeof(out_hci));
	CHECK(b.hw_scan_on);

	/* Now bluetoothd sends 0xfd48 with its real RPA -> must pause scan, send 0x2005(btd_rpa), resume scan! */
	make_fd48(pkt, 1, btd_rpa);
	struct vayu_f47_tx_result r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.reply_status == 0x00U && r.reply_nparams == 1U && r.reply_param0 == 0U);
	size_t nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 3U);
	CHECK(cmds[0].opcode == 0x200cU && cmds[0].params[0] == 0x00U);
	CHECK(cmds[1].opcode == 0x2005U && memcmp(cmds[1].params, btd_rpa, 6) == 0);
	CHECK(cmds[2].opcode == 0x200cU && cmds[2].params[0] == 0x01U);
	CHECK(b.pending_200c == 2U && b.pending_2005 == 1U);

	/* Feed CCs with 0x2005 failing (0x0c) -> hw_rand_addr_valid becomes false! */
	uint8_t ccs[21], rx_out[32], ev = 0;
	make_cc(ccs + 0, 0x200cU, 0x00U);
	make_cc(ccs + 7, 0x2005U, 0x0cU);
	make_cc(ccs + 14, 0x200cU, 0x00U);
	size_t kept = vayu_f47_rx_filter(&b, ccs, sizeof(ccs), rx_out, sizeof(rx_out), &ev);
	CHECK(kept == 0U && !b.hw_rand_addr_valid && b.hw_scan_on && b.rx_cc_err == 1U && b.rx_cc_ok == 2U);

	/* Next enable will automatically re-program 0x2005 because hw_rand_addr_valid is false! */
	const uint8_t ad[] = { 0x07, 0xff, 0x4c, 0x00, 0x05, 0x02, 0x01, 0x02 };
	make_fd4b_or_c(pkt, 0xfd4bU, 0, ad, (uint8_t)sizeof(ad));
	(void)vayu_f47_handle_tx_cmd(&b, pkt, 37, out_hci, sizeof(out_hci));
	make_fd4d(pkt, 0, 1);
	r = vayu_f47_handle_tx_cmd(&b, pkt, 11, out_hci, sizeof(out_hci));
	nc = parse_hci_stream(out_hci, r.hci_len, cmds, 16);
	CHECK(nc == 6U && cmds[1].opcode == 0x2005U && cmds[5].opcode == 0x200aU);

	/* Simulate controller dropping CCs -> verify clean expiry after VAYU_F47_RX_TIMEOUT_CALLS */
	uint8_t dummy_evt[5] = { 0x04, 0x13, 0x02, 0x00, 0x00 }; /* unrelated event */
	bool saw_expired = false;
	for (uint32_t t = 0; t < VAYU_F47_RX_TIMEOUT_CALLS + 4U; t++) {
		ev = 0;
		kept = vayu_f47_rx_filter(&b, dummy_evt, sizeof(dummy_evt), rx_out, sizeof(rx_out), &ev);
		CHECK(kept == sizeof(dummy_evt));
		if ((ev & VAYU_F47_RX_EVT_EXPIRED) != 0U) {
			saw_expired = true;
			break;
		}
	}
	CHECK(saw_expired && !vayu_f47_has_pending(&b));

	/* 0x0c03 HCI Reset clears all instances while preserving mode */
	const uint8_t reset_cmd[] = { 0x01, 0x03, 0x0c, 0x00 };
	(void)vayu_f47_handle_tx_cmd(&b, reset_cmd, sizeof(reset_cmd), out_hci, sizeof(out_hci));
	CHECK(b.mode == VAYU_F47_MODE_MADV && !b.hw_adv_on && !b.inst[0].allocated);

	g_tests_passed++;
}

/* Test 7: Android/Broadcom 0xfd54 & legacy 0xfce9/0x32 embedded 0x004C compatibility */
static void
test_fd54_and_fce9_compat(void)
{
	struct vayu_f47_bridge b;
	uint8_t out_hci[VAYU_F47_OUT_MAX];
	struct parsed_cmd cmds[16];

	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV);

	/* 0xfd54 subop 0x02 (Set Adv Data) + subop 0x05 (Enable) */
	uint8_t fd54_data[4 + 10] = {
		0x01, 0x54, 0xfd, 10,
		0x02, 8, 0x07, 0xff, 0x4c, 0x00, 0x10, 0x02, 0x0b, 0x1c
	};
	struct vayu_f47_tx_result r = vayu_f47_handle_tx_cmd(&b, fd54_data, sizeof(fd54_data), out_hci, sizeof(out_hci));
	CHECK(r.consumed && r.continuity_seen && r.continuity_type == 0x10 && r.hci_len == 0U);

	uint8_t fd54_en[4 + 3] = { 0x01, 0x54, 0xfd, 3, 0x05, 0x01, 0x00 };
	r = vayu_f47_handle_tx_cmd(&b, fd54_en, sizeof(fd54_en), out_hci, sizeof(out_hci));
	CHECK(r.consumed && parse_hci_stream(out_hci, r.hci_len, cmds, 16) == 3U);
	CHECK(cmds[0].opcode == 0x2006U && cmds[1].opcode == 0x2008U && cmds[2].opcode == 0x200aU);

	/* Legacy synthetic 0xfce9/0x32 with real embedded Apple 0x004C AirDrop AD */
	vayu_f47_bridge_reset(&b, VAYU_F47_MODE_MADV);
	uint8_t fce9_synth[4 + 16] = {
		0x01, 0xe9, 0xfc, 16,
		0x32, 0x01, 0x00, 0x00,
		0x02, 0x01, 0x1a,
		0x08, 0xff, 0x4c, 0x00, 0x05, 0x03, 0x01, 0xaa, 0xbb
	};
	r = vayu_f47_handle_tx_cmd(&b, fce9_synth, sizeof(fce9_synth), out_hci, sizeof(out_hci));
	CHECK(r.consumed && !r.is_rx_filter_noop && r.continuity_seen && r.continuity_type == 0x05);
	CHECK(parse_hci_stream(out_hci, r.hci_len, cmds, 16) == 3U);
	CHECK(cmds[1].opcode == 0x2008U && cmds[1].params[0] == 12U);

	g_tests_passed++;
}

int
main(void)
{
	test_live_i16_f46_sequence();
	test_continuity_and_airdrop_preemption();
	test_live_data_and_rpa_rotation();
	test_exhaustion_and_sanitization();
	test_rx_filter_h4_boundary_and_poisoned_payloads();
	test_error_reconcile_and_macos_leinit_order();
	test_fd54_and_fce9_compat();
	printf("ALL %u F47-02 TESTS PASSED (0 errors, 0 secrets logged)\n", g_tests_passed);
	return 0;
}

/*
 * test_f47_03.c -- Host C11 ASan+UBSan verification suite for Track F47-03:
 *   - Boot-arg & config resolution (default OFF legacy parity + F47-03 overrides)
 *   - WMI 0x7006 (TLV tag 0x1a7, len 20) completion parser & dual 32/16-bit desc_id routing
 *   - 5 GHz AWDL Social Channel (149 / 44) & OPCLASS (0x7c95 / 0x732c / 0x5106) + proto round-trip
 *   - WMI_MGMT_RX (0x7001) Action frame classification, buf_len clamping, & RX channel dispatch
 *   - STA-safe brief passive off-channel dwell scheduler (safety guards, scan_id 0xa047 isolation,
 *     WMI_START_SCAN wire builder, FOREIGN_CHANNEL on-channel TX gating, stuck-scan watchdog).
 *
 * Build & run with both GCC and Clang:
 *   gcc   -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -g -O1 test_f47_03.c -o test_f47_03_gcc
 *   clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -g -O1 test_f47_03.c -o test_f47_03_clang
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_awdl_f47_logic.h"
#if defined(__has_include)
#if __has_include("vayu_wifi_awdl_proto.h")
#define F47_03_HAVE_PROTO 1
#include "vayu_wifi_awdl_proto.h"
#endif
#endif

static uint32_t g_tests_passed;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		return 1; \
	} \
} while (0)

/* Helper: build a WCN3990 WMI 0x7006 payload (24 bytes: 4B TLV hdr tag 0x1a7 len 20 + 5x LE32). */
static uint32_t
build_wmi_0x7006_payload(uint8_t *buf, uint32_t desc_id, uint32_t status,
    uint32_t pdev_id, uint32_t ppdu_id, uint32_t ack_rssi)
{
	uint8_t *p = buf;
	p = vayu_awdl_f47_put_tlv(p, VAYU_AWDL_F47_TAG_MGMT_TX_COMPL, 20U);
	p = vayu_awdl_f47_put32(p, desc_id);
	p = vayu_awdl_f47_put32(p, status);
	p = vayu_awdl_f47_put32(p, pdev_id);
	p = vayu_awdl_f47_put32(p, ppdu_id);
	p = vayu_awdl_f47_put32(p, ack_rssi);
	return (uint32_t)(p - buf);
}

/* Helper: wrap an 802.11 mgmt frame in WCN3990 WMI 0x7001 TLVs (0x2c HDR + 0x11 ARRAY_BYTE). */
static uint32_t
build_wmi_0x7001_payload(uint8_t *buf, uint32_t chan, uint32_t snr,
    const uint8_t *frame, uint32_t frame_len)
{
	uint8_t *p = buf;
	uint32_t padded = (frame_len + 3U) & ~3U;

	p = vayu_awdl_f47_put_tlv(p, VAYU_AWDL_F47_TAG_MGMT_RX_HDR, 24U);
	p = vayu_awdl_f47_put32(p, chan);       /* +0  channel */
	p = vayu_awdl_f47_put32(p, snr);        /* +4  snr (rssi = snr - 95) */
	p = vayu_awdl_f47_put32(p, 6000U);      /* +8  rate */
	p = vayu_awdl_f47_put32(p, 0U);         /* +12 phy_mode */
	p = vayu_awdl_f47_put32(p, frame_len);  /* +16 buf_len (unpadded) */
	p = vayu_awdl_f47_put32(p, 0U);         /* +20 status */

	p = vayu_awdl_f47_put_tlv(p, VAYU_AWDL_F47_TAG_ARRAY_BYTE, (uint16_t)padded);
	memset(p, 0xcc, padded);                /* poison padding bytes to verify clamp */
	memcpy(p, frame, frame_len);
	p += padded;
	return (uint32_t)(p - buf);
}

/* ---- Test 1: Boot-arg & Config Resolution ----------------------------------------------------- */
static int
test_config_resolution(void)
{
	struct vayu_awdl_f47_cfg cfg;

	/* Default (all 0): completely OFF, zero legacy behavior change */
	vayu_awdl_f47_resolve_cfg(0, 0, 0, 0, 0, false, 0, false, 0, false, 0, false, 0, &cfg);
	CHECK(!cfg.f47_enabled);
	CHECK(!cfg.awdl_on);
	CHECK(!cfg.awdl_tx_on);
	CHECK(cfg.chan_override == 0U);
	CHECK(cfg.dwell_ms == 0U);

	/* Legacy vayu_airdrop_f38=1 without f47=1: awdl_on + awdl_tx_on, but f47 stays OFF */
	vayu_awdl_f47_resolve_cfg(0, 1, 0, 0, 0, false, 0, false, 0, true, 149, true, 50, &cfg);
	CHECK(!cfg.f47_enabled);
	CHECK(cfg.awdl_on);
	CHECK(cfg.awdl_tx_on);
	CHECK(cfg.chan_override == 0U);
	CHECK(cfg.dwell_ms == 0U);

	/* mac13 umbrella vayu_mac_airdrop=1: enables awdl_on + awdl_tx_on cleanly */
	vayu_awdl_f47_resolve_cfg(0, 0, 0, 0, 1, false, 0, false, 0, false, 0, false, 0, &cfg);
	CHECK(!cfg.f47_enabled);
	CHECK(cfg.awdl_on);
	CHECK(cfg.awdl_tx_on);

	/* vayu_airdrop_f47=1 defaults: dwell=40 ms, auto channel */
	vayu_awdl_f47_resolve_cfg(1, 0, 0, 0, 0, false, 0, false, 0, false, 0, false, 0, &cfg);
	CHECK(cfg.f47_enabled);
	CHECK(cfg.awdl_on);
	CHECK(cfg.awdl_tx_on);
	CHECK(cfg.chan_override == 0U);
	CHECK(cfg.dwell_ms == VAYU_AWDL_F47_DWELL_DEFAULT_MS);

	/* Explicit overrides & dwell clamping */
	vayu_awdl_f47_resolve_cfg(1, 0, 0, 0, 0, false, 0, false, 0, true, 149, true, 10, &cfg);
	CHECK(cfg.chan_override == 149U);
	CHECK(cfg.dwell_ms == VAYU_AWDL_F47_DWELL_MIN_MS);

	vayu_awdl_f47_resolve_cfg(1, 0, 0, 0, 0, false, 0, false, 0, true, 44, true, 500, &cfg);
	CHECK(cfg.chan_override == 44U);
	CHECK(cfg.dwell_ms == VAYU_AWDL_F47_DWELL_MAX_MS);

	vayu_awdl_f47_resolve_cfg(1, 0, 0, 0, 0, false, 0, false, 0, true, 161, true, 0, &cfg);
	CHECK(cfg.chan_override == 0U); /* 161 is not a social channel */
	CHECK(cfg.dwell_ms == 0U);      /* explicit 0 disables off-channel dwell */

	/* Explicit vayu_wifi_awdl=0 overrides umbrella */
	vayu_awdl_f47_resolve_cfg(1, 1, 1, 1, 1, true, 0, false, 0, false, 0, false, 0, &cfg);
	CHECK(!cfg.awdl_on);
	CHECK(!cfg.awdl_tx_on);

	/* Explicit vayu_awdl_tx=0 disables TX while keeping awdl_on */
	vayu_awdl_f47_resolve_cfg(1, 0, 0, 0, 0, false, 0, true, 0, false, 0, false, 0, &cfg);
	CHECK(cfg.awdl_on);
	CHECK(!cfg.awdl_tx_on);

	g_tests_passed++;
	return 0;
}

/* ---- Test 2: WMI 0x7006 (TLV tag 0x1a7) Parser & Dual 32/16-bit desc_id Routing --------------- */
static int
test_wmi_0x7006_parser_and_routing(void)
{
	uint8_t pkt[64];
	uint32_t plen;
	struct vayu_awdl_f47_tx_compl tc;
	struct vayu_awdl_f47_tx_tracker tr;

	/* Exact live i16-f46 case: status=1 (DISCARD) at +4, pdev_id=0 at +8! */
	plen = build_wmi_0x7006_payload(pkt, 0x5a005a01U, 1U, 0U, 0x1234U, 42U);
	CHECK(plen == 24U);
	CHECK(vayu_awdl_f47_parse_mgmt_tx_compl(pkt, plen, &tc));
	CHECK(tc.valid);
	CHECK(tc.tlv_tag == 0x1a7U);
	CHECK(tc.tlv_len == 20U);
	CHECK(tc.desc_id == 0x5a005a01U);
	CHECK(tc.status == 1U);      /* MUST be 1 (DISCARD), NOT pdev_id (0)! */
	CHECK(tc.pdev_id == 0U);
	CHECK(tc.ppdu_id == 0x1234U);
	CHECK(tc.ack_rssi == 42U);

	/* Verify dual 32-bit & 16-bit tags */
	uint32_t awdl_d1 = vayu_awdl_f47_make_awdl_desc_id(1U);
	uint32_t ap_d1 = vayu_awdl_f47_make_ap_desc_id(1U);
	CHECK(awdl_d1 == 0x5a005a01U);
	CHECK(ap_d1 == 0x41004101U);
	CHECK(vayu_awdl_f47_is_awdl_desc_id(awdl_d1));
	CHECK(vayu_awdl_f47_is_awdl_desc_id(awdl_d1 & 0xffffU)); /* WCN3990 16-bit truncation */
	CHECK(!vayu_awdl_f47_is_awdl_desc_id(ap_d1));
	CHECK(!vayu_awdl_f47_is_awdl_desc_id(ap_d1 & 0xffffU));
	CHECK(!vayu_awdl_f47_is_awdl_desc_id(1U));               /* en0 STA AUTH desc 1 */
	CHECK(vayu_awdl_f47_is_ap_desc_id(ap_d1));
	CHECK(vayu_awdl_f47_is_ap_desc_id(ap_d1 & 0xffffU));     /* WCN3990 16-bit truncated AP */
	CHECK(vayu_awdl_f47_is_ap_desc_id(0x41000007U));         /* legacy f39 32-bit AP tag */
	CHECK(!vayu_awdl_f47_is_ap_desc_id(awdl_d1));
	CHECK(!vayu_awdl_f47_is_ap_desc_id(1U));

	/* Tracker lifecycle: full 32-bit OK, 16-bit truncated DISCARD, NO_ACK, INSPECT, AP & STA reject */
	vayu_awdl_f47_tx_tracker_reset(&tr);
	vayu_awdl_f47_tx_tracker_submit(&tr, vayu_awdl_f47_make_awdl_desc_id(1U));
	vayu_awdl_f47_tx_tracker_submit(&tr, vayu_awdl_f47_make_awdl_desc_id(2U));
	vayu_awdl_f47_tx_tracker_submit(&tr, vayu_awdl_f47_make_awdl_desc_id(3U));
	vayu_awdl_f47_tx_tracker_submit(&tr, vayu_awdl_f47_make_awdl_desc_id(4U));

	/* STA desc_id=1 must NOT be consumed by AWDL */
	CHECK(!vayu_awdl_f47_tx_tracker_complete(&tr, 1U, 0U, 0U));
	/* AP desc_id (32-bit and 16-bit) must NOT be consumed by AWDL */
	CHECK(!vayu_awdl_f47_tx_tracker_complete(&tr, 0x41004101U, 0U, 0U));
	CHECK(!vayu_awdl_f47_tx_tracker_complete(&tr, 0x00004101U, 0U, 0U));

	/* AWDL #1: WCN3990 16-bit truncated echo 0x5a01 with status=0 (OK) */
	CHECK(vayu_awdl_f47_tx_tracker_complete(&tr, 0x00005a01U, VAYU_AWDL_F47_TX_STATUS_OK, 35U));
	CHECK(tr.tx_ok == 1U && tr.tx_fail == 0U && tr.last_tx_status == 0U && tr.last_ack_rssi == 35U);

	/* AWDL #2: full 32-bit echo with status=1 (DISCARD) */
	CHECK(vayu_awdl_f47_tx_tracker_complete(&tr, 0x5a005a02U, VAYU_AWDL_F47_TX_STATUS_DISCARD, 0U));
	CHECK(tr.tx_ok == 1U && tr.tx_fail == 1U && tr.tx_discard == 1U && tr.last_tx_status == 1U);

	/* AWDL #3: 16-bit echo with status=3 (NO_ACK) */
	CHECK(vayu_awdl_f47_tx_tracker_complete(&tr, 0x00005a03U, VAYU_AWDL_F47_TX_STATUS_NO_ACK, 0U));
	CHECK(tr.tx_ok == 1U && tr.tx_fail == 2U && tr.tx_no_ack == 1U && tr.last_tx_status == 3U);

	/* AWDL #4: 16-bit echo with status=2 (INSPECT) */
	CHECK(vayu_awdl_f47_tx_tracker_complete(&tr, 0x00005a04U, VAYU_AWDL_F47_TX_STATUS_INSPECT, 0U));
	CHECK(tr.tx_ok == 1U && tr.tx_fail == 3U && tr.tx_inspect == 1U && tr.last_tx_status == 2U);

	/* Multi-TLV packet: filler TLV followed by tag 0x1a7 (minimal 8B len) */
	uint8_t *p = pkt;
	p = vayu_awdl_f47_put_tlv(p, 0x0010U, 4U);
	p = vayu_awdl_f47_put32(p, 0xdeadbeefU);
	p = vayu_awdl_f47_put_tlv(p, VAYU_AWDL_F47_TAG_MGMT_TX_COMPL, 8U);
	p = vayu_awdl_f47_put32(p, 0x00005a09U);
	p = vayu_awdl_f47_put32(p, 0U);
	CHECK(vayu_awdl_f47_parse_mgmt_tx_compl(pkt, (uint32_t)(p - pkt), &tc));
	CHECK(tc.desc_id == 0x5a09U && tc.status == 0U && tc.pdev_id == 0U && tc.ack_rssi == 0U);

	/* Malformed / bounds edge cases */
	CHECK(!vayu_awdl_f47_parse_mgmt_tx_compl(NULL, 24U, &tc));
	CHECK(!vayu_awdl_f47_parse_mgmt_tx_compl(pkt, 0U, &tc));
	CHECK(!vayu_awdl_f47_parse_mgmt_tx_compl(pkt, 11U, &tc));
	/* Overrunning TLV length */
	p = vayu_awdl_f47_put_tlv(pkt, VAYU_AWDL_F47_TAG_MGMT_TX_COMPL, 100U);
	CHECK(!vayu_awdl_f47_parse_mgmt_tx_compl(pkt, 24U, &tc));
	/* Wrong TLV tag */
	p = vayu_awdl_f47_put_tlv(pkt, 0x01a6U, 20U);
	memset(p, 0, 20U);
	CHECK(!vayu_awdl_f47_parse_mgmt_tx_compl(pkt, 24U, &tc));

	g_tests_passed++;
	return 0;
}

/* ---- Test 3: 5 GHz Social Channel (149 / 44) & OPCLASS + Proto Round-Trip --------------------- */
static int
test_5ghz_social_channel_and_opclass(void)
{
	/* Frequencies & OPCLASS exact values */
	CHECK(vayu_awdl_f47_chan_to_freq(149U) == 5745U);
	CHECK(vayu_awdl_f47_chan_to_freq(44U) == 5220U);
	CHECK(vayu_awdl_f47_chan_to_freq(6U) == 2437U);
	CHECK(vayu_awdl_f47_freq_to_chan(5745U) == 149U);
	CHECK(vayu_awdl_f47_freq_to_chan(5220U) == 44U);
	CHECK(vayu_awdl_f47_freq_to_chan(2437U) == 6U);
	CHECK(vayu_awdl_f47_chan_to_opclass(149U) == 0x7c95U);
	CHECK(vayu_awdl_f47_chan_to_opclass(44U) == 0x732cU);
	CHECK(vayu_awdl_f47_chan_to_opclass(6U) == 0x5106U);
#ifdef F47_03_HAVE_PROTO
	CHECK(awdl_proto_chan_encode_opclass(149U) == 0x7c95U);
	CHECK(awdl_proto_chan_encode_opclass(44U) == 0x732cU);
	CHECK(awdl_proto_chan_encode_opclass(6U) == 0x5106U);
#endif

	/* Vlad's live home AP: 5 GHz ch 161, CN regulatory (both 149 & 44 allowed) -> ch 149! */
	CHECK(vayu_awdl_f47_select_social_chan(161U, 0U, true, true, true) == 149U);
	/* Legacy f47=0 stays hardcoded at ch 6 */
	CHECK(vayu_awdl_f47_select_social_chan(161U, 0U, true, true, false) == 6U);
	/* EU/JP regulatory (149 disallowed, 44 allowed) -> ch 44 */
	CHECK(vayu_awdl_f47_select_social_chan(36U, 0U, false, true, true) == 44U);
	/* STA literally on ch 44 -> stays ch 44 (zero off-channel jump!) */
	CHECK(vayu_awdl_f47_select_social_chan(44U, 0U, true, true, true) == 44U);
	/* STA on 2.4 GHz (ch 11) -> ch 6 */
	CHECK(vayu_awdl_f47_select_social_chan(11U, 0U, true, true, true) == 6U);
	/* Explicit vayu_awdl_chan=44 override wins over STA ch 161 */
	CHECK(vayu_awdl_f47_select_social_chan(161U, 44U, true, true, true) == 44U);
	/* STA idle (0) -> 5 GHz ch 149 when allowed */
	CHECK(vayu_awdl_f47_select_social_chan(0U, 0U, true, true, true) == 149U);
	/* Neither 5 GHz channel permitted -> ch 6 */
	CHECK(vayu_awdl_f47_select_social_chan(161U, 0U, false, false, true) == 6U);

	/* mgmt_tx_freq gating: avoid WCN3990 status=1 DISCARD when off-channel & not dwelling */
	CHECK(vayu_awdl_f47_mgmt_tx_freq(161U, 149U, false, 0U, true) == VAYU_AWDL_F47_TX_DEFER);
	CHECK(vayu_awdl_f47_mgmt_tx_freq(161U, 149U, true, 5745U, true) == 5745U);
	CHECK(vayu_awdl_f47_mgmt_tx_freq(161U, 149U, true, 5220U, true) == VAYU_AWDL_F47_TX_DEFER);
	CHECK(vayu_awdl_f47_mgmt_tx_freq(149U, 149U, false, 0U, true) == 0U);
	CHECK(vayu_awdl_f47_mgmt_tx_freq(44U, 44U, false, 0U, true) == 0U);
	CHECK(vayu_awdl_f47_mgmt_tx_freq(161U, 6U, false, 0U, false) == 2437U); /* legacy */

	/* Full AWDL 5 GHz ch 149 & ch 44 Action Frame WMI 0x7001 wrap + parse + OPCLASS verify */
	const uint8_t mb_mac[6] = { 0x02, 0xaa, 0x11, 0x22, 0x33, 0x44 };
	uint8_t af[320], wmi_ev[512];
	uint32_t flen, elen;
	struct vayu_awdl_f47_mgmt_rx mrx;

#ifdef F47_03_HAVE_PROTO
	{
		struct awdl_proto_state macbook, phone;
		const uint8_t ph_mac[6] = { 0x02, 0x50, 0x49, 0x58, 0x45, 0x4e };
		struct awdl_proto_parsed_af parsed;
		uint32_t active_peers = 0;

		awdl_proto_state_init(&macbook, mb_mac, 149U);
		macbook.self_metric = 600U;
		macbook.master_metric = 600U;
		awdl_proto_state_init(&phone, ph_mac, 149U);

		flen = awdl_proto_build_af(&macbook, af, sizeof(af), AWDL_PROTO_SUBTYPE_PSF, 1000U);
		CHECK(flen >= 240U && flen <= sizeof(af));

		/* Verify OPCLASS 0x7c95 (LE bytes 0x95, 0x7c) is encoded in Sync TLV 0x04 slot 0 */
		CHECK(af[40] == AWDL_PROTO_TLV_SYNC_PARAMS);
		CHECK(vayu_awdl_f47_rd16(af + 41) == 71U);
		CHECK(af[43 + 0] == 149U && af[43 + 3] == 149U);
		CHECK(af[43 + 34] == AWDL_PROTO_CHAN_ENC_OPCLASS);
		CHECK(vayu_awdl_f47_rd16(af + 43 + 39) == 0x7c95U);

		/* Wrap in WMI 0x7001 (with 4-byte padded TLV length & 0xcc poison padding!) */
		elen = build_wmi_0x7001_payload(wmi_ev, 149U, 40U, af, flen);
		CHECK(vayu_awdl_f47_parse_mgmt_rx(wmi_ev, elen, &mrx));
		CHECK(mrx.valid && mrx.chan == 149U && mrx.rssi == -55);
		CHECK(mrx.frame_len == flen); /* MUST be clamped to hdr->buf_len */
		CHECK(mrx.kind == VAYU_AWDL_F47_RX_AWDL_AF && mrx.awdl_subtype == AWDL_PROTO_SUBTYPE_PSF);

		CHECK(awdl_proto_parse_af(mrx.frame, mrx.frame_len, (uint8_t)mrx.chan, &parsed));
		CHECK(parsed.has_sync && parsed.has_elec_v2 && parsed.has_chanseq && parsed.has_version);
		CHECK(parsed.channel == 149U && parsed.master_metric == 600U);

		/* Phone discovers MacBook on ch 149 and elects MacBook (metric 600 > 60) as master! */
		CHECK(awdl_proto_peer_update(&phone, &parsed, mrx.rssi, 10000ULL, &active_peers));
		CHECK(active_peers == 1U && !phone.is_master);
		CHECK(memcmp(phone.master_addr, mb_mac, 6) == 0 && phone.peers[0].channel == 149U);

		/* Repeat OPCLASS check for ch 44 (0x732c) */
		awdl_proto_state_init(&macbook, mb_mac, 44U);
		flen = awdl_proto_build_af(&macbook, af, sizeof(af), AWDL_PROTO_SUBTYPE_MIF, 2000U);
		CHECK(flen >= 240U && vayu_awdl_f47_rd16(af + 43 + 39) == 0x732cU);
		elen = build_wmi_0x7001_payload(wmi_ev, 44U, 35U, af, flen);
		CHECK(vayu_awdl_f47_parse_mgmt_rx(wmi_ev, elen, &mrx));
		CHECK(mrx.kind == VAYU_AWDL_F47_RX_AWDL_AF && mrx.awdl_subtype == AWDL_PROTO_SUBTYPE_MIF);
		CHECK(mrx.chan == 44U && mrx.rssi == -60);
	}
#else
	{
		/* Standalone wire synthesis (no external proto header required) */
		memset(af, 0, sizeof(af));
		af[0] = 0xd0U;
		memset(af + 4, 0xff, 6);
		memcpy(af + 10, mb_mac, 6);
		af[16] = 0x00U; af[17] = 0x25U; af[18] = 0x00U;
		af[19] = 0xffU; af[20] = 0x94U; af[21] = 0x73U;
		af[24] = 0x7fU; af[25] = 0x00U; af[26] = 0x17U; af[27] = 0xf2U;
		af[28] = 0x08U; af[29] = 0x10U; af[30] = 0x00U; /* PSF */
		af[40] = 0x04U; af[41] = 71U; af[42] = 0U;
		af[43 + 0] = 149U; af[43 + 3] = 149U; af[43 + 34] = 1U;
		(void)vayu_awdl_f47_put16(af + 43 + 39, vayu_awdl_f47_chan_to_opclass(149U));
		flen = 43U + 71U; /* 114 bytes (non-4-byte-aligned to verify buf_len clamp!) */

		elen = build_wmi_0x7001_payload(wmi_ev, 149U, 40U, af, flen);
		CHECK(vayu_awdl_f47_parse_mgmt_rx(wmi_ev, elen, &mrx));
		CHECK(mrx.valid && mrx.chan == 149U && mrx.rssi == -55 && mrx.frame_len == flen);
		CHECK(mrx.kind == VAYU_AWDL_F47_RX_AWDL_AF && mrx.awdl_subtype == 0x00U);

		af[30] = 0x03U; /* MIF on ch 44 */
		af[43 + 0] = 44U; af[43 + 3] = 44U;
		(void)vayu_awdl_f47_put16(af + 43 + 39, vayu_awdl_f47_chan_to_opclass(44U));
		elen = build_wmi_0x7001_payload(wmi_ev, 44U, 35U, af, flen);
		CHECK(vayu_awdl_f47_parse_mgmt_rx(wmi_ev, elen, &mrx));
		CHECK(mrx.kind == VAYU_AWDL_F47_RX_AWDL_AF && mrx.awdl_subtype == 0x03U);
		CHECK(mrx.chan == 44U && mrx.rssi == -60);
	}
#endif

	g_tests_passed++;
	return 0;
}

/* ---- Test 4: Action Frame RX Classification (AWDL vs Non-AWDL Action vs Beacon) --------------- */
static int
test_action_rx_classification(void)
{
	uint8_t beacon[64], pub_act[48], wmi_ev[256];
	struct vayu_awdl_f47_mgmt_rx mrx;
	uint8_t st = 0xffU;

	/* Standard Beacon (fc=0x80): MUST return RX_NONE */
	memset(beacon, 0, sizeof(beacon));
	beacon[0] = 0x80U;
	CHECK(vayu_awdl_f47_classify_action(beacon, sizeof(beacon), &st) == VAYU_AWDL_F47_RX_NONE);
	uint32_t elen = build_wmi_0x7001_payload(wmi_ev, 161U, 40U, beacon, sizeof(beacon));
	CHECK(vayu_awdl_f47_parse_mgmt_rx(wmi_ev, elen, &mrx));
	CHECK(mrx.kind == VAYU_AWDL_F47_RX_NONE);

	/* Non-AWDL 802.11 Public Action frame (fc=0xd0, Category 0x04): RX_OTHER_ACTION */
	memset(pub_act, 0, sizeof(pub_act));
	pub_act[0] = 0xd0U;
	pub_act[24] = 0x04U;
	CHECK(vayu_awdl_f47_classify_action(pub_act, sizeof(pub_act), &st) == VAYU_AWDL_F47_RX_OTHER_ACTION);
	elen = build_wmi_0x7001_payload(wmi_ev, 149U, 30U, pub_act, sizeof(pub_act));
	CHECK(vayu_awdl_f47_parse_mgmt_rx(wmi_ev, elen, &mrx));
	CHECK(mrx.kind == VAYU_AWDL_F47_RX_OTHER_ACTION);

	/* Short/NULL safety */
	CHECK(vayu_awdl_f47_classify_action(NULL, 40U, &st) == VAYU_AWDL_F47_RX_NONE);
	CHECK(vayu_awdl_f47_classify_action(pub_act, 24U, &st) == VAYU_AWDL_F47_RX_NONE);
	CHECK(!vayu_awdl_f47_parse_mgmt_rx(NULL, 32U, &mrx));

	g_tests_passed++;
	return 0;
}

/* ---- Test 5: STA-Safe Brief Passive Off-Channel Dwell Scheduler ------------------------------- */
static int
test_dwell_scheduler(void)
{
	struct vayu_awdl_f47_dwell_sched ds;
	uint16_t freqs[VAYU_AWDL_F47_DWELL_MAX_CHANS];
	uint32_t nfreqs = 0U;
	uint16_t tx_freq = 0U;
	uint8_t cmd[256];

	/* 1. Disabled when f47=0 */
	vayu_awdl_f47_dwell_init(&ds, false, 40U, 0U);
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));

	/* 2. Enabled with 40 ms dwell, STA associated on ch 161 (Vlad's setup) */
	vayu_awdl_f47_dwell_init(&ds, true, 40U, 0U);
	CHECK(ds.enabled && ds.dwell_ms == 40U);

	/* Every single STA safety guard MUST block dwell */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 161U, true,  false, false, false, 0U, 149U, true, true, freqs, &nfreqs)); /* joining */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 161U, false, true,  false, false, 0U, 149U, true, true, freqs, &nfreqs)); /* iOS scan */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 161U, false, false, true,  false, 0U, 149U, true, true, freqs, &nfreqs)); /* SoftAP up */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 161U, false, false, false, true,  0U, 149U, true, true, freqs, &nfreqs)); /* display off */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 161U, false, false, false, false, 1U, 149U, true, true, freqs, &nfreqs)); /* STA TX fail */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 149U, false, false, false, false, 0U, 149U, true, true, freqs, &nfreqs)); /* already on 149 */

	/* Healthy STA on ch 161 -> single-channel dwell #1 on 5745 MHz (ch 149)! */
	CHECK(vayu_awdl_f47_dwell_should_start(&ds, 5000ULL, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	CHECK(nfreqs == 1U && freqs[0] == 5745U);
	CHECK(ds.in_flight && ds.dwells_req == 1U);

	/* Build & validate WMI_START_SCAN_CMDID (0x3001) wire format */
	uint32_t clen = vayu_awdl_f47_build_dwell_scan_cmd(cmd, sizeof(cmd), 0U, freqs, nfreqs, ds.dwell_ms);
	CHECK(clen == 4U + 4U + 100U + 4U + 4U + 4U + 4U + 8U + 4U);
	CHECK(vayu_awdl_f47_rd32(cmd + 0U) == VAYU_AWDL_F47_WMI_CMD_START_SCAN);
	CHECK(vayu_awdl_f47_rd16(cmd + 4U) == 100U);
	CHECK(vayu_awdl_f47_rd16(cmd + 6U) == VAYU_AWDL_F47_TAG_START_SCAN_CMD);
	CHECK(vayu_awdl_f47_rd32(cmd + 8U) == VAYU_AWDL_F47_SCAN_ID);
	CHECK(vayu_awdl_f47_rd32(cmd + 12U) == VAYU_AWDL_F47_SCAN_REQ_ID);
	CHECK(vayu_awdl_f47_rd32(cmd + 16U) == 0U);   /* vdev 0 */
	CHECK(vayu_awdl_f47_rd32(cmd + 20U) == 1U);   /* low priority */
	CHECK(vayu_awdl_f47_rd32(cmd + 32U) == 40U);  /* dwell_time_passive = 40 ms */
	CHECK(vayu_awdl_f47_rd32(cmd + 72U) == 1U);   /* num_chan = 1 */
	CHECK(vayu_awdl_f47_rd32(cmd + 112U) == 5745U);

	/* iOS scan_id (0xa001) MUST be ignored (returns false) */
	CHECK(!vayu_awdl_f47_dwell_on_scan_event(&ds, VAYU_AWDL_F47_SCAN_EV_COMPLETED, 0U, 5745U, 0xa001U, 5010ULL, &tx_freq));
	CHECK(ds.in_flight && tx_freq == 0U);

	/* AWDL scan_id (0xa047): STARTED -> FOREIGN_CHANNEL -> FOREIGN_EXIT -> COMPLETED */
	CHECK(vayu_awdl_f47_dwell_on_scan_event(&ds, VAYU_AWDL_F47_SCAN_EV_STARTED, 0U, 0U, 0xa047U, 5002ULL, &tx_freq));
	CHECK(tx_freq == 0U && !ds.foreign_active);

	CHECK(vayu_awdl_f47_dwell_on_scan_event(&ds, VAYU_AWDL_F47_SCAN_EV_FOREIGN, 0U, 5745U, 0xa047U, 5005ULL, &tx_freq));
	CHECK(ds.foreign_active && ds.foreign_freq == 5745U && tx_freq == 5745U && ds.offchan_tx_triggers == 1U);
	CHECK(vayu_awdl_f47_mgmt_tx_freq(161U, 149U, ds.foreign_active, ds.foreign_freq, true) == 5745U);

	CHECK(vayu_awdl_f47_dwell_on_scan_event(&ds, VAYU_AWDL_F47_SCAN_EV_FOREIGN_EXIT, 0U, 5745U, 0xa047U, 5045ULL, &tx_freq));
	CHECK(!ds.foreign_active && ds.foreign_freq == 0U);

	CHECK(vayu_awdl_f47_dwell_on_scan_event(&ds, VAYU_AWDL_F47_SCAN_EV_COMPLETED, 0U, 0U, 0xa047U, 5048ULL, &tx_freq));
	CHECK(!ds.in_flight && ds.dwells_ok == 1U && ds.dwells_fail == 0U);

	/* Cooldown (< 2000 ms) blocks immediate re-dwell */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, 6500ULL, 161U, false, false, false, false, 0U, 149U, true, true, freqs, &nfreqs));

	/* Weighted cycle across next 3 dwells: 5745 -> 5220 -> 2437 */
	uint16_t expected_seq[3] = { 5745U, 5220U, 2437U };
	uint64_t t = 7100ULL;
	for (int i = 0; i < 3; i++) {
		CHECK(vayu_awdl_f47_dwell_should_start(&ds, t, 161U, false, false, false, false, 0U,
		    149U, true, true, freqs, &nfreqs));
		CHECK(nfreqs == 1U && freqs[0] == expected_seq[i]);
		CHECK(vayu_awdl_f47_dwell_on_scan_event(&ds, VAYU_AWDL_F47_SCAN_EV_COMPLETED, 0U, 0U, 0xa047U, t + 45ULL, &tx_freq));
		t += 2100ULL;
	}

	/* Stuck-scan watchdog + backoff recovery */
	CHECK(vayu_awdl_f47_dwell_should_start(&ds, t, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	CHECK(ds.in_flight);
	/* 200 ms later: still waiting */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, t + 200ULL, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	/* 1000 ms later: watchdog trips, clears in_flight, doubles backoff to 4000 ms */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, t + 1000ULL, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	CHECK(!ds.in_flight && ds.dwells_timeout == 1U && ds.backoff_ms == 4000U);
	/* 3000 ms after timeout: still in 4000 ms backoff */
	CHECK(!vayu_awdl_f47_dwell_should_start(&ds, t + 4000ULL, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	/* 4100 ms after timeout: allowed again, and clean COMPLETED resets backoff to 2000 ms */
	CHECK(vayu_awdl_f47_dwell_should_start(&ds, t + 5100ULL, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	CHECK(vayu_awdl_f47_dwell_on_scan_event(&ds, VAYU_AWDL_F47_SCAN_EV_COMPLETED, 0U, 0U, 0xa047U, t + 5145ULL, &tx_freq));
	CHECK(ds.backoff_ms == VAYU_AWDL_F47_DWELL_INTERVAL_MS);

	/* STA idle (sta_chan == 0): bursts all 3 permitted social channels [5745, 5220, 2437] */
	vayu_awdl_f47_dwell_init(&ds, true, 40U, 0U);
	CHECK(vayu_awdl_f47_dwell_should_start(&ds, 1000ULL, 0U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	CHECK(nfreqs == 3U && freqs[0] == 5745U && freqs[1] == 5220U && freqs[2] == 2437U);

	/* Pinned channel override (vayu_awdl_chan=149) only scans 5745 */
	vayu_awdl_f47_dwell_init(&ds, true, 40U, 149U);
	CHECK(vayu_awdl_f47_dwell_should_start(&ds, 1000ULL, 161U, false, false, false, false, 0U,
	    149U, true, true, freqs, &nfreqs));
	CHECK(nfreqs == 1U && freqs[0] == 5745U);

	g_tests_passed++;
	return 0;
}

int
main(void)
{
	if (test_config_resolution() != 0) return 1;
	if (test_wmi_0x7006_parser_and_routing() != 0) return 1;
	if (test_5ghz_social_channel_and_opclass() != 0) return 1;
	if (test_action_rx_classification() != 0) return 1;
	if (test_dwell_scheduler() != 0) return 1;

	printf("[F47-03] ALL %u TEST SUITES PASSED (0x7006/0x1a7, 5 GHz ch 149/44 OPCLASS, Action RX, STA-safe dwell)\n",
	    g_tests_passed);
	return 0;
}

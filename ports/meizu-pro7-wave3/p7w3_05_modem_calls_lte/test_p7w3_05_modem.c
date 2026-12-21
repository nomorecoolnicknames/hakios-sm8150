/*
 * test_p7w3_05_modem.c — Host C11 ASan/UBSan test suite (200+ assertions) for
 * Meizu PRO 7 Cellular Modem iOS 16.5 Bridge (CCMNI1 -> pdp_ip0, UART2 ->
 * /dev/mtk-at, SIM/Network/PDP/Voice +ECPI/SMS PDU FSM, MTK_AFE PCM2/MOD_DAI
 * audio handoff, ctshimd/apphangd ABI, and meizu_ccci=0 inert guarantees).
 *
 * Uses strictly synthetic 001-01 PLMN, 55501xx test numbers, and RFC IPs.
 */

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_modem_ios_bridge_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr) do { \
	if (expr) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

static void
make_ipv4_pkt(uint8_t *buf, uint16_t total_len, uint8_t ihl_words)
{
	memset(buf, 0, total_len);
	buf[0] = (uint8_t)(0x40u | (ihl_words & 0x0Fu));
	buf[2] = (uint8_t)((total_len >> 8) & 0xFFu);
	buf[3] = (uint8_t)(total_len & 0xFFu);
	buf[8] = 64u;  /* TTL */
	buf[9] = 17u;  /* UDP */
	buf[12] = 10u; buf[13] = 0u; buf[14] = 0u; buf[15] = 2u;
	buf[16] = 198u; buf[17] = 51u; buf[18] = 100u; buf[19] = 53u;
}

static void
make_ipv6_pkt(uint8_t *buf, uint16_t payload_len)
{
	size_t total = 40u + (size_t)payload_len;
	memset(buf, 0, total);
	buf[0] = 0x60u;
	buf[4] = (uint8_t)((payload_len >> 8) & 0xFFu);
	buf[5] = (uint8_t)(payload_len & 0xFFu);
	buf[6] = 17u; /* UDP */
	buf[7] = 64u; /* Hop limit */
}

/* 1. Boot-arg meizu_ccci=0 inert & gating guarantees */
static void
test_boot_arg_zero_interference(void)
{
	CHECK(mtk_pro7_mode_is_inert(0u) == true);
	CHECK(mtk_pro7_mode_may_register_devs(0u) == false);
	CHECK(mtk_pro7_mode_may_attach_pdp(0u) == false);
	CHECK(mtk_pro7_mode_may_write_mmio(0u) == false);

	CHECK(mtk_pro7_mode_is_inert(1u) == false);
	CHECK(mtk_pro7_mode_may_register_devs(1u) == true);
	CHECK(mtk_pro7_mode_may_attach_pdp(1u) == false);
	CHECK(mtk_pro7_mode_may_write_mmio(1u) == false);

	CHECK(mtk_pro7_mode_is_inert(2u) == false);
	CHECK(mtk_pro7_mode_may_register_devs(2u) == true);
	CHECK(mtk_pro7_mode_may_attach_pdp(2u) == true);
	CHECK(mtk_pro7_mode_may_write_mmio(2u) == true);
}

/* 2. CCMNI1 (CH 20/22) raw IPv4/IPv6 pdp_ip0 path, MTU 1410, ring accounting */
static void
test_ccmni1_ipv4_ipv6_and_drops(void)
{
	mtk_ccmni_bridge_t b;
	mtk_ccmni_bridge_init(&b, MTK_PRO7_PDP_DEFAULT_MTU, 4u);
	CHECK(b.mtu == 1410u);
	CHECK(b.tx_ring_cap == 4u);
	CHECK(b.rx_ring_cap == 4u);
	CHECK(b.rx_ring_armed == 4u);
	CHECK(b.pdp_up == false);

	uint8_t ip4[64];
	make_ipv4_pkt(ip4, sizeof(ip4), 5u);
	uint8_t frame[MTK_PRO7_CCMNI_MAX_FRAME];
	size_t flen = 0u;

	/* Down interface must drop cleanly */
	CHECK(mtk_ccmni_tx_encap(&b, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_ERR_DOWN);
	CHECK(b.tx_drops == 1u);
	CHECK(b.tx_pkts == 0u);

	/* Bring PDP up */
	b.pdp_up = true;
	CHECK(mtk_ccmni_tx_encap(&b, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_OK);
	CHECK(flen == MTK_CCCI_HEADER_SIZE + sizeof(ip4));
	CHECK(b.tx_pkts == 1u);
	CHECK(b.tx_v4 == 1u);
	CHECK(b.tx_v6 == 0u);
	CHECK(b.tx_bytes == sizeof(ip4));
	CHECK(b.tx_ring_used == 1u);

	ccci_header_t hdr;
	mtk_ccci_hdr_decode(frame, &hdr);
	CHECK(hdr.channel == CCCI_CCMNI1_TX);
	CHECK(hdr.data[1] == (uint32_t)flen);
	CHECK((hdr.seq_assert & MTK_CCCI_SEQ_MASK) == 0u);

	/* IPv6 TX encap */
	uint8_t ip6[80];
	make_ipv6_pkt(ip6, 40u);
	CHECK(mtk_ccmni_tx_encap(&b, ip6, sizeof(ip6), frame, sizeof(frame), &flen) == MTK_IP_OK);
	CHECK(flen == MTK_CCCI_HEADER_SIZE + sizeof(ip6));
	CHECK(b.tx_pkts == 2u);
	CHECK(b.tx_v6 == 1u);
	CHECK(b.tx_ring_used == 2u);

	/* Fill remaining 2 TX ring slots, then verify ring full drop */
	CHECK(mtk_ccmni_tx_encap(&b, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_OK);
	CHECK(mtk_ccmni_tx_encap(&b, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_OK);
	CHECK(b.tx_ring_used == 4u);
	CHECK(mtk_ccmni_tx_encap(&b, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_ERR_RING_FULL);
	CHECK(b.tx_ring_full_drops == 1u);
	CHECK(mtk_ccmni_tx_reclaim(&b, 3u) == 3u);
	CHECK(b.tx_ring_used == 1u);
	CHECK(mtk_ccmni_tx_reclaim(&b, 10u) == 1u);
	CHECK(b.tx_ring_used == 0u);

	/* MTU 1410 boundary: 1410 accepted, 1411 dropped */
	uint8_t big_ok[1410];
	make_ipv4_pkt(big_ok, 1410u, 5u);
	CHECK(mtk_ccmni_tx_encap(&b, big_ok, sizeof(big_ok), frame, sizeof(frame), &flen) == MTK_IP_OK);
	CHECK(mtk_ccmni_tx_reclaim(&b, 1u) == 1u);

	uint8_t big_bad[1411];
	make_ipv4_pkt(big_bad, 1411u, 5u);
	CHECK(mtk_ccmni_tx_encap(&b, big_bad, sizeof(big_bad), frame, sizeof(frame), &flen) == MTK_IP_ERR_MTU);
	CHECK(b.tx_mtu_drops == 1u);

	/* MTU adjustment bounds */
	CHECK(mtk_ccmni_set_mtu(&b, 575u) == false);
	CHECK(mtk_ccmni_set_mtu(&b, 1501u) == false);
	CHECK(mtk_ccmni_set_mtu(&b, 1400u) == true);
	CHECK(b.mtu == 1400u);
	CHECK(mtk_ccmni_set_mtu(&b, MTK_PRO7_PDP_DEFAULT_MTU) == true);

	/* RX decap: valid IPv4 & IPv6 on CH 20 */
	CHECK(mtk_ccmni_tx_encap(&b, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_OK);
	mtk_ccci_le16_put(frame + 8, CCCI_CCMNI1_RX);
	const uint8_t *out_ip = NULL;
	size_t out_len = 0u;
	uint8_t ver = 0u;
	CHECK(mtk_ccmni_rx_decap(&b, frame, flen, &out_ip, &out_len, &ver) == MTK_IP_OK);
	CHECK(ver == 4u && out_len == sizeof(ip4) && out_ip == frame + MTK_CCCI_HEADER_SIZE);
	CHECK(b.rx_pkts == 1u && b.rx_v4 == 1u && b.rx_ring_armed == 3u);

	CHECK(mtk_ccmni_tx_encap(&b, ip6, sizeof(ip6), frame, sizeof(frame), &flen) == MTK_IP_OK);
	mtk_ccci_le16_put(frame + 8, CCCI_CCMNI1_RX);
	CHECK(mtk_ccmni_rx_decap(&b, frame, flen, &out_ip, &out_len, &ver) == MTK_IP_OK);
	CHECK(ver == 6u && out_len == sizeof(ip6) && b.rx_v6 == 1u);
	CHECK(mtk_ccmni_rx_rearm(&b, 2u) == 2u);
	CHECK(b.rx_ring_armed == 4u);

	/* RX rejection tests: wrong channel, runt, bad IP version (0x50, 0x00, 0xF0), bad IHL, bad len */
	mtk_ccci_le16_put(frame + 8, CCCI_UART2_RX);
	CHECK(mtk_ccmni_rx_decap(&b, frame, flen, &out_ip, &out_len, &ver) == MTK_IP_ERR_CHANNEL);
	CHECK(b.rx_channel_drops == 1u);

	uint8_t runt[16];
	memset(runt, 0, sizeof(runt));
	CHECK(mtk_ccmni_rx_decap(&b, runt, sizeof(runt), &out_ip, &out_len, &ver) == MTK_IP_ERR_RUNT);
	CHECK(b.rx_runt_drops == 1u);

	/* Bad IP versions */
	uint8_t bad_ver[40];
	memset(bad_ver, 0, sizeof(bad_ver));
	bad_ver[0] = 0x55u;
	CHECK(mtk_pro7_validate_raw_ip(bad_ver, sizeof(bad_ver), 1410u, &ver) == MTK_IP_ERR_VERSION);
	bad_ver[0] = 0x00u;
	CHECK(mtk_pro7_validate_raw_ip(bad_ver, sizeof(bad_ver), 1410u, &ver) == MTK_IP_ERR_VERSION);
	bad_ver[0] = 0xF0u;
	CHECK(mtk_pro7_validate_raw_ip(bad_ver, sizeof(bad_ver), 1410u, &ver) == MTK_IP_ERR_VERSION);

	/* IPv4 runt (19B), bad IHL (4*4=16B), total_len > buf_len */
	uint8_t bad_v4[24];
	make_ipv4_pkt(bad_v4, 24u, 5u);
	CHECK(mtk_pro7_validate_raw_ip(bad_v4, 19u, 1410u, &ver) == MTK_IP_ERR_RUNT);
	make_ipv4_pkt(bad_v4, 24u, 4u);
	CHECK(mtk_pro7_validate_raw_ip(bad_v4, 24u, 1410u, &ver) == MTK_IP_ERR_MALFORMED);
	make_ipv4_pkt(bad_v4, 24u, 5u);
	bad_v4[2] = 0x01u; /* total_len = 280 > 24 */
	CHECK(mtk_pro7_validate_raw_ip(bad_v4, 24u, 1410u, &ver) == MTK_IP_ERR_MALFORMED);

	/* IPv6 runt (39B) and truncated payload_len */
	uint8_t bad_v6[44];
	make_ipv6_pkt(bad_v6, 4u);
	CHECK(mtk_pro7_validate_raw_ip(bad_v6, 39u, 1410u, &ver) == MTK_IP_ERR_RUNT);
	bad_v6[5] = 20u; /* 40 + 20 > 44 */
	CHECK(mtk_pro7_validate_raw_ip(bad_v6, 44u, 1410u, &ver) == MTK_IP_ERR_MALFORMED);

	/* Halted TX rejects cleanly */
	b.tx_halted = true;
	CHECK(mtk_ccmni_tx_encap(&b, ip4, sizeof(ip4), frame, sizeof(frame), &flen) == MTK_IP_ERR_DOWN);
}

/* 3. UART2 (CH 10/12) AT framing, chunked line assembly, SMS prompt, URC demux */
static void
test_uart2_at_stream_and_urc_demux(void)
{
	mtk_uart2_stream_t s;
	mtk_uart2_stream_init(&s);
	CHECK(mtk_uart2_poll_readable(&s) == false);
	CHECK(mtk_uart2_poll_writable(&s) == true);
	CHECK(mtk_uart2_poll_urc_ready(&s) == false);

	/* TX encap into CCCI_UART2_TX (CH 12) */
	CHECK(mtk_uart2_write_at(&s, "AT+CPIN?\r", 9u) == true);
	uint8_t tx_frame[128];
	size_t tx_len = mtk_uart2_encap_next_tx(&s, tx_frame, sizeof(tx_frame));
	CHECK(tx_len == MTK_CCCI_HEADER_SIZE + 9u);
	ccci_header_t hdr;
	mtk_ccci_hdr_decode(tx_frame, &hdr);
	CHECK(hdr.channel == CCCI_UART2_TX);
	CHECK(hdr.data[1] == (uint32_t)tx_len);
	CHECK(memcmp(tx_frame + MTK_CCCI_HEADER_SIZE, "AT+CPIN?\r", 9u) == 0);

	/* Feed RX across split CCCI_UART2_RX (CH 10) chunks */
	const char *chunk1 = "\r\n+ESIM";
	const char *chunk2 = "S: 1,0\r\n+CEREG: 1,\"0001\",\"0002\",7\r\n";
	const char *chunk3 = "+CEREG: 2,1,\"0001\",\"0002\",7\r\nOK\r\n> ";

	uint8_t rx_frame[256];
	hdr.data[0] = 0u;
	hdr.channel = CCCI_UART2_RX;
	hdr.seq_assert = 1u;
	hdr.reserved = 0u;

	hdr.data[1] = (uint32_t)(MTK_CCCI_HEADER_SIZE + strlen(chunk1));
	mtk_ccci_hdr_encode(rx_frame, &hdr);
	memcpy(rx_frame + MTK_CCCI_HEADER_SIZE, chunk1, strlen(chunk1));
	CHECK(mtk_uart2_feed_ccci_rx(&s, rx_frame, hdr.data[1]) == true);
	CHECK(s.rx_lines == 0u); /* Partial line buffered */

	hdr.data[1] = (uint32_t)(MTK_CCCI_HEADER_SIZE + strlen(chunk2));
	mtk_ccci_hdr_encode(rx_frame, &hdr);
	memcpy(rx_frame + MTK_CCCI_HEADER_SIZE, chunk2, strlen(chunk2));
	CHECK(mtk_uart2_feed_ccci_rx(&s, rx_frame, hdr.data[1]) == true);
	CHECK(s.rx_lines == 2u);
	CHECK(s.rx_urcs == 2u);
	CHECK(mtk_uart2_poll_urc_ready(&s) == true);

	hdr.data[1] = (uint32_t)(MTK_CCCI_HEADER_SIZE + strlen(chunk3));
	mtk_ccci_hdr_encode(rx_frame, &hdr);
	memcpy(rx_frame + MTK_CCCI_HEADER_SIZE, chunk3, strlen(chunk3));
	CHECK(mtk_uart2_feed_ccci_rx(&s, rx_frame, hdr.data[1]) == true);
	CHECK(s.rx_lines == 5u);
	CHECK(s.rx_urcs == 2u); /* +CEREG: 2,1,... is solicited, OK is solicited, "> " is prompt */

	/* Verify URC demux queue */
	mtk_at_line_t ln;
	CHECK(mtk_at_ring_pop(&s.rx_urc_q, &ln) && strcmp(ln.text, "+ESIMS: 1,0") == 0);
	CHECK(mtk_at_ring_pop(&s.rx_urc_q, &ln) && strcmp(ln.text, "+CEREG: 1,\"0001\",\"0002\",7") == 0);
	CHECK(mtk_at_ring_pop(&s.rx_urc_q, &ln) == false);

	/* Verify solicited queue includes prompt */
	CHECK(mtk_at_ring_pop(&s.rx_resp_q, &ln) && strcmp(ln.text, "+CEREG: 2,1,\"0001\",\"0002\",7") == 0);
	CHECK(mtk_at_ring_pop(&s.rx_resp_q, &ln) && strcmp(ln.text, "OK") == 0);
	CHECK(mtk_at_ring_pop(&s.rx_resp_q, &ln) && ln.cls == MTK_AT_LINE_PROMPT && strcmp(ln.text, "> ") == 0);

	/* Overlong line (> MTK_AT_LINE_MAX) is dropped safely without corrupting next line */
	uint8_t huge[MTK_AT_LINE_MAX + 40u];
	memset(huge, 'A', sizeof(huge) - 6u);
	memcpy(huge + sizeof(huge) - 6u, "\r\nOK\r\n", 6u);
	(void)mtk_uart2_feed_rx_bytes(&s, huge, sizeof(huge));
	CHECK(s.rx_overflow_lines == 1u);
	CHECK(mtk_at_ring_pop(&s.rx_resp_q, &ln) && strcmp(ln.text, "OK") == 0);

	/* Wrong CCCI channel rejected */
	hdr.channel = CCCI_CCMNI1_RX;
	mtk_ccci_hdr_encode(rx_frame, &hdr);
	CHECK(mtk_uart2_feed_ccci_rx(&s, rx_frame, hdr.data[1]) == false);
	CHECK(s.rx_bad_frames == 1u);
}

/* 4. SIM, Network, Operator, Signal (dBm/bars) & LTE PDP FSM */
static void
test_sim_network_signal_pdp_fsm(void)
{
	mtk_modem_fsm_t m;
	mtk_modem_fsm_init(&m);
	CHECK(m.sim_state == MTK_SIM_ABSENT);
	CHECK(m.reg_state == MTK_REG_NOT_REGISTERED);
	CHECK(m.signal_dbm == INT32_MIN);

	/* Builders */
	char cmd[128];
	CHECK(mtk_at_build_cpin_query(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "AT+CPIN?\r") == 0);
	CHECK(mtk_at_build_creg_query(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "AT+CREG?\r") == 0);
	CHECK(mtk_at_build_cereg_query(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "AT+CEREG?\r") == 0);
	CHECK(mtk_at_build_cops_query(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "AT+COPS?\r") == 0);
	CHECK(mtk_at_build_csq_query(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "AT+CSQ\r") == 0);
	CHECK(mtk_at_build_cgdcont(cmd, sizeof(cmd), 1u, "IP", "test.apn") > 0u &&
	      strcmp(cmd, "AT+CGDCONT=1,\"IP\",\"test.apn\"\r") == 0);
	CHECK(mtk_at_build_cgact(cmd, sizeof(cmd), true, 1u) > 0u && strcmp(cmd, "AT+CGACT=1,1\r") == 0);
	CHECK(mtk_at_build_cgpaddr(cmd, sizeof(cmd), 1u) > 0u && strcmp(cmd, "AT+CGPADDR=1\r") == 0);
	CHECK(mtk_at_build_cgcontrdp(cmd, sizeof(cmd), 1u) > 0u && strcmp(cmd, "AT+CGCONTRDP=1\r") == 0);

	/* Reject AT injection in APN / invalid PDP type */
	CHECK(mtk_at_build_cgdcont(cmd, sizeof(cmd), 1u, "IP", "bad\"apn") == 0u);
	CHECK(mtk_at_build_cgdcont(cmd, sizeof(cmd), 1u, "BAD", "test.apn") == 0u);
	CHECK(mtk_at_build_cgdcont(cmd, sizeof(cmd), 0u, "IP", "test.apn") == 0u);

	/* SIM transitions */
	CHECK(mtk_modem_parse_at_line(&m, "+ESIMS: 1,0", 11u) == true);
	CHECK(m.sim_known && m.sim_state == MTK_SIM_PRESENT);
	CHECK(mtk_modem_parse_at_line(&m, "+CPIN: SIM PIN", 14u) == true);
	CHECK(m.sim_state == MTK_SIM_PIN_REQUIRED);
	CHECK(mtk_modem_parse_at_line(&m, "+CPIN: READY", 12u) == true);
	CHECK(m.sim_state == MTK_SIM_READY);

	/* Registration & roaming transitions */
	CHECK(mtk_modem_parse_at_line(&m, "+CEREG: 2,2", 11u) == true);
	CHECK(m.reg_state == MTK_REG_SEARCHING && m.roaming == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CEREG: 2,3", 11u) == true);
	CHECK(m.reg_state == MTK_REG_DENIED);
	CHECK(mtk_modem_parse_at_line(&m, "+CEREG: 5,\"00AA\",\"01234567\",7", 31u) == true);
	CHECK(m.reg_state == MTK_REG_REGISTERED && m.roaming == true);
	CHECK(m.lac == 0x00AAu && m.cid == 0x01234567u && m.radio == MTK_RADIO_LTE);
	CHECK(mtk_modem_parse_at_line(&m, "+CEREG: 2,1,\"0010\",\"0000ABCD\",7", 33u) == true);
	CHECK(m.reg_state == MTK_REG_REGISTERED && m.roaming == false);

	/* Operator numeric + alpha */
	CHECK(mtk_modem_parse_at_line(&m, "+COPS: 0,2,\"00101\",7", 20u) == true);
	CHECK(m.mcc == 1u && m.mnc == 1u && m.radio == MTK_RADIO_LTE);
	CHECK(mtk_modem_parse_at_line(&m, "+COPS: 0,0,\"TestPLMN\",7", 23u) == true);
	CHECK(strcmp(m.operator_name, "TestPLMN") == 0);

	/* CSQ -> dBm & iOS 5-bar curve */
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 31,0", 10u) == true);
	CHECK(m.signal_dbm == -51 && m.signal_bars == 5u);
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 16,0", 10u) == true);
	CHECK(m.signal_dbm == -81 && m.signal_bars == 4u);
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 10,0", 10u) == true);
	CHECK(m.signal_dbm == -93 && m.signal_bars == 3u);
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 5,0", 9u) == true);
	CHECK(m.signal_dbm == -103 && m.signal_bars == 2u);
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 1,0", 9u) == true);
	CHECK(m.signal_dbm == -111 && m.signal_bars == 1u);
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 99,99", 11u) == true);
	CHECK(m.has_signal == false && m.signal_dbm == INT32_MIN && m.signal_bars == 0u);
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 20,0", 10u) == true);
	CHECK(m.signal_dbm == -73 && m.signal_bars == 5u);

	/* PDP activation & dynamic params */
	CHECK(mtk_modem_parse_at_line(&m, "+CGPADDR: 1,\"10.0.0.2\",\"2001:db8::2\"", 36u) == true);
	CHECK(m.pdp.active && m.pdp.has_ipv4 && m.pdp.has_ipv6);
	CHECK(m.pdp.ipv4_addr == 0x0A000002u && strcmp(m.pdp.ipv4_str, "10.0.0.2") == 0);
	CHECK(strcmp(m.pdp.ipv6_str, "2001:db8::2") == 0);

	const char *rdp = "+CGCONTRDP: 1,5,\"test.apn\",\"10.0.0.2.255.255.255.0\",\"10.0.0.1\",\"198.51.100.53\",\"198.51.100.54\"";
	CHECK(mtk_modem_parse_at_line(&m, rdp, strlen(rdp)) == true);
	CHECK(m.pdp.ipv4_mask == 0xFFFFFF00u);
	CHECK(m.pdp.ipv4_gw == 0x0A000001u && strcmp(m.pdp.gw_str, "10.0.0.1") == 0);
	CHECK(m.pdp.ipv4_dns1 == 0xC6336435u && strcmp(m.pdp.dns1_str, "198.51.100.53") == 0);
	CHECK(m.pdp.ipv4_dns2 == 0xC6336436u && strcmp(m.pdp.dns2_str, "198.51.100.54") == 0);

	/* Binary ctshimd 152-byte record export */
	mtk_vayu_cell_record_t rec;
	mtk_modem_export_cell_record(&m, 12345u, &rec);
	CHECK(sizeof(rec) == 152u);
	CHECK(rec.magic == 0x43454C4Cu && rec.version == 1u && rec.size == 152u);
	CHECK(rec.updated_ms == 12345u && rec.mcc == 1u && rec.mnc == 1u);
	CHECK(rec.signal_dbm == -73 && rec.radio == MTK_RADIO_LTE);
	CHECK((rec.flags & (MTK_VAYU_CELL_FLAG_CARD_STATUS | MTK_VAYU_CELL_FLAG_SERVING |
	                    MTK_VAYU_CELL_FLAG_SIGNAL | MTK_VAYU_CELL_FLAG_OPERATOR)) ==
	      (MTK_VAYU_CELL_FLAG_CARD_STATUS | MTK_VAYU_CELL_FLAG_SERVING |
	       MTK_VAYU_CELL_FLAG_SIGNAL | MTK_VAYU_CELL_FLAG_OPERATOR));

	/* PDP deactivation URC */
	CHECK(mtk_modem_parse_at_line(&m, "+CGEV: NW PDN DEACT 1", 21u) == true);
	CHECK(m.pdp.active == false && m.pdp.has_ipv4 == false);
}

/* 5. Voice calls (+ECPI, +CLCC, +CLIP, ATD/ATA/ATH/VTS) & MTK_AFE PCM2/MOD_DAI */
static void
test_voice_ecpi_lifecycle_and_pcm_handoff(void)
{
	mtk_modem_fsm_t m;
	mtk_modem_fsm_init(&m);
	m.radio = MTK_RADIO_LTE;
	m.reg_state = MTK_REG_REGISTERED;

	/* Builders & injection rejection */
	char cmd[64];
	CHECK(mtk_at_build_dial(cmd, sizeof(cmd), "5550100") > 0u && strcmp(cmd, "ATD5550100;\r") == 0);
	CHECK(mtk_at_build_dial(cmd, sizeof(cmd), "+15550100") > 0u && strcmp(cmd, "ATD+15550100;\r") == 0);
	CHECK(mtk_at_build_dial(cmd, sizeof(cmd), "555;AT+CFUN=0") == 0u);
	CHECK(mtk_at_build_dial(cmd, sizeof(cmd), "555+100") == 0u);
	CHECK(mtk_at_build_answer(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "ATA\r") == 0);
	CHECK(mtk_at_build_hangup(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "ATH\r") == 0);
	CHECK(mtk_at_build_dtmf(cmd, sizeof(cmd), '5') > 0u && strcmp(cmd, "AT+VTS=\"5\"\r") == 0);
	CHECK(mtk_at_build_dtmf(cmd, sizeof(cmd), 'Z') == 0u);

	/* MO call via +ECPI: 130 (DIALING) -> 2 (ALERTING) -> 131 (TCH) -> 6 (ACTIVE) -> 133 (IDLE) */
	CHECK(m.pcm.state == MTK_VOICE_PCM_OFF);
	const char *e130 = "+ECPI: 1,130,0,0,0,0,\"5550100\",129";
	CHECK(mtk_modem_parse_at_line(&m, e130, strlen(e130)) == true);
	CHECK(m.call_count == 1u && m.calls[0].id == 1u && m.calls[0].state == MTK_CALL_DIALING);
	CHECK(m.calls[0].direction == MTK_CALL_DIR_MO && strcmp(m.calls[0].number, "5550100") == 0);
	CHECK(m.pcm.state == MTK_VOICE_PCM_ARMED);
	CHECK(m.pcm.sample_rate_hz == 16000u && m.pcm.is_wideband == true);
	CHECK((m.pcm.pcm2_intf_con & (MTK_PCM2_EN_BIT | MTK_PCM2_MODE_16K)) == (MTK_PCM2_EN_BIT | MTK_PCM2_MODE_16K));
	CHECK(m.pcm.route == MTK_VOICE_ROUTE_EARPIECE);

	const char *e2 = "+ECPI: 1,2,1,0,0,0,\"5550100\",129";
	CHECK(mtk_modem_parse_at_line(&m, e2, strlen(e2)) == true);
	CHECK(m.calls[0].state == MTK_CALL_ALERTING);
	CHECK(m.pcm.state == MTK_VOICE_PCM_ARMED);

	const char *e131 = "+ECPI: 1,131,0,1,0,0,\"5550100\",129";
	CHECK(mtk_modem_parse_at_line(&m, e131, strlen(e131)) == true);
	CHECK(m.pcm.tch_ready == true && m.pcm.state == MTK_VOICE_PCM_ACTIVE);
	CHECK(m.pcm.afe_conn12_val == (1u << 14));

	const char *e6 = "+ECPI: 1,6,0,1,0,0,\"5550100\",129";
	CHECK(mtk_modem_parse_at_line(&m, e6, strlen(e6)) == true);
	CHECK(m.calls[0].state == MTK_CALL_ACTIVE && m.pcm.state == MTK_VOICE_PCM_ACTIVE);

	/* Route change to speaker & headset */
	uint32_t seq_before = m.pcm.handoff_seq;
	CHECK(mtk_modem_set_voice_route(&m, MTK_VOICE_ROUTE_SPEAKER) == true);
	CHECK(m.pcm.route == MTK_VOICE_ROUTE_SPEAKER && m.pcm.handoff_seq == seq_before + 1u);
	CHECK(mtk_modem_set_voice_route(&m, MTK_VOICE_ROUTE_HEADSET) == true);
	CHECK(m.pcm.route == MTK_VOICE_ROUTE_HEADSET);
	CHECK(mtk_modem_set_voice_route(&m, MTK_VOICE_ROUTE_NONE) == false);

	/* Hold via +CLCC */
	const char *clcc_hold = "+CLCC: 1,0,1,0,0,\"5550100\",129";
	CHECK(mtk_modem_parse_at_line(&m, clcc_hold, strlen(clcc_hold)) == true);
	CHECK(m.calls[0].state == MTK_CALL_HELD && m.pcm.state == MTK_VOICE_PCM_HELD);

	/* Disconnect via +ECPI 133 */
	const char *e133 = "+ECPI: 1,133,0,0,0,0,\"5550100\",129";
	CHECK(mtk_modem_parse_at_line(&m, e133, strlen(e133)) == true);
	CHECK(m.call_count == 0u && m.pcm.state == MTK_VOICE_PCM_OFF && m.pcm.pcm2_intf_con == 0u);

	/* MT incoming call via +ECPI 0 + +CLIP + narrowband GSM 8 kHz */
	m.radio = MTK_RADIO_GSM;
	const char *e0_mt = "+ECPI: 2,0,0,0,1,0,\"\",129";
	CHECK(mtk_modem_parse_at_line(&m, e0_mt, strlen(e0_mt)) == true);
	CHECK(m.call_count == 1u && m.calls[0].id == 2u && m.calls[0].state == MTK_CALL_INCOMING);
	CHECK(m.calls[0].direction == MTK_CALL_DIR_MT);
	CHECK(m.pcm.state == MTK_VOICE_PCM_ARMED && m.pcm.sample_rate_hz == 8000u && m.pcm.is_wideband == false);

	const char *clip = "+CLIP: \"5550199\",129";
	CHECK(mtk_modem_parse_at_line(&m, clip, strlen(clip)) == true);
	CHECK(strcmp(m.calls[0].number, "5550199") == 0);

	/* Export vayu_voice_record & verify ioctl encoding */
	mtk_vayu_voice_record_t vrec;
	mtk_modem_export_voice_record(&m, 9999u, &vrec);
	CHECK(vrec.magic == MTK_VOICE_RECORD_MAGIC && vrec.version == 2u);
	CHECK(vrec.calls == 1u && vrec.call[0].id == 2u && vrec.call[0].state == MTK_CALL_INCOMING);
	CHECK(vrec.audio == 1u && vrec.path == 3u && vrec.route == MTK_VOICE_ROUTE_HEADSET);
	CHECK((MTK_VAYU_VOICE_IOC_RECORD & 0xC000FFFFu) == (0xC0000000u | ((uint32_t)'V' << 8) | 1u));

	/* NO CARRIER clears call cleanly */
	CHECK(mtk_modem_parse_at_line(&m, "NO CARRIER", 10u) == true);
	CHECK(m.call_count == 0u && m.pcm.state == MTK_VOICE_PCM_OFF);

	/* /dev/meizu-voice text protocol parsing */
	mtk_voice_cmd_t vc;
	CHECK(mtk_voice_parse_text_cmd("help\n", 5u, &vc) && vc.kind == MTK_VCMD_HELP);
	CHECK(mtk_voice_parse_text_cmd("status\n", 7u, &vc) && vc.kind == MTK_VCMD_STATUS);
	CHECK(mtk_voice_parse_text_cmd("calls\n", 6u, &vc) && vc.kind == MTK_VCMD_CALLS && strcmp(vc.at_cmd, "AT+CLCC\r") == 0);
	CHECK(mtk_voice_parse_text_cmd("dial 5550100\n", 13u, &vc) && vc.kind == MTK_VCMD_DIAL && strcmp(vc.at_cmd, "ATD5550100;\r") == 0);
	CHECK(mtk_voice_parse_text_cmd("answer 2\n", 9u, &vc) && vc.kind == MTK_VCMD_ANSWER && vc.call_id == 2u);
	CHECK(mtk_voice_parse_text_cmd("end 2\n", 6u, &vc) && vc.kind == MTK_VCMD_END && vc.call_id == 2u);
	CHECK(mtk_voice_parse_text_cmd("dtmf 1 #\n", 9u, &vc) && vc.kind == MTK_VCMD_DTMF && strcmp(vc.at_cmd, "AT+VTS=\"#\"\r") == 0);
	CHECK(mtk_voice_parse_text_cmd("route speaker\n", 14u, &vc) && vc.kind == MTK_VCMD_ROUTE && vc.route == MTK_VOICE_ROUTE_SPEAKER);
	CHECK(mtk_voice_parse_text_cmd("route invalid\n", 14u, &vc) == false);
	CHECK(mtk_voice_parse_text_cmd("dial 555;bad\n", 13u, &vc) == false);
}

/* 6. SMS PDU mode (AT+CMGF=0, AT+CMGS, +CMT) & malformed input rejection */
static void
test_sms_pdu_and_malformed_rejection(void)
{
	mtk_modem_fsm_t m;
	mtk_modem_fsm_init(&m);

	char cmd[64];
	CHECK(mtk_at_build_cmgf_pdu(cmd, sizeof(cmd)) > 0u && strcmp(cmd, "AT+CMGF=0\r") == 0);

	char hex[MTK_SMS_PDU_HEX_MAX];
	size_t tpdu_len = 0u;
	CHECK(mtk_sms_encode_submit_pdu("+15550199", "Test SMS 123", hex, sizeof(hex), &tpdu_len) == true);
	CHECK(tpdu_len > 12u && strlen(hex) == (tpdu_len + 1u) * 2u);
	CHECK(mtk_at_build_cmgs_cmd(cmd, sizeof(cmd), tpdu_len) > 0u);
	CHECK(mtk_modem_parse_at_line(&m, "+CMGS: 42", 9u) == true);
	CHECK(m.sms_tx_ok == 1u && m.sms_last_mr == 42u);

	/* Reject invalid submit inputs */
	CHECK(mtk_sms_encode_submit_pdu("badnum", "Hi", hex, sizeof(hex), &tpdu_len) == false);
	CHECK(mtk_sms_encode_submit_pdu("5550199", "", hex, sizeof(hex), &tpdu_len) == false);
	CHECK(mtk_at_build_cmgs_cmd(cmd, sizeof(cmd), 0u) == 0u);
	CHECK(mtk_at_build_cmgs_cmd(cmd, sizeof(cmd), 200u) == 0u);

	/* Incoming +CMT GSM-7 PDU */
	CHECK(mtk_modem_parse_at_line(&m, "+CMT: ,20", 9u) == true);
	CHECK(m.expect_cmt_pdu == true);
	const char *pdu_hi = "00040781550591F900006221124120000002C834";
	CHECK(mtk_modem_parse_at_line(&m, pdu_hi, strlen(pdu_hi)) == true);
	CHECK(m.expect_cmt_pdu == false && m.sms_rx_ok == 1u && m.sms_inbox_count == 1u);
	CHECK(strcmp(m.sms_inbox[0].sender, "5550199") == 0);
	CHECK(strcmp(m.sms_inbox[0].text, "Hi") == 0);
	CHECK(strcmp(m.sms_inbox[0].timestamp, "261221140200") == 0);

	/* Incoming +CMT UCS-2 PDU (DCS=0x08, "OK" = 004F 004B) */
	CHECK(mtk_modem_parse_at_line(&m, "+CMT: \"\",22", 11u) == true);
	const char *pdu_ucs2 = "00040791550591F900086221124120000004004F004B";
	CHECK(mtk_modem_parse_at_line(&m, pdu_ucs2, strlen(pdu_ucs2)) == true);
	CHECK(m.sms_rx_ok == 2u && m.sms_inbox_count == 2u);
	CHECK(strcmp(m.sms_inbox[1].sender, "+5550199") == 0);
	CHECK(strcmp(m.sms_inbox[1].text, "OK") == 0 && m.sms_inbox[1].alphabet == 2u);

	/* Malformed +CMT PDUs rejected safely */
	CHECK(mtk_modem_parse_at_line(&m, "+CMT: ,20", 9u) == true);
	CHECK(mtk_modem_parse_at_line(&m, "ZZZZ_NOT_HEX", 12u) == false);
	CHECK(m.sms_err_count == 1u && m.expect_cmt_pdu == false);

	CHECK(mtk_modem_parse_at_line(&m, "+CMT: ,20", 9u) == true);
	CHECK(mtk_modem_parse_at_line(&m, "00040781550", 11u) == false); /* odd length */
	CHECK(m.sms_err_count == 2u);

	/* Non-DELIVER MTI (0x01 = SMS-SUBMIT) rejected */
	mtk_sms_msg_t dummy;
	const char *bad_mti = "00010781550591F900006221124120000002C834";
	CHECK(mtk_sms_decode_deliver_pdu(bad_mti, strlen(bad_mti), &dummy) == false);

	/* Malformed AT lines rejected without crash/UB */
	uint32_t bad_before = m.malformed_count;
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: 50,0", 10u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CSQ: abc,0", 11u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+ESIMS: 9,0", 11u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CREG: 9", 8u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CGPADDR: 1,\"999.0.0.1\"", 23u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CGPADDR: 0,\"10.0.0.2\"", 22u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+ECPI: 0,6,0,1,0,0", 18u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+ECPI: 1,6,0,1,9,0", 18u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CLCC: 1,0,9,0,0", 16u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CLIP: bad", 10u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CMGS: 999", 10u) == false);
	CHECK(mtk_modem_parse_at_line(&m, "+CPIN: GARBAGE", 14u) == false);
	CHECK(m.malformed_count == bad_before + 12u);
}

int
main(void)
{
	test_boot_arg_zero_interference();
	test_ccmni1_ipv4_ipv6_and_drops();
	test_uart2_at_stream_and_urc_demux();
	test_sim_network_signal_pdp_fsm();
	test_voice_ecpi_lifecycle_and_pcm_handoff();
	test_sms_pdu_and_malformed_rejection();

	printf("test_p7w3_05_modem: %d passed, %d failed\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : 1;
}

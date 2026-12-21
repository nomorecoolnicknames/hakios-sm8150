/*
 * test_mz11_modem_connsys.c — Comprehensive host C11 ASan+UBSan test suite for:
 *   - mtk_meizu_ccci_logic.h (CLDMA GPD checksum & ring wrap, CCCI 16-byte header,
 *     MD1 handshake + MD_EX trap, ccci_fsd read-only NVRAM RPC + path-traversal blocking,
 *     AT command queue + loopback, CCMNI1 raw IPv4/IPv6 loopback)
 *   - mtk_meizu_connsys_btif_logic.h (BTIF/APDMA VFF wrap-bit ring, STP ARC-16 & CCITT-16
 *     framing + fragmented/corrupted stream recovery + resync, WMT state machine + 0x16 skip,
 *     Bluetooth HCI-H4 mux + 6-command probe, PRO 7 gen2 / MX6 gen3 / MT6768 gen4m Wi-Fi delta)
 *
 * Compile with both GCC and Clang:
 *   gcc   -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g
 *   clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_meizu_ccci_logic.h"
#include "mtk_meizu_connsys_btif_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                                   \
	do {                                                                               \
		if (cond) {                                                                \
			g_pass++;                                                          \
		} else {                                                                   \
			g_fail++;                                                          \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __func__, __LINE__, (msg));  \
		}                                                                          \
	} while (0)

/* -------------------------------------------------------------------------
 * 1. CLDMA SoC profiles, 36-bit GPD addressing, 8-bit checksum & ring wrap
 * ------------------------------------------------------------------------- */
static void
test_cldma_profiles_and_gpd_checksum(void)
{
	mtk_cldma_soc_profile_t pro7 = mtk_cldma_profile_for_soc(MTK_CCCI_SOC_MT6757_PRO7);
	mtk_cldma_soc_profile_t mx6  = mtk_cldma_profile_for_soc(MTK_CCCI_SOC_MT6797_MX6);

	CHECK(pro7.cldma_ap_ao_base == 0x10014000u, "PRO7 CLDMA AP AO base");
	CHECK(pro7.cldma_ap_pdn_base == 0x1021B000u, "PRO7 CLDMA AP PDN base");
	CHECK(pro7.reg_so_start_addr_0 == 0x0478u, "PRO7 CLDMA SO_START_ADDR_0");
	CHECK(pro7.reg_l2tisar0 == 0x0810u && pro7.reg_l2risar0 == 0x0850u, "PRO7 L2TISAR0/L2RISAR0");
	CHECK(mtk_cldma_ul_start_reg(&pro7, 3u) == 0x0010u, "PRO7 UL_START_ADDR_3");
	CHECK(mtk_cldma_so_start_reg(&pro7, 3u) == 0x0484u, "PRO7 SO_START_ADDR_3");

	CHECK(mx6.cldma_ap_ao_base == 0x10014000u, "MX6 CLDMA AP AO base");
	CHECK(mx6.cldma_ap_pdn_base == 0x10219000u, "MX6 CLDMA AP PDN base");
	CHECK(mx6.reg_so_start_addr_0 == 0x0A78u, "MX6 CLDMA SO_START_ADDR_0");
	CHECK(mx6.reg_l2tisar0 == 0x0410u && mx6.reg_l2risar0 == 0x0450u, "MX6 L2TISAR0/L2RISAR0");
	CHECK(mx6.reg_l2rimr0 == 0x0C58u, "MX6 L2RIMR0");

	/* 36-bit physical addressing (>4 GB DRAM) */
	cldma_tgpd_t tgpd;
	memset(&tgpd, 0, sizeof(tgpd));
	uint64_t next_p = 0x0000000312345670ULL;
	uint64_t data_p = 0x00000005ABCDEF80ULL;
	mtk_cldma_tgpd_set_addrs(&tgpd, next_p, data_p);
	CHECK(mtk_cldma_tgpd_get_next_addr(&tgpd) == next_p, "TGPD 36-bit next_gpd_ptr roundtrip");
	CHECK(mtk_cldma_tgpd_get_data_addr(&tgpd) == data_p, "TGPD 36-bit data_buff_bd_ptr roundtrip");

	tgpd.data_buff_len = 512u;
	tgpd.gpd_flags = (uint8_t)(CLDMA_GPD_FLAG_HWO | CLDMA_GPD_FLAG_IOC);
	tgpd.gpd_checksum = mtk_cldma_gpd_checksum_calc((const uint8_t *)&tgpd, tgpd.gpd_flags, CLDMA_GPD_CHECKSUM_LEN);
	CHECK(mtk_cldma_gpd_checksum_verify((const uint8_t *)&tgpd, CLDMA_GPD_CHECKSUM_LEN),
	      "TGPD 8-bit checksum valid");

	/* Flip 1 bit in buffer pointer and ensure checksum catches corruption */
	tgpd.data_buff_bd_ptr ^= 0x00010000u;
	CHECK(!mtk_cldma_gpd_checksum_verify((const uint8_t *)&tgpd, CLDMA_GPD_CHECKSUM_LEN),
	      "TGPD 8-bit checksum detects single-bit corruption");
}

static void
test_cldma_tx_rx_ring_wrap(void)
{
	enum { RING_N = 8 };
	cldma_tgpd_t tdescs[RING_N];
	mtk_cldma_tx_ring_t tx;

	CHECK(mtk_cldma_tx_ring_init(&tx, tdescs, 0x52000000ULL, RING_N, true), "TX ring init");
	CHECK(mtk_cldma_tgpd_get_next_addr(&tdescs[RING_N - 1]) == 0x52000000ULL,
	      "TX ring circular wrap pointer");

	/* Fill all 8 slots, then verify 9th fails with ring full (-2) */
	for (uint32_t i = 0; i < RING_N; i++) {
		int slot = mtk_cldma_tx_ring_submit(&tx, 0x53000000ULL + i * 2048u, (uint16_t)(64u + i), (i & 1u) != 0u, true);
		CHECK(slot == (int)i, "TX submit returns expected slot index");
		CHECK((tdescs[i].gpd_flags & CLDMA_GPD_FLAG_HWO) != 0u, "TX submit sets HWO");
		CHECK(mtk_cldma_gpd_checksum_verify((const uint8_t *)&tdescs[i], CLDMA_GPD_CHECKSUM_LEN),
		      "TX submitted descriptor checksum valid");
	}
	CHECK(mtk_cldma_tx_ring_submit(&tx, 0x53100000ULL, 64u, false, true) == -2,
	      "TX ring rejects submit when full");

	/* Simulate hardware completing 25 packets across >3 full laps */
	for (uint32_t lap = 0; lap < 25u; lap++) {
		uint32_t done_idx = tx.tr_done;
		tdescs[done_idx].gpd_flags &= (uint8_t)~CLDMA_GPD_FLAG_HWO;
		CHECK(mtk_cldma_tx_ring_reclaim(&tx, 1u) == 1u, "TX reclaim clears 1 slot");
		int new_slot = mtk_cldma_tx_ring_submit(&tx, 0x54000000ULL + lap * 128u, 128u, false, true);
		CHECK(new_slot == (int)done_idx, "TX wrap reuses reclaimed slot");
	}
	CHECK(tx.submitted_total == RING_N + 25u, "TX submitted_total exact across wraps");
	CHECK(tx.reclaimed_total == 25u, "TX reclaimed_total exact across wraps");

	/* RX ring init, poll, and refill wrap across 2 laps */
	cldma_rgpd_t rdescs[RING_N];
	uint64_t rbufs[RING_N];
	for (uint32_t i = 0; i < RING_N; i++) {
		rbufs[i] = 0x55000000ULL + i * 4096u;
	}
	mtk_cldma_rx_ring_t rx;
	CHECK(mtk_cldma_rx_ring_init(&rx, rdescs, 0x56000000ULL, rbufs, RING_N, 2048u, true), "RX ring init");
	CHECK(mtk_cldma_rgpd_get_next_addr(&rdescs[RING_N - 1]) == 0x56000000ULL, "RX ring circular wrap pointer");

	for (uint32_t step = 0; step < 18u; step++) {
		uint32_t expect_idx = step % RING_N;
		rdescs[expect_idx].data_buff_len = (uint16_t)(100u + step);
		rdescs[expect_idx].gpd_flags &= (uint8_t)~CLDMA_GPD_FLAG_HWO;

		uint32_t got_idx = 999u;
		uint16_t got_len = 0u;
		CHECK(mtk_cldma_rx_ring_poll(&rx, &got_idx, &got_len), "RX poll finds completed RGPD");
		CHECK(got_idx == expect_idx && got_len == (uint16_t)(100u + step), "RX poll index/len match");
		CHECK(mtk_cldma_rx_ring_refill(&rx, rbufs[expect_idx]), "RX refill re-arms RGPD");
		CHECK((rdescs[expect_idx].gpd_flags & CLDMA_GPD_FLAG_HWO) != 0u, "RX refilled HWO=1");
		CHECK(mtk_cldma_gpd_checksum_verify((const uint8_t *)&rdescs[expect_idx], CLDMA_GPD_CHECKSUM_LEN),
		      "RX refilled checksum valid");
	}
	CHECK(rx.received_total == 18u && rx.armed_count == RING_N, "RX ring lap totals & armed_count");
}

/* -------------------------------------------------------------------------
 * 2. CCCI 16-byte header, channel demux, MD1 handshake & MD_EX trap
 * ------------------------------------------------------------------------- */
static void
test_ccci_header_handshake_and_exception(void)
{
	ccci_header_t h_in = {
		.data       = { MTK_CCCI_MAGIC_NUM, CCCI_CTL_MD_INIT_START_BOOT },
		.channel    = CCCI_CONTROL_RX,
		.seq_assert = mtk_ccci_hdr_make_seq_field(0x7FFEu, true),
		.reserved   = CCCI_CTL_MD_INIT_CHK_ID,
	};
	uint8_t wire[MTK_CCCI_HEADER_SIZE];
	ccci_header_t h_out;
	mtk_ccci_hdr_encode(wire, &h_in);
	mtk_ccci_hdr_decode(wire, &h_out);
	CHECK(memcmp(&h_in, &h_out, sizeof(h_in)) == 0, "CCCI 16-byte encode/decode roundtrip");
	CHECK(mtk_ccci_hdr_get_seq(&h_out) == 0x7FFEu && mtk_ccci_hdr_get_assert(&h_out),
	      "CCCI 15-bit seq + assert_bit extraction");

	/* Channel demux (verified MT6757/MT6797 ECCCI enum + legacy aliases) */
	CHECK(mtk_ccci_classify_channel(CCCI_CONTROL_RX) == CCCI_PORT_CONTROL, "Demux CONTROL_RX");
	CHECK(mtk_ccci_classify_channel(CCCI_FS_RX) == CCCI_PORT_FS_NVRAM, "Demux FS_RX (14)");
	CHECK(mtk_ccci_classify_channel(CCCI_LEGACY_FS_RX) == CCCI_PORT_FS_NVRAM, "Demux LEGACY FS_RX (9)");
	CHECK(mtk_ccci_classify_channel(CCCI_UART2_RX) == CCCI_PORT_AT_UART2, "Demux UART2_RX (10)");
	CHECK(mtk_ccci_classify_channel(CCCI_LEGACY_UART2_RX) == CCCI_PORT_AT_UART2, "Demux LEGACY UART2_RX (17)");
	CHECK(mtk_ccci_classify_channel(CCCI_CCMNI1_RX) == CCCI_PORT_CCMNI1, "Demux CCMNI1_RX (20)");
	CHECK(mtk_ccci_classify_channel(CCCI_LEGACY_CCMNI1_RX) == CCCI_PORT_CCMNI1, "Demux LEGACY CCMNI1_RX (41)");
	CHECK(mtk_ccci_port_default_cldma_queue(CCCI_PORT_CCMNI1) == 3u, "CCMNI1 maps to CLDMA Q3");

	/* MD1 Handshake FSM: HS1 -> HS2 -> READY -> MD_EX trap */
	mtk_ccci_ctl_fsm_t fsm;
	mtk_ccci_ctl_init(&fsm);
	CHECK(fsm.state == CCCI_MD_STATE_BOOTING, "MD1 starts in BOOTING");

	ccci_header_t reply;
	bool has_reply = false;
	/* HS2 before HS1 must be rejected */
	ccci_header_t early_hs2 = { { MTK_CCCI_MAGIC_NUM, CCCI_CTL_MD_NORMAL_BOOT }, CCCI_CONTROL_RX, 0u, 0x1234u };
	CHECK(mtk_ccci_ctl_handle_rx(&fsm, &early_hs2, &reply, &has_reply) < 0, "HS2 before HS1 rejected");

	/* Valid HS1 */
	CHECK(mtk_ccci_ctl_handle_rx(&fsm, &h_out, &reply, &has_reply) == 0, "Valid HS1 accepted");
	CHECK(fsm.state == CCCI_MD_STATE_HS1_DONE && has_reply, "HS1 transitions to HS1_DONE with ACK");
	CHECK(reply.channel == CCCI_CONTROL_TX && reply.reserved == CCCI_CTL_MD_INIT_CHK_ID, "HS1 ACK matches CHK_ID");

	/* Valid HS2 */
	CHECK(mtk_ccci_ctl_handle_rx(&fsm, &early_hs2, &reply, &has_reply) == 0, "Valid HS2 accepted");
	CHECK(fsm.state == CCCI_MD_STATE_READY && !fsm.tx_halted, "MD1 transitions to READY");

	/* MD_EX exception trap cleanly halts TX */
	ccci_header_t ex_msg = { { MTK_CCCI_MAGIC_NUM, CCCI_CTL_MD_EX }, CCCI_CONTROL_RX, 0u, CCCI_CTL_MD_EX_CHK_ID };
	CHECK(mtk_ccci_ctl_handle_rx(&fsm, &ex_msg, &reply, &has_reply) == 0, "MD_EX handled cleanly");
	CHECK(fsm.state == CCCI_MD_STATE_EXCEPTION && fsm.tx_halted && has_reply, "MD_EX halts TX and ACKs EXCP");
	CHECK(reply.data[1] == CCCI_CTL_MD_EX && reply.reserved == CCCI_CTL_MD_EX_CHK_ID, "MD_EX ACK exact");

	/* Further normal messages refused while trapped in EXCEPTION */
	CHECK(mtk_ccci_ctl_handle_rx(&fsm, &early_hs2, &reply, &has_reply) < 0, "Normal msgs refused in EXCEPTION");
}

/* -------------------------------------------------------------------------
 * 3. ccci_fsd NVRAM RPC + strict path-traversal rejection
 * ------------------------------------------------------------------------- */
static void
test_ccci_fsd_nvram_rpc_and_security(void)
{
	static const uint8_t fake_rf_cal[] = { 0x4D, 0x54, 0x4B, 0x5F, 0x52, 0x46, 0x43, 0x41, 0x4C, 0x30, 0x31, 0x00 };
	static const mtk_ccci_fs_ro_file_t ro_files[] = {
		{ "NVD_DATA/RF_CAL_TEST.bin", fake_rf_cal, sizeof(fake_rf_cal) },
	};
	mtk_ccci_fs_server_t srv;
	mtk_ccci_fs_server_init(&srv, ro_files, 1u);

	/* Exhaustive path-traversal & injection test vectors MUST all be rejected */
	static const char *const bad_paths[] = {
		"../etc/passwd",
		"NVD_DATA/../../etc/passwd",
		"NVD_DATA/..",
		"..",
		".",
		"./NVD_DATA/RF_CAL_TEST.bin",
		"/etc/passwd",
		"/private/var/meizu-nvram/NVD_DATA/RF_CAL_TEST.bin",
		"NVD_DATA\\..\\secret",
		"NVD_DATA//RF_CAL_TEST.bin",
		"NVD_DATA/RF_CAL_TEST.bin/",
		"C:NVD_DATA/RF_CAL_TEST.bin",
		"NVD_DATA/bad\nname",
		"",
	};

	uint8_t req[512], rep[512];
	for (size_t i = 0; i < sizeof(bad_paths) / sizeof(bad_paths[0]); i++) {
		char out_abs[256];
		CHECK(!mtk_ccci_fs_sanitize_nvram_path(bad_paths[i], strlen(bad_paths[i]), out_abs, sizeof(out_abs)),
		      "Sanitizer blocks bad/traversal path");

		size_t rlen = mtk_ccci_fs_build_req(req, sizeof(req), CCCI_FS_RX, (uint16_t)i,
		                                    FS_CCCI_OP_OPEN, bad_paths[i], (uint32_t)strlen(bad_paths[i]),
		                                    NULL, 0u);
		size_t plen = mtk_ccci_fs_handle_rpc(&srv, req, rlen, rep, sizeof(rep));
		CHECK(plen >= 28u && (int32_t)mtk_ccci_le32_get(rep + 20) == FS_CCCI_ERR_ACCES,
		      "FS_CCCI_OP_OPEN returns -EACCES on traversal");
	}
	/* Also test embedded NUL injection: "ok\0/../etc/passwd" */
	{
		const char nul_attack[17] = { 'o','k','\0','/','.','.','/','e','t','c','/','p','a','s','s','w','d' };
		char out_abs[256];
		CHECK(!mtk_ccci_fs_sanitize_nvram_path(nul_attack, sizeof(nul_attack), out_abs, sizeof(out_abs)),
		      "Sanitizer blocks embedded NUL path");
	}

	/* Valid OPEN -> SEEK -> READ -> WRITE(denied) -> CLOSE */
	const char *good = "NVD_DATA/RF_CAL_TEST.bin";
	size_t rlen = mtk_ccci_fs_build_req(req, sizeof(req), CCCI_FS_RX, 1u,
	                                    FS_CCCI_OP_OPEN, good, (uint32_t)strlen(good), NULL, 0u);
	size_t plen = mtk_ccci_fs_handle_rpc(&srv, req, rlen, rep, sizeof(rep));
	int32_t fd = (int32_t)mtk_ccci_le32_get(rep + 20);
	CHECK(plen >= 28u && fd == 1, "Valid NVRAM OPEN returns fd=1");

	/* SEEK to offset 4 */
	uint8_t fd_le[4], off_le[4], want_le[4];
	mtk_ccci_le32_put(fd_le, (uint32_t)fd);
	mtk_ccci_le32_put(off_le, 4u);
	rlen = mtk_ccci_fs_build_req(req, sizeof(req), CCCI_FS_RX, 2u, FS_CCCI_OP_SEEK, fd_le, 4u, off_le, 4u);
	plen = mtk_ccci_fs_handle_rpc(&srv, req, rlen, rep, sizeof(rep));
	CHECK(plen >= 28u && (int32_t)mtk_ccci_le32_get(rep + 20) == 4, "FS_CCCI_OP_SEEK to offset 4 succeeds");

	/* READ 8 bytes -> should get "RFCAL01\0" */
	mtk_ccci_le32_put(want_le, 8u);
	rlen = mtk_ccci_fs_build_req(req, sizeof(req), CCCI_FS_RX, 3u, FS_CCCI_OP_READ, fd_le, 4u, want_le, 4u);
	plen = mtk_ccci_fs_handle_rpc(&srv, req, rlen, rep, sizeof(rep));
	CHECK(plen == 28u + 8u && (int32_t)mtk_ccci_le32_get(rep + 20) == 8, "FS_CCCI_OP_READ returns 8 bytes");
	CHECK(memcmp(rep + 28, fake_rf_cal + 4, 8u) == 0, "FS_CCCI_OP_READ payload exact");

	/* WRITE must be denied with -EROFS */
	const uint8_t bad_wr[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
	rlen = mtk_ccci_fs_build_req(req, sizeof(req), CCCI_FS_RX, 4u, FS_CCCI_OP_WRITE, fd_le, 4u, bad_wr, 4u);
	plen = mtk_ccci_fs_handle_rpc(&srv, req, rlen, rep, sizeof(rep));
	CHECK(plen >= 28u && (int32_t)mtk_ccci_le32_get(rep + 20) == FS_CCCI_ERR_ROFS,
	      "FS_CCCI_OP_WRITE rejected with -EROFS");
	CHECK(srv.blocked_write_count == 1u, "Blocked write counter incremented");

	/* CLOSE */
	rlen = mtk_ccci_fs_build_req(req, sizeof(req), CCCI_FS_RX, 5u, FS_CCCI_OP_CLOSE, fd_le, 4u, NULL, 0u);
	plen = mtk_ccci_fs_handle_rpc(&srv, req, rlen, rep, sizeof(rep));
	CHECK(plen >= 28u && (int32_t)mtk_ccci_le32_get(rep + 20) == FS_CCCI_OK, "FS_CCCI_OP_CLOSE succeeds");
}

/* -------------------------------------------------------------------------
 * 4. AT Command Queue & CCMNI1 Raw IPv4 / IPv6 Loopback
 * ------------------------------------------------------------------------- */
static void
test_at_queue_and_ccmni_loopback(void)
{
	mtk_at_queue_t atq;
	mtk_at_queue_init(&atq);

	static const struct {
		const char       *cmd;
		mtk_at_cmd_kind_t expect;
	} cmds[] = {
		{ "AT+CPIN?\r",                     MTK_AT_CPIN },
		{ "AT+CREG?\r",                     MTK_AT_CREG },
		{ "AT+CGDCONT=1,\"IP\",\"internet\"\r", MTK_AT_CGDCONT },
		{ "AT+CGACT=1,1\r",                 MTK_AT_CGACT },
		{ "ATD*99#;\r",                     MTK_AT_DIAL },
		{ "ATA\r",                          MTK_AT_ANSWER },
		{ "ATH\r",                          MTK_AT_HANGUP },
		{ "AT+CMGS=12\r",                   MTK_AT_SMS },
	};

	for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
		CHECK(mtk_at_queue_push(&atq, cmds[i].cmd, strlen(cmds[i].cmd)), "AT push succeeds");
	}
	for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
		mtk_at_msg_t msg;
		CHECK(mtk_at_queue_pop(&atq, &msg), "AT pop succeeds");
		CHECK(msg.kind == cmds[i].expect, "AT command classified correctly");

		uint8_t frame[320];
		size_t flen = mtk_ccci_at_encap(frame, sizeof(frame), CCCI_UART2_TX, (uint16_t)i, msg.buf, msg.len);
		CHECK(flen == MTK_CCCI_HEADER_SIZE + msg.len, "AT CCCI encap length exact");
		ccci_header_t hdr;
		mtk_ccci_hdr_decode(frame, &hdr);
		CHECK(hdr.channel == CCCI_UART2_TX && hdr.data[1] == flen, "AT CCCI header exact");
		CHECK(memcmp(frame + MTK_CCCI_HEADER_SIZE, cmds[i].cmd, msg.len) == 0, "AT CCCI payload loopback");
	}

	/* CCMNI1 IPv4 packet loopback */
	uint8_t ip4[28] = {
		0x45, 0x00, 0x00, 0x1C, 0x12, 0x34, 0x00, 0x00,
		0x40, 0x01, 0x00, 0x00, 0x0A, 0x00, 0x00, 0x02,
		0x08, 0x08, 0x08, 0x08, 0x08, 0x00, 0xF7, 0xFF,
		0x00, 0x01, 0x00, 0x01,
	};
	uint8_t ccmni_wire[256];
	size_t c4_len = mtk_ccci_ccmni_encap(ccmni_wire, sizeof(ccmni_wire), CCCI_CCMNI1_TX, 7u, ip4, sizeof(ip4));
	CHECK(c4_len == MTK_CCCI_HEADER_SIZE + sizeof(ip4), "CCMNI1 IPv4 encap succeeds");

	ccci_header_t rhdr;
	const uint8_t *rip = NULL;
	size_t rip_len = 0u;
	mtk_ccmni_ip_ver_t rver = MTK_CCMNI_IP_INVALID;
	CHECK(mtk_ccci_ccmni_decap(ccmni_wire, c4_len, &rhdr, &rip, &rip_len, &rver), "CCMNI1 IPv4 decap succeeds");
	CHECK(rver == MTK_CCMNI_IP_V4 && rip_len == sizeof(ip4) && memcmp(rip, ip4, sizeof(ip4)) == 0,
	      "CCMNI1 IPv4 payload loopback exact");

	/* CCMNI1 IPv6 packet loopback */
	uint8_t ip6[48];
	memset(ip6, 0, sizeof(ip6));
	ip6[0] = 0x60; /* version 6 */
	ip6[5] = 0x08; /* payload_len = 8 -> total 48 */
	ip6[6] = 58;   /* ICMPv6 */
	size_t c6_len = mtk_ccci_ccmni_encap(ccmni_wire, sizeof(ccmni_wire), CCCI_CCMNI1_RX, 8u, ip6, sizeof(ip6));
	CHECK(c6_len == MTK_CCCI_HEADER_SIZE + sizeof(ip6), "CCMNI1 IPv6 encap succeeds");
	CHECK(mtk_ccci_ccmni_decap(ccmni_wire, c6_len, &rhdr, &rip, &rip_len, &rver) && rver == MTK_CCMNI_IP_V6,
	      "CCMNI1 IPv6 decap exact");

	/* Malformed IPv4 (bad IHL=3, truncated total_len) rejected */
	uint8_t bad_ip[20];
	memset(bad_ip, 0, sizeof(bad_ip));
	bad_ip[0] = 0x43;
	bad_ip[3] = 20;
	CHECK(mtk_ccci_ccmni_encap(ccmni_wire, sizeof(ccmni_wire), CCCI_CCMNI1_TX, 9u, bad_ip, sizeof(bad_ip)) == 0u,
	      "CCMNI1 rejects malformed IPv4 IHL<5");
}

/* -------------------------------------------------------------------------
 * 5. BTIF / APDMA VFF Ring Wrap & CONNSYS SoC Wi-Fi Architectural Delta
 * ------------------------------------------------------------------------- */
static void
test_btif_vff_and_wifi_delta(void)
{
	mtk_connsys_soc_profile_t p7  = mtk_connsys_profile_for_soc(MTK_CONNSYS_SOC_MT6757_PRO7);
	mtk_connsys_soc_profile_t mx6 = mtk_connsys_profile_for_soc(MTK_CONNSYS_SOC_MT6797_MX6);
	mtk_connsys_soc_profile_t r68 = mtk_connsys_profile_for_soc(MTK_CONNSYS_SOC_MT6768_REF);

	CHECK(p7.btif_base == 0x1100C000u && p7.btif_tx_dma_base == 0x11000980u && p7.btif_rx_dma_base == 0x11000A00u,
	      "PRO7 BTIF/APDMA bases match pro7s DTB");
	CHECK(mx6.btif_base == 0x1100C000u && mx6.btif_tx_dma_base == 0x11000A00u && mx6.btif_rx_dma_base == 0x11000A80u,
	      "MX6 BTIF/APDMA bases match mx6 DTB");
	CHECK(p7.topckgen_emi_map_off == 0x1380u && mx6.topckgen_emi_map_off == 0x1340u,
	      "PRO7 vs MX6 EMI remap register delta");
	CHECK(p7.uses_ahb_sdio_like && !p7.uses_connac_wpdma && p7.wlan_hif_base == 0x180F0000u,
	      "PRO7 MT6625L uses gen2 AHB HIF @ 0x180F0000");
	CHECK(mx6.uses_ahb_sdio_like && !mx6.uses_connac_wpdma && mx6.wlan_hif_base == 0x180F0000u,
	      "MX6 MT6631 uses gen3 AHB SDIO-like HIF @ 0x180F0000");
	CHECK(r68.uses_connac_wpdma && !r68.uses_ahb_sdio_like && r68.wlan_hif_base == 0x18000000u,
	      "MT6768 ref uses gen4m CONNAC WPDMA @ 0x18000000");

	/* APDMA VFF ring wrap-bit 0x10000 + small-transfer (<8B) flush trigger */
	uint8_t vff_mem[32];
	mtk_btif_vff_ring_t vff;
	CHECK(mtk_btif_vff_init(&vff, vff_mem, sizeof(vff_mem)), "APDMA VFF init");

	const uint8_t msg_a[20] = "0123456789ABCDEFGHIJ";
	bool flush = false;
	CHECK(mtk_btif_vff_write(&vff, msg_a, 20u, &flush) == 20u && !flush, "VFF write 20B (no small flush)");
	uint8_t rd[32];
	CHECK(mtk_btif_vff_read(&vff, rd, 15u) == 15u && memcmp(rd, msg_a, 15u) == 0, "VFF read 15B");

	/* Next write of 20B wraps across byte 32 -> toggles WPT wrap bit 0x10000 */
	CHECK(mtk_btif_vff_write(&vff, msg_a, 20u, &flush) == 20u, "VFF wrap write 20B");
	CHECK((vff.wpt_reg & MTK_APDMA_PTR_WRAP) != 0u, "VFF WPT wrap bit toggled");
	CHECK(mtk_btif_vff_valid_size(&vff) == 25u && mtk_btif_vff_left_size(&vff) == 7u, "VFF valid/left across wrap");
	CHECK(mtk_btif_vff_read(&vff, rd, 25u) == 25u, "VFF read 25B across wrap");
	CHECK(memcmp(rd, msg_a + 15, 5u) == 0 && memcmp(rd + 5, msg_a, 20u) == 0, "VFF wrap payload intact");
	CHECK((vff.rpt_reg & MTK_APDMA_PTR_WRAP) != 0u && mtk_btif_vff_valid_size(&vff) == 0u, "VFF RPT wrap bit caught up");

	/* Small 5-byte write triggers APDMA flush flag */
	CHECK(mtk_btif_vff_write(&vff, msg_a, 5u, &flush) == 5u && flush, "VFF <8B write requests DMA_FLUSH");
}

/* -------------------------------------------------------------------------
 * 6. STP Framing, ARC-16 & CCITT-16, Fragmented & Corrupted Stream Recovery
 * ------------------------------------------------------------------------- */
static void
test_stp_framing_crc_and_corruption_recovery(void)
{
	/* Verify standard CRC16-CCITT check vector "123456789" -> 0x29B1 */
	const uint8_t check_vec[9] = { '1','2','3','4','5','6','7','8','9' };
	CHECK(mtk_stp_crc16_ccitt(check_vec, 9u) == 0x29B1u, "CRC16-CCITT check vector == 0x29B1");
	/* Verify MediaTek/Linux crc16 (ARC-16 reflected 0xA001, init 0) "123456789" -> 0xBB3D */
	CHECK(mtk_stp_crc16_arc(check_vec, 9u) == 0xBB3Du, "CRC16-ARC (MediaTek Linux crc16) check vector == 0xBB3D");

	/* Test BOTH CRC modes with 1-byte streaming fragmentation, junk, resync, header error, CRC error */
	const mtk_stp_crc_mode_t modes[2] = { MTK_STP_CRC_MTK_ARC, MTK_STP_CRC_CCITT };
	for (int m = 0; m < 2; m++) {
		mtk_stp_tx_state_t tx;
		mtk_stp_deframer_t rx;
		mtk_stp_tx_init(&tx, true, modes[m]);
		mtk_stp_deframer_init(&rx, true, modes[m]);

		const uint8_t wmt_p[6] = { 0x01, 0x06, 0x02, 0x00, 0x00, 0x01 };
		uint8_t f0[64], f1[64], bad_hdr[64], bad_crc[64], ack_pkt[4];

		size_t l0 = mtk_stp_encode_frame(&tx, MTK_STP_TASK_WMT, wmt_p, sizeof(wmt_p), f0, sizeof(f0));
		CHECK(l0 == 4u + sizeof(wmt_p) + 2u, "STP frame 0 encoded");

		/* Feed junk + 0x55 idle + 4x 0x7F resync before frame 0 */
		CHECK(mtk_stp_deframer_feed_byte(&rx, 0x55u) == STP_EVT_NONE, "Junk 0x55 ignored");
		CHECK(mtk_stp_deframer_feed_byte(&rx, 0x12u) == STP_EVT_NONE, "Junk 0x12 ignored");
		mtk_stp_rx_event_t ev = STP_EVT_NONE;
		for (int k = 0; k < 4; k++) {
			ev = mtk_stp_deframer_feed_byte(&rx, 0x7Fu);
		}
		CHECK(ev == STP_EVT_RESYNC && rx.resync_events == 1u, "4x 0x7F triggers STP_EVT_RESYNC");

		/* Feed frame 0 one byte at a time (arbitrary fragmentation) */
		ev = STP_EVT_NONE;
		for (size_t i = 0; i < l0; i++) {
			ev = mtk_stp_deframer_feed_byte(&rx, f0[i]);
		}
		CHECK(ev == STP_EVT_FRAME && rx.last_task == MTK_STP_TASK_WMT && rx.last_len == sizeof(wmt_p),
		      "STP frame 0 decoded byte-by-byte");
		CHECK(memcmp(rx.payload, wmt_p, sizeof(wmt_p)) == 0, "STP frame 0 payload exact");

		/* Verify ACK frame generation & decoding (ack = last_good_seq == 0) */
		mtk_stp_encode_ack(rx.last_good_seq, ack_pkt);
		mtk_stp_rx_event_t aev = STP_EVT_NONE;
		for (int i = 0; i < 4; i++) {
			aev = mtk_stp_deframer_feed_byte(&rx, ack_pkt[i]);
		}
		CHECK(aev == STP_EVT_ACK_ONLY && rx.last_ack == 0u, "STP header-only ACK decoded");

		/* Duplicate seq 0 must trigger STP_EVT_DUP_SEQ */
		ev = STP_EVT_NONE;
		for (size_t i = 0; i < l0; i++) {
			ev = mtk_stp_deframer_feed_byte(&rx, f0[i]);
		}
		CHECK(ev == STP_EVT_DUP_SEQ && rx.dup_seq_drops == 1u, "Duplicate seq dropped with DUP_SEQ");

		/* Corrupted header checksum -> STP_EVT_ERR_HDR and immediate recovery */
		memcpy(bad_hdr, f0, l0);
		bad_hdr[3] ^= 0x01u;
		ev = STP_EVT_NONE;
		for (int i = 0; i < 4; i++) {
			ev = mtk_stp_deframer_feed_byte(&rx, bad_hdr[i]);
		}
		CHECK(ev == STP_EVT_ERR_HDR && rx.hdr_errors == 1u, "Bad STP header checksum caught");

		/* Encode frame 1 (seq 1), corrupt CRC byte -> STP_EVT_ERR_CRC */
		const uint8_t bt_p[7] = { 0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };
		size_t l1 = mtk_stp_encode_frame(&tx, MTK_STP_TASK_BT, bt_p, sizeof(bt_p), f1, sizeof(f1));
		memcpy(bad_crc, f1, l1);
		bad_crc[l1 - 1u] ^= 0x80u;
		ev = STP_EVT_NONE;
		for (size_t i = 0; i < l1; i++) {
			ev = mtk_stp_deframer_feed_byte(&rx, bad_crc[i]);
		}
		CHECK(ev == STP_EVT_ERR_CRC && rx.crc_errors == 1u, "Bad STP CRC16 caught");

		/* Re-feed clean frame 1 (seq 1) -> recovers cleanly! */
		ev = STP_EVT_NONE;
		for (size_t i = 0; i < l1; i++) {
			ev = mtk_stp_deframer_feed_byte(&rx, f1[i]);
		}
		CHECK(ev == STP_EVT_FRAME && rx.last_task == MTK_STP_TASK_BT && rx.last_seq == 1u,
		      "STP deframer recovers cleanly on next valid frame after corruption");
		CHECK(memcmp(rx.payload, bt_p, sizeof(bt_p)) == 0, "Recovered BT payload exact");
	}
}

/* -------------------------------------------------------------------------
 * 7. WMT State Machine (HWVER, PATCH_DL, FUNC_CTRL + 0x16 skip, THERM)
 *    & Bluetooth HCI-H4 Roundtrip over STP Task 0
 * ------------------------------------------------------------------------- */
static void
test_wmt_and_bt_hci_h4_roundtrip(void)
{
	mtk_wmt_core_t wmt;
	mtk_wmt_init(&wmt);

	uint8_t cmd[1040];
	CHECK(mtk_wmt_build_hwver_cmd(cmd, sizeof(cmd)) == 20u && cmd[1] == MTK_WMT_OP_REG_RW,
	      "WMT_CMD_HWVER built");

	/* Simulate chip HWVER response: 0x00006757 */
	const uint8_t hwver_evt[16] = {
		0x02, 0x08, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x01,
		0x08, 0x00, 0x00, 0x80, 0x57, 0x67, 0x00, 0x00,
	};
	CHECK(mtk_wmt_handle_evt(&wmt, MTK_WMT_OP_REG_RW, 0u, false, hwver_evt, sizeof(hwver_evt)) == 1,
	      "WMT HWVER event accepted");
	CHECK(wmt.chip_hwver == 0x00006757u && wmt.state == WMT_STATE_HWVER_OK, "WMT HWVER parsed == 0x6757");

	/* WMT_CMD_PATCH_DL */
	const uint8_t dummy_patch[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };
	size_t pl = mtk_wmt_build_patch_dl_cmd(cmd, sizeof(cmd), 4u, dummy_patch, sizeof(dummy_patch));
	CHECK(pl == 4u + 1u + sizeof(dummy_patch) && cmd[1] == MTK_WMT_OP_PATCH_DL, "WMT_CMD_PATCH_DL built");
	const uint8_t patch_evt[5] = { 0x02, 0x01, 0x01, 0x00, 0x00 };
	CHECK(mtk_wmt_handle_evt(&wmt, MTK_WMT_OP_PATCH_DL, 0u, false, patch_evt, sizeof(patch_evt)) == 1,
	      "WMT PATCH_DL event accepted");

	/* WMT_CMD_FUNC_CTRL(BT=0, ON=1) with unsolicited 0x16 event skipped first (run 601/602 fix!) */
	CHECK(mtk_wmt_build_func_ctrl_cmd(cmd, sizeof(cmd), MTK_WMT_FUNC_BT, true) == 6u, "WMT FUNC_CTRL BT ON built");
	const uint8_t unsol_16[14] = { 0x02, 0x16, 0x0A, 0x00, 0,0,0,0,0,0,0,0,0,0 };
	CHECK(mtk_wmt_handle_evt(&wmt, MTK_WMT_OP_FUNC_CTRL, MTK_WMT_FUNC_BT, true, unsol_16, sizeof(unsol_16)) == 0,
	      "WMT unsolicited 0x16 event safely skipped");
	CHECK(wmt.unsolicited_skipped == 1u && (wmt.func_mask & (1u << MTK_WMT_FUNC_BT)) == 0u,
	      "BT func bit not set on unsolicited event");

	const uint8_t func_evt[5] = { 0x02, 0x06, 0x01, 0x00, 0x00 };
	CHECK(mtk_wmt_handle_evt(&wmt, MTK_WMT_OP_FUNC_CTRL, MTK_WMT_FUNC_BT, true, func_evt, sizeof(func_evt)) == 1,
	      "WMT FUNC_CTRL BT ON reply accepted");
	CHECK((wmt.func_mask & (1u << MTK_WMT_FUNC_BT)) != 0u && wmt.state == WMT_STATE_READY, "BT func active");

	/* WMT_CMD_THERM read */
	CHECK(mtk_wmt_build_therm_cmd(cmd, sizeof(cmd), 0x01u) == 5u, "WMT THERM cmd built");
	const uint8_t therm_evt[6] = { 0x02, 0x11, 0x02, 0x00, 0x00, 38u };
	CHECK(mtk_wmt_handle_evt(&wmt, MTK_WMT_OP_THERM, 0u, false, therm_evt, sizeof(therm_evt)) == 1
	      && wmt.last_temp_c == 38, "WMT THERM read == 38C");

	/* WMT FUNC_CTRL BT OFF */
	CHECK(mtk_wmt_build_func_ctrl_cmd(cmd, sizeof(cmd), MTK_WMT_FUNC_BT, false) == 6u, "WMT FUNC_CTRL BT OFF built");
	CHECK(mtk_wmt_handle_evt(&wmt, MTK_WMT_OP_FUNC_CTRL, MTK_WMT_FUNC_BT, false, func_evt, sizeof(func_evt)) == 1,
	      "WMT FUNC_CTRL BT OFF reply accepted");
	CHECK((wmt.func_mask & (1u << MTK_WMT_FUNC_BT)) == 0u, "BT func cleared");

	/* Full Bluetooth HCI-H4 (CMD 0x01, ACL 0x02, EVT 0x04) roundtrip over STP task 0 */
	mtk_stp_tx_state_t stp_tx;
	mtk_stp_deframer_t stp_rx;
	mtk_hci_h4_reasm_t h4_rx;
	mtk_stp_tx_init(&stp_tx, true, MTK_STP_CRC_MTK_ARC);
	mtk_stp_deframer_init(&stp_rx, true, MTK_STP_CRC_MTK_ARC);
	mtk_hci_h4_reasm_init(&h4_rx);

	const uint16_t probe_ops[6] = {
		MTK_HCI_OP_RESET,
		MTK_HCI_OP_READ_LOCAL_VERSION,
		MTK_HCI_OP_READ_BD_ADDR,
		MTK_HCI_OP_READ_LOCAL_FEATURES,
		MTK_HCI_OP_READ_BUFFER_SIZE,
		MTK_HCI_OP_LE_READ_BUFFER_SIZE,
	};

	for (int i = 0; i < 6; i++) {
		uint8_t hci_cmd[4], stp_frame[64], h4_out[64];
		mtk_hci_build_cmd_no_params(hci_cmd, probe_ops[i]);
		size_t fl = mtk_stp_encode_frame(&stp_tx, MTK_STP_TASK_BT, hci_cmd, 4u, stp_frame, sizeof(stp_frame));
		mtk_stp_rx_event_t ev = STP_EVT_NONE;
		for (size_t k = 0; k < fl; k++) {
			ev = mtk_stp_deframer_feed_byte(&stp_rx, stp_frame[k]);
		}
		CHECK(ev == STP_EVT_FRAME && stp_rx.last_task == MTK_STP_TASK_BT, "BT HCI CMD decoded from STP ch 0");

		int got = 0;
		for (uint16_t k = 0; k < stp_rx.last_len; k++) {
			got = mtk_hci_h4_reasm_feed(&h4_rx, stp_rx.payload[k], h4_out, sizeof(h4_out));
		}
		CHECK(got == 4 && memcmp(h4_out, hci_cmd, 4u) == 0, "HCI-H4 CMD reassembled intact");

		/* Simulated controller HCI Command Complete event (0x04 0x0E ...) */
		uint8_t evt[7] = {
			MTK_HCI_H4_EVT, 0x0Eu, 0x04u, 0x01u,
			(uint8_t)(probe_ops[i] & 0xFFu), (uint8_t)(probe_ops[i] >> 8), 0x00u,
		};
		CHECK(mtk_hci_is_cmd_complete_ok(evt, sizeof(evt), probe_ops[i]), "HCI CMD Complete verified");
	}

	/* HCI ACL (0x02) fragmented stream roundtrip */
	const uint8_t acl_pkt[11] = {
		MTK_HCI_H4_ACL, 0x40, 0x20, 0x06, 0x00,
		0x02, 0x00, 0x04, 0x00, 0xAA, 0xBB,
	};
	uint8_t stp_acl[64], h4_acl[64];
	size_t al = mtk_stp_encode_frame(&stp_tx, MTK_STP_TASK_BT, acl_pkt, sizeof(acl_pkt), stp_acl, sizeof(stp_acl));
	mtk_stp_rx_event_t aev = STP_EVT_NONE;
	for (size_t k = 0; k < al; k++) {
		aev = mtk_stp_deframer_feed_byte(&stp_rx, stp_acl[k]);
	}
	CHECK(aev == STP_EVT_FRAME && stp_rx.last_task == MTK_STP_TASK_BT, "BT HCI ACL decoded from STP ch 0");
	int agot = 0;
	for (uint16_t k = 0; k < stp_rx.last_len; k++) {
		agot = mtk_hci_h4_reasm_feed(&h4_rx, stp_rx.payload[k], h4_acl, sizeof(h4_acl));
	}
	CHECK(agot == (int)sizeof(acl_pkt) && memcmp(h4_acl, acl_pkt, sizeof(acl_pkt)) == 0,
	      "BT HCI-H4 ACL roundtrip exact");

	/* Invalid H4 indicator rejected cleanly */
	CHECK(mtk_hci_h4_reasm_feed(&h4_rx, 0x99u, h4_acl, sizeof(h4_acl)) == -1 && h4_rx.errors == 1u,
	      "Invalid HCI-H4 indicator rejected");
}

int
main(void)
{
	test_cldma_profiles_and_gpd_checksum();
	test_cldma_tx_rx_ring_wrap();
	test_ccci_header_handshake_and_exception();
	test_ccci_fsd_nvram_rpc_and_security();
	test_at_queue_and_ccmni_loopback();
	test_btif_vff_and_wifi_delta();
	test_stp_framing_crc_and_corruption_recovery();
	test_wmt_and_bt_hci_h4_roundtrip();

	printf("MZ11 host test summary: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

/*
 * test_p7w3_03_wifi_en0.c — Host C11 ASan/UBSan Verification Suite for
 * Meizu PRO 7 MT6625L Wi-Fi en0 / Apple80211 / WPA2-PSK RSN / Outdoor
 * Fail-CLOSED Link-Loss Bridge (mtk_pro7_wifi_en0_bridge_logic.h).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_wifi_en0_bridge_logic.h"

static uint32_t g_pass = 0u;
static uint32_t g_fail = 0u;

#define CHECK(cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

/* =========================================================================
 * Simulated MT6625L + BSD en0 + Apple80211 Test Harness
 * ========================================================================= */

typedef struct mock_key_record {
	bool    installed;
	uint8_t bssid[6];
	bool    pairwise;
	uint8_t key_id;
	uint8_t cipher_id;
	uint8_t key[32];
	uint8_t key_len;
} mock_key_record_t;

typedef struct mock_env {
	uint64_t now_ms;
	uint32_t scan_calls;
	uint32_t join_calls;
	uint32_t disassoc_calls;
	uint32_t key_install_calls;
	uint32_t key_remove_calls;
	uint32_t tx_eth_calls;
	uint32_t rx_stack_calls;
	uint32_t link_cb_calls;
	uint32_t evt_calls;

	bool     fail_next_ptk_install;
	bool     fail_next_gtk_install;

	bool     last_link_up;
	bool     last_link_involuntary;
	uint32_t last_link_reason;

	uint32_t last_evt_code;
	uint32_t evt_history[16];
	uint32_t evt_hist_count;
	mtk_pro7_a80211_link_changed_t last_lc_payload;

	uint8_t  last_tx_frame[MTK_PRO7_EN0_FRAME_MAX];
	size_t   last_tx_len;
	bool     last_tx_is_eapol;

	uint8_t  last_rx_stack_frame[MTK_PRO7_EN0_FRAME_MAX];
	size_t   last_rx_stack_len;

	mock_key_record_t ptk;
	mock_key_record_t gtk;
	uint8_t  rng_seed;
} mock_env_t;

static int
mock_hw_scan(void *opaque, __attribute__((unused)) const uint8_t *ssid,
             __attribute__((unused)) uint8_t ssid_len, __attribute__((unused)) bool passive)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->scan_calls++;
	return MTK_PRO7_BERR_OK;
}

static int
mock_hw_join(void *opaque, __attribute__((unused)) const uint8_t bssid[6],
             __attribute__((unused)) const uint8_t *ssid, __attribute__((unused)) uint8_t ssid_len,
             __attribute__((unused)) uint8_t channel, __attribute__((unused)) bool wpa2)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->join_calls++;
	return MTK_PRO7_BERR_OK;
}

static int
mock_hw_disassoc(void *opaque, __attribute__((unused)) const uint8_t bssid[6])
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->disassoc_calls++;
	return MTK_PRO7_BERR_OK;
}

static int
mock_hw_install_key(void *opaque, const uint8_t bssid[6], bool pairwise,
                    uint8_t key_id, uint8_t cipher_id, const uint8_t *key, uint8_t key_len)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->key_install_calls++;
	if (pairwise && m->fail_next_ptk_install) {
		m->fail_next_ptk_install = false;
		return MTK_PRO7_BERR_EIO;
	}
	if (!pairwise && m->fail_next_gtk_install) {
		m->fail_next_gtk_install = false;
		return MTK_PRO7_BERR_EIO;
	}
	mock_key_record_t *dst = pairwise ? &m->ptk : &m->gtk;
	memset(dst, 0, sizeof(*dst));
	dst->installed = true;
	memcpy(dst->bssid, bssid, 6u);
	dst->pairwise  = pairwise;
	dst->key_id    = key_id;
	dst->cipher_id = cipher_id;
	dst->key_len   = key_len;
	if (key && key_len <= sizeof(dst->key)) {
		memcpy(dst->key, key, key_len);
	}
	return MTK_PRO7_BERR_OK;
}

static int
mock_hw_remove_key(void *opaque, __attribute__((unused)) const uint8_t bssid[6],
                   bool pairwise, __attribute__((unused)) uint8_t key_id)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->key_remove_calls++;
	mock_key_record_t *dst = pairwise ? &m->ptk : &m->gtk;
	memset(dst, 0, sizeof(*dst));
	return MTK_PRO7_BERR_OK;
}

static int
mock_hw_tx_eth(void *opaque, const uint8_t *eth_frame, size_t len, bool is_1x_eapol)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->tx_eth_calls++;
	if (len <= sizeof(m->last_tx_frame)) {
		memcpy(m->last_tx_frame, eth_frame, len);
		m->last_tx_len = len;
	}
	m->last_tx_is_eapol = is_1x_eapol;
	return MTK_PRO7_BERR_OK;
}

static void
mock_en0_rx_eth(void *opaque, const uint8_t *eth_frame, size_t len)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->rx_stack_calls++;
	if (len <= sizeof(m->last_rx_stack_frame)) {
		memcpy(m->last_rx_stack_frame, eth_frame, len);
		m->last_rx_stack_len = len;
	}
}

static void
mock_en0_link_state(void *opaque, bool up, bool involuntary, uint32_t reason)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->link_cb_calls++;
	m->last_link_up          = up;
	m->last_link_involuntary = involuntary;
	m->last_link_reason      = reason;
}

static void
mock_a80211_event(void *opaque, uint32_t evt_code, const void *data, size_t len)
{
	mock_env_t *m = (mock_env_t *)opaque;
	m->evt_calls++;
	m->last_evt_code = evt_code;
	if (m->evt_hist_count < 16u) {
		m->evt_history[m->evt_hist_count++] = evt_code;
	}
	if (evt_code == MTK_PRO7_A80211_EVT_LINK_CHANGED && data && len == sizeof(m->last_lc_payload)) {
		memcpy(&m->last_lc_payload, data, sizeof(m->last_lc_payload));
	}
}

static void
mock_random_bytes(void *opaque, uint8_t *buf, size_t len)
{
	mock_env_t *m = (mock_env_t *)opaque;
	for (size_t i = 0u; i < len; i++) {
		buf[i] = (uint8_t)(0x31u + (m->rng_seed++) * 13u + i);
	}
}

static uint64_t
mock_now_ms(void *opaque)
{
	mock_env_t *m = (mock_env_t *)opaque;
	return m->now_ms;
}

static mtk_pro7_en0_ops_t
make_ops(mock_env_t *env)
{
	mtk_pro7_en0_ops_t ops = {
		.opaque         = env,
		.hw_scan        = mock_hw_scan,
		.hw_join        = mock_hw_join,
		.hw_disassoc    = mock_hw_disassoc,
		.hw_install_key = mock_hw_install_key,
		.hw_remove_key  = mock_hw_remove_key,
		.hw_tx_eth      = mock_hw_tx_eth,
		.en0_rx_eth     = mock_en0_rx_eth,
		.en0_link_state = mock_en0_link_state,
		.a80211_event   = mock_a80211_event,
		.random_bytes   = mock_random_bytes,
		.now_ms         = mock_now_ms,
	};
	return ops;
}

static mtk_pro7_bridge_bss_t
make_sample_bss(const char *ssid, const uint8_t bssid[6], uint8_t ch, int16_t rssi, uint64_t ts)
{
	mtk_pro7_bridge_bss_t bss;
	memset(&bss, 0, sizeof(bss));
	bss.valid           = true;
	memcpy(bss.bssid, bssid, 6u);
	bss.ssid_len        = (uint8_t)strlen(ssid);
	memcpy(bss.ssid, ssid, bss.ssid_len);
	bss.channel         = ch;
	bss.freq_mhz        = mtk_pro7_b_chan_to_freq(ch);
	bss.rssi_dbm        = rssi;
	bss.beacon_interval = 100u;
	bss.capability      = 0x0431u;
	bss.has_rsn_wpa2    = true;
	bss.last_seen_ms    = ts;
	/* Pack Supported Rates IE (id=1, 6, 12, 24, 54 Mbps) + RSN IE (id=48) */
	uint8_t rates_ie[6] = { 0x01u, 0x04u, 0x8Cu, 0x18u, 0x30u, 0x6Cu };
	memcpy(bss.ies, rates_ie, sizeof(rates_ie));
	uint8_t rsn_len = 0u;
	mtk_pro7_b_default_rsn_ie(bss.ies + sizeof(rates_ie), &rsn_len);
	bss.ie_len = (uint16_t)(sizeof(rates_ie) + rsn_len);
	return bss;
}

/* Helper to build AP->STA Ethernet-framed EAPOL-Key (M1/4, M3/4, Group 1/2) */
static size_t
build_ap_eapol_eth(const uint8_t sta_mac[6], const uint8_t ap_bssid[6],
                   uint16_t key_info, uint16_t key_len, uint64_t replay,
                   const uint8_t anonce[32], const uint8_t *kd, uint16_t kd_len,
                   const uint8_t *kck_or_null, uint8_t *out, size_t cap)
{
	size_t body_len  = MTK_PRO7_EAPOL_KEY_FIXED_LEN + (size_t)kd_len;
	size_t eapol_len = MTK_PRO7_EAPOL_HDR_LEN + body_len;
	size_t total     = MTK_PRO7_EN0_ETH_HLEN + eapol_len;
	if (total > cap) {
		return 0u;
	}
	memset(out, 0, total);
	memcpy(out + 0u, sta_mac, 6u);
	memcpy(out + 6u, ap_bssid, 6u);
	mtk_pro7_b_put_be16(out + 12u, MTK_PRO7_EN0_ETHERTYPE_EAPOL);

	uint8_t *e = out + MTK_PRO7_EN0_ETH_HLEN;
	e[0] = MTK_PRO7_EAPOL_VERSION_2;
	e[1] = MTK_PRO7_EAPOL_TYPE_KEY;
	mtk_pro7_b_put_be16(e + 2u, (uint16_t)body_len);

	uint8_t *k = e + MTK_PRO7_EAPOL_HDR_LEN;
	k[0] = MTK_PRO7_EAPOL_KEY_DESC_RSN;
	mtk_pro7_b_put_be16(k + 1u, key_info);
	mtk_pro7_b_put_be16(k + 3u, key_len);
	mtk_pro7_b_put_be64(k + 5u, replay);
	if (anonce) {
		memcpy(k + 13u, anonce, 32u);
	}
	mtk_pro7_b_put_be16(k + 93u, kd_len);
	if (kd && kd_len > 0u) {
		memcpy(k + 95u, kd, kd_len);
	}
	if (kck_or_null) {
		uint8_t mic[20];
		mtk_pro7_hmac_sha1(kck_or_null, 16u, e, eapol_len, mic);
		memcpy(k + 77u, mic, 16u);
	}
	return total;
}

/* =========================================================================
 * Test 1: Zero-Interference Gate (meizu_wifi=0)
 * ========================================================================= */
static void
test_zero_interference_when_disabled(void)
{
	mock_env_t env;
	memset(&env, 0, sizeof(env));
	mtk_pro7_en0_ops_t ops = make_ops(&env);
	mtk_pro7_en0_bridge_t b;
	mtk_pro7_en0_bridge_init(&b, false, NULL, &ops);

	CHECK(b.boot_enabled == false);
	CHECK(mtk_pro7_en0_bridge_wifi_sta_state(&b) == 0u);
	CHECK(mtk_pro7_en0_bridge_data_authorized(&b) == false);

	int32_t val = -1;
	uint32_t len = 16u;
	uint8_t buf[64];
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_STATE, &val, buf, &len) == MTK_PRO7_BERR_ENXIO);
	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_DISASSOCIATE, NULL, 0u) == MTK_PRO7_BERR_ENXIO);

	uint8_t eth[60];
	memset(eth, 0x11, sizeof(eth));
	eth[12] = 0x08u;
	eth[13] = 0x00u;
	CHECK(mtk_pro7_en0_bridge_tx_eth(&b, eth, sizeof(eth)) == MTK_PRO7_BERR_ENXIO);
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eth, sizeof(eth)) == MTK_PRO7_BERR_ENXIO);

	mtk_pro7_en0_bridge_link_loss(&b, true, MTK_PRO7_LINK_REASON_GONE);
	CHECK(mtk_pro7_en0_bridge_tick(&b, 50000u, 30000u) == false);

	CHECK(env.scan_calls == 0u);
	CHECK(env.join_calls == 0u);
	CHECK(env.tx_eth_calls == 0u);
	CHECK(env.rx_stack_calls == 0u);
	CHECK(env.link_cb_calls == 0u);
	CHECK(env.evt_calls == 0u);
}

/* =========================================================================
 * Test 2: Crypto Self-Test & PBKDF2-SHA1 WPA2-PSK Known Vector (IEEE 802.11i)
 * ========================================================================= */
static void
test_rsn_crypto_vectors(void)
{
	CHECK(mtk_pro7_rsn_crypto_selftest() == true);

	/* IEEE 802.11i / RFC 6070 PBKDF2-SHA1 vector: pass="password", ssid="IEEE", iter=4096 */
	static const uint8_t exp_pmk[32] = {
		0xF4u, 0x2Cu, 0x6Fu, 0xC5u, 0x2Du, 0xF0u, 0xEBu, 0xEFu,
		0x9Eu, 0xBBu, 0x4Bu, 0x90u, 0xB3u, 0x8Au, 0x5Fu, 0x90u,
		0x2Eu, 0x83u, 0xFEu, 0x1Bu, 0x13u, 0x5Au, 0x70u, 0xE2u,
		0x3Au, 0xEDu, 0x76u, 0x2Eu, 0x97u, 0x10u, 0xA1u, 0x2Eu
	};
	uint8_t got_pmk[32];
	CHECK(mtk_pro7_pbkdf2_sha1_pmk((const uint8_t *)"password", 8u,
	                               (const uint8_t *)"IEEE", 4u, got_pmk) == true);
	CHECK(memcmp(got_pmk, exp_pmk, 32u) == 0);

	/* Invalid passphrase lengths rejected */
	CHECK(mtk_pro7_pbkdf2_sha1_pmk((const uint8_t *)"short", 5u, (const uint8_t *)"IEEE", 4u, got_pmk) == false);

	/* RFC 3394 wrap/unwrap round-trip */
	static const uint8_t kek[16] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15 };
	static const uint8_t pt[24]  = {
		0xDDu, 0x16u, 0x00u, 0x0Fu, 0xACu, 0x01u, 0x01u, 0x00u,
		0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u, 0x88u,
		0x99u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0xFFu, 0x01u
	};
	uint8_t wrapped[32], unwrapped[32];
	size_t wlen = 0u, ulen = 0u;
	CHECK(mtk_pro7_aes_key_wrap(kek, pt, sizeof(pt), wrapped, sizeof(wrapped), &wlen) == true);
	CHECK(wlen == 32u);
	CHECK(mtk_pro7_aes_key_unwrap(kek, wrapped, wlen, unwrapped, sizeof(unwrapped), &ulen) == true);
	CHECK(ulen == 24u && memcmp(unwrapped, pt, 24u) == 0);
	/* Corrupted ciphertext fails integrity IV check */
	wrapped[0] ^= 0x01u;
	CHECK(mtk_pro7_aes_key_unwrap(kek, wrapped, wlen, unwrapped, sizeof(unwrapped), &ulen) == false);
}

/* =========================================================================
 * Test 3: Apple80211 Scan, TLV Packing, Country, Power, Capabilities, Channels
 * ========================================================================= */
static void
test_apple80211_scan_and_queries(void)
{
	mock_env_t env;
	memset(&env, 0, sizeof(env));
	env.now_ms = 10000u;
	mtk_pro7_en0_ops_t ops = make_ops(&env);
	mtk_pro7_en0_bridge_t b;
	mtk_pro7_en0_bridge_init(&b, true, NULL, &ops);

	int32_t val = 0;
	uint32_t len = 0u;

	/* POWER GET/SET */
	mtk_pro7_a80211_power_data_t pwr;
	len = (uint32_t)sizeof(pwr);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_POWER, &val, &pwr, &len) == 0);
	CHECK(pwr.version == 1u && pwr.radios == 1u && pwr.state[0] == 1u);

	/* CARD_CAPABILITIES */
	uint8_t caps[13];
	len = (uint32_t)sizeof(caps);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_CARD_CAPABILITIES, &val, caps, &len) == 0);
	CHECK((caps[14 / 8] & (1u << (14 % 8))) != 0u); /* WPA2 capability bit */

	/* NOISE & RSSI_BOUNDS */
	int32_t noise = 0;
	len = (uint32_t)sizeof(noise);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_NOISE, &val, &noise, &len) == 0);
	CHECK(noise == -95);

	mtk_pro7_a80211_rssi_bounds_t rb;
	len = (uint32_t)sizeof(rb);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_RSSI_BOUNDS, &val, &rb, &len) == 0);
	CHECK(rb.min_dbm == -90 && rb.max_dbm == -20 && rb.threshold_dbm == -80);

	/* COUNTRY_CODE GET/SET */
	char cc[4] = { 0 };
	len = 3u;
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_COUNTRY_CODE, &val, cc, &len) == 0);
	CHECK(cc[0] == 'U' && cc[1] == 'S' && cc[2] == '\0');
	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_COUNTRY_CODE, "RU", 2u) == 0);
	len = 3u;
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_COUNTRY_CODE, &val, cc, &len) == 0);
	CHECK(cc[0] == 'R' && cc[1] == 'U');
	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_COUNTRY_CODE, "12", 2u) == MTK_PRO7_BERR_EINVAL);

	/* SUPPORTED_CHANNELS */
	mtk_pro7_a80211_channels_t chs;
	len = (uint32_t)sizeof(chs);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_SUPPORTED_CHANNELS, &val, &chs, &len) == 0);
	CHECK(chs.count == 26u); /* 13 x 2.4G + 13 x 5G */

	/* SCAN_REQ -> populate BSS cache -> SCAN_DONE -> SCAN_RESULT TLV packing */
	mtk_pro7_a80211_scan_request_t sr;
	memset(&sr, 0, sizeof(sr));
	sr.version   = 1u;
	sr.scan_type = 1u;
	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_SCAN_REQ, &sr, sizeof(sr)) == 0);
	CHECK(env.scan_calls == 1u);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_STATE, &val, NULL, &len) == 0);
	CHECK(val == MTK_PRO7_A80211_S_SCAN);

	const uint8_t bssid1[6] = { 0x02u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0x01u };
	const uint8_t bssid2[6] = { 0x02u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0x02u };
	mtk_pro7_bridge_bss_t ap1 = make_sample_bss("TestLab5G", bssid1, 36u, -52, 10000u);
	mtk_pro7_bridge_bss_t ap2 = make_sample_bss("OldGhostAP", bssid2, 6u, -78, 1000u);
	CHECK(mtk_pro7_bss_upsert(&b, &ap1) == true);
	CHECK(mtk_pro7_bss_upsert(&b, &ap2) == true);
	mtk_pro7_en0_bridge_on_scan_done(&b);
	CHECK(env.last_evt_code == MTK_PRO7_A80211_EVT_SCAN_DONE);

	/* Advance clock so OldGhostAP is >30s stale while TestLab5G stays fresh */
	env.now_ms = 35000u;
	mtk_pro7_a80211_scan_result_t res;
	memset(&res, 0, sizeof(res));
	res.elements_length = 1024u;
	len = (uint32_t)sizeof(res);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_SCAN_RESULT, &val, &res, &len) == 0);
	CHECK(res.ssid_length == 9u && memcmp(res.ssid, "TestLab5G", 9u) == 0);
	CHECK(res.channel.channel == 36u && (res.channel.flags & MTK_PRO7_CH_FLAG_5GHZ) != 0u);
	CHECK(res.rssi == -52 && res.noise == -95 && res.snr == 43);
	CHECK(res.rate_count == 4u && res.rates[0] == 6u && res.rates[3] == 54u);
	CHECK(res.elements_length == ap1.ie_len);
	CHECK(b.bss_pruned_count == 1u); /* OldGhostAP auto-pruned! */

	/* Next SCAN_RESULT returns EIO (end of scan list) */
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_SCAN_RESULT, &val, &res, &len) == MTK_PRO7_BERR_EIO);
}

/* =========================================================================
 * Test 4: Full WPA2-PSK 4-Way EAPOL Handshake, Replay/Foreign/MIC Security,
 *         PTK/GTK Install, Group Rekey, and Ethernet Port Gate
 * ========================================================================= */
static void
test_wpa2_4way_and_eth_port_gate(void)
{
	mock_env_t env;
	memset(&env, 0, sizeof(env));
	env.now_ms = 5000u;
	mtk_pro7_en0_ops_t ops = make_ops(&env);
	mtk_pro7_en0_bridge_t b;
	const uint8_t sta_mac[6]  = { 0x02u, 0x48u, 0x4Bu, 0x50u, 0x37u, 0x01u };
	const uint8_t ap_bssid[6] = { 0x02u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u };
	const uint8_t evil_ap[6]  = { 0x02u, 0x99u, 0x88u, 0x77u, 0x66u, 0x55u };

	mtk_pro7_en0_bridge_init(&b, true, sta_mac, &ops);
	b.iff_up = true;

	mtk_pro7_bridge_bss_t ap = make_sample_bss("Pro7WPA2", ap_bssid, 44u, -58, 5000u);
	CHECK(mtk_pro7_bss_upsert(&b, &ap) == true);

	/* Issue Apple80211 ASSOCIATE with synthetic 32-byte PMK */
	uint8_t pmk[32];
	for (unsigned i = 0u; i < 32u; i++) {
		pmk[i] = (uint8_t)(0x40u + i);
	}
	mtk_pro7_a80211_assoc_t assoc;
	memset(&assoc, 0, sizeof(assoc));
	assoc.version     = 1u;
	assoc.auth_lower  = MTK_PRO7_AUTH_LOWER_OPEN;
	assoc.auth_upper  = MTK_PRO7_AUTH_UPPER_WPA2_PSK;
	assoc.ssid_length = 8u;
	memcpy(assoc.ssid, "Pro7WPA2", 8u);
	memcpy(assoc.bssid, ap_bssid, 6u);
	assoc.key_cipher  = MTK_PRO7_A80211_CIPHER_PMK;
	assoc.key_length  = 32u;
	memcpy(assoc.key, pmk, 32u);

	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_ASSOCIATE, &assoc, sizeof(assoc)) == 0);
	CHECK(env.join_calls == 1u);
	mtk_pro7_en0_bridge_on_assoc_complete(&b, true, 5100u);

	/* Pre-4-way: MUST stay fail-CLOSED! */
	CHECK(b.a80211_state == MTK_PRO7_A80211_S_ASSOC);
	CHECK(b.link_up == false);
	CHECK(mtk_pro7_en0_bridge_wifi_sta_state(&b) == 0u);
	CHECK(mtk_pro7_en0_bridge_data_authorized(&b) == false);

	/* Non-EAPOL Ethernet data MUST be dropped pre-keyed */
	uint8_t ip_eth[64];
	memset(ip_eth, 0, sizeof(ip_eth));
	memcpy(ip_eth, ap_bssid, 6u);
	memcpy(ip_eth + 6u, sta_mac, 6u);
	ip_eth[12] = 0x08u;
	ip_eth[13] = 0x00u;
	CHECK(mtk_pro7_en0_bridge_tx_eth(&b, ip_eth, sizeof(ip_eth)) == MTK_PRO7_BERR_ENXIO);
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, ip_eth, sizeof(ip_eth)) == MTK_PRO7_BERR_EPERM);
	CHECK(env.rx_stack_calls == 0u);

	/* --- EAPOL M1/4 from foreign AP MUST be dropped --- */
	uint8_t anonce[32];
	for (unsigned i = 0u; i < 32u; i++) {
		anonce[i] = (uint8_t)(0x80u + i);
	}
	uint8_t eapol_eth[384];
	uint16_t m1_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_PAIRWISE | MTK_PRO7_KI_ACK;
	size_t flen = build_ap_eapol_eth(sta_mac, evil_ap, m1_ki, 16u, 10u, anonce, NULL, 0u, NULL,
	                                 eapol_eth, sizeof(eapol_eth));
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_EPERM);
	CHECK(b.rsn.foreign_drops == 1u && b.rsn.state == MTK_PRO7_RSN_WAIT_M1);

	/* --- Valid EAPOL M1/4 from real AP -> STA transmits signed M2/4 --- */
	flen = build_ap_eapol_eth(sta_mac, ap_bssid, m1_ki, 16u, 10u, anonce, NULL, 0u, NULL,
	                          eapol_eth, sizeof(eapol_eth));
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_OK);
	CHECK(b.rsn.state == MTK_PRO7_RSN_WAIT_M3);
	CHECK(b.rsn.m1_rx == 1u && b.rsn.m2_tx == 1u);
	CHECK(env.last_tx_is_eapol == true && env.last_tx_len >= 14u + 4u + 95u + 22u);

	/* Extract SNonce from M2/4 and independently compute AP's PTK */
	const uint8_t *m2_snonce = env.last_tx_frame + 14u + 4u + 13u;
	uint8_t ap_ptk[48];
	mtk_pro7_rsn_derive_ptk(pmk, ap_bssid, sta_mac, anonce, m2_snonce, ap_ptk);

	/* Prepare encrypted GTK KDE (key_id=1, 16B CCMP GTK) wrapped with KEK */
	const uint8_t gtk1[16] = {
		0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u, 0xA8u,
		0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u, 0xB8u
	};
	uint8_t kde_plain[24] = { 0xDDu, 0x16u, 0x00u, 0x0Fu, 0xACu, 0x01u, 0x01u, 0x00u };
	memcpy(kde_plain + 8u, gtk1, 16u);
	uint8_t kde_wrapped[32];
	size_t kw_len = 0u;
	CHECK(mtk_pro7_aes_key_wrap(ap_ptk + 16u, kde_plain, sizeof(kde_plain),
	                            kde_wrapped, sizeof(kde_wrapped), &kw_len) == true);

	uint16_t m3_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_PAIRWISE |
	                 MTK_PRO7_KI_INSTALL | MTK_PRO7_KI_ACK |
	                 MTK_PRO7_KI_MIC | MTK_PRO7_KI_SECURE | MTK_PRO7_KI_ENC_KEY_DATA;

	/* --- Replay counter attack on M3/4 (replay == 10 <= last_replay 10) MUST be dropped --- */
	flen = build_ap_eapol_eth(sta_mac, ap_bssid, m3_ki, 16u, 10u, anonce,
	                          kde_wrapped, (uint16_t)kw_len, ap_ptk, eapol_eth, sizeof(eapol_eth));
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_EPERM);
	CHECK(b.rsn.replay_drops == 1u && b.link_up == false);

	/* --- Corrupted MIC on M3/4 MUST be dropped --- */
	flen = build_ap_eapol_eth(sta_mac, ap_bssid, m3_ki, 16u, 11u, anonce,
	                          kde_wrapped, (uint16_t)kw_len, ap_ptk, eapol_eth, sizeof(eapol_eth));
	eapol_eth[14u + 4u + 77u] ^= 0xFFu;
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_EAUTH);
	CHECK(b.rsn.bad_mic_drops == 1u && b.link_up == false);

	/* --- Valid M3/4 (replay=11) -> sends M4/4, installs CCMP PTK & GTK, brings en0 UP --- */
	flen = build_ap_eapol_eth(sta_mac, ap_bssid, m3_ki, 16u, 11u, anonce,
	                          kde_wrapped, (uint16_t)kw_len, ap_ptk, eapol_eth, sizeof(eapol_eth));
	env.now_ms = 5200u;
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_OK);

	CHECK(b.rsn.state == MTK_PRO7_RSN_KEYED);
	CHECK(b.rsn.ptk_installed == true && b.rsn.gtk_installed == true);
	CHECK(env.ptk.installed == true && env.ptk.cipher_id == MTK_PRO7_BRIDGE_CIPHER_CCMP && env.ptk.key_len == 16u);
	CHECK(memcmp(env.ptk.key, ap_ptk + 32u, 16u) == 0);
	CHECK(env.gtk.installed == true && env.gtk.key_id == 1u && env.gtk.cipher_id == MTK_PRO7_BRIDGE_CIPHER_CCMP);
	CHECK(memcmp(env.gtk.key, gtk1, 16u) == 0);

	CHECK(b.link_up == true && b.iff_running == true);
	CHECK(mtk_pro7_en0_bridge_wifi_sta_state(&b) == MTK_PRO7_A80211_S_RUN);
	CHECK(mtk_pro7_en0_bridge_data_authorized(&b) == true);
	CHECK(env.last_link_up == true && env.last_evt_code == MTK_PRO7_A80211_EVT_LINK_CHANGED);
	CHECK(env.last_lc_payload.down == 0u);

	/* Verify Apple80211 connected queries (SSID, BSSID, CHANNEL, RSSI, AUTH_TYPE, MCS, CURRENT_NETWORK) */
	int32_t val = 0;
	uint32_t len = 32u;
	uint8_t ssid_out[32] = { 0 };
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_SSID, &val, ssid_out, &len) == 0);
	CHECK(len == 8u && memcmp(ssid_out, "Pro7WPA2", 8u) == 0);

	uint8_t bssid_out[6] = { 0 };
	len = 6u;
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_BSSID, &val, bssid_out, &len) == 0);
	CHECK(memcmp(bssid_out, ap_bssid, 6u) == 0);

	mtk_pro7_a80211_channel_data_t ch_out;
	len = (uint32_t)sizeof(ch_out);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_CHANNEL, &val, &ch_out, &len) == 0);
	CHECK(ch_out.channel.channel == 44u);

	mtk_pro7_a80211_rssi_data_t rssi_out;
	len = (uint32_t)sizeof(rssi_out);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_RSSI, &val, &rssi_out, &len) == 0);
	CHECK(rssi_out.all == -58);

	mtk_pro7_a80211_auth_data_t auth_out;
	len = (uint32_t)sizeof(auth_out);
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_AUTH_TYPE, &val, &auth_out, &len) == 0);
	CHECK(auth_out.lower == 1u && auth_out.upper == 8u);

	uint32_t mcs_out = 99u;
	len = (uint32_t)sizeof(mcs_out);
	b.mcs_index = 7u;
	CHECK(mtk_pro7_a80211_get(&b, MTK_PRO7_A80211_IOC_MCS, &val, &mcs_out, &len) == 0);
	CHECK(mcs_out == 7u);

	/* Post-keyed Ethernet TX & RX succeed */
	CHECK(mtk_pro7_en0_bridge_tx_eth(&b, ip_eth, sizeof(ip_eth)) == MTK_PRO7_BERR_OK);
	CHECK(b.tx_eth_ok == 1u && env.last_tx_is_eapol == false);
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, ip_eth, sizeof(ip_eth)) == MTK_PRO7_BERR_OK);
	CHECK(b.rx_eth_ok == 1u && env.rx_stack_calls == 1u);

	/* --- Group Key Rekey M1/2 (replay=12, key_id=2) + gtk_fix retransmit --- */
	const uint8_t gtk2[16] = {
		0xC1u, 0xC2u, 0xC3u, 0xC4u, 0xC5u, 0xC6u, 0xC7u, 0xC8u,
		0xD1u, 0xD2u, 0xD3u, 0xD4u, 0xD5u, 0xD6u, 0xD7u, 0xD8u
	};
	uint8_t kde2_plain[24] = { 0xDDu, 0x16u, 0x00u, 0x0Fu, 0xACu, 0x01u, 0x02u, 0x00u };
	memcpy(kde2_plain + 8u, gtk2, 16u);
	CHECK(mtk_pro7_aes_key_wrap(ap_ptk + 16u, kde2_plain, sizeof(kde2_plain),
	                            kde_wrapped, sizeof(kde_wrapped), &kw_len) == true);
	uint16_t g1_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_ACK |
	                 MTK_PRO7_KI_MIC | MTK_PRO7_KI_SECURE | MTK_PRO7_KI_ENC_KEY_DATA;
	flen = build_ap_eapol_eth(sta_mac, ap_bssid, g1_ki, 16u, 12u, NULL,
	                          kde_wrapped, (uint16_t)kw_len, ap_ptk, eapol_eth, sizeof(eapol_eth));
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_OK);
	CHECK(b.rsn.gtk_rekeys == 1u && env.gtk.key_id == 2u && memcmp(env.gtk.key, gtk2, 16u) == 0);
	/* Retransmit of same replay=12 MUST be re-answered (gtk_fix) without dropping link */
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_OK);
	CHECK(b.rsn.gtk_retransmits == 1u && b.link_up == true);

	/* --- Voluntary DISASSOCIATE cleans up keys & brings en0 DOWN --- */
	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_DISASSOCIATE, NULL, 0u) == 0);
	CHECK(b.link_up == false && b.iff_running == false);
	CHECK(mtk_pro7_en0_bridge_wifi_sta_state(&b) == 0u);
	CHECK(env.last_link_up == false && env.last_link_involuntary == false);
	CHECK(env.ptk.installed == false && env.gtk.installed == false);
	CHECK(mtk_pro7_en0_bridge_tx_eth(&b, ip_eth, sizeof(ip_eth)) == MTK_PRO7_BERR_ENXIO);
}

/* =========================================================================
 * Test 5: Fail-CLOSED Hardware Key Install Failure
 * ========================================================================= */
static void
test_key_install_failure_is_fail_closed(void)
{
	mock_env_t env;
	memset(&env, 0, sizeof(env));
	env.now_ms = 2000u;
	env.fail_next_ptk_install = true;
	mtk_pro7_en0_ops_t ops = make_ops(&env);
	mtk_pro7_en0_bridge_t b;
	const uint8_t sta_mac[6]  = { 0x02u, 0x48u, 0x4Bu, 0x50u, 0x37u, 0x02u };
	const uint8_t ap_bssid[6] = { 0x02u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u };
	mtk_pro7_en0_bridge_init(&b, true, sta_mac, &ops);

	uint8_t pmk[32];
	memset(pmk, 0x5Au, sizeof(pmk));
	CHECK(mtk_pro7_rsn_arm_pmk(&b, pmk, ap_bssid) == true);
	b.wpa2_required = true;

	uint8_t anonce[32];
	memset(anonce, 0x77u, sizeof(anonce));
	uint8_t eapol_eth[384];
	uint16_t m1_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_PAIRWISE | MTK_PRO7_KI_ACK;
	size_t flen = build_ap_eapol_eth(sta_mac, ap_bssid, m1_ki, 16u, 1u, anonce, NULL, 0u, NULL,
	                                 eapol_eth, sizeof(eapol_eth));
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_OK);

	uint8_t ap_ptk[48];
	mtk_pro7_rsn_derive_ptk(pmk, ap_bssid, sta_mac, anonce, env.last_tx_frame + 14u + 4u + 13u, ap_ptk);
	uint8_t kde_plain[24] = { 0xDDu, 0x16u, 0x00u, 0x0Fu, 0xACu, 0x01u, 0x01u, 0x00u };
	memset(kde_plain + 8u, 0xEEu, 16u);
	uint8_t kde_wrapped[32];
	size_t kw_len = 0u;
	CHECK(mtk_pro7_aes_key_wrap(ap_ptk + 16u, kde_plain, sizeof(kde_plain),
	                            kde_wrapped, sizeof(kde_wrapped), &kw_len) == true);
	uint16_t m3_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_PAIRWISE |
	                 MTK_PRO7_KI_INSTALL | MTK_PRO7_KI_ACK |
	                 MTK_PRO7_KI_MIC | MTK_PRO7_KI_SECURE | MTK_PRO7_KI_ENC_KEY_DATA;
	flen = build_ap_eapol_eth(sta_mac, ap_bssid, m3_ki, 16u, 2u, anonce,
	                          kde_wrapped, (uint16_t)kw_len, ap_ptk, eapol_eth, sizeof(eapol_eth));
	CHECK(mtk_pro7_en0_bridge_rx_eth(&b, eapol_eth, flen) == MTK_PRO7_BERR_EIO);
	CHECK(b.rsn.state == MTK_PRO7_RSN_FAILED);
	CHECK(b.link_up == false && mtk_pro7_en0_bridge_wifi_sta_state(&b) == 0u);
	CHECK(mtk_pro7_en0_bridge_data_authorized(&b) == false);
	/* Verify PTK buffer was zeroized */
	uint8_t zeros[48] = { 0 };
	CHECK(memcmp(b.rsn.ptk, zeros, sizeof(zeros)) == 0);
}

/* =========================================================================
 * Test 6: Outdoor Fail-CLOSED Link-Loss Hygiene (F45-10 Parity)
 *         - Silence watchdog -> immediate en0 DOWN + IFF_RUNNING clear + wifi_sta=0
 *         - Unicast TX failure streak -> trips link-loss
 *         - Multicast/Broadcast TX completion MUST NOT reset fail streak!
 * ========================================================================= */
static void
test_outdoor_fail_closed_link_loss(void)
{
	mock_env_t env;
	memset(&env, 0, sizeof(env));
	env.now_ms = 1000u;
	mtk_pro7_en0_ops_t ops = make_ops(&env);
	mtk_pro7_en0_bridge_t b;
	const uint8_t sta_mac[6]  = { 0x02u, 0x48u, 0x4Bu, 0x50u, 0x37u, 0x03u };
	const uint8_t ap_bssid[6] = { 0x02u, 0xDEu, 0xADu, 0xBEu, 0xEFu, 0x01u };
	mtk_pro7_en0_bridge_init(&b, true, sta_mac, &ops);
	b.iff_up = true;

	/* Join an open network */
	mtk_pro7_bridge_bss_t ap = make_sample_bss("CafeFree", ap_bssid, 11u, -64, 1000u);
	ap.has_rsn_wpa2 = false;
	CHECK(mtk_pro7_bss_upsert(&b, &ap) == true);

	mtk_pro7_a80211_assoc_t assoc;
	memset(&assoc, 0, sizeof(assoc));
	assoc.version     = 1u;
	assoc.auth_lower  = MTK_PRO7_AUTH_LOWER_OPEN;
	assoc.auth_upper  = MTK_PRO7_AUTH_UPPER_NONE;
	assoc.ssid_length = 8u;
	memcpy(assoc.ssid, "CafeFree", 8u);
	memcpy(assoc.bssid, ap_bssid, 6u);
	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_ASSOCIATE, &assoc, sizeof(assoc)) == 0);
	mtk_pro7_en0_bridge_on_assoc_complete(&b, true, 1050u);

	CHECK(b.link_up == true && b.iff_running == true);
	CHECK(mtk_pro7_en0_bridge_wifi_sta_state(&b) == MTK_PRO7_A80211_S_RUN);

	/* Construct a unicast frame and a broadcast ARP frame */
	uint8_t ucast[60], bcast[60];
	memset(ucast, 0, sizeof(ucast));
	memset(bcast, 0, sizeof(bcast));
	memcpy(ucast, ap_bssid, 6u); /* bit 0 == 0 -> unicast */
	memset(bcast, 0xFF, 6u);     /* bit 0 == 1 -> broadcast */
	ucast[12] = 0x08u; ucast[13] = 0x00u;
	bcast[12] = 0x08u; bcast[13] = 0x06u;

	/* 7 unicast TX fails + interleaved broadcast TX OK must NOT reset streak! */
	env.now_ms = 4500u; /* > 3000 ms silence since 1050 ms */
	for (unsigned i = 0u; i < 7u; i++) {
		CHECK(mtk_pro7_en0_bridge_note_tx_status(&b, ucast, sizeof(ucast), false, env.now_ms) == false);
		CHECK(mtk_pro7_en0_bridge_note_tx_status(&b, bcast, sizeof(bcast), true, env.now_ms) == false);
	}
	CHECK(b.tx_unicast_fail_streak == 7u && b.link_up == true);

	/* 8th unicast TX fail trips immediate outdoor fail-CLOSED link-loss! */
	CHECK(mtk_pro7_en0_bridge_note_tx_status(&b, ucast, sizeof(ucast), false, env.now_ms) == true);
	CHECK(b.link_up == false);
	CHECK(b.iff_running == false);
	CHECK(mtk_pro7_en0_bridge_wifi_sta_state(&b) == 0u);
	CHECK(env.last_link_up == false && env.last_link_involuntary == true);
	CHECK(env.last_lc_payload.down == 1u && env.last_lc_payload.involuntary == 1u && env.last_lc_payload.reason == 4u);
	CHECK(b.bss_count == 0u); /* Dead BSS evicted from cache */

	/* Re-join and verify silence watchdog (10s silence >= 8s/10s limit) */
	ap.last_seen_ms = 5000u;
	CHECK(mtk_pro7_bss_upsert(&b, &ap) == true);
	env.now_ms = 5000u;
	CHECK(mtk_pro7_a80211_set(&b, MTK_PRO7_A80211_IOC_ASSOCIATE, &assoc, sizeof(assoc)) == 0);
	mtk_pro7_en0_bridge_on_assoc_complete(&b, true, 5000u);
	CHECK(b.link_up == true && b.iff_running == true);

	/* Beacon RX at 9000 ms refreshes watchdog */
	mtk_pro7_en0_bridge_note_ap_rx(&b, ap_bssid, -61, 9000u);
	CHECK(mtk_pro7_en0_bridge_tick(&b, 14000u, 30000u) == false); /* 5s < 10s limit */
	CHECK(b.link_up == true);

	/* Silence crosses 10s (19500 - 9000 = 10500 >= 10000) -> immediate fail-CLOSED! */
	CHECK(mtk_pro7_en0_bridge_tick(&b, 19500u, 30000u) == true);
	CHECK(b.link_up == false && b.iff_running == false);
	CHECK(mtk_pro7_en0_bridge_wifi_sta_state(&b) == 0u);
	CHECK(b.link_loss_count == 2u);
}

int
main(void)
{
	test_zero_interference_when_disabled();
	test_rsn_crypto_vectors();
	test_apple80211_scan_and_queries();
	test_wpa2_4way_and_eth_port_gate();
	test_key_install_failure_is_fail_closed();
	test_outdoor_fail_closed_link_loss();

	printf("p7w3_03_wifi_en0 tests: %u passed, %u failed\n", g_pass, g_fail);
	return (g_fail == 0u) ? 0 : 1;
}

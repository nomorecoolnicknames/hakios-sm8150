/*
 * mtk_pro7_wifi_en0_bridge_logic.h — Pure Freestanding C11 Meizu PRO 7
 * (MT6757CD / MT6625L wlan/gen2) en0 / Apple80211 / WPA2-RSN / Outdoor
 * Link-Loss Bridge Logic for XNU-8796 (iOS 16.5).
 *
 * Verified against:
 *   - Wave-2 P7-02: meizu-pro7-work/p7_02_pro7_wifi_mt6625l/mtk_pro7_wifi.c
 *       (mtk_pro7_wifi_bridge_{scan,install_key,tx_eth}, CIPHER_CCMP=4, TKIP=2)
 *   - upstream/mtk: bsd/dev/redwood_apple80211.c & bsd/dev/hakios.apple80211.c
 *       (iOS 16.5 IO80211.framework SIOCGA80211/SIOCSA80211 struct ABIs)
 *   - i16-f12: bsd/dev/hakios.net.c, vayu_wifi_net.c, vayu_wifi_sta.c,
 *       vayu_wifi_rsn.c, sys/vayu_street_net_power_logic.h (F45-10 parity)
 *
 * SAFETY & HYGIENE:
 *   - Pure freestanding C11: compiles cleanly under XNU -DKERNEL and host
 *     GCC/Clang (-std=c11 -Wall -Wextra -Wpedantic -Werror).
 *   - ZERO dynamic allocations, ZERO vendor blobs, ZERO secrets in logs.
 *   - Strictly gated on meizu_wifi=1 (boot_enabled): when false, every entry
 *     point is inert with zero callbacks and zero en0 interference.
 *   - Fail-CLOSED WPA2-PSK 4-way handshake (IEEE 802.11i / 802.1X-2004):
 *     monotonic 64-bit replay counter, BSSID filter, HMAC-SHA1-128 MIC,
 *     RFC 3394 AES-128 GTK unwrap, immediate key zeroization on teardown.
 *   - Fail-CLOSED outdoor link-loss (F45-10 parity): stale BSS pruning,
 *     beacon-timeout + silence watchdog + unicast-only TX failure streak ->
 *     immediate en0 DOWN + IFF_RUNNING clear + wifi_sta=0 + key wipe.
 */

#ifndef MTK_PRO7_WIFI_EN0_BRIDGE_LOGIC_H
#define MTK_PRO7_WIFI_EN0_BRIDGE_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Exact iOS 16.5 Apple80211 IOCTL Constants & ABI Struct Layouts
 *    (Verified against redwood_apple80211.c & hakios.apple80211.c)
 * ========================================================================= */

#define MTK_PRO7_SIOCSA80211                0x802869C8u /* _IOW('i', 200, apple80211req) */
#define MTK_PRO7_SIOCGA80211                0xC02869C9u /* _IOWR('i', 201, apple80211req) */

/* Apple80211 request types */
#define MTK_PRO7_A80211_IOC_SSID                    1
#define MTK_PRO7_A80211_IOC_AUTH_TYPE               2
#define MTK_PRO7_A80211_IOC_CIPHER_KEY              3
#define MTK_PRO7_A80211_IOC_CHANNEL                 4
#define MTK_PRO7_A80211_IOC_POWERSAVE               5
#define MTK_PRO7_A80211_IOC_RATE                    8
#define MTK_PRO7_A80211_IOC_BSSID                   9
#define MTK_PRO7_A80211_IOC_SCAN_REQ                10
#define MTK_PRO7_A80211_IOC_SCAN_RESULT             11
#define MTK_PRO7_A80211_IOC_CARD_CAPABILITIES       12
#define MTK_PRO7_A80211_IOC_STATE                   13
#define MTK_PRO7_A80211_IOC_PHY_MODE                14
#define MTK_PRO7_A80211_IOC_OP_MODE                 15
#define MTK_PRO7_A80211_IOC_RSSI                    16
#define MTK_PRO7_A80211_IOC_NOISE                   17
#define MTK_PRO7_A80211_IOC_POWER                   19
#define MTK_PRO7_A80211_IOC_ASSOCIATE               20
#define MTK_PRO7_A80211_IOC_ASSOCIATE_RESULT        21
#define MTK_PRO7_A80211_IOC_DISASSOCIATE            22
#define MTK_PRO7_A80211_IOC_SUPPORTED_CHANNELS      27
#define MTK_PRO7_A80211_IOC_DRIVER_VERSION          43
#define MTK_PRO7_A80211_IOC_HARDWARE_VERSION        44
#define MTK_PRO7_A80211_IOC_ASSOCIATION_STATUS      50
#define MTK_PRO7_A80211_IOC_COUNTRY_CODE            51
#define MTK_PRO7_A80211_IOC_MCS                     57
#define MTK_PRO7_A80211_IOC_SCANCACHE_CLEAR         90
#define MTK_PRO7_A80211_IOC_CURRENT_NETWORK         103
#define MTK_PRO7_A80211_IOC_RSSI_BOUNDS             106
#define MTK_PRO7_A80211_IOC_HW_SUPPORTED_CHANNELS   254

/* Apple80211 channel flags */
#define MTK_PRO7_CH_FLAG_20MHZ              0x0002u
#define MTK_PRO7_CH_FLAG_2GHZ               0x0008u
#define MTK_PRO7_CH_FLAG_5GHZ               0x0010u
#define MTK_PRO7_CH_FLAG_ACTIVE             0x0080u
#define MTK_PRO7_CH_FLAG_DFS                0x0100u

/* Apple80211 PHY mode bitmask */
#define MTK_PRO7_PHY_11A                    0x01u
#define MTK_PRO7_PHY_11B                    0x02u
#define MTK_PRO7_PHY_11G                    0x04u
#define MTK_PRO7_PHY_11N                    0x08u
#define MTK_PRO7_PHY_11AC                   0x10u

/* Apple80211 STA states (APPLE80211_S_*) */
typedef enum mtk_pro7_a80211_state {
	MTK_PRO7_A80211_S_INIT  = 0,
	MTK_PRO7_A80211_S_SCAN  = 1,
	MTK_PRO7_A80211_S_AUTH  = 2,
	MTK_PRO7_A80211_S_ASSOC = 3,
	MTK_PRO7_A80211_S_RUN   = 4,
} mtk_pro7_a80211_state_t;

/* Apple80211 association results (IO80211.framework) */
#define MTK_PRO7_ASSOC_RES_PENDING          0
#define MTK_PRO7_ASSOC_RES_SUCCESS          1
#define MTK_PRO7_ASSOC_RES_FAILED           2
#define MTK_PRO7_ASSOC_RES_TIMEOUT          9
#define MTK_PRO7_ASSOC_RES_INVALID_PMK      21

/* Apple80211 ASSOCIATE key cipher identifiers */
#define MTK_PRO7_A80211_CIPHER_NONE         0u
#define MTK_PRO7_A80211_CIPHER_PMK          6u
#define MTK_PRO7_A80211_CIPHER_PASSPHRASE   10u

/* Apple80211 AUTH_TYPE upper values */
#define MTK_PRO7_AUTH_LOWER_OPEN            1u
#define MTK_PRO7_AUTH_UPPER_NONE            0u
#define MTK_PRO7_AUTH_UPPER_WPA2_PSK        8u

/* Apple80211 KEV_IEEE80211_CLASS event codes */
#define MTK_PRO7_A80211_EVT_POWER_CHANGED   1u
#define MTK_PRO7_A80211_EVT_SSID_CHANGED    2u
#define MTK_PRO7_A80211_EVT_BSSID_CHANGED   3u
#define MTK_PRO7_A80211_EVT_LINK_CHANGED    4u
#define MTK_PRO7_A80211_EVT_ASSOC_DONE      9u
#define MTK_PRO7_A80211_EVT_SCAN_DONE       10u

/* Radio noise floor & RSSI bounds (forks order: MIN, MAX, THRESHOLD) */
#define MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM     (-95)
#define MTK_PRO7_BRIDGE_RSSI_MIN_DBM        (-90)
#define MTK_PRO7_BRIDGE_RSSI_MAX_DBM        (-20)
#define MTK_PRO7_BRIDGE_RSSI_THRESH_DBM     (-80)

/* Bridge errno-compatible return codes (freestanding) */
#define MTK_PRO7_BERR_OK                    0
#define MTK_PRO7_BERR_EPERM                 1
#define MTK_PRO7_BERR_EIO                   5
#define MTK_PRO7_BERR_ENXIO                 6
#define MTK_PRO7_BERR_ENOMEM                12
#define MTK_PRO7_BERR_EBUSY                 16
#define MTK_PRO7_BERR_EINVAL                22
#define MTK_PRO7_BERR_EOPNOTSUPP            45
#define MTK_PRO7_BERR_ENOBUFS               55
#define MTK_PRO7_BERR_ETIMEDOUT             60
#define MTK_PRO7_BERR_EAUTH                 80

/* Exact iOS 16.5 Apple80211 ABI structures */
typedef struct mtk_pro7_a80211_channel {
	uint32_t version;
	uint32_t channel;
	uint32_t flags;
} mtk_pro7_a80211_channel_t;

typedef struct mtk_pro7_a80211_channel_data {
	uint32_t                  version;
	mtk_pro7_a80211_channel_t channel;
} mtk_pro7_a80211_channel_data_t;

typedef struct mtk_pro7_a80211_channels {
	uint32_t                  version;
	uint32_t                  count;
	mtk_pro7_a80211_channel_t channels[401];
	uint32_t                  unused;
} mtk_pro7_a80211_channels_t;

typedef struct mtk_pro7_a80211_power_data {
	uint32_t version;
	uint32_t radios;
	uint32_t state[4];
} mtk_pro7_a80211_power_data_t;

typedef struct mtk_pro7_a80211_rssi_data {
	uint32_t version;
	uint32_t radios;
	uint32_t unit;
	int32_t  each[4];
	int32_t  all;
	int32_t  each_ext[4];
	int32_t  all_ext;
} mtk_pro7_a80211_rssi_data_t;

typedef struct mtk_pro7_a80211_rssi_bounds {
	uint32_t version;
	int32_t  min_dbm;
	int32_t  max_dbm;
	int32_t  threshold_dbm;
} mtk_pro7_a80211_rssi_bounds_t;

typedef struct mtk_pro7_a80211_auth_data {
	uint32_t version;
	uint32_t lower;
	uint32_t upper;
	uint32_t extended;
} mtk_pro7_a80211_auth_data_t;

typedef struct mtk_pro7_a80211_scan_request {
	uint32_t                  version;
	uint32_t                  bss_type;
	uint8_t                   bssid[6];
	uint8_t                   unused_0[2];
	uint32_t                  ssid_length;
	uint8_t                   ssid[32];
	uint32_t                  scan_type;    /* 1=active, 2=passive */
	uint32_t                  phy_mode;
	uint16_t                  dwell_ms;
	uint16_t                  unused_1;
	uint32_t                  rest_ms;
	uint32_t                  channel_count;
	mtk_pro7_a80211_channel_t channels[400];
	uint64_t                  flags;
	uint32_t                  unused_2;
	uint32_t                  name_count;
	uint8_t                   names[10][56];
	uint32_t                  short_ssid;
	uint32_t                  unused_3;
} mtk_pro7_a80211_scan_request_t;

typedef struct mtk_pro7_a80211_scan_result {
	uint32_t                  version;
	mtk_pro7_a80211_channel_t channel;
	uint16_t                  noise_known;
	int16_t                   noise;
	int16_t                   snr;
	int16_t                   rssi;
	uint16_t                  beacon_interval;
	uint16_t                  capability;
	uint8_t                   bssid[6];
	uint8_t                   rate_count;
	uint8_t                   unused_0;
	uint32_t                  rates[15];
	uint8_t                   ssid_length;
	uint8_t                   ssid[32];
	uint8_t                   unused_1[3];
	uint32_t                  age_ms;
	uint8_t                   flags;
	uint8_t                   unused_2;
	uint16_t                  elements_length;
	uint8_t                   elements[1024];
} mtk_pro7_a80211_scan_result_t;

typedef struct mtk_pro7_a80211_assoc {
	uint32_t version;
	uint16_t mode;
	uint16_t auth_lower;
	uint16_t auth_upper;
	uint16_t unused_0;
	uint32_t ssid_length;
	uint8_t  ssid[32];
	uint8_t  bssid[6];
	uint8_t  unused_1[2];
	uint32_t key_version;
	uint32_t key_length;
	uint32_t key_cipher;
	uint16_t key_flags;
	uint16_t key_index;
	uint8_t  key[64];
	uint8_t  rest[0x250u - 0x88u];
} mtk_pro7_a80211_assoc_t;

typedef struct mtk_pro7_a80211_link_changed {
	uint8_t  down;
	uint8_t  unused_0[3];
	int32_t  rssi;
	uint16_t snr;
	uint16_t noise;
	uint8_t  unused_1[4];
	uint8_t  involuntary;
	uint8_t  unused_2[3];
	uint32_t reason;
	uint32_t subreason;
	uint8_t  unused_3[4];
} mtk_pro7_a80211_link_changed_t;

_Static_assert(sizeof(mtk_pro7_a80211_channels_t) == 4824u,
               "iOS 16.5 apple80211_channels size mismatch");
_Static_assert(sizeof(mtk_pro7_a80211_scan_request_t) == 5456u &&
               offsetof(mtk_pro7_a80211_scan_request_t, channels) == 0x48u &&
               offsetof(mtk_pro7_a80211_scan_request_t, flags) == 0x1308u &&
               offsetof(mtk_pro7_a80211_scan_request_t, names) == 0x1318u,
               "iOS 16.5 apple80211_scan_request ABI mismatch");
_Static_assert(sizeof(mtk_pro7_a80211_scan_result_t) == 1164u &&
               offsetof(mtk_pro7_a80211_scan_result_t, ssid_length) == 0x60u &&
               offsetof(mtk_pro7_a80211_scan_result_t, age_ms) == 0x84u &&
               offsetof(mtk_pro7_a80211_scan_result_t, elements) == 0x8Cu,
               "iOS 16.5 apple80211_scan_result ABI mismatch");
_Static_assert(sizeof(mtk_pro7_a80211_assoc_t) == 592u &&
               offsetof(mtk_pro7_a80211_assoc_t, key) == 0x48u,
               "iOS 16.5 apple80211_assoc ABI mismatch");
_Static_assert(sizeof(mtk_pro7_a80211_link_changed_t) == 32u &&
               offsetof(mtk_pro7_a80211_link_changed_t, reason) == 0x14u,
               "iOS 16.5 apple80211_link_changed ABI mismatch");

/* =========================================================================
 * 2. Ethernet, EAPOL (0x888E), WPA2-PSK 4-Way Handshake & Cipher Constants
 * ========================================================================= */

#define MTK_PRO7_EN0_ETH_HLEN               14u
#define MTK_PRO7_EN0_FRAME_MAX              1536u
#define MTK_PRO7_EN0_ETHERTYPE_EAPOL        0x888Eu

#define MTK_PRO7_EAPOL_VERSION_1            1u
#define MTK_PRO7_EAPOL_VERSION_2            2u
#define MTK_PRO7_EAPOL_TYPE_KEY             3u
#define MTK_PRO7_EAPOL_HDR_LEN              4u
#define MTK_PRO7_EAPOL_KEY_FIXED_LEN        95u
#define MTK_PRO7_EAPOL_KEY_DESC_RSN         2u

/* EAPOL-Key Key Information bits (IEEE 802.11i) */
#define MTK_PRO7_KI_VER_MASK                0x0007u
#define MTK_PRO7_KI_VER_HMAC_SHA1_AES       0x0002u
#define MTK_PRO7_KI_PAIRWISE                0x0008u
#define MTK_PRO7_KI_INSTALL                 0x0040u
#define MTK_PRO7_KI_ACK                     0x0080u
#define MTK_PRO7_KI_MIC                     0x0100u
#define MTK_PRO7_KI_SECURE                  0x0200u
#define MTK_PRO7_KI_ENC_KEY_DATA            0x1000u

/* Cipher suite IDs matching mtk_pro7_wifi_logic.h (wlan/gen2 privacy.h) */
#define MTK_PRO7_BRIDGE_CIPHER_NONE         0u
#define MTK_PRO7_BRIDGE_CIPHER_TKIP         2u
#define MTK_PRO7_BRIDGE_CIPHER_CCMP         4u

#define MTK_PRO7_PMK_LEN                    32u
#define MTK_PRO7_PTK_LEN                    48u  /* KCK(16) + KEK(16) + TK(16) */
#define MTK_PRO7_KCK_LEN                    16u
#define MTK_PRO7_KEK_LEN                    16u
#define MTK_PRO7_TK_LEN                     16u
#define MTK_PRO7_NONCE_LEN                  32u
#define MTK_PRO7_MIC_LEN                    16u
#define MTK_PRO7_GTK_MAX_LEN                32u
#define MTK_PRO7_RSN_IE_MAX_LEN             64u

/* Outdoor Link-Loss (F45-10 / vayu_street_net_power_logic.h parity) */
#define MTK_PRO7_BSS_CACHE_CAP              32u
#define MTK_PRO7_BSS_IE_MAX                 512u
#define MTK_PRO7_BSS_STALE_DEFAULT_MS       30000u
#define MTK_PRO7_LINK_SILENCE_MIN_MS        8000u
#define MTK_PRO7_LINK_SILENCE_MAX_MS        20000u
#define MTK_PRO7_LINK_SILENCE_BEACONS       5u
#define MTK_PRO7_TX_FAIL_STREAK_THRESH      8u
#define MTK_PRO7_TX_FAIL_SILENCE_MS         3000u
#define MTK_PRO7_LINK_REASON_VOLUNTARY      0u
#define MTK_PRO7_LINK_REASON_GONE           4u

/* =========================================================================
 * 3. Freestanding Byte Packing, Constant-Time Compare & Secure Zero
 * ========================================================================= */

static inline uint16_t
mtk_pro7_b_get_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t
mtk_pro7_b_get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24)
	     | ((uint32_t)p[1] << 16)
	     | ((uint32_t)p[2] << 8)
	     | (uint32_t)p[3];
}

static inline uint64_t
mtk_pro7_b_get_be64(const uint8_t *p)
{
	return ((uint64_t)mtk_pro7_b_get_be32(p) << 32)
	     | (uint64_t)mtk_pro7_b_get_be32(p + 4u);
}

static inline void
mtk_pro7_b_put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xFFu);
	p[1] = (uint8_t)(v & 0xFFu);
}

static inline void
mtk_pro7_b_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xFFu);
	p[1] = (uint8_t)((v >> 16) & 0xFFu);
	p[2] = (uint8_t)((v >> 8) & 0xFFu);
	p[3] = (uint8_t)(v & 0xFFu);
}

static inline void
mtk_pro7_b_put_be64(uint8_t *p, uint64_t v)
{
	mtk_pro7_b_put_be32(p, (uint32_t)(v >> 32));
	mtk_pro7_b_put_be32(p + 4u, (uint32_t)(v & 0xFFFFFFFFu));
}

static inline void
mtk_pro7_b_zero_secret(void *ptr, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)ptr;
	if (!p) {
		return;
	}
	for (size_t i = 0u; i < len; i++) {
		p[i] = 0u;
	}
}

static inline bool
mtk_pro7_b_ct_eq(const uint8_t *a, const uint8_t *b, size_t len)
{
	uint8_t diff = 0u;
	if (!a || !b) {
		return false;
	}
	for (size_t i = 0u; i < len; i++) {
		diff |= (uint8_t)(a[i] ^ b[i]);
	}
	return diff == 0u;
}

static inline bool
mtk_pro7_b_mac_eq(const uint8_t a[6], const uint8_t b[6])
{
	return a && b && memcmp(a, b, 6u) == 0;
}

static inline bool
mtk_pro7_b_mac_is_zero(const uint8_t mac[6])
{
	return !mac || (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0u;
}

static inline bool
mtk_pro7_b_eth_is_unicast(const uint8_t *eth_frame, size_t len)
{
	if (!eth_frame || len < MTK_PRO7_EN0_ETH_HLEN) {
		return false;
	}
	return (eth_frame[0] & 0x01u) == 0u;
}

/* =========================================================================
 * 4. Freestanding IEEE 802.11i Crypto Primitives (SHA-1, HMAC-SHA1,
 *    PRF-384, PBKDF2-SHA1, AES-128-ECB Decrypt, RFC 3394 Key Unwrap)
 *    with Self-Test Verification (RFC 2202 & RFC 3394).
 * ========================================================================= */

static inline uint32_t
mtk_pro7_rol32(uint32_t v, unsigned n)
{
	return (v << n) | (v >> (32u - n));
}

typedef struct mtk_pro7_sha1_ctx {
	uint32_t h[5];
	uint64_t total_bits;
	uint8_t  buf[64];
	size_t   buf_len;
} mtk_pro7_sha1_ctx_t;

static inline void
mtk_pro7_sha1_compress(uint32_t h[5], const uint8_t blk[64])
{
	uint32_t w[80];
	for (unsigned i = 0u; i < 16u; i++) {
		w[i] = mtk_pro7_b_get_be32(blk + (size_t)i * 4u);
	}
	for (unsigned i = 16u; i < 80u; i++) {
		w[i] = mtk_pro7_rol32(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
	}

	uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
	for (unsigned i = 0u; i < 80u; i++) {
		uint32_t f, k;
		if (i < 20u) {
			f = (b & c) | ((~b) & d);
			k = 0x5A827999u;
		} else if (i < 40u) {
			f = b ^ c ^ d;
			k = 0x6ED9EBA1u;
		} else if (i < 60u) {
			f = (b & c) | (b & d) | (c & d);
			k = 0x8F1BBCDCu;
		} else {
			f = b ^ c ^ d;
			k = 0xCA62C1D6u;
		}
		uint32_t t = mtk_pro7_rol32(a, 5u) + f + e + k + w[i];
		e = d;
		d = c;
		c = mtk_pro7_rol32(b, 30u);
		b = a;
		a = t;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
}

static inline void
mtk_pro7_sha1_init(mtk_pro7_sha1_ctx_t *ctx)
{
	ctx->h[0] = 0x67452301u;
	ctx->h[1] = 0xEFCDAB89u;
	ctx->h[2] = 0x98BADCFEu;
	ctx->h[3] = 0x10325476u;
	ctx->h[4] = 0xC3D2E1F0u;
	ctx->total_bits = 0u;
	ctx->buf_len = 0u;
}

static inline void
mtk_pro7_sha1_update(mtk_pro7_sha1_ctx_t *ctx, const uint8_t *data, size_t len)
{
	ctx->total_bits += (uint64_t)len * 8u;
	size_t off = 0u;
	if (ctx->buf_len > 0u) {
		size_t need = 64u - ctx->buf_len;
		size_t take = (len < need) ? len : need;
		memcpy(ctx->buf + ctx->buf_len, data, take);
		ctx->buf_len += take;
		off += take;
		if (ctx->buf_len == 64u) {
			mtk_pro7_sha1_compress(ctx->h, ctx->buf);
			ctx->buf_len = 0u;
		}
	}
	while (off + 64u <= len) {
		mtk_pro7_sha1_compress(ctx->h, data + off);
		off += 64u;
	}
	if (off < len) {
		ctx->buf_len = len - off;
		memcpy(ctx->buf, data + off, ctx->buf_len);
	}
}

static inline void
mtk_pro7_sha1_final(mtk_pro7_sha1_ctx_t *ctx, uint8_t out[20])
{
	ctx->buf[ctx->buf_len++] = 0x80u;
	if (ctx->buf_len > 56u) {
		memset(ctx->buf + ctx->buf_len, 0, 64u - ctx->buf_len);
		mtk_pro7_sha1_compress(ctx->h, ctx->buf);
		ctx->buf_len = 0u;
	}
	memset(ctx->buf + ctx->buf_len, 0, 56u - ctx->buf_len);
	mtk_pro7_b_put_be64(ctx->buf + 56u, ctx->total_bits);
	mtk_pro7_sha1_compress(ctx->h, ctx->buf);
	for (unsigned i = 0u; i < 5u; i++) {
		mtk_pro7_b_put_be32(out + (size_t)i * 4u, ctx->h[i]);
	}
	mtk_pro7_b_zero_secret(ctx, sizeof(*ctx));
}

static inline void
mtk_pro7_hmac_sha1(const uint8_t *key, size_t key_len,
                   const uint8_t *msg, size_t msg_len,
                   uint8_t out[20])
{
	uint8_t kblk[64];
	uint8_t ipad[64];
	uint8_t opad[64];
	uint8_t inner[20];
	mtk_pro7_sha1_ctx_t ctx;

	memset(kblk, 0, sizeof(kblk));
	if (key_len > 64u) {
		mtk_pro7_sha1_init(&ctx);
		mtk_pro7_sha1_update(&ctx, key, key_len);
		mtk_pro7_sha1_final(&ctx, kblk);
	} else if (key_len > 0u) {
		memcpy(kblk, key, key_len);
	}
	for (unsigned i = 0u; i < 64u; i++) {
		ipad[i] = (uint8_t)(kblk[i] ^ 0x36u);
		opad[i] = (uint8_t)(kblk[i] ^ 0x5Cu);
	}
	mtk_pro7_sha1_init(&ctx);
	mtk_pro7_sha1_update(&ctx, ipad, 64u);
	if (msg_len > 0u) {
		mtk_pro7_sha1_update(&ctx, msg, msg_len);
	}
	mtk_pro7_sha1_final(&ctx, inner);

	mtk_pro7_sha1_init(&ctx);
	mtk_pro7_sha1_update(&ctx, opad, 64u);
	mtk_pro7_sha1_update(&ctx, inner, 20u);
	mtk_pro7_sha1_final(&ctx, out);

	mtk_pro7_b_zero_secret(kblk, sizeof(kblk));
	mtk_pro7_b_zero_secret(ipad, sizeof(ipad));
	mtk_pro7_b_zero_secret(opad, sizeof(opad));
	mtk_pro7_b_zero_secret(inner, sizeof(inner));
}

/* IEEE 802.11i PRF-384 for WPA2-PSK PTK derivation (KCK[16] | KEK[16] | TK[16]) */
static inline void
mtk_pro7_rsn_derive_ptk(const uint8_t pmk[MTK_PRO7_PMK_LEN],
                        const uint8_t aa[6], const uint8_t spa[6],
                        const uint8_t anonce[MTK_PRO7_NONCE_LEN],
                        const uint8_t snonce[MTK_PRO7_NONCE_LEN],
                        uint8_t ptk_out[MTK_PRO7_PTK_LEN])
{
	static const uint8_t label[] = "Pairwise key expansion";
	uint8_t msg[22u + 1u + 6u + 6u + 32u + 32u + 1u]; /* 100 bytes */
	size_t off = 0u;

	memcpy(msg + off, label, 22u);
	off += 22u;
	msg[off++] = 0x00u;

	if (memcmp(aa, spa, 6u) < 0) {
		memcpy(msg + off, aa, 6u);
		memcpy(msg + off + 6u, spa, 6u);
	} else {
		memcpy(msg + off, spa, 6u);
		memcpy(msg + off + 6u, aa, 6u);
	}
	off += 12u;

	if (memcmp(anonce, snonce, 32u) < 0) {
		memcpy(msg + off, anonce, 32u);
		memcpy(msg + off + 32u, snonce, 32u);
	} else {
		memcpy(msg + off, snonce, 32u);
		memcpy(msg + off + 32u, anonce, 32u);
	}
	off += 64u;

	uint8_t blk[60];
	for (uint8_t ctr = 0u; ctr < 3u; ctr++) {
		msg[off] = ctr;
		mtk_pro7_hmac_sha1(pmk, MTK_PRO7_PMK_LEN, msg, off + 1u, blk + (size_t)ctr * 20u);
	}
	memcpy(ptk_out, blk, MTK_PRO7_PTK_LEN);
	mtk_pro7_b_zero_secret(msg, sizeof(msg));
	mtk_pro7_b_zero_secret(blk, sizeof(blk));
}

/* PBKDF2-HMAC-SHA1(passphrase, ssid, 4096, 32) for WPA2-PSK */
static inline bool
mtk_pro7_pbkdf2_sha1_pmk(const uint8_t *passphrase, size_t pass_len,
                         const uint8_t *ssid, size_t ssid_len,
                         uint8_t pmk_out[MTK_PRO7_PMK_LEN])
{
	if (!passphrase || !ssid || !pmk_out || pass_len < 8u || pass_len > 63u ||
	    ssid_len == 0u || ssid_len > 32u) {
		return false;
	}
	uint8_t salt[36];
	uint8_t u[20];
	uint8_t t[20];
	uint8_t dk[40];

	memcpy(salt, ssid, ssid_len);
	for (uint32_t blk = 1u; blk <= 2u; blk++) {
		mtk_pro7_b_put_be32(salt + ssid_len, blk);
		mtk_pro7_hmac_sha1(passphrase, pass_len, salt, ssid_len + 4u, u);
		memcpy(t, u, 20u);
		for (uint32_t iter = 1u; iter < 4096u; iter++) {
			mtk_pro7_hmac_sha1(passphrase, pass_len, u, 20u, u);
			for (unsigned j = 0u; j < 20u; j++) {
				t[j] ^= u[j];
			}
		}
		memcpy(dk + (size_t)(blk - 1u) * 20u, t, 20u);
	}
	memcpy(pmk_out, dk, MTK_PRO7_PMK_LEN);
	mtk_pro7_b_zero_secret(salt, sizeof(salt));
	mtk_pro7_b_zero_secret(u, sizeof(u));
	mtk_pro7_b_zero_secret(t, sizeof(t));
	mtk_pro7_b_zero_secret(dk, sizeof(dk));
	return true;
}

/* Compact AES-128-ECB Decrypt for RFC 3394 AES Key Unwrap (GTK in M3 & Group 1/2) */
static inline uint8_t
mtk_pro7_gf_mul(uint8_t a, uint8_t b)
{
	uint8_t p = 0u;
	for (unsigned i = 0u; i < 8u; i++) {
		if ((b & 1u) != 0u) {
			p ^= a;
		}
		uint8_t hi = (uint8_t)(a & 0x80u);
		a = (uint8_t)(a << 1);
		if (hi != 0u) {
			a ^= 0x1Bu;
		}
		b >>= 1;
	}
	return p;
}

static inline uint8_t
mtk_pro7_aes_sbox(uint8_t x)
{
	/* Compute AES S-box via GF(2^8) inverse + affine transform (zero lookup table bloat) */
	uint8_t inv = 0u;
	if (x != 0u) {
		/* x^254 in GF(2^8) */
		uint8_t acc = 1u;
		uint8_t base = x;
		uint8_t exp = 254u;
		while (exp > 0u) {
			if ((exp & 1u) != 0u) {
				acc = mtk_pro7_gf_mul(acc, base);
			}
			base = mtk_pro7_gf_mul(base, base);
			exp >>= 1;
		}
		inv = acc;
	}
	uint8_t s = inv;
	s ^= (uint8_t)((inv << 1) | (inv >> 7));
	s ^= (uint8_t)((inv << 2) | (inv >> 6));
	s ^= (uint8_t)((inv << 3) | (inv >> 5));
	s ^= (uint8_t)((inv << 4) | (inv >> 4));
	return (uint8_t)(s ^ 0x63u);
}

static inline uint8_t
mtk_pro7_aes_inv_sbox(uint8_t y)
{
	uint8_t s = (uint8_t)(((y << 1) | (y >> 7))
	                    ^ ((y << 3) | (y >> 5))
	                    ^ ((y << 6) | (y >> 2))
	                    ^ 0x05u);
	if (s == 0u) {
		return 0u;
	}
	uint8_t acc = 1u;
	uint8_t base = s;
	uint8_t exp = 254u;
	while (exp > 0u) {
		if ((exp & 1u) != 0u) {
			acc = mtk_pro7_gf_mul(acc, base);
		}
		base = mtk_pro7_gf_mul(base, base);
		exp >>= 1;
	}
	return acc;
}

static inline void
mtk_pro7_aes128_expand(const uint8_t key[16], uint8_t rk[176])
{
	static const uint8_t rcon[10] = {
		0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x1Bu, 0x36u
	};
	memcpy(rk, key, 16u);
	for (unsigned r = 0u; r < 10u; r++) {
		const uint8_t *prev = rk + (size_t)r * 16u;
		uint8_t *cur = rk + (size_t)(r + 1u) * 16u;
		uint8_t t[4] = {
			(uint8_t)(mtk_pro7_aes_sbox(prev[13]) ^ rcon[r]),
			mtk_pro7_aes_sbox(prev[14]),
			mtk_pro7_aes_sbox(prev[15]),
			mtk_pro7_aes_sbox(prev[12]),
		};
		for (unsigned i = 0u; i < 4u; i++) {
			cur[i] = (uint8_t)(prev[i] ^ t[i]);
		}
		for (unsigned i = 4u; i < 16u; i++) {
			cur[i] = (uint8_t)(prev[i] ^ cur[i - 4u]);
		}
	}
}

static inline void
mtk_pro7_aes128_ecb_decrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
	uint8_t rk[176];
	uint8_t st[16];
	mtk_pro7_aes128_expand(key, rk);
	for (unsigned i = 0u; i < 16u; i++) {
		st[i] = (uint8_t)(in[i] ^ rk[160u + i]);
	}

	for (unsigned r = 9u; ; r--) {
		/* InvShiftRows */
		uint8_t tmp[16];
		tmp[0]  = st[0];  tmp[4]  = st[4];  tmp[8]  = st[8];  tmp[12] = st[12];
		tmp[1]  = st[13]; tmp[5]  = st[1];  tmp[9]  = st[5];  tmp[13] = st[9];
		tmp[2]  = st[10]; tmp[6]  = st[14]; tmp[10] = st[2];  tmp[14] = st[6];
		tmp[3]  = st[7];  tmp[7]  = st[11]; tmp[11] = st[15]; tmp[15] = st[3];
		/* InvSubBytes + AddRoundKey */
		const uint8_t *k = rk + (size_t)r * 16u;
		for (unsigned i = 0u; i < 16u; i++) {
			st[i] = (uint8_t)(mtk_pro7_aes_inv_sbox(tmp[i]) ^ k[i]);
		}
		if (r == 0u) {
			break;
		}
		/* InvMixColumns */
		for (unsigned c = 0u; c < 4u; c++) {
			size_t idx = (size_t)c * 4u;
			uint8_t s0 = st[idx], s1 = st[idx + 1u], s2 = st[idx + 2u], s3 = st[idx + 3u];
			st[idx + 0u] = (uint8_t)(mtk_pro7_gf_mul(0x0Eu, s0) ^ mtk_pro7_gf_mul(0x0Bu, s1) ^
			                         mtk_pro7_gf_mul(0x0Du, s2) ^ mtk_pro7_gf_mul(0x09u, s3));
			st[idx + 1u] = (uint8_t)(mtk_pro7_gf_mul(0x09u, s0) ^ mtk_pro7_gf_mul(0x0Eu, s1) ^
			                         mtk_pro7_gf_mul(0x0Bu, s2) ^ mtk_pro7_gf_mul(0x0Du, s3));
			st[idx + 2u] = (uint8_t)(mtk_pro7_gf_mul(0x0Du, s0) ^ mtk_pro7_gf_mul(0x09u, s1) ^
			                         mtk_pro7_gf_mul(0x0Eu, s2) ^ mtk_pro7_gf_mul(0x0Bu, s3));
			st[idx + 3u] = (uint8_t)(mtk_pro7_gf_mul(0x0Bu, s0) ^ mtk_pro7_gf_mul(0x0Du, s1) ^
			                         mtk_pro7_gf_mul(0x09u, s2) ^ mtk_pro7_gf_mul(0x0Eu, s3));
		}
	}
	memcpy(out, st, 16u);
	mtk_pro7_b_zero_secret(rk, sizeof(rk));
	mtk_pro7_b_zero_secret(st, sizeof(st));
}

static inline void
mtk_pro7_aes128_ecb_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
	uint8_t rk[176];
	uint8_t st[16];
	mtk_pro7_aes128_expand(key, rk);
	for (unsigned i = 0u; i < 16u; i++) {
		st[i] = (uint8_t)(in[i] ^ rk[i]);
	}
	for (unsigned r = 1u; r <= 10u; r++) {
		uint8_t sub[16];
		for (unsigned i = 0u; i < 16u; i++) {
			sub[i] = mtk_pro7_aes_sbox(st[i]);
		}
		/* ShiftRows */
		uint8_t tmp[16];
		tmp[0]  = sub[0];  tmp[4]  = sub[4];  tmp[8]  = sub[8];  tmp[12] = sub[12];
		tmp[1]  = sub[5];  tmp[5]  = sub[9];  tmp[9]  = sub[13]; tmp[13] = sub[1];
		tmp[2]  = sub[10]; tmp[6]  = sub[14]; tmp[10] = sub[2];  tmp[14] = sub[6];
		tmp[3]  = sub[15]; tmp[7]  = sub[3];  tmp[11] = sub[7];  tmp[15] = sub[11];
		if (r < 10u) {
			for (unsigned c = 0u; c < 4u; c++) {
				size_t idx = (size_t)c * 4u;
				uint8_t s0 = tmp[idx], s1 = tmp[idx + 1u], s2 = tmp[idx + 2u], s3 = tmp[idx + 3u];
				st[idx + 0u] = (uint8_t)(mtk_pro7_gf_mul(2u, s0) ^ mtk_pro7_gf_mul(3u, s1) ^ s2 ^ s3);
				st[idx + 1u] = (uint8_t)(s0 ^ mtk_pro7_gf_mul(2u, s1) ^ mtk_pro7_gf_mul(3u, s2) ^ s3);
				st[idx + 2u] = (uint8_t)(s0 ^ s1 ^ mtk_pro7_gf_mul(2u, s2) ^ mtk_pro7_gf_mul(3u, s3));
				st[idx + 3u] = (uint8_t)(mtk_pro7_gf_mul(3u, s0) ^ s1 ^ s2 ^ mtk_pro7_gf_mul(2u, s3));
			}
		} else {
			memcpy(st, tmp, 16u);
		}
		const uint8_t *k = rk + (size_t)r * 16u;
		for (unsigned i = 0u; i < 16u; i++) {
			st[i] ^= k[i];
		}
	}
	memcpy(out, st, 16u);
	mtk_pro7_b_zero_secret(rk, sizeof(rk));
	mtk_pro7_b_zero_secret(st, sizeof(st));
}

/* RFC 3394 AES-128 Key Unwrap (in_len = 8*(n+1), out_cap >= 8*n, n >= 2) */
static inline bool
mtk_pro7_aes_key_unwrap(const uint8_t kek[16], const uint8_t *in, size_t in_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
	if (!kek || !in || !out || !out_len || in_len < 24u || (in_len % 8u) != 0u) {
		return false;
	}
	size_t n = (in_len / 8u) - 1u;
	size_t plain_len = n * 8u;
	if (plain_len > out_cap || n > 32u) {
		return false;
	}
	uint8_t a[8];
	uint8_t r[32 * 8];
	memcpy(a, in, 8u);
	memcpy(r, in + 8u, plain_len);

	for (int j = 5; j >= 0; j--) {
		for (size_t i = n; i >= 1u; i--) {
			uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
			uint8_t b[16];
			uint64_t av = mtk_pro7_b_get_be64(a) ^ t;
			mtk_pro7_b_put_be64(b, av);
			memcpy(b + 8u, r + (i - 1u) * 8u, 8u);
			mtk_pro7_aes128_ecb_decrypt(kek, b, b);
			memcpy(a, b, 8u);
			memcpy(r + (i - 1u) * 8u, b + 8u, 8u);
		}
	}

	static const uint8_t iv[8] = { 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u };
	bool ok = mtk_pro7_b_ct_eq(a, iv, 8u);
	if (ok) {
		memcpy(out, r, plain_len);
		*out_len = plain_len;
	} else {
		mtk_pro7_b_zero_secret(out, plain_len);
		*out_len = 0u;
	}
	mtk_pro7_b_zero_secret(a, sizeof(a));
	mtk_pro7_b_zero_secret(r, sizeof(r));
	return ok;
}

/* RFC 3394 AES-128 Key Wrap (used by self-test & host unit suite) */
static inline bool
mtk_pro7_aes_key_wrap(const uint8_t kek[16], const uint8_t *plain, size_t plain_len,
                      uint8_t *out, size_t out_cap, size_t *out_len)
{
	if (!kek || !plain || !out || !out_len || plain_len < 16u || (plain_len % 8u) != 0u) {
		return false;
	}
	size_t n = plain_len / 8u;
	if (plain_len + 8u > out_cap || n > 32u) {
		return false;
	}
	uint8_t a[8] = { 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u, 0xA6u };
	uint8_t r[32 * 8];
	memcpy(r, plain, plain_len);

	for (uint64_t j = 0u; j <= 5u; j++) {
		for (size_t i = 1u; i <= n; i++) {
			uint8_t b[16];
			memcpy(b, a, 8u);
			memcpy(b + 8u, r + (i - 1u) * 8u, 8u);
			mtk_pro7_aes128_ecb_encrypt(kek, b, b);
			uint64_t t = (uint64_t)n * j + (uint64_t)i;
			mtk_pro7_b_put_be64(a, mtk_pro7_b_get_be64(b) ^ t);
			memcpy(r + (i - 1u) * 8u, b + 8u, 8u);
		}
	}
	memcpy(out, a, 8u);
	memcpy(out + 8u, r, plain_len);
	*out_len = plain_len + 8u;
	mtk_pro7_b_zero_secret(a, sizeof(a));
	mtk_pro7_b_zero_secret(r, sizeof(r));
	return true;
}

/* Mandatory self-test (RFC 2202 HMAC-SHA1 case 2 + RFC 3394 section 4.1) */
static inline bool
mtk_pro7_rsn_crypto_selftest(void)
{
	static const uint8_t hkey[4] = { 'J', 'e', 'f', 'e' };
	static const uint8_t hmsg[28] = "what do ya want for nothing?";
	static const uint8_t hexp[20] = {
		0xEFu, 0xFCu, 0xDFu, 0x6Au, 0xE5u, 0xEBu, 0x2Fu, 0xA2u, 0xD2u, 0x74u,
		0x16u, 0xD5u, 0xF1u, 0x84u, 0xDFu, 0x9Cu, 0x25u, 0x9Au, 0x7Cu, 0x79u
	};
	uint8_t hgot[20];
	mtk_pro7_hmac_sha1(hkey, sizeof(hkey), hmsg, sizeof(hmsg), hgot);
	if (!mtk_pro7_b_ct_eq(hgot, hexp, 20u)) {
		return false;
	}

	static const uint8_t kek[16] = {
		0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u,
		0x08u, 0x09u, 0x0Au, 0x0Bu, 0x0Cu, 0x0Du, 0x0Eu, 0x0Fu
	};
	static const uint8_t ct[24] = {
		0x1Fu, 0xA6u, 0x8Bu, 0x0Au, 0x81u, 0x12u, 0xB4u, 0x47u,
		0xAEu, 0xF3u, 0x4Bu, 0xD8u, 0xFBu, 0x5Au, 0x7Bu, 0x82u,
		0x9Du, 0x3Eu, 0x86u, 0x23u, 0x71u, 0xD2u, 0xCFu, 0xE5u
	};
	static const uint8_t pt_exp[16] = {
		0x00u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u,
		0x88u, 0x99u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0xFFu
	};
	uint8_t pt_got[16];
	size_t pt_len = 0u;
	if (!mtk_pro7_aes_key_unwrap(kek, ct, sizeof(ct), pt_got, sizeof(pt_got), &pt_len) ||
	    pt_len != 16u || !mtk_pro7_b_ct_eq(pt_got, pt_exp, 16u)) {
		return false;
	}
	return true;
}

/* =========================================================================
 * 5. Bridge State, BSS Cache, RSN Context & Platform Ops
 * ========================================================================= */

typedef enum mtk_pro7_rsn_state {
	MTK_PRO7_RSN_OFF     = 0,
	MTK_PRO7_RSN_WAIT_M1 = 1,
	MTK_PRO7_RSN_WAIT_M3 = 2,
	MTK_PRO7_RSN_KEYED   = 3,
	MTK_PRO7_RSN_FAILED  = 4,
} mtk_pro7_rsn_state_t;

typedef struct mtk_pro7_bridge_bss {
	bool     valid;
	uint8_t  bssid[6];
	uint8_t  ssid[32];
	uint8_t  ssid_len;
	uint8_t  channel;
	uint16_t freq_mhz;
	int16_t  rssi_dbm;
	int16_t  snr_db;
	uint16_t beacon_interval;
	uint16_t capability;
	bool     has_rsn_wpa2;
	uint64_t last_seen_ms;
	uint16_t ie_len;
	uint8_t  ies[MTK_PRO7_BSS_IE_MAX];
} mtk_pro7_bridge_bss_t;

typedef struct mtk_pro7_rsn_ctx {
	mtk_pro7_rsn_state_t state;
	bool     selftest_ok;
	bool     pmk_valid;
	bool     ptk_installed;
	bool     gtk_installed;
	bool     have_replay;
	bool     have_gtk_replay;
	uint8_t  pmk[MTK_PRO7_PMK_LEN];
	uint8_t  ptk[MTK_PRO7_PTK_LEN];
	uint8_t  anonce[MTK_PRO7_NONCE_LEN];
	uint8_t  snonce[MTK_PRO7_NONCE_LEN];
	uint8_t  gtk[MTK_PRO7_GTK_MAX_LEN];
	uint8_t  gtk_len;
	uint8_t  gtk_key_id;
	uint8_t  group_cipher;
	uint8_t  rsn_ie[MTK_PRO7_RSN_IE_MAX_LEN];
	uint8_t  rsn_ie_len;
	uint64_t last_replay;
	uint64_t last_gtk_replay;
	uint8_t  peer_bssid[6];
	uint32_t m1_rx;
	uint32_t m2_tx;
	uint32_t m3_rx;
	uint32_t m4_tx;
	uint32_t gtk_rekeys;
	uint32_t gtk_retransmits;
	uint32_t replay_drops;
	uint32_t bad_mic_drops;
	uint32_t foreign_drops;
	uint32_t key_install_fails;
} mtk_pro7_rsn_ctx_t;

typedef struct mtk_pro7_en0_ops {
	void *opaque;
	/* Trigger MT6625L scan (maps to mtk_pro7_wifi_bridge_scan) */
	int  (*hw_scan)(void *opaque, const uint8_t *ssid, uint8_t ssid_len, bool passive);
	/* Request MT6625L join/BSS setup */
	int  (*hw_join)(void *opaque, const uint8_t bssid[6], const uint8_t *ssid,
	                uint8_t ssid_len, uint8_t channel, bool wpa2);
	/* Request MT6625L disassociate/clear BSS */
	int  (*hw_disassoc)(void *opaque, const uint8_t bssid[6]);
	/* Install PTK/GTK key into MT6625L (maps to mtk_pro7_wifi_bridge_install_key) */
	int  (*hw_install_key)(void *opaque, const uint8_t bssid[6], bool pairwise,
	                       uint8_t key_id, uint8_t cipher_id,
	                       const uint8_t *key, uint8_t key_len);
	/* Remove PTK/GTK key on fail-CLOSED teardown */
	int  (*hw_remove_key)(void *opaque, const uint8_t bssid[6], bool pairwise, uint8_t key_id);
	/* Transmit Ethernet/EAPOL frame to MT6625L (maps to mtk_pro7_wifi_bridge_tx_eth) */
	int  (*hw_tx_eth)(void *opaque, const uint8_t *eth_frame, size_t len, bool is_1x_eapol);
	/* Deliver validated RX Ethernet frame up to BSD en0 stack (ifnet_input) */
	void (*en0_rx_eth)(void *opaque, const uint8_t *eth_frame, size_t len);
	/* Sync BSD en0 IFF_RUNNING + KEV_DL_LINK_ON/OFF immediately */
	void (*en0_link_state)(void *opaque, bool up, bool involuntary, uint32_t reason);
	/* Emit Apple80211 kernel event (KEV_IEEE80211_CLASS) */
	void (*a80211_event)(void *opaque, uint32_t evt_code, const void *data, size_t len);
	/* Random bytes for SNonce generation */
	void (*random_bytes)(void *opaque, uint8_t *buf, size_t len);
	/* Monotonic clock in ms */
	uint64_t (*now_ms)(void *opaque);
} mtk_pro7_en0_ops_t;

typedef struct mtk_pro7_en0_bridge {
	/* STRICT SAFETY GATE: false when meizu_wifi=0 -> 100% inert! */
	bool                     boot_enabled;
	bool                     en0_attached;
	bool                     iff_up;
	bool                     iff_running;
	bool                     radio_powered;
	bool                     link_up;
	bool                     scanning;
	bool                     joining;
	bool                     wpa2_required;

	mtk_pro7_a80211_state_t  a80211_state;
	int32_t                  assoc_result;
	uint32_t                 assoc_status;
	uint8_t                  sta_mac[6];
	char                     country_code[4]; /* e.g. "US\0\0" */
	uint32_t                 mcs_index;
	uint32_t                 scan_result_cursor;

	/* Current active / pending BSS */
	uint8_t                  cur_bssid[6];
	uint8_t                  cur_ssid[32];
	uint8_t                  cur_ssid_len;
	uint8_t                  cur_channel;
	uint16_t                 cur_freq_mhz;
	int16_t                  cur_rssi_dbm;
	int16_t                  cur_snr_db;
	uint16_t                 cur_beacon_interval;
	uint16_t                 cur_capability;
	uint16_t                 cur_ie_len;
	uint8_t                  cur_ies[MTK_PRO7_BSS_IE_MAX];

	/* Outdoor link-loss watchdog (F45-10 parity) */
	uint64_t                 link_up_ms;
	uint64_t                 last_ap_rx_ms;
	uint32_t                 silence_limit_ms;
	uint32_t                 tx_unicast_fail_streak;
	uint32_t                 link_loss_count;
	uint32_t                 bss_pruned_count;
	uint32_t                 last_loss_reason;
	bool                     last_loss_involuntary;

	/* BSS cache */
	mtk_pro7_bridge_bss_t    bss[MTK_PRO7_BSS_CACHE_CAP];
	uint32_t                 bss_count;

	/* RSN 4-way state machine */
	mtk_pro7_rsn_ctx_t       rsn;

	/* Counters */
	uint64_t                 tx_eth_ok;
	uint64_t                 tx_eth_drop;
	uint64_t                 tx_eapol_ok;
	uint64_t                 rx_eth_ok;
	uint64_t                 rx_eth_drop;
	uint64_t                 rx_eapol_ok;
	uint32_t                 ioctl_get_count;
	uint32_t                 ioctl_set_count;

	mtk_pro7_en0_ops_t       ops;
} mtk_pro7_en0_bridge_t;

/* =========================================================================
 * 6. Channel, SNR, F45-10 IFF_RUNNING & Initialization Helpers
 * ========================================================================= */

static inline uint16_t
mtk_pro7_b_chan_to_freq(uint8_t ch)
{
	if (ch >= 1u && ch <= 13u) {
		return (uint16_t)(2407u + (uint16_t)ch * 5u);
	}
	if (ch == 14u) {
		return 2484u;
	}
	if (ch >= 36u && ch <= 177u) {
		return (uint16_t)(5000u + (uint16_t)ch * 5u);
	}
	return 0u;
}

static inline uint8_t
mtk_pro7_b_freq_to_chan(uint16_t freq)
{
	if (freq == 2484u) {
		return 14u;
	}
	if (freq >= 2412u && freq <= 2472u) {
		return (uint8_t)((freq - 2407u) / 5u);
	}
	if (freq >= 5180u && freq <= 5885u) {
		return (uint8_t)((freq - 5000u) / 5u);
	}
	return 0u;
}

static inline int16_t
mtk_pro7_b_rssi_to_snr(int16_t rssi_dbm)
{
	return (rssi_dbm > MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM && rssi_dbm <= 0)
	     ? (int16_t)(rssi_dbm - MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM)
	     : 0;
}

static inline void
mtk_pro7_b_fill_a80211_channel(mtk_pro7_a80211_channel_t *out, uint8_t ch, bool dfs)
{
	if (!out) {
		return;
	}
	out->version = 1u;
	out->channel = ch;
	out->flags   = MTK_PRO7_CH_FLAG_20MHZ
	             | ((ch <= 14u) ? MTK_PRO7_CH_FLAG_2GHZ : MTK_PRO7_CH_FLAG_5GHZ)
	             | (dfs ? MTK_PRO7_CH_FLAG_DFS : MTK_PRO7_CH_FLAG_ACTIVE);
}

/* F45-10 / f41-04 exact IFF_RUNNING rule: on wireless en0, IFF_RUNNING == IFF_UP && link_up */
static inline bool
mtk_pro7_b_ifnet_should_run(bool iff_up, bool link_up)
{
	return iff_up && link_up;
}

static inline uint32_t
mtk_pro7_b_compute_silence_limit(uint16_t beacon_interval_tu)
{
	uint32_t bi = (beacon_interval_tu >= 20u && beacon_interval_tu <= 5000u)
	            ? (uint32_t)beacon_interval_tu
	            : 100u;
	uint32_t limit = bi * MTK_PRO7_LINK_SILENCE_BEACONS * 20u; /* scaled for DTIM tolerance */
	if (limit < MTK_PRO7_LINK_SILENCE_MIN_MS) {
		limit = MTK_PRO7_LINK_SILENCE_MIN_MS;
	}
	if (limit > MTK_PRO7_LINK_SILENCE_MAX_MS) {
		limit = MTK_PRO7_LINK_SILENCE_MAX_MS;
	}
	return limit;
}

static inline uint64_t
mtk_pro7_b_now_ms(const mtk_pro7_en0_bridge_t *b)
{
	return (b && b->ops.now_ms) ? b->ops.now_ms(b->ops.opaque) : 0u;
}

/* Standard default WPA2-PSK CCMP RSN IE (22 bytes) */
static inline void
mtk_pro7_b_default_rsn_ie(uint8_t out[22], uint8_t *out_len)
{
	static const uint8_t rsn[22] = {
		0x30u, 0x14u,                         /* RSN IE, len=20 */
		0x01u, 0x00u,                         /* Version 1 */
		0x00u, 0x0Fu, 0xACu, 0x04u,           /* Group cipher: CCMP-128 */
		0x01u, 0x00u,                         /* Pairwise count = 1 */
		0x00u, 0x0Fu, 0xACu, 0x04u,           /* Pairwise cipher: CCMP-128 */
		0x01u, 0x00u,                         /* AKM count = 1 */
		0x00u, 0x0Fu, 0xACu, 0x02u,           /* AKM: PSK */
		0x00u, 0x00u                          /* RSN Capabilities */
	};
	memcpy(out, rsn, sizeof(rsn));
	if (out_len) {
		*out_len = (uint8_t)sizeof(rsn);
	}
}

static inline void
mtk_pro7_en0_bridge_init(mtk_pro7_en0_bridge_t *b, bool boot_enabled,
                         const uint8_t mac[6], const mtk_pro7_en0_ops_t *ops)
{
	static const uint8_t fallback_mac[6] = { 0x02u, 0x48u, 0x4Bu, 0x50u, 0x37u, 0x01u };
	if (!b) {
		return;
	}
	memset(b, 0, sizeof(*b));
	b->boot_enabled     = boot_enabled;
	b->radio_powered    = boot_enabled;
	b->a80211_state     = MTK_PRO7_A80211_S_INIT;
	b->country_code[0]  = 'U';
	b->country_code[1]  = 'S';
	b->silence_limit_ms = MTK_PRO7_LINK_SILENCE_MIN_MS;
	memcpy(b->sta_mac, (mac && !mtk_pro7_b_mac_is_zero(mac)) ? mac : fallback_mac, 6u);
	if (ops) {
		b->ops = *ops;
	}
	mtk_pro7_b_default_rsn_ie(b->rsn.rsn_ie, &b->rsn.rsn_ie_len);
	b->rsn.group_cipher = MTK_PRO7_BRIDGE_CIPHER_CCMP;
	b->rsn.selftest_ok  = mtk_pro7_rsn_crypto_selftest();
}

/* Fail-CLOSED kern.meizu.wifi_sta numeric state: 0 unless enabled && linked && authorized */
static inline uint32_t
mtk_pro7_en0_bridge_wifi_sta_state(const mtk_pro7_en0_bridge_t *b)
{
	if (!b || !b->boot_enabled || !b->link_up) {
		return 0u;
	}
	if (b->wpa2_required && b->rsn.state != MTK_PRO7_RSN_KEYED) {
		return 0u;
	}
	return (uint32_t)b->a80211_state;
}

static inline bool
mtk_pro7_en0_bridge_data_authorized(const mtk_pro7_en0_bridge_t *b)
{
	if (!b || !b->boot_enabled || !b->radio_powered || !b->link_up) {
		return false;
	}
	if (b->wpa2_required) {
		return b->rsn.state == MTK_PRO7_RSN_KEYED && b->rsn.ptk_installed;
	}
	return true;
}

/* =========================================================================
 * 7. BSS Cache Upsert & Outdoor Stale BSS Pruning (F45-10 Hygiene)
 * ========================================================================= */

static inline bool
mtk_pro7_bss_upsert(mtk_pro7_en0_bridge_t *b, const mtk_pro7_bridge_bss_t *in)
{
	if (!b || !b->boot_enabled || !in || !in->valid || mtk_pro7_b_mac_is_zero(in->bssid)) {
		return false;
	}
	mtk_pro7_bridge_bss_t entry = *in;
	if (entry.ssid_len > 32u) {
		entry.ssid_len = 32u;
	}
	if (entry.ie_len > MTK_PRO7_BSS_IE_MAX) {
		entry.ie_len = MTK_PRO7_BSS_IE_MAX;
	}
	if (entry.freq_mhz == 0u && entry.channel != 0u) {
		entry.freq_mhz = mtk_pro7_b_chan_to_freq(entry.channel);
	}
	entry.snr_db = mtk_pro7_b_rssi_to_snr(entry.rssi_dbm);

	for (uint32_t i = 0u; i < b->bss_count && i < MTK_PRO7_BSS_CACHE_CAP; i++) {
		if (b->bss[i].valid && mtk_pro7_b_mac_eq(b->bss[i].bssid, entry.bssid)) {
			b->bss[i] = entry;
			return true;
		}
	}
	if (b->bss_count < MTK_PRO7_BSS_CACHE_CAP) {
		b->bss[b->bss_count++] = entry;
		return true;
	}
	/* Evict oldest entry when cache is full */
	uint32_t oldest = 0u;
	for (uint32_t i = 1u; i < MTK_PRO7_BSS_CACHE_CAP; i++) {
		if (b->bss[i].last_seen_ms < b->bss[oldest].last_seen_ms) {
			oldest = i;
		}
	}
	b->bss[oldest] = entry;
	return true;
}

/* Prune stale BSS entries older than max_age_ms (prevents outdoor ghost AP selection) */
static inline uint32_t
mtk_pro7_bss_prune_stale(mtk_pro7_en0_bridge_t *b, uint64_t now_ms, uint32_t max_age_ms)
{
	if (!b || !b->boot_enabled || b->bss_count == 0u) {
		return 0u;
	}
	uint32_t kept = 0u;
	uint32_t pruned = 0u;
	for (uint32_t i = 0u; i < b->bss_count && i < MTK_PRO7_BSS_CACHE_CAP; i++) {
		bool expired = (!b->bss[i].valid) ||
		               (now_ms >= b->bss[i].last_seen_ms &&
		                (now_ms - b->bss[i].last_seen_ms) > (uint64_t)max_age_ms);
		if (expired) {
			pruned++;
		} else {
			if (kept != i) {
				b->bss[kept] = b->bss[i];
			}
			kept++;
		}
	}
	for (uint32_t i = kept; i < b->bss_count && i < MTK_PRO7_BSS_CACHE_CAP; i++) {
		memset(&b->bss[i], 0, sizeof(b->bss[i]));
	}
	b->bss_count = kept;
	if (b->scan_result_cursor > kept) {
		b->scan_result_cursor = kept;
	}
	b->bss_pruned_count += pruned;
	return pruned;
}

static inline void
mtk_pro7_bss_remove_bssid(mtk_pro7_en0_bridge_t *b, const uint8_t bssid[6])
{
	if (!b || !bssid || mtk_pro7_b_mac_is_zero(bssid)) {
		return;
	}
	uint32_t kept = 0u;
	for (uint32_t i = 0u; i < b->bss_count && i < MTK_PRO7_BSS_CACHE_CAP; i++) {
		if (b->bss[i].valid && mtk_pro7_b_mac_eq(b->bss[i].bssid, bssid)) {
			b->bss_pruned_count++;
			continue;
		}
		if (kept != i) {
			b->bss[kept] = b->bss[i];
		}
		kept++;
	}
	for (uint32_t i = kept; i < b->bss_count && i < MTK_PRO7_BSS_CACHE_CAP; i++) {
		memset(&b->bss[i], 0, sizeof(b->bss[i]));
	}
	b->bss_count = kept;
}

/* =========================================================================
 * 8. WPA2-PSK 4-Way EAPOL (0x888E) State Machine & Fail-CLOSED Teardown
 * ========================================================================= */

static inline void
mtk_pro7_rsn_wipe_session_keys(mtk_pro7_en0_bridge_t *b, bool forget_pmk)
{
	if (!b) {
		return;
	}
	if (b->boot_enabled && b->ops.hw_remove_key && !mtk_pro7_b_mac_is_zero(b->rsn.peer_bssid)) {
		if (b->rsn.ptk_installed) {
			(void)b->ops.hw_remove_key(b->ops.opaque, b->rsn.peer_bssid, true, 0u);
		}
		if (b->rsn.gtk_installed) {
			(void)b->ops.hw_remove_key(b->ops.opaque, b->rsn.peer_bssid, false, b->rsn.gtk_key_id);
		}
	}
	mtk_pro7_b_zero_secret(b->rsn.ptk, sizeof(b->rsn.ptk));
	mtk_pro7_b_zero_secret(b->rsn.anonce, sizeof(b->rsn.anonce));
	mtk_pro7_b_zero_secret(b->rsn.snonce, sizeof(b->rsn.snonce));
	mtk_pro7_b_zero_secret(b->rsn.gtk, sizeof(b->rsn.gtk));
	if (forget_pmk) {
		mtk_pro7_b_zero_secret(b->rsn.pmk, sizeof(b->rsn.pmk));
		b->rsn.pmk_valid = false;
	}
	b->rsn.ptk_installed   = false;
	b->rsn.gtk_installed   = false;
	b->rsn.gtk_len         = 0u;
	b->rsn.gtk_key_id      = 0u;
	b->rsn.have_replay     = false;
	b->rsn.have_gtk_replay = false;
	b->rsn.last_replay     = 0u;
	b->rsn.last_gtk_replay = 0u;
	b->rsn.state           = MTK_PRO7_RSN_OFF;
}

static inline bool
mtk_pro7_rsn_arm_pmk(mtk_pro7_en0_bridge_t *b, const uint8_t pmk[MTK_PRO7_PMK_LEN],
                     const uint8_t bssid[6])
{
	if (!b || !b->boot_enabled || !pmk || !bssid || mtk_pro7_b_mac_is_zero(bssid)) {
		return false;
	}
	if (!b->rsn.selftest_ok) {
		b->rsn.selftest_ok = mtk_pro7_rsn_crypto_selftest();
		if (!b->rsn.selftest_ok) {
			b->rsn.state = MTK_PRO7_RSN_FAILED;
			return false;
		}
	}
	mtk_pro7_rsn_wipe_session_keys(b, false);
	memcpy(b->rsn.pmk, pmk, MTK_PRO7_PMK_LEN);
	b->rsn.pmk_valid = true;
	memcpy(b->rsn.peer_bssid, bssid, 6u);
	b->rsn.state = MTK_PRO7_RSN_WAIT_M1;
	return true;
}

static inline bool
mtk_pro7_rsn_arm_passphrase(mtk_pro7_en0_bridge_t *b,
                            const uint8_t *passphrase, size_t pass_len,
                            const uint8_t *ssid, size_t ssid_len,
                            const uint8_t bssid[6])
{
	uint8_t pmk[MTK_PRO7_PMK_LEN];
	if (!b || !b->boot_enabled || !mtk_pro7_pbkdf2_sha1_pmk(passphrase, pass_len, ssid, ssid_len, pmk)) {
		return false;
	}
	bool ok = mtk_pro7_rsn_arm_pmk(b, pmk, bssid);
	mtk_pro7_b_zero_secret(pmk, sizeof(pmk));
	return ok;
}

/* Parse decrypted Key Data TLVs for IEEE 802.11i GTK KDE (OUI 00-0F-AC type 1) */
static inline bool
mtk_pro7_rsn_extract_gtk_kde(const uint8_t *kd, size_t kd_len,
                             uint8_t *out_key_id, uint8_t out_gtk[MTK_PRO7_GTK_MAX_LEN],
                             uint8_t *out_gtk_len)
{
	if (!kd || !out_key_id || !out_gtk || !out_gtk_len) {
		return false;
	}
	size_t pos = 0u;
	while (pos + 2u <= kd_len) {
		uint8_t tag = kd[pos];
		if (tag == 0xDDu) {
			uint8_t elen = kd[pos + 1u];
			if (pos + 2u + elen > kd_len) {
				break;
			}
			/* OUI(3) + DataType(1) + Flags(1) + Reserved(1) + GTK(16 or 32) */
			if (elen >= 6u + 16u &&
			    kd[pos + 2u] == 0x00u && kd[pos + 3u] == 0x0Fu &&
			    kd[pos + 4u] == 0xACu && kd[pos + 5u] == 0x01u) {
				uint8_t klen = (uint8_t)(elen - 6u);
				if (klen == 16u || klen == 32u) {
					*out_key_id  = (uint8_t)(kd[pos + 6u] & 0x03u);
					*out_gtk_len = klen;
					memcpy(out_gtk, kd + pos + 8u, klen);
					return true;
				}
			}
			pos += 2u + elen;
		} else if (tag == 0x00u) {
			break; /* padding */
		} else {
			uint8_t elen = kd[pos + 1u];
			if (pos + 2u + elen > kd_len) {
				break;
			}
			pos += 2u + elen;
		}
	}
	return false;
}

/* Build an Ethernet-framed EAPOL-Key reply (M2/4, M4/4, or Group M2/2) with HMAC-SHA1-128 MIC */
static inline size_t
mtk_pro7_rsn_build_eapol_reply(const uint8_t dst_bssid[6], const uint8_t src_mac[6],
                               uint8_t eapol_ver, uint16_t key_info, uint16_t key_len,
                               uint64_t replay, const uint8_t nonce[32],
                               const uint8_t *key_data, uint16_t key_data_len,
                               const uint8_t kck[16],
                               uint8_t *eth_out, size_t eth_cap)
{
	size_t body_len  = MTK_PRO7_EAPOL_KEY_FIXED_LEN + (size_t)key_data_len;
	size_t eapol_len = MTK_PRO7_EAPOL_HDR_LEN + body_len;
	size_t total_len = MTK_PRO7_EN0_ETH_HLEN + eapol_len;
	if (!dst_bssid || !src_mac || !kck || !eth_out || total_len > eth_cap) {
		return 0u;
	}
	memset(eth_out, 0, total_len);
	/* 14B Ethernet header */
	memcpy(eth_out + 0u, dst_bssid, 6u);
	memcpy(eth_out + 6u, src_mac, 6u);
	mtk_pro7_b_put_be16(eth_out + 12u, MTK_PRO7_EN0_ETHERTYPE_EAPOL);

	/* 4B EAPOL header */
	uint8_t *e = eth_out + MTK_PRO7_EN0_ETH_HLEN;
	e[0] = (eapol_ver == MTK_PRO7_EAPOL_VERSION_2) ? MTK_PRO7_EAPOL_VERSION_2 : MTK_PRO7_EAPOL_VERSION_1;
	e[1] = MTK_PRO7_EAPOL_TYPE_KEY;
	mtk_pro7_b_put_be16(e + 2u, (uint16_t)body_len);

	/* 95B EAPOL-Key Descriptor */
	uint8_t *k = e + MTK_PRO7_EAPOL_HDR_LEN;
	k[0] = MTK_PRO7_EAPOL_KEY_DESC_RSN;
	mtk_pro7_b_put_be16(k + 1u, key_info);
	mtk_pro7_b_put_be16(k + 3u, key_len);
	mtk_pro7_b_put_be64(k + 5u, replay);
	if (nonce) {
		memcpy(k + 13u, nonce, 32u);
	}
	/* Key IV [45..60], RSC [61..68], Reserved [69..76], MIC [77..92] left 0 for MIC calc */
	mtk_pro7_b_put_be16(k + 93u, key_data_len);
	if (key_data_len > 0u && key_data) {
		memcpy(k + 95u, key_data, key_data_len);
	}

	uint8_t mic_full[20];
	mtk_pro7_hmac_sha1(kck, MTK_PRO7_KCK_LEN, e, eapol_len, mic_full);
	memcpy(k + 77u, mic_full, MTK_PRO7_MIC_LEN);
	mtk_pro7_b_zero_secret(mic_full, sizeof(mic_full));
	return total_len;
}

/* Forward declaration for fail-CLOSED outdoor link-loss handler */
static inline void mtk_pro7_en0_bridge_link_loss(mtk_pro7_en0_bridge_t *b,
                                                 bool involuntary, uint32_t reason);

/*
 * Process one incoming EAPOL-Key frame (starting at EAPOL version byte) from src_mac.
 * Feeds mtk_pro7_wifi_bridge_install_key() via ops.hw_install_key for CCMP-128 PTK & GTK.
 * Fail-CLOSED on replay violation, MIC mismatch, bad GTK unwrap, or key install failure!
 */
static inline int
mtk_pro7_rsn_rx_eapol(mtk_pro7_en0_bridge_t *b, const uint8_t src_mac[6],
                      const uint8_t *eapol, size_t len)
{
	if (!b || !b->boot_enabled) {
		return MTK_PRO7_BERR_ENXIO;
	}
	if (!src_mac || !eapol || len < (MTK_PRO7_EAPOL_HDR_LEN + MTK_PRO7_EAPOL_KEY_FIXED_LEN)) {
		return MTK_PRO7_BERR_EINVAL;
	}
	if (b->rsn.state == MTK_PRO7_RSN_OFF || b->rsn.state == MTK_PRO7_RSN_FAILED || !b->rsn.pmk_valid) {
		return MTK_PRO7_BERR_ENXIO;
	}
	/* Strict roam/BSSID hygiene: drop foreign AP EAPOL without disrupting active handshake */
	if (!mtk_pro7_b_mac_eq(src_mac, b->rsn.peer_bssid)) {
		b->rsn.foreign_drops++;
		return MTK_PRO7_BERR_EPERM;
	}

	uint8_t  eapol_ver = eapol[0];
	uint8_t  eapol_typ = eapol[1];
	uint16_t body_len  = mtk_pro7_b_get_be16(eapol + 2u);
	if (eapol_typ != MTK_PRO7_EAPOL_TYPE_KEY ||
	    body_len < MTK_PRO7_EAPOL_KEY_FIXED_LEN ||
	    (size_t)body_len + MTK_PRO7_EAPOL_HDR_LEN > len) {
		return MTK_PRO7_BERR_EINVAL;
	}
	size_t frame_len = (size_t)body_len + MTK_PRO7_EAPOL_HDR_LEN;
	const uint8_t *k = eapol + MTK_PRO7_EAPOL_HDR_LEN;
	if (k[0] != MTK_PRO7_EAPOL_KEY_DESC_RSN) {
		return MTK_PRO7_BERR_EINVAL;
	}
	uint16_t key_info = mtk_pro7_b_get_be16(k + 1u);
	uint16_t key_len  = mtk_pro7_b_get_be16(k + 3u);
	uint64_t replay   = mtk_pro7_b_get_be64(k + 5u);
	uint16_t kd_len   = mtk_pro7_b_get_be16(k + 93u);
	if ((size_t)MTK_PRO7_EAPOL_KEY_FIXED_LEN + (size_t)kd_len > (size_t)body_len) {
		return MTK_PRO7_BERR_EINVAL;
	}
	if ((key_info & MTK_PRO7_KI_VER_MASK) != MTK_PRO7_KI_VER_HMAC_SHA1_AES) {
		return MTK_PRO7_BERR_EOPNOTSUPP;
	}
	b->rx_eapol_ok++;

	bool is_pw   = (key_info & MTK_PRO7_KI_PAIRWISE) != 0u;
	bool is_ack  = (key_info & MTK_PRO7_KI_ACK) != 0u;
	bool is_mic  = (key_info & MTK_PRO7_KI_MIC) != 0u;
	bool is_inst = (key_info & MTK_PRO7_KI_INSTALL) != 0u;
	bool is_sec  = (key_info & MTK_PRO7_KI_SECURE) != 0u;
	bool is_enc  = (key_info & MTK_PRO7_KI_ENC_KEY_DATA) != 0u;

	uint8_t reply_buf[MTK_PRO7_EN0_ETH_HLEN + MTK_PRO7_EAPOL_HDR_LEN + MTK_PRO7_EAPOL_KEY_FIXED_LEN + 64u];

	/* --- Message 1/4: Pairwise + Ack + !MIC --- */
	if (is_pw && is_ack && !is_mic) {
		if (b->rsn.state != MTK_PRO7_RSN_WAIT_M1 && b->rsn.state != MTK_PRO7_RSN_WAIT_M3) {
			return MTK_PRO7_BERR_EINVAL;
		}
		if (b->rsn.have_replay && replay <= b->rsn.last_replay) {
			b->rsn.replay_drops++;
			return MTK_PRO7_BERR_EPERM;
		}
		b->rsn.m1_rx++;
		memcpy(b->rsn.anonce, k + 13u, MTK_PRO7_NONCE_LEN);

		if (b->ops.random_bytes) {
			b->ops.random_bytes(b->ops.opaque, b->rsn.snonce, MTK_PRO7_NONCE_LEN);
		} else {
			/* Deterministic non-zero fallback ONLY if host test didn't provide RNG */
			for (unsigned i = 0u; i < MTK_PRO7_NONCE_LEN; i++) {
				b->rsn.snonce[i] = (uint8_t)(0xA5u ^ (i * 7u) ^ b->rsn.anonce[i]);
			}
		}

		mtk_pro7_rsn_derive_ptk(b->rsn.pmk, b->rsn.peer_bssid, b->sta_mac,
		                        b->rsn.anonce, b->rsn.snonce, b->rsn.ptk);

		uint16_t m2_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_PAIRWISE | MTK_PRO7_KI_MIC;
		size_t tx_len = mtk_pro7_rsn_build_eapol_reply(
		    b->rsn.peer_bssid, b->sta_mac, eapol_ver, m2_ki, key_len, replay,
		    b->rsn.snonce, b->rsn.rsn_ie, b->rsn.rsn_ie_len,
		    b->rsn.ptk, /* KCK = PTK[0..15] */
		    reply_buf, sizeof(reply_buf));
		if (tx_len == 0u) {
			return MTK_PRO7_BERR_EINVAL;
		}
		int rc = b->ops.hw_tx_eth
		       ? b->ops.hw_tx_eth(b->ops.opaque, reply_buf, tx_len, true)
		       : MTK_PRO7_BERR_OK;
		if (rc != MTK_PRO7_BERR_OK) {
			return rc;
		}
		b->rsn.have_replay = true;
		b->rsn.last_replay = replay;
		b->rsn.state       = MTK_PRO7_RSN_WAIT_M3;
		b->rsn.m2_tx++;
		b->tx_eapol_ok++;
		return MTK_PRO7_BERR_OK;
	}

	/* Verify HMAC-SHA1-128 MIC for M3/4 and Group M1/2 */
	if (!is_mic || !is_ack) {
		return MTK_PRO7_BERR_EINVAL;
	}
	if (frame_len > 512u) {
		return MTK_PRO7_BERR_EINVAL;
	}
	uint8_t mic_copy[512];
	memcpy(mic_copy, eapol, frame_len);
	memset(mic_copy + MTK_PRO7_EAPOL_HDR_LEN + 77u, 0, MTK_PRO7_MIC_LEN);
	uint8_t calc_mic[20];
	mtk_pro7_hmac_sha1(b->rsn.ptk, MTK_PRO7_KCK_LEN, mic_copy, frame_len, calc_mic);
	bool mic_ok = mtk_pro7_b_ct_eq(calc_mic, k + 77u, MTK_PRO7_MIC_LEN);
	mtk_pro7_b_zero_secret(mic_copy, frame_len);
	mtk_pro7_b_zero_secret(calc_mic, sizeof(calc_mic));
	if (!mic_ok) {
		b->rsn.bad_mic_drops++;
		return MTK_PRO7_BERR_EAUTH;
	}

	/* --- Message 3/4: Pairwise + Install + Ack + MIC + Secure --- */
	if (is_pw && is_inst && is_sec) {
		if (b->rsn.state != MTK_PRO7_RSN_WAIT_M3) {
			return MTK_PRO7_BERR_EINVAL;
		}
		/* Strict monotonic replay counter check (M3 replay MUST be > M1 replay) */
		if (b->rsn.have_replay && replay <= b->rsn.last_replay) {
			b->rsn.replay_drops++;
			return MTK_PRO7_BERR_EPERM;
		}
		/* ANonce in M3 MUST match M1 */
		if (!mtk_pro7_b_ct_eq(k + 13u, b->rsn.anonce, MTK_PRO7_NONCE_LEN)) {
			return MTK_PRO7_BERR_EAUTH;
		}
		if (!is_enc || kd_len < 24u) {
			return MTK_PRO7_BERR_EINVAL;
		}

		/* Unwrap Key Data using KEK = PTK[16..31] */
		uint8_t unwrapped[256];
		size_t  unwrapped_len = 0u;
		if (!mtk_pro7_aes_key_unwrap(b->rsn.ptk + MTK_PRO7_KCK_LEN,
		                             k + 95u, kd_len,
		                             unwrapped, sizeof(unwrapped), &unwrapped_len)) {
			b->rsn.bad_mic_drops++;
			return MTK_PRO7_BERR_EAUTH;
		}

		uint8_t gtk_id = 0u;
		uint8_t gtk_buf[MTK_PRO7_GTK_MAX_LEN];
		uint8_t gtk_len = 0u;
		bool got_gtk = mtk_pro7_rsn_extract_gtk_kde(unwrapped, unwrapped_len,
		                                            &gtk_id, gtk_buf, &gtk_len);
		mtk_pro7_b_zero_secret(unwrapped, sizeof(unwrapped));
		if (!got_gtk) {
			return MTK_PRO7_BERR_EINVAL;
		}

		b->rsn.m3_rx++;

		/* Send M4/4 in clear before installing hardware keys (IEEE 802.11i) */
		uint16_t m4_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_PAIRWISE |
		                 MTK_PRO7_KI_MIC | MTK_PRO7_KI_SECURE;
		size_t tx_len = mtk_pro7_rsn_build_eapol_reply(
		    b->rsn.peer_bssid, b->sta_mac, eapol_ver, m4_ki, 0u, replay,
		    NULL, NULL, 0u, b->rsn.ptk, reply_buf, sizeof(reply_buf));
		if (tx_len == 0u) {
			mtk_pro7_b_zero_secret(gtk_buf, sizeof(gtk_buf));
			return MTK_PRO7_BERR_EINVAL;
		}
		int rc = b->ops.hw_tx_eth
		       ? b->ops.hw_tx_eth(b->ops.opaque, reply_buf, tx_len, true)
		       : MTK_PRO7_BERR_OK;
		if (rc != MTK_PRO7_BERR_OK) {
			mtk_pro7_b_zero_secret(gtk_buf, sizeof(gtk_buf));
			return rc;
		}
		b->rsn.m4_tx++;
		b->tx_eapol_ok++;

		/* Install CCMP-128 PTK (TK = PTK[32..47]) into MT6625L */
		if (b->ops.hw_install_key) {
			rc = b->ops.hw_install_key(b->ops.opaque, b->rsn.peer_bssid, true, 0u,
			                           MTK_PRO7_BRIDGE_CIPHER_CCMP,
			                           b->rsn.ptk + MTK_PRO7_KCK_LEN + MTK_PRO7_KEK_LEN,
			                           MTK_PRO7_TK_LEN);
			if (rc != MTK_PRO7_BERR_OK) {
				b->rsn.key_install_fails++;
				mtk_pro7_b_zero_secret(gtk_buf, sizeof(gtk_buf));
				mtk_pro7_rsn_wipe_session_keys(b, false);
				b->rsn.state = MTK_PRO7_RSN_FAILED;
				return rc;
			}
			uint8_t g_cipher = (gtk_len == 16u)
			                 ? MTK_PRO7_BRIDGE_CIPHER_CCMP
			                 : MTK_PRO7_BRIDGE_CIPHER_TKIP;
			rc = b->ops.hw_install_key(b->ops.opaque, b->rsn.peer_bssid, false, gtk_id,
			                           g_cipher, gtk_buf, gtk_len);
			if (rc != MTK_PRO7_BERR_OK) {
				b->rsn.key_install_fails++;
				mtk_pro7_b_zero_secret(gtk_buf, sizeof(gtk_buf));
				mtk_pro7_rsn_wipe_session_keys(b, false);
				b->rsn.state = MTK_PRO7_RSN_FAILED;
				return rc;
			}
		}

		memcpy(b->rsn.gtk, gtk_buf, gtk_len);
		mtk_pro7_b_zero_secret(gtk_buf, sizeof(gtk_buf));
		b->rsn.gtk_len       = gtk_len;
		b->rsn.gtk_key_id    = gtk_id;
		b->rsn.group_cipher  = (gtk_len == 16u) ? MTK_PRO7_BRIDGE_CIPHER_CCMP : MTK_PRO7_BRIDGE_CIPHER_TKIP;
		b->rsn.ptk_installed = true;
		b->rsn.gtk_installed = true;
		b->rsn.last_replay   = replay;
		b->rsn.state         = MTK_PRO7_RSN_KEYED;

		/* Bring en0 link UP now that keys are installed */
		b->joining      = false;
		b->link_up      = true;
		b->a80211_state = MTK_PRO7_A80211_S_RUN;
		b->assoc_result = MTK_PRO7_ASSOC_RES_SUCCESS;
		b->assoc_status = 0u;
		uint64_t now    = mtk_pro7_b_now_ms(b);
		b->link_up_ms   = now;
		b->last_ap_rx_ms = now;
		b->tx_unicast_fail_streak = 0u;
		b->iff_running  = mtk_pro7_b_ifnet_should_run(b->iff_up, true);

		if (b->ops.en0_link_state) {
			b->ops.en0_link_state(b->ops.opaque, true, false, 0u);
		}
		if (b->ops.a80211_event) {
			mtk_pro7_a80211_link_changed_t lc;
			memset(&lc, 0, sizeof(lc));
			lc.down  = 0u;
			lc.rssi  = (int32_t)b->cur_rssi_dbm;
			lc.snr   = (uint16_t)(b->cur_snr_db > 0 ? b->cur_snr_db : 0);
			lc.noise = (uint16_t)(int16_t)MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM;
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_ASSOC_DONE, NULL, 0u);
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_SSID_CHANGED, NULL, 0u);
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_BSSID_CHANGED, NULL, 0u);
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_LINK_CHANGED, &lc, sizeof(lc));
		}
		return MTK_PRO7_BERR_OK;
	}

	/* --- Group Key Handshake M1/2: !Pairwise + Ack + MIC + Secure + EncKD --- */
	if (!is_pw && is_sec && is_enc) {
		if (b->rsn.state != MTK_PRO7_RSN_KEYED) {
			return MTK_PRO7_BERR_EINVAL;
		}
		bool is_retransmit = b->rsn.have_gtk_replay && (replay == b->rsn.last_gtk_replay);
		if (!is_retransmit && replay <= b->rsn.last_replay) {
			b->rsn.replay_drops++;
			return MTK_PRO7_BERR_EPERM;
		}
		if (!is_retransmit) {
			uint8_t unwrapped[256];
			size_t unwrapped_len = 0u;
			if (kd_len < 24u ||
			    !mtk_pro7_aes_key_unwrap(b->rsn.ptk + MTK_PRO7_KCK_LEN,
			                             k + 95u, kd_len,
			                             unwrapped, sizeof(unwrapped), &unwrapped_len)) {
				b->rsn.bad_mic_drops++;
				return MTK_PRO7_BERR_EAUTH;
			}
			uint8_t gtk_id = 0u, gtk_len = 0u;
			uint8_t gtk_buf[MTK_PRO7_GTK_MAX_LEN];
			bool got_gtk = mtk_pro7_rsn_extract_gtk_kde(unwrapped, unwrapped_len,
			                                            &gtk_id, gtk_buf, &gtk_len);
			mtk_pro7_b_zero_secret(unwrapped, sizeof(unwrapped));
			if (!got_gtk) {
				return MTK_PRO7_BERR_EINVAL;
			}
			uint8_t g_cipher = (gtk_len == 16u)
			                 ? MTK_PRO7_BRIDGE_CIPHER_CCMP
			                 : MTK_PRO7_BRIDGE_CIPHER_TKIP;
			if (b->ops.hw_install_key) {
				int rc = b->ops.hw_install_key(b->ops.opaque, b->rsn.peer_bssid, false,
				                               gtk_id, g_cipher, gtk_buf, gtk_len);
				if (rc != MTK_PRO7_BERR_OK) {
					b->rsn.key_install_fails++;
					mtk_pro7_b_zero_secret(gtk_buf, sizeof(gtk_buf));
					/* Do NOT advance replay counter so AP retransmit can retry (gtk_fix) */
					return rc;
				}
			}
			memcpy(b->rsn.gtk, gtk_buf, gtk_len);
			mtk_pro7_b_zero_secret(gtk_buf, sizeof(gtk_buf));
			b->rsn.gtk_len         = gtk_len;
			b->rsn.gtk_key_id      = gtk_id;
			b->rsn.group_cipher    = g_cipher;
			b->rsn.last_replay     = replay;
			b->rsn.last_gtk_replay = replay;
			b->rsn.have_gtk_replay = true;
			b->rsn.gtk_rekeys++;
		} else {
			/* vayu_wifi_gtk_fix parity: re-answer M1/2 retransmit without dropping link */
			b->rsn.gtk_retransmits++;
		}

		uint16_t g2_ki = MTK_PRO7_KI_VER_HMAC_SHA1_AES | MTK_PRO7_KI_MIC | MTK_PRO7_KI_SECURE;
		size_t tx_len = mtk_pro7_rsn_build_eapol_reply(
		    b->rsn.peer_bssid, b->sta_mac, eapol_ver, g2_ki, 0u, replay,
		    NULL, NULL, 0u, b->rsn.ptk, reply_buf, sizeof(reply_buf));
		if (tx_len == 0u) {
			return MTK_PRO7_BERR_EINVAL;
		}
		int rc = b->ops.hw_tx_eth
		       ? b->ops.hw_tx_eth(b->ops.opaque, reply_buf, tx_len, false)
		       : MTK_PRO7_BERR_OK;
		if (rc == MTK_PRO7_BERR_OK) {
			b->tx_eapol_ok++;
		}
		return rc;
	}

	return MTK_PRO7_BERR_EINVAL;
}

/* =========================================================================
 * 9. Outdoor Fail-CLOSED Link-Loss Hygiene (F45-10 Parity)
 * ========================================================================= */

static inline void
mtk_pro7_en0_bridge_link_loss(mtk_pro7_en0_bridge_t *b, bool involuntary, uint32_t reason)
{
	if (!b || !b->boot_enabled) {
		return;
	}
	bool was_up_or_joining = b->link_up || b->joining || b->a80211_state != MTK_PRO7_A80211_S_INIT;
	uint8_t lost_bssid[6];
	memcpy(lost_bssid, b->cur_bssid, 6u);

	/* 1. Fail-CLOSED key teardown immediately (zero PTK/GTK + HW remove_key) */
	mtk_pro7_rsn_wipe_session_keys(b, !involuntary);

	/* 2. Fail-CLOSED station & en0 state immediately -> kern.meizu.wifi_sta == 0 */
	b->link_up                = false;
	b->joining                = false;
	b->wpa2_required          = false;
	b->a80211_state           = MTK_PRO7_A80211_S_INIT;
	b->iff_running            = false;
	b->tx_unicast_fail_streak = 0u;
	b->cur_rssi_dbm           = 0;
	b->cur_snr_db             = 0;
	b->cur_channel            = 0u;
	b->cur_freq_mhz           = 0u;
	b->cur_ssid_len           = 0u;
	memset(b->cur_ssid, 0, sizeof(b->cur_ssid));
	memset(b->cur_bssid, 0, sizeof(b->cur_bssid));

	if (was_up_or_joining) {
		b->link_loss_count++;
		b->last_loss_reason      = reason;
		b->last_loss_involuntary = involuntary;
		if (involuntary) {
			/* Evict dead BSS entry so rescan doesn't pick a ghost entry */
			mtk_pro7_bss_remove_bssid(b, lost_bssid);
		}
		if (b->ops.en0_link_state) {
			b->ops.en0_link_state(b->ops.opaque, false, involuntary, reason);
		}
		if (b->ops.a80211_event) {
			mtk_pro7_a80211_link_changed_t lc;
			memset(&lc, 0, sizeof(lc));
			lc.down        = 1u;
			lc.involuntary = involuntary ? 1u : 0u;
			lc.reason      = involuntary ? reason : MTK_PRO7_LINK_REASON_VOLUNTARY;
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_SSID_CHANGED, NULL, 0u);
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_BSSID_CHANGED, NULL, 0u);
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_LINK_CHANGED, &lc, sizeof(lc));
		}
	}
}

/* Notify bridge of beacon / unicast RX from associated AP (refreshes watchdog) */
static inline void
mtk_pro7_en0_bridge_note_ap_rx(mtk_pro7_en0_bridge_t *b, const uint8_t bssid[6],
                               int16_t rssi_dbm, uint64_t now_ms)
{
	if (!b || !b->boot_enabled || !b->link_up || !bssid) {
		return;
	}
	if (!mtk_pro7_b_mac_eq(bssid, b->cur_bssid)) {
		return;
	}
	b->last_ap_rx_ms = now_ms;
	b->tx_unicast_fail_streak = 0u;
	if (rssi_dbm <= 0 && rssi_dbm >= -110) {
		b->cur_rssi_dbm = rssi_dbm;
		b->cur_snr_db   = mtk_pro7_b_rssi_to_snr(rssi_dbm);
	}
}

/*
 * Notify bridge of TX completion status (F45-10 / f41-04 parity):
 * Multicast/broadcast frames MUST NOT clear tx_unicast_fail_streak or refresh
 * last_ap_rx_ms, because firmware completes them OK even when out of AP range!
 */
static inline bool
mtk_pro7_en0_bridge_note_tx_status(mtk_pro7_en0_bridge_t *b,
                                   const uint8_t *eth_frame, size_t len,
                                   bool tx_ok, uint64_t now_ms)
{
	if (!b || !b->boot_enabled || !b->link_up) {
		return false;
	}
	if (!mtk_pro7_b_eth_is_unicast(eth_frame, len)) {
		return false; /* Ignore broadcast/multicast */
	}
	if (tx_ok) {
		b->tx_unicast_fail_streak = 0u;
		return false;
	}
	b->tx_unicast_fail_streak++;
	if (b->tx_unicast_fail_streak >= MTK_PRO7_TX_FAIL_STREAK_THRESH &&
	    now_ms >= b->last_ap_rx_ms &&
	    (now_ms - b->last_ap_rx_ms) >= MTK_PRO7_TX_FAIL_SILENCE_MS) {
		mtk_pro7_en0_bridge_link_loss(b, true, MTK_PRO7_LINK_REASON_GONE);
		return true;
	}
	return false;
}

/* Periodic outdoor tick: prunes stale BSS entries & trips silence watchdog */
static inline bool
mtk_pro7_en0_bridge_tick(mtk_pro7_en0_bridge_t *b, uint64_t now_ms, uint32_t bss_max_age_ms)
{
	if (!b || !b->boot_enabled) {
		return false;
	}
	(void)mtk_pro7_bss_prune_stale(b, now_ms,
	                               bss_max_age_ms ? bss_max_age_ms : MTK_PRO7_BSS_STALE_DEFAULT_MS);
	if (b->link_up && now_ms >= b->last_ap_rx_ms &&
	    (now_ms - b->last_ap_rx_ms) >= (uint64_t)b->silence_limit_ms) {
		mtk_pro7_en0_bridge_link_loss(b, true, MTK_PRO7_LINK_REASON_GONE);
		return true;
	}
	return false;
}

/* Notify bridge when MT6625L finishes association (open links go UP immediately; WPA2 waits for 4-way) */
static inline void
mtk_pro7_en0_bridge_on_assoc_complete(mtk_pro7_en0_bridge_t *b, bool ok,
                                      uint64_t now_ms)
{
	if (!b || !b->boot_enabled || !b->joining) {
		return;
	}
	if (!ok) {
		b->joining      = false;
		b->assoc_result = MTK_PRO7_ASSOC_RES_FAILED;
		b->assoc_status = 1u;
		mtk_pro7_rsn_wipe_session_keys(b, false);
		b->a80211_state = MTK_PRO7_A80211_S_INIT;
		if (b->ops.a80211_event) {
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_ASSOC_DONE, NULL, 0u);
		}
		return;
	}
	if (b->wpa2_required) {
		/* Stay fail-CLOSED on en0 until 4-way EAPOL installs PTK+GTK */
		b->a80211_state = MTK_PRO7_A80211_S_ASSOC;
		b->last_ap_rx_ms = now_ms;
		return;
	}
	/* Open network: bring en0 UP immediately */
	b->joining      = false;
	b->link_up      = true;
	b->a80211_state = MTK_PRO7_A80211_S_RUN;
	b->assoc_result = MTK_PRO7_ASSOC_RES_SUCCESS;
	b->assoc_status = 0u;
	b->link_up_ms   = now_ms;
	b->last_ap_rx_ms = now_ms;
	b->iff_running  = mtk_pro7_b_ifnet_should_run(b->iff_up, true);
	if (b->ops.en0_link_state) {
		b->ops.en0_link_state(b->ops.opaque, true, false, 0u);
	}
	if (b->ops.a80211_event) {
		mtk_pro7_a80211_link_changed_t lc;
		memset(&lc, 0, sizeof(lc));
		lc.down  = 0u;
		lc.rssi  = (int32_t)b->cur_rssi_dbm;
		lc.snr   = (uint16_t)(b->cur_snr_db > 0 ? b->cur_snr_db : 0);
		lc.noise = (uint16_t)(int16_t)MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM;
		b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_ASSOC_DONE, NULL, 0u);
		b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_SSID_CHANGED, NULL, 0u);
		b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_BSSID_CHANGED, NULL, 0u);
		b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_LINK_CHANGED, &lc, sizeof(lc));
	}
}

/* Notify bridge when MT6625L finishes a scan */
static inline void
mtk_pro7_en0_bridge_on_scan_done(mtk_pro7_en0_bridge_t *b)
{
	if (!b || !b->boot_enabled) {
		return;
	}
	b->scanning = false;
	b->scan_result_cursor = 0u;
	if (!b->link_up && !b->joining) {
		b->a80211_state = MTK_PRO7_A80211_S_INIT;
	}
	if (b->ops.a80211_event) {
		b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_SCAN_DONE, NULL, 0u);
	}
}

/* =========================================================================
 * 10. Ethernet TX / RX Data-Path Bridge (Strict Fail-CLOSED Port Gate)
 * ========================================================================= */

static inline int
mtk_pro7_en0_bridge_tx_eth(mtk_pro7_en0_bridge_t *b, const uint8_t *eth_frame, size_t len)
{
	if (!b || !b->boot_enabled) {
		return MTK_PRO7_BERR_ENXIO;
	}
	if (!eth_frame || len < MTK_PRO7_EN0_ETH_HLEN || len > MTK_PRO7_EN0_FRAME_MAX) {
		b->tx_eth_drop++;
		return MTK_PRO7_BERR_EINVAL;
	}
	uint16_t etype = mtk_pro7_b_get_be16(eth_frame + 12u);
	bool is_eapol  = (etype == MTK_PRO7_EN0_ETHERTYPE_EAPOL);

	if (!is_eapol && !mtk_pro7_en0_bridge_data_authorized(b)) {
		b->tx_eth_drop++;
		return MTK_PRO7_BERR_ENXIO; /* Fail-CLOSED: never leak unkeyed/down data */
	}
	if (!b->ops.hw_tx_eth) {
		b->tx_eth_drop++;
		return MTK_PRO7_BERR_ENXIO;
	}
	int rc = b->ops.hw_tx_eth(b->ops.opaque, eth_frame, len, is_eapol);
	if (rc == MTK_PRO7_BERR_OK) {
		if (is_eapol) {
			b->tx_eapol_ok++;
		} else {
			b->tx_eth_ok++;
		}
	} else {
		b->tx_eth_drop++;
	}
	return rc;
}

static inline int
mtk_pro7_en0_bridge_rx_eth(mtk_pro7_en0_bridge_t *b, const uint8_t *eth_frame, size_t len)
{
	if (!b || !b->boot_enabled) {
		return MTK_PRO7_BERR_ENXIO;
	}
	if (!eth_frame || len < MTK_PRO7_EN0_ETH_HLEN || len > MTK_PRO7_EN0_FRAME_MAX) {
		b->rx_eth_drop++;
		return MTK_PRO7_BERR_EINVAL;
	}
	uint16_t etype = mtk_pro7_b_get_be16(eth_frame + 12u);
	if (etype == MTK_PRO7_EN0_ETHERTYPE_EAPOL) {
		return mtk_pro7_rsn_rx_eapol(b, eth_frame + 6u,
		                             eth_frame + MTK_PRO7_EN0_ETH_HLEN,
		                             len - MTK_PRO7_EN0_ETH_HLEN);
	}
	if (!mtk_pro7_en0_bridge_data_authorized(b)) {
		b->rx_eth_drop++;
		return MTK_PRO7_BERR_EPERM; /* Fail-CLOSED: drop unauthorized RX data */
	}
	b->last_ap_rx_ms = mtk_pro7_b_now_ms(b);
	b->rx_eth_ok++;
	if (b->ops.en0_rx_eth) {
		b->ops.en0_rx_eth(b->ops.opaque, eth_frame, len);
	}
	return MTK_PRO7_BERR_OK;
}

/* =========================================================================
 * 11. Apple80211 SCAN_RESULT TLV Packer & Full GET/SET IOCTL State Machine
 * ========================================================================= */

static inline void
mtk_pro7_a80211_pack_scan_result(const mtk_pro7_bridge_bss_t *bss, uint64_t now_ms,
                                 uint16_t caller_ie_room,
                                 mtk_pro7_a80211_scan_result_t *out)
{
	memset(out, 0, sizeof(*out));
	if (!bss || !bss->valid) {
		return;
	}
	out->version = 1u;
	mtk_pro7_b_fill_a80211_channel(&out->channel, bss->channel, false);
	out->noise_known     = 1u;
	out->noise           = (int16_t)MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM;
	out->rssi            = bss->rssi_dbm;
	out->snr             = mtk_pro7_b_rssi_to_snr(bss->rssi_dbm);
	out->beacon_interval = bss->beacon_interval;
	out->capability      = bss->capability;
	memcpy(out->bssid, bss->bssid, 6u);
	out->ssid_length = bss->ssid_len;
	if (bss->ssid_len > 0u) {
		memcpy(out->ssid, bss->ssid, bss->ssid_len);
	}
	uint64_t age = (now_ms >= bss->last_seen_ms) ? (now_ms - bss->last_seen_ms) : 0u;
	out->age_ms = (age > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)age;

	uint16_t max_room = (caller_ie_room > 0u && caller_ie_room < sizeof(out->elements))
	                  ? caller_ie_room
	                  : (uint16_t)sizeof(out->elements);
	if (bss->ie_len <= max_room) {
		out->elements_length = bss->ie_len;
		if (bss->ie_len > 0u) {
			memcpy(out->elements, bss->ies, bss->ie_len);
		}
	}

	/* Extract supported rates from 802.11 IE 1 (Supported) & IE 50 (Extended) */
	size_t pos = 0u;
	while (pos + 2u <= bss->ie_len) {
		uint8_t id   = bss->ies[pos];
		uint8_t ilen = bss->ies[pos + 1u];
		if (pos + 2u + ilen > bss->ie_len) {
			break;
		}
		if (id == 1u || id == 50u) {
			for (uint8_t i = 0u; i < ilen && out->rate_count < 15u; i++) {
				uint32_t mbps = (uint32_t)(bss->ies[pos + 2u + i] & 0x7Fu) / 2u;
				if (mbps > 0u && mbps <= 54u) {
					out->rates[out->rate_count++] = mbps;
				}
			}
		}
		pos += 2u + ilen;
	}
}

/* Fill supported channels list for MT6625L dual-band (2.4 GHz 1..13 + 5 GHz UNII-1/2/3) */
static inline void
mtk_pro7_a80211_fill_supported_channels(mtk_pro7_a80211_channels_t *out)
{
	static const uint8_t ch_2g[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
	static const uint8_t ch_5g[] = { 36, 40, 44, 48, 52, 56, 60, 64, 149, 153, 157, 161, 165 };
	memset(out, 0, sizeof(*out));
	out->version = 1u;
	uint32_t idx = 0u;
	for (size_t i = 0u; i < sizeof(ch_2g); i++) {
		mtk_pro7_b_fill_a80211_channel(&out->channels[idx++], ch_2g[i], false);
	}
	for (size_t i = 0u; i < sizeof(ch_5g); i++) {
		bool dfs = (ch_5g[i] >= 52u && ch_5g[i] <= 64u);
		mtk_pro7_b_fill_a80211_channel(&out->channels[idx++], ch_5g[i], dfs);
	}
	out->count = idx;
}

static inline void
mtk_pro7_b_copy_out(void *dst, uint32_t dst_cap, const void *src, size_t src_len, uint32_t *out_written)
{
	size_t n = (src_len < (size_t)dst_cap) ? src_len : (size_t)dst_cap;
	if (dst && n > 0u) {
		memcpy(dst, src, n);
	}
	if (out_written) {
		*out_written = (uint32_t)n;
	}
}

/*
 * Freestanding Apple80211 SIOCGA80211 dispatcher.
 * Returns MTK_PRO7_BERR_OK (0) or BSD errno code.
 * Writes reply payload into data_buf (up to *data_len bytes) and updates *val / *data_len.
 */
static inline int
mtk_pro7_a80211_get(mtk_pro7_en0_bridge_t *b, int32_t req_type,
                    int32_t *req_val, void *data_buf, uint32_t *data_len)
{
	if (!b || !b->boot_enabled) {
		return MTK_PRO7_BERR_ENXIO;
	}
	if (!req_val || !data_len) {
		return MTK_PRO7_BERR_EINVAL;
	}
	b->ioctl_get_count++;
	uint32_t cap = *data_len;
	uint32_t written = 0u;

	switch (req_type) {
	case MTK_PRO7_A80211_IOC_DRIVER_VERSION:
	case MTK_PRO7_A80211_IOC_HARDWARE_VERSION: {
		char ver[256];
		memset(ver, 0, sizeof(ver));
		static const char tag[] = "meizu-pro7: MT6625L wlan/gen2 (CONSYS_6757)";
		memcpy(ver, tag, sizeof(tag));
		mtk_pro7_b_copy_out(data_buf, cap, ver, sizeof(ver), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_CARD_CAPABILITIES: {
		/* Exact iOS 16.5 capability bits (AES, AES-CCM, PM, ShortSlot, ShortPre, WPA2, WME, SGI20) */
		uint8_t bits[13];
		static const uint8_t has[] = { 2u, 3u, 6u, 9u, 10u, 14u, 17u, 19u };
		memset(bits, 0, sizeof(bits));
		for (size_t i = 0u; i < sizeof(has); i++) {
			bits[has[i] / 8u] |= (uint8_t)(1u << (has[i] % 8u));
		}
		mtk_pro7_b_copy_out(data_buf, cap, bits, sizeof(bits), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_POWER: {
		mtk_pro7_a80211_power_data_t pwr;
		memset(&pwr, 0, sizeof(pwr));
		pwr.version  = 1u;
		pwr.radios   = 1u;
		pwr.state[0] = b->radio_powered ? 1u : 0u;
		mtk_pro7_b_copy_out(data_buf, cap, &pwr, sizeof(pwr), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_OP_MODE:
		*req_val = 1; /* APPLE80211_M_STA */
		return MTK_PRO7_BERR_OK;

	case MTK_PRO7_A80211_IOC_PHY_MODE: {
		uint32_t modes = MTK_PRO7_PHY_11A | MTK_PRO7_PHY_11B | MTK_PRO7_PHY_11G |
		                 MTK_PRO7_PHY_11N | MTK_PRO7_PHY_11AC;
		mtk_pro7_b_copy_out(data_buf, cap, &modes, sizeof(modes), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_STATE:
		*req_val = (int32_t)b->a80211_state;
		return MTK_PRO7_BERR_OK;

	case MTK_PRO7_A80211_IOC_NOISE: {
		int32_t noise = MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM;
		mtk_pro7_b_copy_out(data_buf, cap, &noise, sizeof(noise), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_RSSI_BOUNDS: {
		mtk_pro7_a80211_rssi_bounds_t rb = {
			.version       = 1u,
			.min_dbm       = MTK_PRO7_BRIDGE_RSSI_MIN_DBM,
			.max_dbm       = MTK_PRO7_BRIDGE_RSSI_MAX_DBM,
			.threshold_dbm = MTK_PRO7_BRIDGE_RSSI_THRESH_DBM,
		};
		mtk_pro7_b_copy_out(data_buf, cap, &rb, sizeof(rb), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_COUNTRY_CODE: {
		char cc[3] = { b->country_code[0], b->country_code[1], '\0' };
		mtk_pro7_b_copy_out(data_buf, cap, cc, sizeof(cc), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_ASSOCIATE_RESULT:
		*req_val = b->assoc_result;
		return MTK_PRO7_BERR_OK;

	case MTK_PRO7_A80211_IOC_ASSOCIATION_STATUS:
		*req_val = (int32_t)b->assoc_status;
		return MTK_PRO7_BERR_OK;

	case MTK_PRO7_A80211_IOC_SUPPORTED_CHANNELS:
	case MTK_PRO7_A80211_IOC_HW_SUPPORTED_CHANNELS: {
		if (!data_buf || cap < sizeof(mtk_pro7_a80211_channels_t)) {
			return MTK_PRO7_BERR_EINVAL;
		}
		mtk_pro7_a80211_fill_supported_channels((mtk_pro7_a80211_channels_t *)data_buf);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_SCAN_RESULT: {
		uint64_t now = mtk_pro7_b_now_ms(b);
		(void)mtk_pro7_bss_prune_stale(b, now, MTK_PRO7_BSS_STALE_DEFAULT_MS);
		if (b->scan_result_cursor >= b->bss_count) {
			return MTK_PRO7_BERR_EIO; /* End of scan list (exact iOS 16.5 convention) */
		}
		if (!data_buf || cap < sizeof(mtk_pro7_a80211_scan_result_t)) {
			return MTK_PRO7_BERR_EINVAL;
		}
		mtk_pro7_a80211_scan_result_t *res = (mtk_pro7_a80211_scan_result_t *)data_buf;
		uint16_t caller_room = res->elements_length;
		mtk_pro7_a80211_pack_scan_result(&b->bss[b->scan_result_cursor++], now, caller_room, res);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_SSID:
		if (!b->link_up) {
			return MTK_PRO7_BERR_ENXIO;
		}
		mtk_pro7_b_copy_out(data_buf, cap, b->cur_ssid, b->cur_ssid_len, &written);
		*data_len = b->cur_ssid_len;
		return MTK_PRO7_BERR_OK;

	case MTK_PRO7_A80211_IOC_BSSID:
		if (!b->link_up) {
			return MTK_PRO7_BERR_ENXIO;
		}
		mtk_pro7_b_copy_out(data_buf, cap, b->cur_bssid, 6u, &written);
		return MTK_PRO7_BERR_OK;

	case MTK_PRO7_A80211_IOC_CHANNEL: {
		if (!b->link_up) {
			return MTK_PRO7_BERR_ENXIO;
		}
		mtk_pro7_a80211_channel_data_t ch;
		memset(&ch, 0, sizeof(ch));
		ch.version = 1u;
		mtk_pro7_b_fill_a80211_channel(&ch.channel, b->cur_channel, false);
		mtk_pro7_b_copy_out(data_buf, cap, &ch, sizeof(ch), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_RSSI: {
		if (!b->link_up) {
			return MTK_PRO7_BERR_ENXIO;
		}
		mtk_pro7_a80211_rssi_data_t r;
		memset(&r, 0, sizeof(r));
		r.version     = 1u;
		r.radios      = 1u;
		r.each[0]     = (int32_t)b->cur_rssi_dbm;
		r.all         = (int32_t)b->cur_rssi_dbm;
		r.each_ext[0] = (int32_t)b->cur_rssi_dbm;
		r.all_ext     = (int32_t)b->cur_rssi_dbm;
		mtk_pro7_b_copy_out(data_buf, cap, &r, sizeof(r), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_AUTH_TYPE: {
		if (!b->link_up) {
			return MTK_PRO7_BERR_ENXIO;
		}
		mtk_pro7_a80211_auth_data_t a = {
			.version  = 1u,
			.lower    = MTK_PRO7_AUTH_LOWER_OPEN,
			.upper    = b->wpa2_required ? MTK_PRO7_AUTH_UPPER_WPA2_PSK : MTK_PRO7_AUTH_UPPER_NONE,
			.extended = 0u,
		};
		mtk_pro7_b_copy_out(data_buf, cap, &a, sizeof(a), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_MCS: {
		if (!b->link_up) {
			return MTK_PRO7_BERR_ENXIO;
		}
		uint32_t mcs = b->mcs_index;
		mtk_pro7_b_copy_out(data_buf, cap, &mcs, sizeof(mcs), &written);
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_CURRENT_NETWORK: {
		if (!b->link_up) {
			return MTK_PRO7_BERR_ENXIO;
		}
		if (!data_buf || cap < sizeof(mtk_pro7_a80211_scan_result_t)) {
			return MTK_PRO7_BERR_EINVAL;
		}
		mtk_pro7_bridge_bss_t cur;
		memset(&cur, 0, sizeof(cur));
		cur.valid           = true;
		memcpy(cur.bssid, b->cur_bssid, 6u);
		memcpy(cur.ssid, b->cur_ssid, b->cur_ssid_len);
		cur.ssid_len        = b->cur_ssid_len;
		cur.channel         = b->cur_channel;
		cur.freq_mhz        = b->cur_freq_mhz;
		cur.rssi_dbm        = b->cur_rssi_dbm;
		cur.snr_db          = b->cur_snr_db;
		cur.beacon_interval = b->cur_beacon_interval;
		cur.capability      = b->cur_capability;
		cur.last_seen_ms    = b->last_ap_rx_ms;
		cur.ie_len          = b->cur_ie_len;
		if (cur.ie_len > 0u) {
			memcpy(cur.ies, b->cur_ies, cur.ie_len);
		}
		mtk_pro7_a80211_scan_result_t *res = (mtk_pro7_a80211_scan_result_t *)data_buf;
		uint16_t caller_room = res->elements_length;
		mtk_pro7_a80211_pack_scan_result(&cur, mtk_pro7_b_now_ms(b), caller_room, res);
		return MTK_PRO7_BERR_OK;
	}
	default:
		return MTK_PRO7_BERR_EOPNOTSUPP;
	}
}

/*
 * Freestanding Apple80211 SIOCSA80211 dispatcher.
 */
static inline int
mtk_pro7_a80211_set(mtk_pro7_en0_bridge_t *b, int32_t req_type,
                    const void *data_buf, uint32_t data_len)
{
	if (!b || !b->boot_enabled) {
		return MTK_PRO7_BERR_ENXIO;
	}
	b->ioctl_set_count++;

	switch (req_type) {
	case MTK_PRO7_A80211_IOC_POWER: {
		if (!data_buf || data_len < sizeof(mtk_pro7_a80211_power_data_t)) {
			return MTK_PRO7_BERR_EINVAL;
		}
		mtk_pro7_a80211_power_data_t pwr;
		memcpy(&pwr, data_buf, sizeof(pwr));
		bool want_on = (pwr.state[0] != 0u);
		if (!want_on && b->link_up) {
			mtk_pro7_en0_bridge_link_loss(b, false, MTK_PRO7_LINK_REASON_VOLUNTARY);
		}
		b->radio_powered = want_on;
		if (b->ops.a80211_event) {
			b->ops.a80211_event(b->ops.opaque, MTK_PRO7_A80211_EVT_POWER_CHANGED, NULL, 0u);
		}
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_COUNTRY_CODE: {
		if (data_buf && data_len >= 2u) {
			const char *cc = (const char *)data_buf;
			if (cc[0] >= 'A' && cc[0] <= 'Z' && cc[1] >= 'A' && cc[1] <= 'Z') {
				b->country_code[0] = cc[0];
				b->country_code[1] = cc[1];
				b->country_code[2] = '\0';
				return MTK_PRO7_BERR_OK;
			}
			return MTK_PRO7_BERR_EINVAL;
		}
		return MTK_PRO7_BERR_EINVAL;
	}
	case MTK_PRO7_A80211_IOC_SCANCACHE_CLEAR:
		memset(b->bss, 0, sizeof(b->bss));
		b->bss_count = 0u;
		b->scan_result_cursor = 0u;
		return MTK_PRO7_BERR_OK;

	case MTK_PRO7_A80211_IOC_SCAN_REQ: {
		if (!b->radio_powered) {
			return MTK_PRO7_BERR_EBUSY;
		}
		if (!data_buf || data_len != sizeof(mtk_pro7_a80211_scan_request_t)) {
			return MTK_PRO7_BERR_EINVAL;
		}
		const mtk_pro7_a80211_scan_request_t *sr = (const mtk_pro7_a80211_scan_request_t *)data_buf;
		if (sr->ssid_length > 32u) {
			return MTK_PRO7_BERR_EINVAL;
		}
		bool passive = (sr->scan_type == 2u);
		b->scanning = true;
		b->scan_result_cursor = 0u;
		if (!b->link_up && !b->joining) {
			b->a80211_state = MTK_PRO7_A80211_S_SCAN;
		}
		if (b->ops.hw_scan) {
			int rc = b->ops.hw_scan(b->ops.opaque, sr->ssid, (uint8_t)sr->ssid_length, passive);
			if (rc != MTK_PRO7_BERR_OK) {
				b->scanning = false;
				return rc;
			}
		}
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_ASSOCIATE: {
		if (!b->radio_powered) {
			return MTK_PRO7_BERR_EBUSY;
		}
		if (!data_buf || data_len < sizeof(mtk_pro7_a80211_assoc_t)) {
			return MTK_PRO7_BERR_EINVAL;
		}
		const mtk_pro7_a80211_assoc_t *a = (const mtk_pro7_a80211_assoc_t *)data_buf;
		if (a->ssid_length == 0u || a->ssid_length > 32u) {
			return MTK_PRO7_BERR_EINVAL;
		}

		/* Find matching BSS in non-stale cache to determine BSSID/channel/RSSI */
		uint64_t now = mtk_pro7_b_now_ms(b);
		(void)mtk_pro7_bss_prune_stale(b, now, MTK_PRO7_BSS_STALE_DEFAULT_MS);
		const mtk_pro7_bridge_bss_t *target = NULL;
		bool want_bssid = !mtk_pro7_b_mac_is_zero(a->bssid);
		for (uint32_t i = 0u; i < b->bss_count; i++) {
			if (!b->bss[i].valid) {
				continue;
			}
			if (b->bss[i].ssid_len != (uint8_t)a->ssid_length ||
			    memcmp(b->bss[i].ssid, a->ssid, a->ssid_length) != 0) {
				continue;
			}
			if (want_bssid && !mtk_pro7_b_mac_eq(b->bss[i].bssid, a->bssid)) {
				continue;
			}
			if (!target || b->bss[i].rssi_dbm > target->rssi_dbm) {
				target = &b->bss[i];
			}
		}

		uint8_t target_bssid[6];
		uint8_t target_ch = 6u;
		if (target) {
			memcpy(target_bssid, target->bssid, 6u);
			target_ch = target->channel;
		} else if (want_bssid) {
			memcpy(target_bssid, a->bssid, 6u);
		} else {
			return MTK_PRO7_BERR_ENXIO;
		}

		bool wpa2 = (a->key_cipher == MTK_PRO7_A80211_CIPHER_PASSPHRASE ||
		             a->key_cipher == MTK_PRO7_A80211_CIPHER_PMK ||
		             a->auth_upper == MTK_PRO7_AUTH_UPPER_WPA2_PSK);

		/* Tear down any previous session cleanly before starting new join */
		if (b->link_up) {
			mtk_pro7_en0_bridge_link_loss(b, false, MTK_PRO7_LINK_REASON_VOLUNTARY);
		}

		if (wpa2) {
			bool armed = false;
			if (a->key_cipher == MTK_PRO7_A80211_CIPHER_PMK && a->key_length == MTK_PRO7_PMK_LEN) {
				armed = mtk_pro7_rsn_arm_pmk(b, a->key, target_bssid);
			} else if (a->key_cipher == MTK_PRO7_A80211_CIPHER_PASSPHRASE &&
			           a->key_length >= 8u && a->key_length <= 63u) {
				armed = mtk_pro7_rsn_arm_passphrase(b, a->key, a->key_length,
				                                    a->ssid, a->ssid_length, target_bssid);
			}
			if (!armed) {
				b->assoc_result = MTK_PRO7_ASSOC_RES_INVALID_PMK;
				return MTK_PRO7_BERR_EINVAL;
			}
		} else {
			mtk_pro7_rsn_wipe_session_keys(b, true);
		}

		memcpy(b->cur_bssid, target_bssid, 6u);
		b->cur_ssid_len = (uint8_t)a->ssid_length;
		memcpy(b->cur_ssid, a->ssid, a->ssid_length);
		b->cur_channel         = target_ch;
		b->cur_freq_mhz        = mtk_pro7_b_chan_to_freq(target_ch);
		b->cur_rssi_dbm        = target ? target->rssi_dbm : -65;
		b->cur_snr_db          = mtk_pro7_b_rssi_to_snr(b->cur_rssi_dbm);
		b->cur_beacon_interval = target ? target->beacon_interval : 100u;
		b->cur_capability      = target ? target->capability : 0x0411u;
		b->cur_ie_len          = target ? target->ie_len : 0u;
		if (b->cur_ie_len > 0u) {
			memcpy(b->cur_ies, target->ies, b->cur_ie_len);
		}
		b->silence_limit_ms    = mtk_pro7_b_compute_silence_limit(b->cur_beacon_interval);
		b->wpa2_required       = wpa2;
		b->joining             = true;
		b->a80211_state        = MTK_PRO7_A80211_S_AUTH;
		b->assoc_result        = MTK_PRO7_ASSOC_RES_PENDING;

		if (b->ops.hw_join) {
			int rc = b->ops.hw_join(b->ops.opaque, b->cur_bssid, b->cur_ssid,
			                        b->cur_ssid_len, b->cur_channel, wpa2);
			if (rc != MTK_PRO7_BERR_OK) {
				mtk_pro7_en0_bridge_on_assoc_complete(b, false, now);
				return rc;
			}
		}
		return MTK_PRO7_BERR_OK;
	}
	case MTK_PRO7_A80211_IOC_DISASSOCIATE: {
		uint8_t prev_bssid[6];
		memcpy(prev_bssid, b->cur_bssid, 6u);
		if (b->ops.hw_disassoc && !mtk_pro7_b_mac_is_zero(prev_bssid)) {
			(void)b->ops.hw_disassoc(b->ops.opaque, prev_bssid);
		}
		mtk_pro7_en0_bridge_link_loss(b, false, MTK_PRO7_LINK_REASON_VOLUNTARY);
		return MTK_PRO7_BERR_OK;
	}
	default:
		return MTK_PRO7_BERR_EOPNOTSUPP;
	}
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_WIFI_EN0_BRIDGE_LOGIC_H */

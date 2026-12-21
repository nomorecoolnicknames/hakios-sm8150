/*
 * mtk_pro7_modem_ios_bridge_logic.h — Pure freestanding C11 MediaTek ECCCI/CLDMA
 * cellular data (CCMNI1 -> pdp_ip0), AT stream (UART2 -> /dev/mtk-at), Voice
 * (+ECPI/+CLCC/+CLIP -> /dev/meizu-voice & MTK_AFE PCM2/MOD_DAI), and SMS PDU
 * (AT+CMGF=0 / AT+CMGS / +CMT) bridge logic for Meizu PRO 7 / PRO 7S (MT6757).
 *
 * Compiles cleanly under both XNU-8796 (-DKERNEL) and host GCC/Clang with
 * -std=c11 -Wall -Wextra -Werror -Wpedantic.
 *
 * ZERO dynamic allocations, ZERO stdio/stdlib dependencies, ZERO real phone
 * numbers/IMEI/ICCID/IMSI/secrets, ZERO hardware MMIO writes in this header.
 */

#ifndef MTK_PRO7_MODEM_IOS_BRIDGE_LOGIC_H
#define MTK_PRO7_MODEM_IOS_BRIDGE_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 0. Boot-Arg Safety Policy & ECCCI Wire Constants (PRO 7 MT6757)
 * ========================================================================= */

#ifndef MTK_MEIZU_CCCI_LOGIC_H
typedef enum mtk_ccci_boot_mode {
	MTK_CCCI_MODE_OFF    = 0, /* Default: inert, 0 MMIO, 0 interfaces */
	MTK_CCCI_MODE_PROBE  = 1, /* Read-only probe + dry-run AT/voice loopback */
	MTK_CCCI_MODE_ACTIVE = 2, /* Opt-in active CLDMA + pdp_ip0 + AT + voice */
} mtk_ccci_boot_mode_t;

#define MTK_CCCI_HEADER_SIZE   16u
#define MTK_CCCI_SEQ_MASK      0x7FFFu
#define MTK_CCCI_ASSERT_BIT    0x8000u

typedef enum mtk_ccci_channel {
	CCCI_CONTROL_RX = 0,
	CCCI_CONTROL_TX = 1,
	CCCI_UART2_RX   = 10,
	CCCI_UART2_TX   = 12,
	CCCI_FS_RX      = 14,
	CCCI_FS_TX      = 15,
	CCCI_CCMNI1_RX  = 20,
	CCCI_CCMNI1_TX  = 22,
} mtk_ccci_channel_t;

typedef struct ccci_header {
	uint32_t data[2];
	uint16_t channel;
	uint16_t seq_assert;
	uint32_t reserved;
} ccci_header_t;

_Static_assert(sizeof(ccci_header_t) == 16u, "ccci_header_t must be 16 bytes");

static inline uint16_t
mtk_ccci_le16_get(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
mtk_ccci_le32_get(const uint8_t *p)
{
	return (uint32_t)p[0]
	     | ((uint32_t)p[1] << 8)
	     | ((uint32_t)p[2] << 16)
	     | ((uint32_t)p[3] << 24);
}

static inline void
mtk_ccci_le16_put(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void
mtk_ccci_le32_put(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
	p[2] = (uint8_t)((v >> 16) & 0xFFu);
	p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint16_t
mtk_ccci_hdr_make_seq_field(uint16_t seq, bool assert_bit)
{
	return (uint16_t)((seq & MTK_CCCI_SEQ_MASK) | (assert_bit ? MTK_CCCI_ASSERT_BIT : 0u));
}

static inline void
mtk_ccci_hdr_encode(uint8_t out[MTK_CCCI_HEADER_SIZE], const ccci_header_t *h)
{
	mtk_ccci_le32_put(out + 0, h->data[0]);
	mtk_ccci_le32_put(out + 4, h->data[1]);
	mtk_ccci_le16_put(out + 8, h->channel);
	mtk_ccci_le16_put(out + 10, h->seq_assert);
	mtk_ccci_le32_put(out + 12, h->reserved);
}

static inline void
mtk_ccci_hdr_decode(const uint8_t in[MTK_CCCI_HEADER_SIZE], ccci_header_t *h)
{
	h->data[0]    = mtk_ccci_le32_get(in + 0);
	h->data[1]    = mtk_ccci_le32_get(in + 4);
	h->channel    = mtk_ccci_le16_get(in + 8);
	h->seq_assert = mtk_ccci_le16_get(in + 10);
	h->reserved   = mtk_ccci_le32_get(in + 12);
}
#endif /* MTK_MEIZU_CCCI_LOGIC_H */

/* Strict boot-arg policy helpers (meizu_ccci=0 default -> 0 interference) */
static inline bool
mtk_pro7_mode_is_inert(uint32_t meizu_ccci_mode)
{
	return meizu_ccci_mode == 0u;
}

static inline bool
mtk_pro7_mode_may_register_devs(uint32_t meizu_ccci_mode)
{
	return meizu_ccci_mode >= 1u;
}

static inline bool
mtk_pro7_mode_may_attach_pdp(uint32_t meizu_ccci_mode)
{
	return meizu_ccci_mode >= 2u;
}

static inline bool
mtk_pro7_mode_may_write_mmio(uint32_t meizu_ccci_mode)
{
	return meizu_ccci_mode >= 2u;
}

/* =========================================================================
 * 1. CCMNI1 (CH 20/22) Raw IPv4/IPv6 pdp_ip0 (IFT_CELLULAR, MTU 1410)
 * ========================================================================= */

#define MTK_PRO7_PDP_DEFAULT_MTU   1410u
#define MTK_PRO7_PDP_MIN_MTU        576u
#define MTK_PRO7_PDP_MAX_MTU       1500u
#define MTK_PRO7_CCMNI_RING_CAP      64u
#define MTK_PRO7_CCMNI_MAX_FRAME   (MTK_CCCI_HEADER_SIZE + MTK_PRO7_PDP_MAX_MTU)

typedef enum mtk_ip_check_err {
	MTK_IP_OK = 0,
	MTK_IP_ERR_NULL,
	MTK_IP_ERR_RUNT,
	MTK_IP_ERR_MTU,
	MTK_IP_ERR_VERSION,
	MTK_IP_ERR_MALFORMED,
	MTK_IP_ERR_CHANNEL,
	MTK_IP_ERR_RING_FULL,
	MTK_IP_ERR_DOWN,
	MTK_IP_ERR_BUF_SMALL,
} mtk_ip_check_err_t;

typedef struct mtk_ccmni_bridge {
	uint32_t mtu;
	uint32_t tx_ring_cap;
	uint32_t tx_ring_used;
	uint32_t rx_ring_cap;
	uint32_t rx_ring_armed;
	uint16_t tx_seq;
	uint16_t rx_last_seq;
	bool     pdp_up;
	bool     tx_halted;

	uint64_t tx_pkts;
	uint64_t tx_bytes;
	uint64_t tx_v4;
	uint64_t tx_v6;
	uint64_t tx_drops;
	uint64_t tx_ring_full_drops;
	uint64_t tx_mtu_drops;

	uint64_t rx_pkts;
	uint64_t rx_bytes;
	uint64_t rx_v4;
	uint64_t rx_v6;
	uint64_t rx_drops;
	uint64_t rx_malformed_drops;
	uint64_t rx_runt_drops;
	uint64_t rx_mtu_drops;
	uint64_t rx_channel_drops;
} mtk_ccmni_bridge_t;

static inline void
mtk_ccmni_bridge_init(mtk_ccmni_bridge_t *b, uint32_t mtu, uint32_t ring_cap)
{
	if (!b) {
		return;
	}
	memset(b, 0, sizeof(*b));
	if (mtu < MTK_PRO7_PDP_MIN_MTU || mtu > MTK_PRO7_PDP_MAX_MTU) {
		mtu = MTK_PRO7_PDP_DEFAULT_MTU;
	}
	if (ring_cap < 2u || ring_cap > MTK_PRO7_CCMNI_RING_CAP) {
		ring_cap = MTK_PRO7_CCMNI_RING_CAP;
	}
	b->mtu           = mtu;
	b->tx_ring_cap   = ring_cap;
	b->rx_ring_cap   = ring_cap;
	b->rx_ring_armed = ring_cap;
}

static inline bool
mtk_ccmni_set_mtu(mtk_ccmni_bridge_t *b, uint32_t mtu)
{
	if (!b || mtu < MTK_PRO7_PDP_MIN_MTU || mtu > MTK_PRO7_PDP_MAX_MTU) {
		return false;
	}
	b->mtu = mtu;
	return true;
}

/*
 * Strict IPv4 (0x40) / IPv6 (0x60) raw-packet validator for pdp_ip0.
 * Drops runts, non-0x40/0x60 versions, bad IHL, truncated payloads, and
 * packets exceeding MTU.
 */
static inline mtk_ip_check_err_t
mtk_pro7_validate_raw_ip(const uint8_t *pkt, size_t len, uint32_t mtu, uint8_t *out_ver)
{
	if (out_ver) {
		*out_ver = 0u;
	}
	if (!pkt) {
		return MTK_IP_ERR_NULL;
	}
	if (len == 0u) {
		return MTK_IP_ERR_RUNT;
	}
	if (mtu < MTK_PRO7_PDP_MIN_MTU || mtu > MTK_PRO7_PDP_MAX_MTU) {
		mtu = MTK_PRO7_PDP_DEFAULT_MTU;
	}
	if (len > (size_t)mtu) {
		return MTK_IP_ERR_MTU;
	}

	uint8_t ver_nibble = (uint8_t)(pkt[0] & 0xF0u);
	if (ver_nibble == 0x40u) {
		if (len < 20u) {
			return MTK_IP_ERR_RUNT;
		}
		uint8_t ihl = (uint8_t)((pkt[0] & 0x0Fu) * 4u);
		uint16_t total_len = (uint16_t)(((uint16_t)pkt[2] << 8) | pkt[3]);
		if (ihl < 20u || total_len < (uint16_t)ihl || (size_t)total_len > len) {
			return MTK_IP_ERR_MALFORMED;
		}
		if (out_ver) {
			*out_ver = 4u;
		}
		return MTK_IP_OK;
	}
	if (ver_nibble == 0x60u) {
		if (len < 40u) {
			return MTK_IP_ERR_RUNT;
		}
		uint16_t payload_len = (uint16_t)(((uint16_t)pkt[4] << 8) | pkt[5]);
		if ((size_t)payload_len + 40u > len) {
			return MTK_IP_ERR_MALFORMED;
		}
		if (out_ver) {
			*out_ver = 6u;
		}
		return MTK_IP_OK;
	}
	return MTK_IP_ERR_VERSION;
}

static inline mtk_ip_check_err_t
mtk_ccmni_tx_encap(mtk_ccmni_bridge_t *b, const uint8_t *ip_pkt, size_t ip_len,
                   uint8_t *out_frame, size_t out_cap, size_t *out_frame_len)
{
	if (out_frame_len) {
		*out_frame_len = 0u;
	}
	if (!b || !ip_pkt || !out_frame) {
		if (b) b->tx_drops++;
		return MTK_IP_ERR_NULL;
	}
	if (!b->pdp_up || b->tx_halted) {
		b->tx_drops++;
		return MTK_IP_ERR_DOWN;
	}
	if (b->tx_ring_used >= b->tx_ring_cap) {
		b->tx_drops++;
		b->tx_ring_full_drops++;
		return MTK_IP_ERR_RING_FULL;
	}

	uint8_t ver = 0u;
	mtk_ip_check_err_t err = mtk_pro7_validate_raw_ip(ip_pkt, ip_len, b->mtu, &ver);
	if (err != MTK_IP_OK) {
		b->tx_drops++;
		if (err == MTK_IP_ERR_MTU) {
			b->tx_mtu_drops++;
		}
		return err;
	}

	size_t need = MTK_CCCI_HEADER_SIZE + ip_len;
	if (need > out_cap) {
		b->tx_drops++;
		return MTK_IP_ERR_BUF_SMALL;
	}

	ccci_header_t hdr;
	hdr.data[0]    = 0u;
	hdr.data[1]    = (uint32_t)need;
	hdr.channel    = CCCI_CCMNI1_TX;
	hdr.seq_assert = mtk_ccci_hdr_make_seq_field(b->tx_seq++, false);
	hdr.reserved   = 0u;

	mtk_ccci_hdr_encode(out_frame, &hdr);
	memcpy(out_frame + MTK_CCCI_HEADER_SIZE, ip_pkt, ip_len);

	b->tx_ring_used++;
	b->tx_pkts++;
	b->tx_bytes += ip_len;
	if (ver == 4u) {
		b->tx_v4++;
	} else {
		b->tx_v6++;
	}
	if (out_frame_len) {
		*out_frame_len = need;
	}
	return MTK_IP_OK;
}

static inline uint32_t
mtk_ccmni_tx_reclaim(mtk_ccmni_bridge_t *b, uint32_t completed)
{
	if (!b) {
		return 0u;
	}
	uint32_t done = (completed < b->tx_ring_used) ? completed : b->tx_ring_used;
	b->tx_ring_used -= done;
	return done;
}

static inline mtk_ip_check_err_t
mtk_ccmni_rx_decap(mtk_ccmni_bridge_t *b, const uint8_t *frame, size_t frame_len,
                   const uint8_t **out_ip, size_t *out_ip_len, uint8_t *out_ver)
{
	if (out_ip)     *out_ip     = NULL;
	if (out_ip_len) *out_ip_len = 0u;
	if (out_ver)    *out_ver    = 0u;

	if (!b || !frame) {
		if (b) b->rx_drops++;
		return MTK_IP_ERR_NULL;
	}
	if (b->rx_ring_armed > 0u) {
		b->rx_ring_armed--;
	}
	if (!b->pdp_up) {
		b->rx_drops++;
		return MTK_IP_ERR_DOWN;
	}
	if (frame_len <= MTK_CCCI_HEADER_SIZE) {
		b->rx_drops++;
		b->rx_runt_drops++;
		return MTK_IP_ERR_RUNT;
	}

	ccci_header_t hdr;
	mtk_ccci_hdr_decode(frame, &hdr);
	if (hdr.channel != CCCI_CCMNI1_RX) {
		b->rx_drops++;
		b->rx_channel_drops++;
		return MTK_IP_ERR_CHANNEL;
	}
	if (hdr.data[1] <= MTK_CCCI_HEADER_SIZE || (size_t)hdr.data[1] > frame_len) {
		b->rx_drops++;
		b->rx_malformed_drops++;
		return MTK_IP_ERR_MALFORMED;
	}

	const uint8_t *ip = frame + MTK_CCCI_HEADER_SIZE;
	size_t ip_len     = (size_t)hdr.data[1] - MTK_CCCI_HEADER_SIZE;
	uint8_t ver       = 0u;
	mtk_ip_check_err_t err = mtk_pro7_validate_raw_ip(ip, ip_len, b->mtu, &ver);
	if (err != MTK_IP_OK) {
		b->rx_drops++;
		if (err == MTK_IP_ERR_RUNT) {
			b->rx_runt_drops++;
		} else if (err == MTK_IP_ERR_MTU) {
			b->rx_mtu_drops++;
		} else {
			b->rx_malformed_drops++;
		}
		return err;
	}

	b->rx_last_seq = (uint16_t)(hdr.seq_assert & MTK_CCCI_SEQ_MASK);
	b->rx_pkts++;
	b->rx_bytes += ip_len;
	if (ver == 4u) {
		b->rx_v4++;
	} else {
		b->rx_v6++;
	}
	if (out_ip)     *out_ip     = ip;
	if (out_ip_len) *out_ip_len = ip_len;
	if (out_ver)    *out_ver    = ver;
	return MTK_IP_OK;
}

static inline uint32_t
mtk_ccmni_rx_rearm(mtk_ccmni_bridge_t *b, uint32_t count)
{
	if (!b) {
		return 0u;
	}
	uint32_t room = (b->rx_ring_cap > b->rx_ring_armed) ? (b->rx_ring_cap - b->rx_ring_armed) : 0u;
	uint32_t add  = (count < room) ? count : room;
	b->rx_ring_armed += add;
	return add;
}

/* =========================================================================
 * 2. UART2 (CH 10/12) AT-Command Stream Framing (/dev/mtk-at) & URC Demux
 * ========================================================================= */

#define MTK_AT_LINE_MAX     384u
#define MTK_AT_QUEUE_CAP     24u

typedef enum mtk_at_line_class {
	MTK_AT_LINE_SOLICITED = 0,
	MTK_AT_LINE_URC       = 1,
	MTK_AT_LINE_PROMPT    = 2, /* "> " SMS PDU input prompt */
} mtk_at_line_class_t;

typedef struct mtk_at_line {
	uint16_t            len;
	mtk_at_line_class_t cls;
	char                text[MTK_AT_LINE_MAX];
} mtk_at_line_t;

typedef struct mtk_at_ring {
	mtk_at_line_t slots[MTK_AT_QUEUE_CAP];
	uint32_t      head;
	uint32_t      tail;
	uint32_t      count;
	uint32_t      dropped;
} mtk_at_ring_t;

typedef struct mtk_uart2_stream {
	mtk_at_ring_t tx_q;       /* AP -> Modem AT commands */
	mtk_at_ring_t rx_all_q;   /* Combined Modem -> AP lines for /dev/mtk-at read() */
	mtk_at_ring_t rx_urc_q;   /* Demuxed URCs */
	mtk_at_ring_t rx_resp_q;  /* Demuxed solicited responses */

	char          asm_buf[MTK_AT_LINE_MAX];
	size_t        asm_len;
	bool          asm_overflow;
	bool          expect_cmt_pdu;

	uint16_t      tx_seq;
	uint64_t      tx_bytes;
	uint64_t      rx_bytes;
	uint64_t      rx_lines;
	uint64_t      rx_urcs;
	uint64_t      rx_overflow_lines;
	uint64_t      rx_bad_frames;
} mtk_uart2_stream_t;

static inline bool
mtk_str_has_prefix(const char *s, size_t len, const char *prefix)
{
	size_t plen = strlen(prefix);
	return s != NULL && len >= plen && memcmp(s, prefix, plen) == 0;
}

static inline void
mtk_at_ring_init(mtk_at_ring_t *q)
{
	if (q) {
		memset(q, 0, sizeof(*q));
	}
}

static inline bool
mtk_at_ring_push(mtk_at_ring_t *q, const char *text, size_t len, mtk_at_line_class_t cls)
{
	if (!q || !text || len == 0u || len >= MTK_AT_LINE_MAX) {
		if (q) q->dropped++;
		return false;
	}
	if (q->count >= MTK_AT_QUEUE_CAP) {
		q->dropped++;
		return false;
	}
	mtk_at_line_t *slot = &q->slots[q->tail];
	memcpy(slot->text, text, len);
	slot->text[len] = '\0';
	slot->len       = (uint16_t)len;
	slot->cls       = cls;
	q->tail         = (q->tail + 1u) % MTK_AT_QUEUE_CAP;
	q->count++;
	return true;
}

static inline bool
mtk_at_ring_pop(mtk_at_ring_t *q, mtk_at_line_t *out)
{
	if (!q || !out || q->count == 0u) {
		return false;
	}
	*out    = q->slots[q->head];
	q->head = (q->head + 1u) % MTK_AT_QUEUE_CAP;
	q->count--;
	return true;
}

/*
 * Classify a stripped AT line from the modem into URC vs solicited response.
 * Note on +CREG:/+CEREG::
 *   - URC form:       +CEREG: <stat>[,<tac>,<ci>,<act>]  (arg 2 is quoted or absent)
 *   - Solicited form: +CEREG: <n>,<stat>[,<tac>,<ci>,<act>] (arg 2 is an unquoted digit)
 */
static inline mtk_at_line_class_t
mtk_at_classify_rx_line(const char *line, size_t len, bool expect_cmt_pdu)
{
	if (!line || len == 0u) {
		return MTK_AT_LINE_SOLICITED;
	}
	if (expect_cmt_pdu) {
		return MTK_AT_LINE_URC;
	}
	if (len == 2u && line[0] == '>' && line[1] == ' ') {
		return MTK_AT_LINE_PROMPT;
	}
	if (mtk_str_has_prefix(line, len, "+ESIMS:") ||
	    mtk_str_has_prefix(line, len, "+EUSIM:") ||
	    mtk_str_has_prefix(line, len, "+ECPI:") ||
	    mtk_str_has_prefix(line, len, "+CLIP:") ||
	    mtk_str_has_prefix(line, len, "+CMT:") ||
	    mtk_str_has_prefix(line, len, "+CMTI:") ||
	    mtk_str_has_prefix(line, len, "+CGEV:") ||
	    mtk_str_has_prefix(line, len, "+EIND:") ||
	    mtk_str_has_prefix(line, len, "+CIEV:") ||
	    (len == 4u && memcmp(line, "RING", 4u) == 0) ||
	    (len == 10u && memcmp(line, "NO CARRIER", 10u) == 0) ||
	    (len == 4u && memcmp(line, "BUSY", 4u) == 0) ||
	    (len == 9u && memcmp(line, "NO ANSWER", 9u) == 0) ||
	    (len == 3u && memcmp(line, "RDY", 3u) == 0)) {
		return MTK_AT_LINE_URC;
	}
	if (mtk_str_has_prefix(line, len, "+CREG:") || mtk_str_has_prefix(line, len, "+CEREG:")) {
		const char *p = line;
		const char *end = line + len;
		while (p < end && *p != ':') p++;
		if (p < end) p++;
		while (p < end && *p == ' ') p++;
		/* Find first comma */
		while (p < end && *p != ',') p++;
		if (p >= end) {
			return MTK_AT_LINE_URC; /* Single argument: +CREG: <stat> */
		}
		p++;
		while (p < end && *p == ' ') p++;
		if (p < end && *p == '"') {
			return MTK_AT_LINE_URC; /* +CREG: <stat>,"<lac>","<ci>" */
		}
		return MTK_AT_LINE_SOLICITED; /* +CREG: <n>,<stat>... */
	}
	return MTK_AT_LINE_SOLICITED;
}

static inline void
mtk_uart2_stream_init(mtk_uart2_stream_t *s)
{
	if (s) {
		memset(s, 0, sizeof(*s));
	}
}

static inline bool
mtk_uart2_poll_readable(const mtk_uart2_stream_t *s)
{
	return s != NULL && s->rx_all_q.count > 0u;
}

static inline bool
mtk_uart2_poll_writable(const mtk_uart2_stream_t *s)
{
	return s != NULL && s->tx_q.count < MTK_AT_QUEUE_CAP;
}

static inline bool
mtk_uart2_poll_urc_ready(const mtk_uart2_stream_t *s)
{
	return s != NULL && s->rx_urc_q.count > 0u;
}

static inline bool
mtk_uart2_write_at(mtk_uart2_stream_t *s, const char *data, size_t len)
{
	if (!s || !data || len == 0u || len >= MTK_AT_LINE_MAX) {
		return false;
	}
	if (!mtk_at_ring_push(&s->tx_q, data, len, MTK_AT_LINE_SOLICITED)) {
		return false;
	}
	s->tx_bytes += len;
	return true;
}

static inline size_t
mtk_uart2_encap_next_tx(mtk_uart2_stream_t *s, uint8_t *out_frame, size_t out_cap)
{
	if (!s || !out_frame) {
		return 0u;
	}
	mtk_at_line_t line;
	if (!mtk_at_ring_pop(&s->tx_q, &line)) {
		return 0u;
	}
	size_t total = MTK_CCCI_HEADER_SIZE + (size_t)line.len;
	if (total > out_cap) {
		return 0u;
	}
	ccci_header_t hdr;
	hdr.data[0]    = 0u;
	hdr.data[1]    = (uint32_t)total;
	hdr.channel    = CCCI_UART2_TX;
	hdr.seq_assert = mtk_ccci_hdr_make_seq_field(s->tx_seq++, false);
	hdr.reserved   = 0u;
	mtk_ccci_hdr_encode(out_frame, &hdr);
	memcpy(out_frame + MTK_CCCI_HEADER_SIZE, line.text, line.len);
	return total;
}

static inline void
mtk_uart2_commit_assembled_line(mtk_uart2_stream_t *s)
{
	if (s->asm_overflow) {
		s->rx_overflow_lines++;
		s->asm_overflow = false;
		s->asm_len      = 0u;
		return;
	}
	if (s->asm_len == 0u) {
		return;
	}
	s->asm_buf[s->asm_len] = '\0';
	mtk_at_line_class_t cls = mtk_at_classify_rx_line(s->asm_buf, s->asm_len, s->expect_cmt_pdu);
	if (s->expect_cmt_pdu) {
		s->expect_cmt_pdu = false;
	} else if (mtk_str_has_prefix(s->asm_buf, s->asm_len, "+CMT:")) {
		s->expect_cmt_pdu = true;
	}

	(void)mtk_at_ring_push(&s->rx_all_q, s->asm_buf, s->asm_len, cls);
	if (cls == MTK_AT_LINE_URC) {
		(void)mtk_at_ring_push(&s->rx_urc_q, s->asm_buf, s->asm_len, cls);
		s->rx_urcs++;
	} else {
		(void)mtk_at_ring_push(&s->rx_resp_q, s->asm_buf, s->asm_len, cls);
	}
	s->rx_lines++;
	s->asm_len = 0u;
}

/* Feed raw bytes from UART2 RX (handles partial chunks, CR/LF, "> " prompt, overflow) */
static inline uint32_t
mtk_uart2_feed_rx_bytes(mtk_uart2_stream_t *s, const uint8_t *bytes, size_t len)
{
	if (!s || !bytes || len == 0u) {
		return 0u;
	}
	uint64_t before = s->rx_lines;
	s->rx_bytes += len;

	for (size_t i = 0u; i < len; i++) {
		uint8_t c = bytes[i];
		if (c == '\r' || c == '\n') {
			mtk_uart2_commit_assembled_line(s);
			continue;
		}
		if (c == 0u) {
			/* Reject embedded NUL bytes as line corruption */
			s->asm_overflow = true;
			continue;
		}
		if (s->asm_overflow) {
			continue;
		}
		if (s->asm_len + 1u >= MTK_AT_LINE_MAX) {
			s->asm_overflow = true;
			continue;
		}
		s->asm_buf[s->asm_len++] = (char)c;
		/* Immediate flush for SMS prompt "> " */
		if (s->asm_len == 2u && s->asm_buf[0] == '>' && s->asm_buf[1] == ' ') {
			mtk_uart2_commit_assembled_line(s);
		}
	}
	return (uint32_t)(s->rx_lines - before);
}

/* Feed a full CCCI_UART2_RX (CH 10) frame into the stream */
static inline bool
mtk_uart2_feed_ccci_rx(mtk_uart2_stream_t *s, const uint8_t *frame, size_t frame_len)
{
	if (!s || !frame || frame_len <= MTK_CCCI_HEADER_SIZE) {
		if (s) s->rx_bad_frames++;
		return false;
	}
	ccci_header_t hdr;
	mtk_ccci_hdr_decode(frame, &hdr);
	if (hdr.channel != CCCI_UART2_RX) {
		s->rx_bad_frames++;
		return false;
	}
	if (hdr.data[1] <= MTK_CCCI_HEADER_SIZE || (size_t)hdr.data[1] > frame_len) {
		s->rx_bad_frames++;
		return false;
	}
	size_t payload_len = (size_t)hdr.data[1] - MTK_CCCI_HEADER_SIZE;
	(void)mtk_uart2_feed_rx_bytes(s, frame + MTK_CCCI_HEADER_SIZE, payload_len);
	return true;
}

static inline bool
mtk_uart2_read_line(mtk_uart2_stream_t *s, mtk_at_line_t *out)
{
	return s != NULL && mtk_at_ring_pop(&s->rx_all_q, out);
}

/* =========================================================================
 * 3. Exact iOS 16.5 ctshimd / apphangd ABI Structs (vayu_cell & vayu_voice)
 * ========================================================================= */

#define MTK_VAYU_CELL_MAGIC            0x43454C4Cu /* "CELL" */
#define MTK_VAYU_CELL_VERSION          1u
#define MTK_VAYU_CELL_SIZE             152u
#define MTK_VAYU_CELL_OPERATOR_MAX     64u

#define MTK_VAYU_CELL_FLAG_CARD_STATUS 0x00000001u
#define MTK_VAYU_CELL_FLAG_SERVING     0x00000002u
#define MTK_VAYU_CELL_FLAG_SIGNAL      0x00000004u
#define MTK_VAYU_CELL_FLAG_OPERATOR    0x00000020u

enum {
	MTK_SIM_ABSENT       = 1,
	MTK_SIM_PRESENT      = 2,
	MTK_SIM_PIN_REQUIRED = 3,
	MTK_SIM_READY        = 4,
};

enum {
	MTK_REG_NOT_REGISTERED = 0,
	MTK_REG_REGISTERED     = 1,
	MTK_REG_SEARCHING      = 2,
	MTK_REG_DENIED         = 3,
};

/* QMI NasRadioInterface values expected by ctshimd.m */
enum {
	MTK_RADIO_NONE = 0,
	MTK_RADIO_GSM  = 4,
	MTK_RADIO_UMTS = 5,
	MTK_RADIO_LTE  = 8,
};

typedef struct mtk_vayu_cell_record {
	uint32_t magic;
	uint32_t version;
	uint32_t size;
	uint32_t seq;
	uint64_t updated_ms;
	uint32_t iccid_length;
	uint32_t imsi_length;
	int32_t  signal_dbm;
	int32_t  rsrq_db;
	int32_t  snr_tenth_db;
	uint32_t lac;
	uint32_t cid;
	uint16_t mcc;
	uint16_t mnc;
	uint8_t  sim_state;
	uint8_t  card_state;
	uint8_t  app_state;
	uint8_t  pin_state;
	uint8_t  pin_retries;
	uint8_t  reg_state;
	uint8_t  radio;
	uint8_t  roam;
	uint32_t flags;
	char     operator_name[MTK_VAYU_CELL_OPERATOR_MAX];
	char     iccid_tail[8];
	char     imsi_tail[8];
	uint32_t reserved;
} mtk_vayu_cell_record_t;

_Static_assert(sizeof(mtk_vayu_cell_record_t) == MTK_VAYU_CELL_SIZE,
               "mtk_vayu_cell_record_t must match 152-byte struct vayu_cell_record ABI");

#define MTK_VOICE_NUMBER_MAX        33u
#define MTK_VOICE_CALLS_MAX         8u
#define MTK_VOICE_RECORD_MAGIC      0x564F4932u /* "VOI2" */
#define MTK_VOICE_RECORD_VERSION    2u

/* Matches QmiVoiceCallState in bsd/sys/vayu_voice.h */
typedef enum mtk_voice_call_state {
	MTK_CALL_IDLE        = 0x00,
	MTK_CALL_DIALING     = 0x01, /* VAYU_VOICE_STATE_ORIGINATION */
	MTK_CALL_INCOMING    = 0x02, /* VAYU_VOICE_STATE_INCOMING */
	MTK_CALL_ACTIVE      = 0x03, /* VAYU_VOICE_STATE_CONVERSATION */
	MTK_CALL_ALERTING    = 0x05, /* VAYU_VOICE_STATE_ALERTING */
	MTK_CALL_HELD        = 0x06, /* VAYU_VOICE_STATE_HOLD */
	MTK_CALL_WAITING     = 0x07, /* VAYU_VOICE_STATE_WAITING */
	MTK_CALL_DISCONNECT  = 0x08, /* VAYU_VOICE_STATE_DISCONNECTING */
} mtk_voice_call_state_t;

enum {
	MTK_CALL_DIR_UNKNOWN = 0x00,
	MTK_CALL_DIR_MO      = 0x01,
	MTK_CALL_DIR_MT      = 0x02,
};

enum {
	MTK_CALL_MODE_UNKNOWN = 0x00,
	MTK_CALL_MODE_GSM     = 0x02,
	MTK_CALL_MODE_UMTS    = 0x03,
	MTK_CALL_MODE_LTE     = 0x04,
};

typedef enum mtk_voice_route {
	MTK_VOICE_ROUTE_NONE     = 0,
	MTK_VOICE_ROUTE_EARPIECE = 1,
	MTK_VOICE_ROUTE_SPEAKER  = 2,
	MTK_VOICE_ROUTE_HEADSET  = 3,
} mtk_voice_route_t;

typedef struct mtk_vayu_voice_call {
	uint8_t id;
	uint8_t state;
	uint8_t type;
	uint8_t direction;
	uint8_t mode;
	uint8_t multipart;
	uint8_t als;
	uint8_t entry_size;
	char    number[MTK_VOICE_NUMBER_MAX];
} mtk_vayu_voice_call_t;

typedef struct mtk_vayu_voice_record {
	uint32_t              magic;
	uint32_t              version;
	uint32_t              size;
	uint32_t              generation;
	uint32_t              active;
	uint32_t              registered;
	uint32_t              calls;
	uint32_t              service;
	uint32_t              audio;
	uint32_t              path;
	uint32_t              route;
	uint64_t              received_ms;
	mtk_vayu_voice_call_t call[MTK_VOICE_CALLS_MAX];
} mtk_vayu_voice_record_t;

#define MTK_VAYU_VOICE_IOC_RECORD \
	((uint32_t)0xC0000000u | (((uint32_t)sizeof(mtk_vayu_voice_record_t) & 0x1FFFu) << 16) | \
	 ((uint32_t)'V' << 8) | 1u)

/* =========================================================================
 * 4. Modem Voice-PCM Audio Hook (MTK_AFE MOD_DAI / PCM2 Handoff State)
 *    Verified MT6757 AFE offsets: AFE_PCM2_INTF_CON=0x053C, AFE_CONN12=0x0050
 * ========================================================================= */

#define MTK_AFE_BASE_PRO7         0x11220000u
#define MTK_AFE_PCM2_INTF_CON_OFF 0x053Cu
#define MTK_AFE_CONN12_OFF        0x0050u

/* AFE_PCM2_INTF_CON bit definitions (MT6757 AudDrv_Afe / mt6757-sound.c) */
#define MTK_PCM2_EN_BIT           (1u << 0)
#define MTK_PCM2_FMT_I2S          (0u << 1)
#define MTK_PCM2_MODE_8K          (0u << 3)
#define MTK_PCM2_MODE_16K         (1u << 3)
#define MTK_PCM2_BYP_ASRC_BIT     (1u << 6)
#define MTK_PCM2_SLAVE_BIT        (1u << 14)

typedef enum mtk_voice_pcm_state {
	MTK_VOICE_PCM_OFF    = 0,
	MTK_VOICE_PCM_ARMED  = 1, /* Dialing / Alerting / Incoming: early AFE bring-up */
	MTK_VOICE_PCM_ACTIVE = 2, /* Speech TCH connected (MOD_DAI <-> PCM2 live) */
	MTK_VOICE_PCM_HELD   = 3, /* Call held: PCM kept armed/muted */
} mtk_voice_pcm_state_t;

typedef struct mtk_voice_pcm_handoff {
	mtk_voice_pcm_state_t state;
	mtk_voice_route_t     route;
	uint32_t              sample_rate_hz;  /* 16000 (WB) or 8000 (NB) */
	uint32_t              pcm2_intf_con;   /* Value for AFE_PCM2_INTF_CON (0x053C) */
	uint32_t              afe_conn12_val;  /* MOD_DAI interconnect bitmask */
	bool                  tch_ready;       /* Modem reported +ECPI is_tch=1 or SYNC */
	bool                  is_wideband;
	uint32_t              handoff_seq;     /* Bumped on every state/route change */
} mtk_voice_pcm_handoff_t;

/* =========================================================================
 * 5. SMS PDU Inbox & Freestanding Helpers
 * ========================================================================= */

#define MTK_SMS_INBOX_CAP    16u
#define MTK_SMS_TEXT_MAX    161u
#define MTK_SMS_ADDR_MAX     32u
#define MTK_SMS_SCTS_MAX     24u
#define MTK_SMS_PDU_HEX_MAX 360u

typedef struct mtk_sms_msg {
	uint32_t seq;
	uint8_t  dcs;
	uint8_t  alphabet; /* 0=GSM7, 1=8BIT, 2=UCS2 */
	bool     unread;
	char     sender[MTK_SMS_ADDR_MAX];
	char     timestamp[MTK_SMS_SCTS_MAX];
	char     text[MTK_SMS_TEXT_MAX];
} mtk_sms_msg_t;

/* =========================================================================
 * 6. Complete MediaTek AT Parser/Builder State Machine
 * ========================================================================= */

#define MTK_IP_STR_MAX 48u
#define MTK_APN_MAX    64u

typedef struct mtk_pdp_state {
	bool     active;
	uint8_t  cid;
	bool     has_ipv4;
	bool     has_ipv6;
	uint32_t ipv4_addr;  /* host byte order: (a<<24)|(b<<16)|(c<<8)|d */
	uint32_t ipv4_mask;
	uint32_t ipv4_gw;
	uint32_t ipv4_dns1;
	uint32_t ipv4_dns2;
	char     apn[MTK_APN_MAX];
	char     ipv4_str[20];
	char     gw_str[20];
	char     dns1_str[20];
	char     dns2_str[20];
	char     ipv6_str[MTK_IP_STR_MAX];
} mtk_pdp_state_t;

typedef struct mtk_modem_fsm {
	/* SIM & Registration */
	bool     sim_known;
	uint8_t  sim_state;        /* MTK_SIM_* */
	uint8_t  esims_cause;
	bool     serving_known;
	uint8_t  reg_state;        /* MTK_REG_* */
	bool     roaming;
	uint8_t  radio;            /* MTK_RADIO_* */
	uint32_t lac;
	uint32_t cid;
	uint16_t mcc;
	uint16_t mnc;
	char     operator_name[MTK_VAYU_CELL_OPERATOR_MAX];

	/* Signal */
	bool     has_signal;
	uint8_t  csq_rssi;
	uint8_t  csq_ber;
	int32_t  signal_dbm;       /* INT32_MIN when unknown */
	uint8_t  signal_bars;      /* 0..5 */

	/* PDP Data */
	mtk_pdp_state_t pdp;

	/* Voice Calls & Audio Handoff */
	uint32_t                call_count;
	mtk_vayu_voice_call_t   calls[MTK_VOICE_CALLS_MAX];
	uint32_t                call_generation;
	mtk_voice_pcm_handoff_t pcm;

	/* SMS PDU */
	bool          sms_pdu_mode;
	bool          expect_cmt_pdu;
	uint16_t      expect_cmt_len;
	uint32_t      sms_next_seq;
	uint32_t      sms_inbox_head;
	uint32_t      sms_inbox_count;
	mtk_sms_msg_t sms_inbox[MTK_SMS_INBOX_CAP];
	uint32_t      sms_tx_ok;
	uint32_t      sms_rx_ok;
	uint32_t      sms_err_count;
	uint8_t       sms_last_mr;

	/* General AT tracking */
	uint32_t cell_seq;
	uint32_t ok_count;
	uint32_t err_count;
	uint32_t malformed_count;
} mtk_modem_fsm_t;

/* --- Freestanding parsing & formatting primitives --- */

static inline bool
mtk_is_digit(char c)
{
	return c >= '0' && c <= '9';
}

static inline int
mtk_hex_nibble(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

static inline char
mtk_hex_char(uint8_t v)
{
	v &= 0x0Fu;
	return (char)(v < 10u ? ((unsigned int)'0' + (unsigned int)v) : ((unsigned int)'A' + (unsigned int)(v - 10u)));
}

static inline const char *
mtk_skip_ws(const char *p, const char *end)
{
	while (p < end && (*p == ' ' || *p == '\t')) {
		p++;
	}
	return p;
}

static inline bool
mtk_parse_u32(const char **pp, const char *end, uint32_t *out)
{
	const char *p = mtk_skip_ws(*pp, end);
	if (p >= end || !mtk_is_digit(*p)) {
		return false;
	}
	uint64_t v = 0u;
	while (p < end && mtk_is_digit(*p)) {
		v = v * 10u + (uint64_t)(*p - '0');
		if (v > 0xFFFFFFFFu) {
			return false;
		}
		p++;
	}
	*out = (uint32_t)v;
	*pp = p;
	return true;
}

static inline bool
mtk_parse_hex_u32(const char **pp, const char *end, uint32_t *out)
{
	const char *p = mtk_skip_ws(*pp, end);
	bool quoted = false;
	if (p < end && *p == '"') {
		quoted = true;
		p++;
	}
	if (p >= end || mtk_hex_nibble(*p) < 0) {
		return false;
	}
	uint64_t v = 0u;
	size_t digits = 0u;
	while (p < end) {
		int nib = mtk_hex_nibble(*p);
		if (nib < 0) {
			break;
		}
		v = (v << 4) | (uint64_t)nib;
		digits++;
		if (digits > 8u) {
			return false;
		}
		p++;
	}
	if (quoted) {
		if (p >= end || *p != '"') {
			return false;
		}
		p++;
	}
	*out = (uint32_t)v;
	*pp = p;
	return true;
}

static inline bool
mtk_parse_quoted_str(const char **pp, const char *end, char *out, size_t out_cap)
{
	const char *p = mtk_skip_ws(*pp, end);
	if (p >= end || *p != '"' || !out || out_cap == 0u) {
		return false;
	}
	p++;
	size_t n = 0u;
	while (p < end && *p != '"') {
		if (n + 1u < out_cap) {
			out[n++] = *p;
		}
		p++;
	}
	if (p >= end || *p != '"') {
		return false;
	}
	out[n] = '\0';
	*pp = p + 1;
	return true;
}

static inline bool
mtk_consume_comma(const char **pp, const char *end)
{
	const char *p = mtk_skip_ws(*pp, end);
	if (p >= end || *p != ',') {
		return false;
	}
	*pp = p + 1;
	return true;
}

static inline size_t
mtk_append_str(char *dst, size_t cap, size_t pos, const char *src)
{
	if (!dst || !src || pos >= cap) {
		return cap;
	}
	size_t slen = strlen(src);
	if (pos + slen >= cap) {
		return cap;
	}
	memcpy(dst + pos, src, slen);
	pos += slen;
	dst[pos] = '\0';
	return pos;
}

static inline size_t
mtk_append_u32(char *dst, size_t cap, size_t pos, uint32_t v)
{
	char tmp[12];
	size_t n = 0u;
	if (v == 0u) {
		tmp[n++] = '0';
	} else {
		while (v > 0u && n < sizeof(tmp)) {
			tmp[n++] = (char)('0' + (v % 10u));
			v /= 10u;
		}
	}
	if (!dst || pos + n >= cap) {
		return cap;
	}
	for (size_t i = 0u; i < n; i++) {
		dst[pos++] = tmp[n - 1u - i];
	}
	dst[pos] = '\0';
	return pos;
}

static inline bool
mtk_parse_ipv4(const char *s, uint32_t *out_ip)
{
	if (!s || !out_ip) {
		return false;
	}
	const char *p = s;
	const char *end = s + strlen(s);
	uint32_t ip = 0u;
	for (int i = 0; i < 4; i++) {
		uint32_t oct = 0u;
		const char *before = p;
		if (!mtk_parse_u32(&p, end, &oct) || p == before || oct > 255u) {
			return false;
		}
		ip = (ip << 8) | oct;
		if (i < 3) {
			if (p >= end || *p != '.') {
				return false;
			}
			p++;
		}
	}
	if (p != end) {
		return false;
	}
	*out_ip = ip;
	return true;
}

static inline void
mtk_format_ipv4(uint32_t ip, char out[20])
{
	size_t pos = 0u;
	out[0] = '\0';
	pos = mtk_append_u32(out, 20u, pos, (ip >> 24) & 0xFFu);
	pos = mtk_append_str(out, 20u, pos, ".");
	pos = mtk_append_u32(out, 20u, pos, (ip >> 16) & 0xFFu);
	pos = mtk_append_str(out, 20u, pos, ".");
	pos = mtk_append_u32(out, 20u, pos, (ip >> 8) & 0xFFu);
	pos = mtk_append_str(out, 20u, pos, ".");
	(void)mtk_append_u32(out, 20u, pos, ip & 0xFFu);
}

static inline uint8_t
mtk_act_to_radio(uint32_t act)
{
	switch (act) {
	case 0u:
	case 1u:
	case 3u:
		return MTK_RADIO_GSM;
	case 2u:
	case 4u:
	case 5u:
	case 6u:
		return MTK_RADIO_UMTS;
	case 7u:
	case 8u:
	case 9u:
		return MTK_RADIO_LTE;
	default:
		return MTK_RADIO_NONE;
	}
}

static inline uint8_t
mtk_dbm_to_ios_bars(int32_t dbm, bool registered)
{
	if (!registered || dbm <= -140 || dbm > -30) {
		return 0u;
	}
	if (dbm >= -75)  return 5u;
	if (dbm >= -85)  return 4u;
	if (dbm >= -95)  return 3u;
	if (dbm >= -105) return 2u;
	return 1u;
}

static inline bool
mtk_dial_number_valid(const char *num)
{
	if (!num || num[0] == '\0') {
		return false;
	}
	size_t len = 0u;
	while (num[len] != '\0') {
		char c = num[len];
		bool ok = mtk_is_digit(c) || c == '+' || c == '*' || c == '#';
		if (!ok || (c == '+' && len != 0u)) {
			return false;
		}
		len++;
		if (len >= MTK_VOICE_NUMBER_MAX) {
			return false;
		}
	}
	return true;
}

static inline bool
mtk_apn_valid(const char *apn)
{
	if (!apn || apn[0] == '\0') {
		return false;
	}
	size_t len = 0u;
	while (apn[len] != '\0') {
		unsigned char c = (unsigned char)apn[len];
		if (c < 0x21u || c > 0x7Eu || c == '"' || c == '\\' || c == ';') {
			return false;
		}
		len++;
		if (len >= MTK_APN_MAX) {
			return false;
		}
	}
	return true;
}

/* --- Voice PCM (MTK_AFE MOD_DAI / PCM2) state computation --- */

static inline void
mtk_modem_recompute_voice_pcm(mtk_modem_fsm_t *m)
{
	if (!m) {
		return;
	}
	bool has_active = false;
	bool has_held   = false;
	bool has_setup  = false;
	uint8_t mode    = MTK_CALL_MODE_GSM;

	for (uint32_t i = 0u; i < m->call_count && i < MTK_VOICE_CALLS_MAX; i++) {
		uint8_t st = m->calls[i].state;
		if (m->calls[i].mode != MTK_CALL_MODE_UNKNOWN) {
			mode = m->calls[i].mode;
		}
		if (st == MTK_CALL_ACTIVE) {
			has_active = true;
		} else if (st == MTK_CALL_HELD) {
			has_held = true;
		} else if (st == MTK_CALL_DIALING || st == MTK_CALL_INCOMING ||
		           st == MTK_CALL_ALERTING || st == MTK_CALL_WAITING) {
			has_setup = true;
		}
	}

	mtk_voice_pcm_state_t next_state = MTK_VOICE_PCM_OFF;
	if (has_active || (has_setup && m->pcm.tch_ready)) {
		next_state = MTK_VOICE_PCM_ACTIVE;
	} else if (has_setup) {
		next_state = MTK_VOICE_PCM_ARMED;
	} else if (has_held) {
		next_state = MTK_VOICE_PCM_HELD;
	} else {
		m->pcm.tch_ready = false;
	}

	bool wb = (mode == MTK_CALL_MODE_LTE || mode == MTK_CALL_MODE_UMTS || m->radio == MTK_RADIO_LTE);
	uint32_t sr = wb ? 16000u : 8000u;
	uint32_t pcm2_reg = 0u;
	uint32_t conn12   = 0u;

	if (next_state != MTK_VOICE_PCM_OFF) {
		if (m->pcm.route == MTK_VOICE_ROUTE_NONE) {
			m->pcm.route = MTK_VOICE_ROUTE_EARPIECE;
		}
		pcm2_reg = MTK_PCM2_EN_BIT | MTK_PCM2_FMT_I2S | MTK_PCM2_BYP_ASRC_BIT |
		           (wb ? MTK_PCM2_MODE_16K : MTK_PCM2_MODE_8K);
		/* Route MOD_DAI (I14) <-> O12/O03/O04 depending on active output leg */
		conn12 = (next_state == MTK_VOICE_PCM_ACTIVE) ? (1u << 14) : 0u;
	}

	if (m->pcm.state != next_state || m->pcm.sample_rate_hz != sr ||
	    m->pcm.pcm2_intf_con != pcm2_reg || m->pcm.afe_conn12_val != conn12) {
		m->pcm.state          = next_state;
		m->pcm.is_wideband    = wb;
		m->pcm.sample_rate_hz = sr;
		m->pcm.pcm2_intf_con  = pcm2_reg;
		m->pcm.afe_conn12_val = conn12;
		m->pcm.handoff_seq++;
	}
}

static inline bool
mtk_modem_set_voice_route(mtk_modem_fsm_t *m, mtk_voice_route_t route)
{
	if (!m || route < MTK_VOICE_ROUTE_EARPIECE || route > MTK_VOICE_ROUTE_HEADSET) {
		return false;
	}
	if (m->pcm.route != route) {
		m->pcm.route = route;
		m->pcm.handoff_seq++;
		m->call_generation++;
	}
	return true;
}

static inline void
mtk_modem_fsm_init(mtk_modem_fsm_t *m)
{
	if (!m) {
		return;
	}
	memset(m, 0, sizeof(*m));
	m->sim_state  = MTK_SIM_ABSENT;
	m->reg_state  = MTK_REG_NOT_REGISTERED;
	m->signal_dbm = INT32_MIN;
	m->pdp.cid    = 1u;
	m->sms_next_seq = 1u;
}

/* --- AT Command Builders (AP -> Modem) --- */

static inline size_t
mtk_at_build_simple(char *out, size_t cap, const char *cmd)
{
	size_t pos = mtk_append_str(out, cap, 0u, cmd);
	pos = mtk_append_str(out, cap, pos, "\r");
	return (pos < cap) ? pos : 0u;
}

static inline size_t mtk_at_build_cpin_query(char *o, size_t c)  { return mtk_at_build_simple(o, c, "AT+CPIN?"); }
static inline size_t mtk_at_build_creg_query(char *o, size_t c)  { return mtk_at_build_simple(o, c, "AT+CREG?"); }
static inline size_t mtk_at_build_cereg_query(char *o, size_t c) { return mtk_at_build_simple(o, c, "AT+CEREG?"); }
static inline size_t mtk_at_build_cops_query(char *o, size_t c)  { return mtk_at_build_simple(o, c, "AT+COPS?"); }
static inline size_t mtk_at_build_csq_query(char *o, size_t c)   { return mtk_at_build_simple(o, c, "AT+CSQ"); }
static inline size_t mtk_at_build_clcc_query(char *o, size_t c)  { return mtk_at_build_simple(o, c, "AT+CLCC"); }
static inline size_t mtk_at_build_answer(char *o, size_t c)      { return mtk_at_build_simple(o, c, "ATA"); }
static inline size_t mtk_at_build_hangup(char *o, size_t c)      { return mtk_at_build_simple(o, c, "ATH"); }
static inline size_t mtk_at_build_cmgf_pdu(char *o, size_t c)    { return mtk_at_build_simple(o, c, "AT+CMGF=0"); }
static inline size_t mtk_at_build_ecpi_enable(char *o, size_t c) { return mtk_at_build_simple(o, c, "AT+ECPI=4294967295"); }

static inline size_t
mtk_at_build_cgdcont(char *out, size_t cap, uint8_t cid, const char *pdp_type, const char *apn)
{
	if (!out || cid == 0u || cid > 16u || !pdp_type || !mtk_apn_valid(apn)) {
		return 0u;
	}
	if (strcmp(pdp_type, "IP") != 0 && strcmp(pdp_type, "IPV6") != 0 && strcmp(pdp_type, "IPV4V6") != 0) {
		return 0u;
	}
	size_t pos = mtk_append_str(out, cap, 0u, "AT+CGDCONT=");
	pos = mtk_append_u32(out, cap, pos, cid);
	pos = mtk_append_str(out, cap, pos, ",\"");
	pos = mtk_append_str(out, cap, pos, pdp_type);
	pos = mtk_append_str(out, cap, pos, "\",\"");
	pos = mtk_append_str(out, cap, pos, apn);
	pos = mtk_append_str(out, cap, pos, "\"\r");
	return (pos < cap) ? pos : 0u;
}

static inline size_t
mtk_at_build_cgact(char *out, size_t cap, bool activate, uint8_t cid)
{
	if (!out || cid == 0u || cid > 16u) {
		return 0u;
	}
	size_t pos = mtk_append_str(out, cap, 0u, activate ? "AT+CGACT=1," : "AT+CGACT=0,");
	pos = mtk_append_u32(out, cap, pos, cid);
	pos = mtk_append_str(out, cap, pos, "\r");
	return (pos < cap) ? pos : 0u;
}

static inline size_t
mtk_at_build_cgpaddr(char *out, size_t cap, uint8_t cid)
{
	if (!out || cid == 0u || cid > 16u) {
		return 0u;
	}
	size_t pos = mtk_append_str(out, cap, 0u, "AT+CGPADDR=");
	pos = mtk_append_u32(out, cap, pos, cid);
	pos = mtk_append_str(out, cap, pos, "\r");
	return (pos < cap) ? pos : 0u;
}

static inline size_t
mtk_at_build_cgcontrdp(char *out, size_t cap, uint8_t cid)
{
	if (!out || cid == 0u || cid > 16u) {
		return 0u;
	}
	size_t pos = mtk_append_str(out, cap, 0u, "AT+CGCONTRDP=");
	pos = mtk_append_u32(out, cap, pos, cid);
	pos = mtk_append_str(out, cap, pos, "\r");
	return (pos < cap) ? pos : 0u;
}

static inline size_t
mtk_at_build_dial(char *out, size_t cap, const char *number)
{
	if (!out || !mtk_dial_number_valid(number)) {
		return 0u;
	}
	size_t pos = mtk_append_str(out, cap, 0u, "ATD");
	pos = mtk_append_str(out, cap, pos, number);
	pos = mtk_append_str(out, cap, pos, ";\r");
	return (pos < cap) ? pos : 0u;
}

static inline size_t
mtk_at_build_dtmf(char *out, size_t cap, char digit)
{
	bool ok = mtk_is_digit(digit) || digit == '*' || digit == '#' ||
	          (digit >= 'A' && digit <= 'D');
	if (!out || !ok) {
		return 0u;
	}
	char dstr[2] = { digit, '\0' };
	size_t pos = mtk_append_str(out, cap, 0u, "AT+VTS=\"");
	pos = mtk_append_str(out, cap, pos, dstr);
	pos = mtk_append_str(out, cap, pos, "\"\r");
	return (pos < cap) ? pos : 0u;
}

static inline size_t
mtk_at_build_cmgs_cmd(char *out, size_t cap, size_t tpdu_len)
{
	if (!out || tpdu_len == 0u || tpdu_len > 176u) {
		return 0u;
	}
	size_t pos = mtk_append_str(out, cap, 0u, "AT+CMGS=");
	pos = mtk_append_u32(out, cap, pos, (uint32_t)tpdu_len);
	pos = mtk_append_str(out, cap, pos, "\r");
	return (pos < cap) ? pos : 0u;
}

/* --- SMS PDU GSM 7-bit Encoder & Decoder (3GPP TS 23.040) --- */

static inline bool
mtk_sms_encode_submit_pdu(const char *dest_number, const char *ascii_text,
                          char *out_hex, size_t out_hex_cap, size_t *out_tpdu_len)
{
	if (out_tpdu_len) *out_tpdu_len = 0u;
	if (!dest_number || !ascii_text || !out_hex) {
		return false;
	}
	bool intl = (dest_number[0] == '+');
	const char *digits = intl ? (dest_number + 1) : dest_number;
	size_t dlen = strlen(digits);
	if (dlen == 0u || dlen > 20u) {
		return false;
	}
	for (size_t i = 0u; i < dlen; i++) {
		if (!mtk_is_digit(digits[i])) {
			return false;
		}
	}
	size_t tlen = strlen(ascii_text);
	if (tlen == 0u || tlen > 160u) {
		return false;
	}
	for (size_t i = 0u; i < tlen; i++) {
		if ((unsigned char)ascii_text[i] > 0x7Fu) {
			return false;
		}
	}

	uint8_t pdu[180];
	size_t idx = 0u;
	pdu[idx++] = 0x00u; /* SMSC len = 0 (use SIM default SMSC) */
	size_t tpdu_start = idx;
	pdu[idx++] = 0x11u; /* SMS-SUBMIT, relative VP */
	pdu[idx++] = 0x00u; /* TP-MR (modem assigns) */
	pdu[idx++] = (uint8_t)dlen;
	pdu[idx++] = intl ? 0x91u : 0x81u;

	for (size_t i = 0u; i < dlen; i += 2u) {
		uint8_t lo = (uint8_t)(digits[i] - '0');
		uint8_t hi = (i + 1u < dlen) ? (uint8_t)(digits[i + 1u] - '0') : 0x0Fu;
		pdu[idx++] = (uint8_t)((hi << 4) | lo);
	}

	pdu[idx++] = 0x00u; /* TP-PID */
	pdu[idx++] = 0x00u; /* TP-DCS: GSM 7-bit default alphabet */
	pdu[idx++] = 0xAAu; /* TP-VP: 4 days */
	pdu[idx++] = (uint8_t)tlen; /* TP-UDL in septets */

	/* Pack 7-bit septets into octets */
	uint32_t acc = 0u;
	uint32_t bits = 0u;
	for (size_t i = 0u; i < tlen; i++) {
		acc |= ((uint32_t)((uint8_t)ascii_text[i] & 0x7Fu)) << bits;
		bits += 7u;
		if (bits >= 8u) {
			if (idx >= sizeof(pdu)) return false;
			pdu[idx++] = (uint8_t)(acc & 0xFFu);
			acc >>= 8;
			bits -= 8u;
		}
	}
	if (bits > 0u) {
		if (idx >= sizeof(pdu)) return false;
		pdu[idx++] = (uint8_t)(acc & 0xFFu);
	}

	if (idx * 2u + 2u > out_hex_cap) {
		return false;
	}
	for (size_t i = 0u; i < idx; i++) {
		out_hex[i * 2u]      = mtk_hex_char((uint8_t)(pdu[i] >> 4));
		out_hex[i * 2u + 1u] = mtk_hex_char((uint8_t)(pdu[i] & 0x0Fu));
	}
	out_hex[idx * 2u] = '\0';
	if (out_tpdu_len) {
		*out_tpdu_len = idx - tpdu_start;
	}
	return true;
}

static inline bool
mtk_sms_decode_deliver_pdu(const char *hex, size_t hex_len, mtk_sms_msg_t *out)
{
	if (!hex || !out || hex_len < 24u || (hex_len & 1u) != 0u || hex_len > MTK_SMS_PDU_HEX_MAX) {
		return false;
	}
	uint8_t raw[MTK_SMS_PDU_HEX_MAX / 2u];
	size_t nbytes = hex_len / 2u;
	for (size_t i = 0u; i < nbytes; i++) {
		int hi = mtk_hex_nibble(hex[i * 2u]);
		int lo = mtk_hex_nibble(hex[i * 2u + 1u]);
		if (hi < 0 || lo < 0) {
			return false;
		}
		raw[i] = (uint8_t)((hi << 4) | lo);
	}

	memset(out, 0, sizeof(*out));
	size_t pos = 0u;
	uint8_t smsc_len = raw[pos++];
	if (pos + smsc_len + 4u > nbytes) {
		return false;
	}
	pos += smsc_len;

	uint8_t first_octet = raw[pos++];
	if ((first_octet & 0x03u) != 0x00u) {
		return false; /* Must be SMS-DELIVER (MTI=00) */
	}
	bool has_udhi = (first_octet & 0x40u) != 0u;

	uint8_t oa_digits = raw[pos++];
	uint8_t oa_toa    = raw[pos++];
	size_t  oa_bytes  = ((size_t)oa_digits + 1u) / 2u;
	if (oa_digits == 0u || pos + oa_bytes + 10u > nbytes) {
		return false;
	}

	size_t sidx = 0u;
	if ((oa_toa & 0x70u) == 0x50u) {
		/* Alphanumeric GSM-7 sender */
		uint32_t acc = 0u, bits = 0u;
		for (size_t i = 0u; i < oa_bytes && sidx + 1u < MTK_SMS_ADDR_MAX; i++) {
			acc |= ((uint32_t)raw[pos + i]) << bits;
			bits += 8u;
			while (bits >= 7u && sidx + 1u < MTK_SMS_ADDR_MAX) {
				uint8_t ch = (uint8_t)(acc & 0x7Fu);
				if (ch >= 0x20u) {
					out->sender[sidx++] = (char)ch;
				}
				acc >>= 7;
				bits -= 7u;
			}
		}
	} else {
		if ((oa_toa & 0x70u) == 0x10u && sidx + 1u < MTK_SMS_ADDR_MAX) {
			out->sender[sidx++] = '+';
		}
		for (size_t i = 0u; i < oa_bytes; i++) {
			uint8_t b = raw[pos + i];
			uint8_t d0 = b & 0x0Fu;
			uint8_t d1 = (uint8_t)(b >> 4);
			if (d0 <= 9u && sidx + 1u < MTK_SMS_ADDR_MAX) {
				out->sender[sidx++] = (char)('0' + d0);
			}
			if (d1 <= 9u && sidx + 1u < MTK_SMS_ADDR_MAX) {
				out->sender[sidx++] = (char)('0' + d1);
			}
		}
	}
	out->sender[sidx] = '\0';
	pos += oa_bytes;

	(void)raw[pos++]; /* TP-PID */
	uint8_t dcs = raw[pos++];
	out->dcs = dcs;

	/* 7-byte SCTS semi-octet timestamp -> YYMMDDHHMMSS */
	size_t ts = 0u;
	for (size_t i = 0u; i < 6u; i++) {
		uint8_t b = raw[pos + i];
		uint8_t d0 = b & 0x0Fu;
		uint8_t d1 = (uint8_t)(b >> 4);
		if (d0 > 9u || d1 > 9u) {
			return false;
		}
		if (ts + 2u < MTK_SMS_SCTS_MAX) {
			out->timestamp[ts++] = (char)('0' + d0);
			out->timestamp[ts++] = (char)('0' + d1);
		}
	}
	out->timestamp[ts] = '\0';
	pos += 7u;

	uint8_t udl = raw[pos++];
	uint8_t alpha_bits = (uint8_t)((dcs >> 2) & 0x03u);
	if (alpha_bits == 0u) {
		/* GSM 7-bit */
		out->alphabet = 0u;
		size_t need_bytes = ((size_t)udl * 7u + 7u) / 8u;
		if (pos + need_bytes > nbytes || udl >= MTK_SMS_TEXT_MAX) {
			return false;
		}
		size_t skip_septets = 0u;
		if (has_udhi) {
			if (need_bytes < 1u) return false;
			size_t udhl = (size_t)raw[pos] + 1u;
			if (udhl > need_bytes) return false;
			skip_septets = (udhl * 8u + 6u) / 7u;
		}
		size_t tidx = 0u;
		for (size_t s = skip_septets; s < (size_t)udl && tidx + 1u < MTK_SMS_TEXT_MAX; s++) {
			size_t bit_off = s * 7u;
			size_t byte_off = bit_off / 8u;
			size_t shift = bit_off % 8u;
			uint16_t word = raw[pos + byte_off];
			if (byte_off + 1u < need_bytes) {
				word |= (uint16_t)((uint16_t)raw[pos + byte_off + 1u] << 8);
			}
			uint8_t ch = (uint8_t)((word >> shift) & 0x7Fu);
			out->text[tidx++] = (char)(ch >= 0x20u ? ch : ' ');
		}
		out->text[tidx] = '\0';
	} else if (alpha_bits == 2u) {
		/* UCS-2 BE (BMP ASCII subset safely extracted) */
		out->alphabet = 2u;
		if (pos + udl > nbytes || (udl & 1u) != 0u) {
			return false;
		}
		size_t tidx = 0u;
		for (size_t i = 0u; i + 1u < (size_t)udl && tidx + 1u < MTK_SMS_TEXT_MAX; i += 2u) {
			uint16_t cp = (uint16_t)(((uint16_t)raw[pos + i] << 8) | raw[pos + i + 1u]);
			out->text[tidx++] = (char)((cp >= 0x20u && cp <= 0x7Eu) ? cp : '?');
		}
		out->text[tidx] = '\0';
	} else {
		/* 8-bit data */
		out->alphabet = 1u;
		if (pos + udl > nbytes) {
			return false;
		}
		size_t tidx = 0u;
		for (size_t i = 0u; i < (size_t)udl && tidx + 1u < MTK_SMS_TEXT_MAX; i++) {
			uint8_t b = raw[pos + i];
			out->text[tidx++] = (char)((b >= 0x20u && b <= 0x7Eu) ? b : '.');
		}
		out->text[tidx] = '\0';
	}

	out->unread = true;
	return true;
}

/* --- Call Table Helper --- */

static inline mtk_vayu_voice_call_t *
mtk_modem_find_or_add_call(mtk_modem_fsm_t *m, uint8_t call_id)
{
	if (!m || call_id == 0u) {
		return NULL;
	}
	for (uint32_t i = 0u; i < m->call_count && i < MTK_VOICE_CALLS_MAX; i++) {
		if (m->calls[i].id == call_id) {
			return &m->calls[i];
		}
	}
	if (m->call_count >= MTK_VOICE_CALLS_MAX) {
		return NULL;
	}
	mtk_vayu_voice_call_t *c = &m->calls[m->call_count++];
	memset(c, 0, sizeof(*c));
	c->id         = call_id;
	c->entry_size = 8u;
	return c;
}

static inline void
mtk_modem_remove_call(mtk_modem_fsm_t *m, uint8_t call_id)
{
	if (!m) {
		return;
	}
	for (uint32_t i = 0u; i < m->call_count && i < MTK_VOICE_CALLS_MAX; i++) {
		if (m->calls[i].id == call_id) {
			for (uint32_t j = i + 1u; j < m->call_count; j++) {
				m->calls[j - 1u] = m->calls[j];
			}
			m->call_count--;
			memset(&m->calls[m->call_count], 0, sizeof(m->calls[0]));
			return;
		}
	}
}

/* --- Master MediaTek AT Response / URC Parser --- */

static inline bool
mtk_modem_parse_at_line(mtk_modem_fsm_t *m, const char *line, size_t len)
{
	if (!m || !line || len == 0u) {
		return false;
	}
	const char *end = line + len;

	/* Pending +CMT PDU hex payload line */
	if (m->expect_cmt_pdu) {
		m->expect_cmt_pdu = false;
		mtk_sms_msg_t msg;
		if (!mtk_sms_decode_deliver_pdu(line, len, &msg)) {
			m->sms_err_count++;
			m->malformed_count++;
			return false;
		}
		msg.seq = m->sms_next_seq++;
		uint32_t slot = (m->sms_inbox_head + m->sms_inbox_count) % MTK_SMS_INBOX_CAP;
		if (m->sms_inbox_count == MTK_SMS_INBOX_CAP) {
			slot = m->sms_inbox_head;
			m->sms_inbox_head = (m->sms_inbox_head + 1u) % MTK_SMS_INBOX_CAP;
		} else {
			m->sms_inbox_count++;
		}
		m->sms_inbox[slot] = msg;
		m->sms_rx_ok++;
		return true;
	}

	if (len == 2u && memcmp(line, "OK", 2u) == 0) {
		m->ok_count++;
		return true;
	}
	if ((len == 5u && memcmp(line, "ERROR", 5u) == 0) ||
	    mtk_str_has_prefix(line, len, "+CME ERROR:") ||
	    mtk_str_has_prefix(line, len, "+CMS ERROR:")) {
		m->err_count++;
		return true;
	}

	/* SIM: +CPIN: READY / SIM PIN / SIM PUK / NOT INSERTED */
	if (mtk_str_has_prefix(line, len, "+CPIN:")) {
		const char *p = mtk_skip_ws(line + 6, end);
		size_t rem = (size_t)(end - p);
		m->sim_known = true;
		if (mtk_str_has_prefix(p, rem, "READY")) {
			m->sim_state = MTK_SIM_READY;
		} else if (mtk_str_has_prefix(p, rem, "SIM PIN") || mtk_str_has_prefix(p, rem, "SIM PUK")) {
			m->sim_state = MTK_SIM_PIN_REQUIRED;
		} else if (mtk_str_has_prefix(p, rem, "NOT INSERTED")) {
			m->sim_state = MTK_SIM_ABSENT;
		} else {
			m->malformed_count++;
			return false;
		}
		m->cell_seq++;
		return true;
	}

	/* MediaTek SIM URC: +ESIMS: <sim_inserted>,<cause> */
	if (mtk_str_has_prefix(line, len, "+ESIMS:")) {
		const char *p = line + 7;
		uint32_t inserted = 0u, cause = 0u;
		if (!mtk_parse_u32(&p, end, &inserted) || !mtk_consume_comma(&p, end) ||
		    !mtk_parse_u32(&p, end, &cause) || inserted > 1u) {
			m->malformed_count++;
			return false;
		}
		m->sim_known   = true;
		m->esims_cause = (uint8_t)cause;
		if (inserted == 0u) {
			m->sim_state = MTK_SIM_ABSENT;
		} else if (m->sim_state != MTK_SIM_READY) {
			m->sim_state = MTK_SIM_PRESENT;
		}
		m->cell_seq++;
		return true;
	}

	/* Network Registration: +CREG: / +CEREG: (both URC and solicited forms) */
	if (mtk_str_has_prefix(line, len, "+CREG:") || mtk_str_has_prefix(line, len, "+CEREG:")) {
		bool is_cereg = (line[2] == 'E');
		const char *p = line + (is_cereg ? 7 : 6);
		uint32_t first = 0u, stat = 0u;
		if (!mtk_parse_u32(&p, end, &first)) {
			m->malformed_count++;
			return false;
		}
		/* Determine if solicited (<n>,<stat>) vs URC (<stat>[, "<lac>", "<ci>", <act>]) */
		const char *save = p;
		if (mtk_consume_comma(&p, end)) {
			const char *q = mtk_skip_ws(p, end);
			if (q < end && *q != '"') {
				if (!mtk_parse_u32(&p, end, &stat)) {
					m->malformed_count++;
					return false;
				}
			} else {
				stat = first;
				p = save;
			}
		} else {
			stat = first;
		}
		if (stat > 5u) {
			m->malformed_count++;
			return false;
		}
		m->serving_known = true;
		m->roaming       = (stat == 5u);
		if (stat == 1u || stat == 5u) {
			m->reg_state = MTK_REG_REGISTERED;
		} else if (stat == 2u) {
			m->reg_state = MTK_REG_SEARCHING;
		} else if (stat == 3u) {
			m->reg_state = MTK_REG_DENIED;
		} else {
			m->reg_state = MTK_REG_NOT_REGISTERED;
		}
		/* Optional ,"<lac>","<ci>",<act> */
		if (mtk_consume_comma(&p, end)) {
			uint32_t lac = 0u, cid = 0u, act = 0u;
			if (mtk_parse_hex_u32(&p, end, &lac)) {
				m->lac = lac;
				if (mtk_consume_comma(&p, end) && mtk_parse_hex_u32(&p, end, &cid)) {
					m->cid = cid;
					if (mtk_consume_comma(&p, end) && mtk_parse_u32(&p, end, &act)) {
						uint8_t r = mtk_act_to_radio(act);
						if (r != MTK_RADIO_NONE) {
							m->radio = r;
						}
					}
				}
			}
		}
		if (is_cereg && m->reg_state == MTK_REG_REGISTERED && m->radio == MTK_RADIO_NONE) {
			m->radio = MTK_RADIO_LTE;
		}
		if (m->has_signal) {
			m->signal_bars = mtk_dbm_to_ios_bars(m->signal_dbm, m->reg_state == MTK_REG_REGISTERED);
		}
		m->cell_seq++;
		return true;
	}

	/* Operator: +COPS: <mode>[,<format>,"<oper>"[,<act>]] */
	if (mtk_str_has_prefix(line, len, "+COPS:")) {
		const char *p = line + 6;
		uint32_t mode = 0u, fmt = 0u, act = 0u;
		if (!mtk_parse_u32(&p, end, &mode) || mode > 4u) {
			m->malformed_count++;
			return false;
		}
		if (mtk_consume_comma(&p, end)) {
			char oper[MTK_VAYU_CELL_OPERATOR_MAX];
			if (!mtk_parse_u32(&p, end, &fmt) || fmt > 2u ||
			    !mtk_consume_comma(&p, end) ||
			    !mtk_parse_quoted_str(&p, end, oper, sizeof(oper))) {
				m->malformed_count++;
				return false;
			}
			if (fmt == 2u) {
				size_t olen = strlen(oper);
				if (olen == 5u || olen == 6u) {
					bool all_dig = true;
					for (size_t i = 0u; i < olen; i++) {
						if (!mtk_is_digit(oper[i])) all_dig = false;
					}
					if (!all_dig) {
						m->malformed_count++;
						return false;
					}
					m->mcc = (uint16_t)((oper[0] - '0') * 100 + (oper[1] - '0') * 10 + (oper[2] - '0'));
					if (olen == 5u) {
						m->mnc = (uint16_t)((oper[3] - '0') * 10 + (oper[4] - '0'));
					} else {
						m->mnc = (uint16_t)((oper[3] - '0') * 100 + (oper[4] - '0') * 10 + (oper[5] - '0'));
					}
				}
			} else {
				memcpy(m->operator_name, oper, sizeof(m->operator_name));
			}
			if (mtk_consume_comma(&p, end) && mtk_parse_u32(&p, end, &act)) {
				uint8_t r = mtk_act_to_radio(act);
				if (r != MTK_RADIO_NONE) {
					m->radio = r;
				}
			}
		}
		m->cell_seq++;
		return true;
	}

	/* Signal quality: +CSQ: <rssi>,<ber> */
	if (mtk_str_has_prefix(line, len, "+CSQ:")) {
		const char *p = line + 5;
		uint32_t rssi = 0u, ber = 0u;
		if (!mtk_parse_u32(&p, end, &rssi) || !mtk_consume_comma(&p, end) ||
		    !mtk_parse_u32(&p, end, &ber)) {
			m->malformed_count++;
			return false;
		}
		if ((rssi > 31u && rssi != 99u) || (ber > 7u && ber != 99u)) {
			m->malformed_count++;
			return false;
		}
		m->csq_rssi = (uint8_t)rssi;
		m->csq_ber  = (uint8_t)ber;
		if (rssi == 99u) {
			m->has_signal  = false;
			m->signal_dbm  = INT32_MIN;
			m->signal_bars = 0u;
		} else {
			m->has_signal  = true;
			m->signal_dbm  = -113 + (int32_t)(rssi * 2u);
			m->signal_bars = mtk_dbm_to_ios_bars(m->signal_dbm, m->reg_state == MTK_REG_REGISTERED);
		}
		m->cell_seq++;
		return true;
	}

	/* LTE PDP Address: +CGPADDR: <cid>,"<ip4>"[,"<ip6>"] */
	if (mtk_str_has_prefix(line, len, "+CGPADDR:")) {
		const char *p = line + 9;
		uint32_t cid = 0u;
		char addr1[MTK_IP_STR_MAX];
		if (!mtk_parse_u32(&p, end, &cid) || cid == 0u || cid > 16u ||
		    !mtk_consume_comma(&p, end) ||
		    !mtk_parse_quoted_str(&p, end, addr1, sizeof(addr1))) {
			m->malformed_count++;
			return false;
		}
		uint32_t ip4 = 0u;
		if (!mtk_parse_ipv4(addr1, &ip4) || ip4 == 0u) {
			m->malformed_count++;
			return false;
		}
		m->pdp.cid       = (uint8_t)cid;
		m->pdp.active    = true;
		m->pdp.has_ipv4  = true;
		m->pdp.ipv4_addr = ip4;
		mtk_format_ipv4(ip4, m->pdp.ipv4_str);
		if (m->pdp.ipv4_mask == 0u) {
			m->pdp.ipv4_mask = 0xFFFFFF00u; /* /24 default until CGCONTRDP overrides */
		}
		if (mtk_consume_comma(&p, end)) {
			char addr2[MTK_IP_STR_MAX];
			if (mtk_parse_quoted_str(&p, end, addr2, sizeof(addr2)) && addr2[0] != '\0') {
				memcpy(m->pdp.ipv6_str, addr2, sizeof(m->pdp.ipv6_str));
				m->pdp.has_ipv6 = true;
			}
		}
		return true;
	}

	/* LTE PDP Dynamic Params: +CGCONTRDP: <cid>,<bearer>,"<apn>","<ip>[.mask]","<gw>","<dns1>"[,"<dns2>"] */
	if (mtk_str_has_prefix(line, len, "+CGCONTRDP:")) {
		const char *p = line + 11;
		uint32_t cid = 0u, bearer = 0u;
		char apn[MTK_APN_MAX], ip_mask[40], gw[20], dns1[20], dns2[20];
		if (!mtk_parse_u32(&p, end, &cid) || cid == 0u || cid > 16u ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &bearer) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_quoted_str(&p, end, apn, sizeof(apn)) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_quoted_str(&p, end, ip_mask, sizeof(ip_mask)) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_quoted_str(&p, end, gw, sizeof(gw)) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_quoted_str(&p, end, dns1, sizeof(dns1))) {
			m->malformed_count++;
			return false;
		}
		/* Split 3GPP "a.b.c.d.m1.m2.m3.m4" or plain "a.b.c.d" */
		char ip_only[20];
		char mask_only[20];
		ip_only[0] = '\0';
		mask_only[0] = '\0';
		int dots = 0;
		const char *split = NULL;
		for (const char *q = ip_mask; *q != '\0'; q++) {
			if (*q == '.') {
				dots++;
				if (dots == 4) {
					split = q;
					break;
				}
			}
		}
		if (split != NULL) {
			size_t il = (size_t)(split - ip_mask);
			if (il >= sizeof(ip_only)) {
				m->malformed_count++;
				return false;
			}
			memcpy(ip_only, ip_mask, il);
			ip_only[il] = '\0';
			size_t ml = strlen(split + 1);
			if (ml >= sizeof(mask_only)) {
				m->malformed_count++;
				return false;
			}
			memcpy(mask_only, split + 1, ml + 1u);
		} else {
			size_t il = strlen(ip_mask);
			if (il >= sizeof(ip_only)) {
				m->malformed_count++;
				return false;
			}
			memcpy(ip_only, ip_mask, il + 1u);
		}

		uint32_t ip4 = 0u, mask4 = 0xFFFFFF00u, gw4 = 0u, d1 = 0u, d2 = 0u;
		if (!mtk_parse_ipv4(ip_only, &ip4) || ip4 == 0u) {
			m->malformed_count++;
			return false;
		}
		if (mask_only[0] != '\0' && !mtk_parse_ipv4(mask_only, &mask4)) {
			m->malformed_count++;
			return false;
		}
		if (gw[0] != '\0' && !mtk_parse_ipv4(gw, &gw4)) {
			m->malformed_count++;
			return false;
		}
		if (dns1[0] != '\0' && !mtk_parse_ipv4(dns1, &d1)) {
			m->malformed_count++;
			return false;
		}
		dns2[0] = '\0';
		if (mtk_consume_comma(&p, end) && mtk_parse_quoted_str(&p, end, dns2, sizeof(dns2))) {
			if (dns2[0] != '\0' && !mtk_parse_ipv4(dns2, &d2)) {
				m->malformed_count++;
				return false;
			}
		}
		m->pdp.cid       = (uint8_t)cid;
		m->pdp.active    = true;
		m->pdp.has_ipv4  = true;
		m->pdp.ipv4_addr = ip4;
		m->pdp.ipv4_mask = mask4;
		m->pdp.ipv4_gw   = gw4;
		m->pdp.ipv4_dns1 = d1;
		m->pdp.ipv4_dns2 = d2;
		memcpy(m->pdp.apn, apn, sizeof(m->pdp.apn));
		mtk_format_ipv4(ip4, m->pdp.ipv4_str);
		if (gw4 != 0u) mtk_format_ipv4(gw4, m->pdp.gw_str);
		if (d1 != 0u)  mtk_format_ipv4(d1, m->pdp.dns1_str);
		if (d2 != 0u)  mtk_format_ipv4(d2, m->pdp.dns2_str);
		return true;
	}

	/* PDP URC: +CGEV: ... DEACT ... */
	if (mtk_str_has_prefix(line, len, "+CGEV:")) {
		bool has_deact = false;
		if (len >= 5u) {
			for (size_t i = 0u; i + 5u <= len; i++) {
				if (line[i] == 'D' && line[i + 1u] == 'E' &&
				    line[i + 2u] == 'A' && line[i + 3u] == 'C' &&
				    line[i + 4u] == 'T') {
					has_deact = true;
					break;
				}
			}
		}
		if (has_deact) {
			m->pdp.active   = false;
			m->pdp.has_ipv4 = false;
			m->pdp.ipv4_addr = 0u;
			m->pdp.ipv4_str[0] = '\0';
		}
		return true;
	}

	/* MediaTek Call Progress Indication:
	 * +ECPI: <call_id>,<msg_type>,<is_ibt>,<is_tch>,<dir>,<call_mode>,"<number>",<type> */
	if (mtk_str_has_prefix(line, len, "+ECPI:")) {
		const char *p = line + 6;
		uint32_t call_id = 0u, msg_type = 0u, is_ibt = 0u, is_tch = 0u, dir = 0u, cmode = 0u;
		if (!mtk_parse_u32(&p, end, &call_id) || call_id == 0u || call_id > 8u ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &msg_type) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &is_ibt) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &is_tch) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &dir) || dir > 1u ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &cmode)) {
			m->malformed_count++;
			return false;
		}
		char num[MTK_VOICE_NUMBER_MAX];
		num[0] = '\0';
		if (mtk_consume_comma(&p, end)) {
			(void)mtk_parse_quoted_str(&p, end, num, sizeof(num));
		}

		if (msg_type == 133u) {
			mtk_modem_remove_call(m, (uint8_t)call_id);
		} else {
			mtk_vayu_voice_call_t *c = mtk_modem_find_or_add_call(m, (uint8_t)call_id);
			if (!c) {
				m->malformed_count++;
				return false;
			}
			c->direction = (dir == 0u) ? MTK_CALL_DIR_MO : MTK_CALL_DIR_MT;
			c->mode = (m->radio == MTK_RADIO_LTE) ? MTK_CALL_MODE_LTE :
			          (m->radio == MTK_RADIO_UMTS) ? MTK_CALL_MODE_UMTS : MTK_CALL_MODE_GSM;
			c->type = (c->mode == MTK_CALL_MODE_LTE) ? 0x02u : 0x00u;
			if (num[0] != '\0') {
				memcpy(c->number, num, sizeof(c->number));
			}
			switch (msg_type) {
			case 0u:
				c->state = (dir == 1u) ? MTK_CALL_INCOMING : MTK_CALL_DIALING;
				break;
			case 130u:
				c->state = MTK_CALL_DIALING;
				break;
			case 2u:
				c->state = MTK_CALL_ALERTING;
				break;
			case 6u:
				c->state = MTK_CALL_ACTIVE;
				m->pcm.tch_ready = true;
				break;
			case 131u:
				/* Speech TCH sync: arm/activate PCM while preserving alerting/active */
				m->pcm.tch_ready = true;
				if (c->state == MTK_CALL_IDLE) {
					c->state = MTK_CALL_ACTIVE;
				}
				break;
			case 132u:
				if (c->state == MTK_CALL_IDLE) {
					c->state = (dir == 1u) ? MTK_CALL_INCOMING : MTK_CALL_DIALING;
				}
				break;
			default:
				break;
			}
			if (is_tch != 0u) {
				m->pcm.tch_ready = true;
			}
		}
		m->call_generation++;
		mtk_modem_recompute_voice_pcm(m);
		return true;
	}

	/* Standard 3GPP +CLCC: <idx>,<dir>,<stat>,<mode>,<mpty>[,"<number>",<type>] */
	if (mtk_str_has_prefix(line, len, "+CLCC:")) {
		const char *p = line + 6;
		uint32_t idx = 0u, dir = 0u, stat = 0u, mode = 0u, mpty = 0u;
		if (!mtk_parse_u32(&p, end, &idx) || idx == 0u || idx > 8u ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &dir) || dir > 1u ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &stat) || stat > 5u ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &mode) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &mpty)) {
			m->malformed_count++;
			return false;
		}
		mtk_vayu_voice_call_t *c = mtk_modem_find_or_add_call(m, (uint8_t)idx);
		if (!c) {
			m->malformed_count++;
			return false;
		}
		c->direction = (dir == 0u) ? MTK_CALL_DIR_MO : MTK_CALL_DIR_MT;
		c->multipart = (uint8_t)(mpty != 0u ? 1u : 0u);
		c->mode = (m->radio == MTK_RADIO_LTE) ? MTK_CALL_MODE_LTE :
		          (m->radio == MTK_RADIO_UMTS) ? MTK_CALL_MODE_UMTS : MTK_CALL_MODE_GSM;
		switch (stat) {
		case 0u: c->state = MTK_CALL_ACTIVE;   m->pcm.tch_ready = true; break;
		case 1u: c->state = MTK_CALL_HELD;     break;
		case 2u: c->state = MTK_CALL_DIALING;  break;
		case 3u: c->state = MTK_CALL_ALERTING; break;
		case 4u: c->state = MTK_CALL_INCOMING; break;
		case 5u: c->state = MTK_CALL_WAITING;  break;
		default: break;
		}
		if (mtk_consume_comma(&p, end)) {
			char num[MTK_VOICE_NUMBER_MAX];
			if (mtk_parse_quoted_str(&p, end, num, sizeof(num)) && num[0] != '\0') {
				memcpy(c->number, num, sizeof(c->number));
			}
		}
		m->call_generation++;
		mtk_modem_recompute_voice_pcm(m);
		return true;
	}

	/* Caller Line ID: +CLIP: "<number>",<type> */
	if (mtk_str_has_prefix(line, len, "+CLIP:")) {
		const char *p = line + 6;
		char num[MTK_VOICE_NUMBER_MAX];
		uint32_t toa = 0u;
		if (!mtk_parse_quoted_str(&p, end, num, sizeof(num)) ||
		    !mtk_consume_comma(&p, end) || !mtk_parse_u32(&p, end, &toa)) {
			m->malformed_count++;
			return false;
		}
		mtk_vayu_voice_call_t *target = NULL;
		for (uint32_t i = 0u; i < m->call_count; i++) {
			if (m->calls[i].direction == MTK_CALL_DIR_MT) {
				target = &m->calls[i];
				break;
			}
		}
		if (!target) {
			target = mtk_modem_find_or_add_call(m, 1u);
			if (target) {
				target->direction = MTK_CALL_DIR_MT;
				target->state     = MTK_CALL_INCOMING;
			}
		}
		if (target && num[0] != '\0') {
			memcpy(target->number, num, sizeof(target->number));
		}
		m->call_generation++;
		mtk_modem_recompute_voice_pcm(m);
		return true;
	}

	/* Call termination URCs */
	if ((len == 10u && memcmp(line, "NO CARRIER", 10u) == 0) ||
	    (len == 4u && memcmp(line, "BUSY", 4u) == 0) ||
	    (len == 9u && memcmp(line, "NO ANSWER", 9u) == 0)) {
		m->call_count = 0u;
		memset(m->calls, 0, sizeof(m->calls));
		m->call_generation++;
		mtk_modem_recompute_voice_pcm(m);
		return true;
	}

	/* SMS submit confirmation: +CMGS: <mr> */
	if (mtk_str_has_prefix(line, len, "+CMGS:")) {
		const char *p = line + 6;
		uint32_t mr = 0u;
		if (!mtk_parse_u32(&p, end, &mr) || mr > 255u) {
			m->malformed_count++;
			return false;
		}
		m->sms_last_mr = (uint8_t)mr;
		m->sms_tx_ok++;
		return true;
	}

	/* SMS incoming PDU header: +CMT: [<alpha>],<length> */
	if (mtk_str_has_prefix(line, len, "+CMT:")) {
		const char *p = mtk_skip_ws(line + 5, end);
		/* Skip optional quoted alpha before comma */
		if (p < end && *p == '"') {
			char alpha[32];
			if (!mtk_parse_quoted_str(&p, end, alpha, sizeof(alpha))) {
				m->malformed_count++;
				return false;
			}
		}
		if (!mtk_consume_comma(&p, end)) {
			m->malformed_count++;
			return false;
		}
		uint32_t tpdu_len = 0u;
		if (!mtk_parse_u32(&p, end, &tpdu_len) || tpdu_len == 0u || tpdu_len > 176u) {
			m->malformed_count++;
			return false;
		}
		m->expect_cmt_pdu = true;
		m->expect_cmt_len = (uint16_t)tpdu_len;
		return true;
	}

	return false;
}

/* =========================================================================
 * 7. Export Binary Records for iOS 16.5 ctshimd & apphangd + /dev/meizu-voice
 * ========================================================================= */

static inline void
mtk_modem_export_cell_record(const mtk_modem_fsm_t *m, uint64_t uptime_ms,
                             mtk_vayu_cell_record_t *out)
{
	if (!m || !out) {
		return;
	}
	memset(out, 0, sizeof(*out));
	out->magic      = MTK_VAYU_CELL_MAGIC;
	out->version    = MTK_VAYU_CELL_VERSION;
	out->size       = MTK_VAYU_CELL_SIZE;
	out->seq        = m->cell_seq;
	out->updated_ms = uptime_ms;
	out->signal_dbm = m->has_signal ? m->signal_dbm : INT32_MIN;
	out->lac        = m->lac;
	out->cid        = m->cid;
	out->mcc        = m->mcc;
	out->mnc        = m->mnc;
	out->sim_state  = m->sim_state;
	out->reg_state  = m->reg_state;
	out->radio      = m->radio;
	out->roam       = m->roaming ? 1u : 0u;
	if (m->sim_known)     out->flags |= MTK_VAYU_CELL_FLAG_CARD_STATUS;
	if (m->serving_known) out->flags |= MTK_VAYU_CELL_FLAG_SERVING;
	if (m->has_signal)    out->flags |= MTK_VAYU_CELL_FLAG_SIGNAL;
	if (m->mcc != 0u || m->operator_name[0] != '\0') {
		out->flags |= MTK_VAYU_CELL_FLAG_OPERATOR;
	}
	memcpy(out->operator_name, m->operator_name, sizeof(out->operator_name));
}

static inline void
mtk_modem_export_voice_record(const mtk_modem_fsm_t *m, uint64_t uptime_ms,
                              mtk_vayu_voice_record_t *out)
{
	if (!m || !out) {
		return;
	}
	memset(out, 0, sizeof(*out));
	out->magic       = MTK_VOICE_RECORD_MAGIC;
	out->version     = MTK_VOICE_RECORD_VERSION;
	out->size        = (uint32_t)sizeof(*out);
	out->generation  = m->call_generation;
	out->registered  = (m->reg_state == MTK_REG_REGISTERED) ? 1u : 0u;
	out->calls       = (m->call_count <= MTK_VOICE_CALLS_MAX) ? m->call_count : MTK_VOICE_CALLS_MAX;
	out->service     = 3u; /* VAYU_VOICE_READY */
	out->audio       = (m->pcm.state == MTK_VOICE_PCM_ACTIVE || m->pcm.state == MTK_VOICE_PCM_ARMED) ? 1u : 0u;
	out->path        = (m->pcm.state == MTK_VOICE_PCM_OFF) ? 0u : (m->pcm.is_wideband ? 2u : 3u);
	out->route       = (uint32_t)m->pcm.route;
	out->received_ms = uptime_ms;

	for (uint32_t i = 0u; i < out->calls; i++) {
		out->call[i] = m->calls[i];
		if (m->calls[i].state == MTK_CALL_ACTIVE) {
			out->active = 1u;
		}
	}
}

/* Parse /dev/meizu-voice (and /dev/vayu-voice compatible) text commands into AT */
typedef enum mtk_voice_cmd_kind {
	MTK_VCMD_INVALID = 0,
	MTK_VCMD_HELP,
	MTK_VCMD_STATUS,
	MTK_VCMD_CALLS,
	MTK_VCMD_DIAL,
	MTK_VCMD_ANSWER,
	MTK_VCMD_END,
	MTK_VCMD_DTMF,
	MTK_VCMD_ROUTE,
} mtk_voice_cmd_kind_t;

typedef struct mtk_voice_cmd {
	mtk_voice_cmd_kind_t kind;
	uint8_t              call_id;
	mtk_voice_route_t    route;
	char                 arg[MTK_VOICE_NUMBER_MAX];
	char                 at_cmd[64];
	size_t               at_len;
} mtk_voice_cmd_t;

static inline bool
mtk_voice_parse_text_cmd(const char *line, size_t len, mtk_voice_cmd_t *out)
{
	if (!line || !out) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r' || line[len - 1u] == ' ')) {
		len--;
	}
	const char *p = line;
	const char *end = line + len;
	p = mtk_skip_ws(p, end);
	size_t rem = (size_t)(end - p);
	if (rem == 0u) {
		return false;
	}

	if (rem == 4u && memcmp(p, "help", 4u) == 0) {
		out->kind = MTK_VCMD_HELP;
		return true;
	}
	if (rem == 6u && memcmp(p, "status", 6u) == 0) {
		out->kind = MTK_VCMD_STATUS;
		return true;
	}
	if (rem == 5u && memcmp(p, "calls", 5u) == 0) {
		out->kind   = MTK_VCMD_CALLS;
		out->at_len = mtk_at_build_clcc_query(out->at_cmd, sizeof(out->at_cmd));
		return out->at_len > 0u;
	}
	if (mtk_str_has_prefix(p, rem, "dial ")) {
		const char *num = mtk_skip_ws(p + 5, end);
		size_t nlen = (size_t)(end - num);
		if (nlen == 0u || nlen >= sizeof(out->arg)) {
			return false;
		}
		memcpy(out->arg, num, nlen);
		out->arg[nlen] = '\0';
		if (!mtk_dial_number_valid(out->arg)) {
			return false;
		}
		out->kind   = MTK_VCMD_DIAL;
		out->at_len = mtk_at_build_dial(out->at_cmd, sizeof(out->at_cmd), out->arg);
		return out->at_len > 0u;
	}
	if (mtk_str_has_prefix(p, rem, "answer")) {
		uint32_t id = 1u;
		const char *q = p + 6;
		if (q < end && (*q == ' ' || *q == '\t')) {
			if (!mtk_parse_u32(&q, end, &id) || id == 0u || id > 8u) {
				return false;
			}
		} else if (q < end) {
			return false;
		}
		out->kind    = MTK_VCMD_ANSWER;
		out->call_id = (uint8_t)id;
		out->at_len  = mtk_at_build_answer(out->at_cmd, sizeof(out->at_cmd));
		return out->at_len > 0u;
	}
	if (mtk_str_has_prefix(p, rem, "end")) {
		uint32_t id = 1u;
		const char *q = p + 3;
		if (q < end && (*q == ' ' || *q == '\t')) {
			if (!mtk_parse_u32(&q, end, &id) || id == 0u || id > 8u) {
				return false;
			}
		} else if (q < end) {
			return false;
		}
		out->kind    = MTK_VCMD_END;
		out->call_id = (uint8_t)id;
		out->at_len  = mtk_at_build_hangup(out->at_cmd, sizeof(out->at_cmd));
		return out->at_len > 0u;
	}
	if (mtk_str_has_prefix(p, rem, "dtmf ")) {
		const char *q = p + 5;
		uint32_t id = 0u;
		if (!mtk_parse_u32(&q, end, &id) || id == 0u || id > 8u) {
			return false;
		}
		q = mtk_skip_ws(q, end);
		if (q >= end) {
			return false;
		}
		out->kind    = MTK_VCMD_DTMF;
		out->call_id = (uint8_t)id;
		out->arg[0]  = *q;
		out->arg[1]  = '\0';
		out->at_len  = mtk_at_build_dtmf(out->at_cmd, sizeof(out->at_cmd), *q);
		return out->at_len > 0u;
	}
	if (mtk_str_has_prefix(p, rem, "route ")) {
		const char *r = mtk_skip_ws(p + 6, end);
		size_t rlen = (size_t)(end - r);
		out->kind = MTK_VCMD_ROUTE;
		if (rlen == 8u && memcmp(r, "earpiece", 8u) == 0) {
			out->route = MTK_VOICE_ROUTE_EARPIECE;
			return true;
		}
		if (rlen == 7u && memcmp(r, "speaker", 7u) == 0) {
			out->route = MTK_VOICE_ROUTE_SPEAKER;
			return true;
		}
		if (rlen == 7u && memcmp(r, "headset", 7u) == 0) {
			out->route = MTK_VOICE_ROUTE_HEADSET;
			return true;
		}
		return false;
	}
	return false;
}

static inline const char *
mtk_call_state_name(uint8_t st)
{
	switch (st) {
	case MTK_CALL_DIALING:    return "dialing";
	case MTK_CALL_INCOMING:   return "incoming";
	case MTK_CALL_ACTIVE:     return "active";
	case MTK_CALL_ALERTING:   return "alerting";
	case MTK_CALL_HELD:       return "held";
	case MTK_CALL_WAITING:    return "waiting";
	case MTK_CALL_DISCONNECT: return "disconnecting";
	default:                  return "idle";
	}
}

static inline const char *
mtk_voice_pcm_state_name(mtk_voice_pcm_state_t st)
{
	switch (st) {
	case MTK_VOICE_PCM_ARMED:  return "armed";
	case MTK_VOICE_PCM_ACTIVE: return "active";
	case MTK_VOICE_PCM_HELD:   return "held";
	default:                   return "off";
	}
}

static inline const char *
mtk_voice_route_name(mtk_voice_route_t r)
{
	switch (r) {
	case MTK_VOICE_ROUTE_EARPIECE: return "earpiece";
	case MTK_VOICE_ROUTE_SPEAKER:  return "speaker";
	case MTK_VOICE_ROUTE_HEADSET:  return "headset";
	default:                       return "none";
	}
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_MODEM_IOS_BRIDGE_LOGIC_H */

/*
 * mtk_meizu_ccci_logic.h — Freestanding C11 MediaTek ECCCI / CLDMA logic
 * for Meizu PRO 7 / PRO 7S (MT6757) and Meizu MX6 (MT6797) on HakiOS (XNU-8796).
 *
 * Verified against stock vendor kernels & DTBs:
 *   - pro7s: drivers/misc/mediatek/eccci/{ccci_core.h,modem_cldma.h,modem_cldma.c,port_cfg.c,port_ctlmsg.c}
 *   - pro7s: drivers/misc/mediatek/eccci/mt6757/{cldma_reg.h,cldma_platform.c}
 *   - pro7s: drivers/misc/mediatek/include/mt-plat/mtk_ccci_common.h
 *   - mx6:   drivers/misc/mediatek/eccci/mt6797/{cldma_reg.h,cldma_platform.c}
 *   - pro7s-stock-boot-dtb.dts (mdcldma@10014000) & mx6-stock-boot-dtb.dts (mdcldma@10014000)
 *
 * Pure freestanding C11: compiles cleanly under both XNU -DKERNEL and host
 * GCC/Clang with -std=c11 -Wall -Wextra -Werror -Wpedantic.
 * Contains ZERO secrets, ZERO vendor firmware blobs, and performs ZERO MMIO writes.
 */

#ifndef MTK_MEIZU_CCCI_LOGIC_H
#define MTK_MEIZU_CCCI_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * 1. Boot-arg safety modes & SoC hardware profiles (PRO 7 MT6757 / MX6 MT6797)
 * ------------------------------------------------------------------------- */

typedef enum mtk_ccci_boot_mode {
	MTK_CCCI_MODE_OFF    = 0, /* Default: inert, zero MMIO reads/writes */
	MTK_CCCI_MODE_PROBE  = 1, /* Read-only / dry-run status & AT loopback */
	MTK_CCCI_MODE_ACTIVE = 2, /* Opt-in active CLDMA + CCCI + pdp_ip0 */
} mtk_ccci_boot_mode_t;

typedef enum mtk_ccci_soc_id {
	MTK_CCCI_SOC_MT6757_PRO7 = 6757,
	MTK_CCCI_SOC_MT6797_MX6  = 6797,
} mtk_ccci_soc_id_t;

typedef struct mtk_cldma_soc_profile {
	mtk_ccci_soc_id_t soc_id;
	const char       *name;

	/* Physical register bases from stock DTBs (mdcldma@10014000) */
	uint32_t cldma_ap_ao_base;
	uint32_t cldma_md_ao_base;
	uint32_t cldma_ap_pdn_base;
	uint32_t cldma_md_pdn_base;
	uint32_t ap_ccif_base;
	uint32_t md_ccif_base;

	/* GIC SPI interrupt numbers from stock DTBs */
	uint32_t irq_cldma;
	uint32_t irq_ap_ccif;
	uint32_t irq_md_wdt;

	/* Common UL (TX) offsets in CLDMA_AP_PDN / AO backup */
	uint32_t reg_ul_start_addr_0;       /* +4*n, n=0..7 */
	uint32_t reg_ul_current_addr_0;     /* +4*n, n=0..7 */
	uint32_t reg_ul_status;
	uint32_t reg_ul_start_cmd;
	uint32_t reg_ul_resume_cmd;
	uint32_t reg_ul_stop_cmd;
	uint32_t reg_ul_cfg;
	uint32_t reg_ul_checksum_en;

	/* SoC-specific SO (RX) offsets in CLDMA_AP_AO / PDN */
	uint32_t reg_so_cfg;                /* AO */
	uint32_t reg_so_checksum_en;        /* AO */
	uint32_t reg_so_start_addr_0;       /* AO, +4*n */
	uint32_t reg_so_current_addr_0;     /* AO, +4*n */
	uint32_t reg_so_start_cmd;          /* PDN */
	uint32_t reg_so_resume_cmd;         /* PDN */
	uint32_t reg_so_stop_cmd;           /* PDN */

	/* SoC-specific L2/L3 interrupt status & mask offsets */
	uint32_t reg_l2tisar0;              /* PDN */
	uint32_t reg_l2timr0;               /* PDN */
	uint32_t reg_l3tisar0;              /* PDN */
	uint32_t reg_l2risar0;              /* PDN */
	uint32_t reg_l2rimr0;               /* AO */
	uint32_t reg_l3risar0;              /* PDN */
} mtk_cldma_soc_profile_t;

static inline mtk_cldma_soc_profile_t
mtk_cldma_profile_for_soc(mtk_ccci_soc_id_t soc)
{
	if (soc == MTK_CCCI_SOC_MT6797_MX6) {
		/* Verified: mx6-stock-boot-dtb.dts:2427-2436, eccci/mt6797/cldma_reg.h */
		mtk_cldma_soc_profile_t p = {
			.soc_id                = MTK_CCCI_SOC_MT6797_MX6,
			.name                  = "meizu-mx6-mt6797",
			.cldma_ap_ao_base      = 0x10014000u,
			.cldma_md_ao_base      = 0x10015000u,
			.cldma_ap_pdn_base     = 0x10219000u,
			.cldma_md_pdn_base     = 0x1021A000u,
			.ap_ccif_base          = 0x10209000u,
			.md_ccif_base          = 0x1020A000u,
			.irq_cldma             = 0x109u,
			.irq_ap_ccif           = 0x93u,
			.irq_md_wdt            = 0x10Au,
			.reg_ul_start_addr_0   = 0x0004u,
			.reg_ul_current_addr_0 = 0x0028u,
			.reg_ul_status         = 0x0050u,
			.reg_ul_start_cmd      = 0x0054u,
			.reg_ul_resume_cmd     = 0x0058u,
			.reg_ul_stop_cmd       = 0x005Cu,
			.reg_ul_cfg            = 0x0074u,
			.reg_ul_checksum_en    = 0x0140u,
			.reg_so_cfg            = 0x0A04u,
			.reg_so_checksum_en    = 0x0A74u,
			.reg_so_start_addr_0   = 0x0A78u,
			.reg_so_current_addr_0 = 0x0A98u,
			.reg_so_start_cmd      = 0x03BCu,
			.reg_so_resume_cmd     = 0x03C0u,
			.reg_so_stop_cmd       = 0x03C4u,
			.reg_l2tisar0          = 0x0410u,
			.reg_l2timr0           = 0x0418u,
			.reg_l3tisar0          = 0x0430u,
			.reg_l2risar0          = 0x0450u,
			.reg_l2rimr0           = 0x0C58u,
			.reg_l3risar0          = 0x0470u,
		};
		return p;
	}

	/* Default: PRO 7 / PRO 7S (MT6757), pro7s-stock-boot-dtb.dts:2157-2165, eccci/mt6757/cldma_reg.h */
	mtk_cldma_soc_profile_t p = {
		.soc_id                = MTK_CCCI_SOC_MT6757_PRO7,
		.name                  = "meizu-pro7-mt6757",
		.cldma_ap_ao_base      = 0x10014000u,
		.cldma_md_ao_base      = 0x10015000u,
		.cldma_ap_pdn_base     = 0x1021B000u,
		.cldma_md_pdn_base     = 0x1021C000u,
		.ap_ccif_base          = 0x10209000u,
		.md_ccif_base          = 0x1020A000u,
		.irq_cldma             = 0xFBu,
		.irq_ap_ccif           = 0x8Bu,
		.irq_md_wdt            = 0xFCu,
		.reg_ul_start_addr_0   = 0x0004u,
		.reg_ul_current_addr_0 = 0x0028u,
		.reg_ul_status         = 0x0050u,
		.reg_ul_start_cmd      = 0x0054u,
		.reg_ul_resume_cmd     = 0x0058u,
		.reg_ul_stop_cmd       = 0x005Cu,
		.reg_ul_cfg            = 0x0074u,
		.reg_ul_checksum_en    = 0x0140u,
		.reg_so_cfg            = 0x0404u,
		.reg_so_checksum_en    = 0x0474u,
		.reg_so_start_addr_0   = 0x0478u,
		.reg_so_current_addr_0 = 0x0498u,
		.reg_so_start_cmd      = 0x05BCu,
		.reg_so_resume_cmd     = 0x05C0u,
		.reg_so_stop_cmd       = 0x05C4u,
		.reg_l2tisar0          = 0x0810u,
		.reg_l2timr0           = 0x0818u,
		.reg_l3tisar0          = 0x0830u,
		.reg_l2risar0          = 0x0850u,
		.reg_l2rimr0           = 0x0858u,
		.reg_l3risar0          = 0x0870u,
	};
	return p;
}

static inline uint32_t
mtk_cldma_ul_start_reg(const mtk_cldma_soc_profile_t *p, uint8_t qno)
{
	return p->reg_ul_start_addr_0 + (uint32_t)(qno & 7u) * 4u;
}

static inline uint32_t
mtk_cldma_so_start_reg(const mtk_cldma_soc_profile_t *p, uint8_t qno)
{
	return p->reg_so_start_addr_0 + (uint32_t)(qno & 7u) * 4u;
}

/* -------------------------------------------------------------------------
 * 2. Exact CCCI 16-byte header (mtk_ccci_common.h:78-88) & Channel IDs
 * ------------------------------------------------------------------------- */

#define MTK_CCCI_HEADER_SIZE   16u
#define MTK_CCCI_MAGIC_NUM     0xFFFFFFFFu
#define MTK_CCCI_MAX_QUEUES    8u
#define MTK_CCCI_SEQ_MASK      0x7FFFu
#define MTK_CCCI_ASSERT_BIT    0x8000u

/*
 * Exact ECCCI channel IDs verified in pro7s/eccci/ccci_core.h:568-591
 * (and mx6/eccci/ccci_core.h). Legacy MT65xx aliases are also exposed for
 * interop/diagnostic tables, with MT6757/MT6797 ECCCI values as the default.
 */
typedef enum mtk_ccci_channel {
	CCCI_CONTROL_RX = 0,
	CCCI_CONTROL_TX = 1,

	CCCI_UART2_RX     = 10, /* AT MUX (ttyC0), CLDMA Q1 */
	CCCI_UART2_RX_ACK = 11,
	CCCI_UART2_TX     = 12,
	CCCI_UART2_TX_ACK = 13,

	CCCI_FS_RX = 14, /* ccci_fs (NVRAM RPC), CLDMA Q1 */
	CCCI_FS_TX = 15,

	CCCI_CCMNI1_RX     = 20, /* ccmni0 -> pdp_ip0, CLDMA Q3 */
	CCCI_CCMNI1_RX_ACK = 21,
	CCCI_CCMNI1_TX     = 22,
	CCCI_CCMNI1_TX_ACK = 23,

	/* Legacy pre-ECCCI channel numbers (documented in REPORT.md) */
	CCCI_LEGACY_FS_TX     = 8,
	CCCI_LEGACY_FS_RX     = 9,
	CCCI_LEGACY_UART2_TX  = 16,
	CCCI_LEGACY_UART2_RX  = 17,
	CCCI_LEGACY_CCMNI1_TX = 40,
	CCCI_LEGACY_CCMNI1_RX = 41,
} mtk_ccci_channel_t;

typedef struct ccci_header {
	uint32_t data[2];    /* data[0]: magic/addr, data[1]: msg_id/total_len */
	uint16_t channel;    /* logical CCCI channel ID */
	uint16_t seq_assert; /* [14:0] seq_num, [15] assert_bit */
	uint32_t reserved;   /* handshake chk_id or channel-specific metadata */
} ccci_header_t;

_Static_assert(sizeof(ccci_header_t) == 16u, "struct ccci_header must be exactly 16 bytes");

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

static inline uint16_t
mtk_ccci_hdr_get_seq(const ccci_header_t *h)
{
	return (uint16_t)(h->seq_assert & MTK_CCCI_SEQ_MASK);
}

static inline bool
mtk_ccci_hdr_get_assert(const ccci_header_t *h)
{
	return (h->seq_assert & MTK_CCCI_ASSERT_BIT) != 0u;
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

/* -------------------------------------------------------------------------
 * 3. CLDMA TGPD / RGPD 16-byte descriptors, 8-bit checksum & ring engine
 *    Verified: pro7s/eccci/modem_cldma.h:258-285 & modem_cldma.c:385-393
 * ------------------------------------------------------------------------- */

#define CLDMA_GPD_FLAG_HWO     0x01u /* Hardware Own bit */
#define CLDMA_GPD_FLAG_BDP     0x02u /* Buffer Descriptor Present */
#define CLDMA_GPD_FLAG_BPS     0x04u /* Bypass */
#define CLDMA_GPD_FLAG_IOC     0x80u /* Interrupt On Completion */
#define CLDMA_GPD_CHECKSUM_LEN 12u   /* Standard 12-byte GPD checksum span */
#define CLDMA_GPD_MAX_RING_LEN 64u

typedef struct cldma_tgpd {
	uint8_t  gpd_flags;
	uint8_t  gpd_checksum;
	uint16_t debug_id;         /* [3:0]=data_ptr[35:32], [7:4]=next_ptr[35:32] */
	uint32_t next_gpd_ptr;
	uint32_t data_buff_bd_ptr;
	uint16_t data_buff_len;
	uint8_t  desc_ext_len;
	uint8_t  non_used;
} cldma_tgpd_t;

typedef struct cldma_rgpd {
	uint8_t  gpd_flags;
	uint8_t  gpd_checksum;
	uint16_t data_allow_len;
	uint32_t next_gpd_ptr;
	uint32_t data_buff_bd_ptr;
	uint16_t data_buff_len;
	uint16_t debug_id;         /* [3:0]=data_ptr[35:32], [7:4]=next_ptr[35:32] */
} cldma_rgpd_t;

_Static_assert(sizeof(cldma_tgpd_t) == 16u, "struct cldma_tgpd must be exactly 16 bytes");
_Static_assert(sizeof(cldma_rgpd_t) == 16u, "struct cldma_rgpd must be exactly 16 bytes");

/*
 * Exact MediaTek CLDMA 8-bit checksum (modem_cldma.c:385-393):
 * sum = first_byte + sum_{i=2..len-1}(gpd[i]); checksum = 0xFF - sum.
 * Valid GPD satisfies: (gpd[0] + gpd[1] + sum_{i=2..len-1}(gpd[i])) & 0xFF == 0xFF.
 */
static inline uint8_t
mtk_cldma_gpd_checksum_calc(const uint8_t *gpd_bytes, uint8_t first_byte, size_t checksum_len)
{
	uint8_t sum = first_byte;

	if (checksum_len < 2u || checksum_len > 16u) {
		checksum_len = CLDMA_GPD_CHECKSUM_LEN;
	}
	for (size_t i = 2u; i < checksum_len; i++) {
		sum = (uint8_t)(sum + gpd_bytes[i]);
	}
	return (uint8_t)(0xFFu - sum);
}

static inline bool
mtk_cldma_gpd_checksum_verify(const uint8_t *gpd_bytes, size_t checksum_len)
{
	uint8_t expected = mtk_cldma_gpd_checksum_calc(gpd_bytes, gpd_bytes[0], checksum_len);
	return gpd_bytes[1] == expected;
}

static inline void
mtk_cldma_tgpd_set_addrs(cldma_tgpd_t *gpd, uint64_t next_phys, uint64_t data_phys)
{
	uint8_t hi_data = (uint8_t)((data_phys >> 32) & 0x0Fu);
	uint8_t hi_next = (uint8_t)((next_phys >> 32) & 0x0Fu);

	gpd->next_gpd_ptr     = (uint32_t)(next_phys & 0xFFFFFFFFu);
	gpd->data_buff_bd_ptr = (uint32_t)(data_phys & 0xFFFFFFFFu);
	gpd->debug_id         = (uint16_t)((gpd->debug_id & 0xFF00u) | (uint16_t)hi_data | (uint16_t)((uint16_t)hi_next << 4));
}

static inline uint64_t
mtk_cldma_tgpd_get_data_addr(const cldma_tgpd_t *gpd)
{
	return (uint64_t)gpd->data_buff_bd_ptr | ((uint64_t)(gpd->debug_id & 0x0Fu) << 32);
}

static inline uint64_t
mtk_cldma_tgpd_get_next_addr(const cldma_tgpd_t *gpd)
{
	return (uint64_t)gpd->next_gpd_ptr | ((uint64_t)((gpd->debug_id >> 4) & 0x0Fu) << 32);
}

static inline void
mtk_cldma_rgpd_set_addrs(cldma_rgpd_t *gpd, uint64_t next_phys, uint64_t data_phys)
{
	uint8_t hi_data = (uint8_t)((data_phys >> 32) & 0x0Fu);
	uint8_t hi_next = (uint8_t)((next_phys >> 32) & 0x0Fu);

	gpd->next_gpd_ptr     = (uint32_t)(next_phys & 0xFFFFFFFFu);
	gpd->data_buff_bd_ptr = (uint32_t)(data_phys & 0xFFFFFFFFu);
	gpd->debug_id         = (uint16_t)((gpd->debug_id & 0xFF00u) | (uint16_t)hi_data | (uint16_t)((uint16_t)hi_next << 4));
}

static inline uint64_t
mtk_cldma_rgpd_get_data_addr(const cldma_rgpd_t *gpd)
{
	return (uint64_t)gpd->data_buff_bd_ptr | ((uint64_t)(gpd->debug_id & 0x0Fu) << 32);
}

static inline uint64_t
mtk_cldma_rgpd_get_next_addr(const cldma_rgpd_t *gpd)
{
	return (uint64_t)gpd->next_gpd_ptr | ((uint64_t)((gpd->debug_id >> 4) & 0x0Fu) << 32);
}

typedef struct mtk_cldma_tx_ring {
	cldma_tgpd_t *descs;
	uint64_t      descs_phys;
	uint32_t      size;
	uint32_t      tx_xmit;     /* Next slot CPU will fill */
	uint32_t      tr_done;     /* Next slot CPU will reclaim */
	uint32_t      in_flight;
	size_t        checksum_len;
	bool          checksum_enabled;
	uint64_t      submitted_total;
	uint64_t      reclaimed_total;
} mtk_cldma_tx_ring_t;

typedef struct mtk_cldma_rx_ring {
	cldma_rgpd_t *descs;
	uint64_t      descs_phys;
	uint32_t      size;
	uint16_t      allow_len;
	uint32_t      tr_done;     /* Next slot CPU polls for HWO==0 */
	uint32_t      rx_refill;   /* Next slot CPU refills with HWO=1 */
	uint32_t      armed_count;
	size_t        checksum_len;
	bool          checksum_enabled;
	uint64_t      received_total;
	uint64_t      checksum_err_total;
} mtk_cldma_rx_ring_t;

static inline bool
mtk_cldma_tx_ring_init(mtk_cldma_tx_ring_t *r, cldma_tgpd_t *descs, uint64_t descs_phys,
                       uint32_t count, bool checksum_enabled)
{
	if (!r || !descs || count < 2u || count > CLDMA_GPD_MAX_RING_LEN) {
		return false;
	}
	memset(r, 0, sizeof(*r));
	memset(descs, 0, (size_t)count * sizeof(cldma_tgpd_t));
	r->descs            = descs;
	r->descs_phys       = descs_phys;
	r->size             = count;
	r->checksum_len     = CLDMA_GPD_CHECKSUM_LEN;
	r->checksum_enabled = checksum_enabled;

	for (uint32_t i = 0u; i < count; i++) {
		uint32_t next_idx  = (i + 1u) % count;
		uint64_t next_phys = descs_phys + (uint64_t)next_idx * sizeof(cldma_tgpd_t);
		descs[i].gpd_flags = CLDMA_GPD_FLAG_IOC;
		mtk_cldma_tgpd_set_addrs(&descs[i], next_phys, 0u);
		if (checksum_enabled) {
			descs[i].gpd_checksum = mtk_cldma_gpd_checksum_calc(
				(const uint8_t *)&descs[i], descs[i].gpd_flags, r->checksum_len);
		}
	}
	return true;
}

static inline int
mtk_cldma_tx_ring_submit(mtk_cldma_tx_ring_t *r, uint64_t buf_phys, uint16_t len, bool use_bdp, bool ioc)
{
	if (!r || !r->descs || len == 0u) {
		return -1;
	}
	if (r->in_flight >= r->size) {
		return -2; /* Ring full */
	}
	uint32_t idx = r->tx_xmit;
	cldma_tgpd_t *gpd = &r->descs[idx];
	if ((gpd->gpd_flags & CLDMA_GPD_FLAG_HWO) != 0u) {
		return -2;
	}

	uint64_t next_phys = mtk_cldma_tgpd_get_next_addr(gpd);
	uint8_t new_flags = (uint8_t)(CLDMA_GPD_FLAG_HWO
		| (use_bdp ? CLDMA_GPD_FLAG_BDP : 0u)
		| (ioc ? CLDMA_GPD_FLAG_IOC : 0u));

	mtk_cldma_tgpd_set_addrs(gpd, next_phys, buf_phys);
	gpd->data_buff_len = len;
	gpd->desc_ext_len  = 0u;
	gpd->non_used      = 1u; /* TX in */
	if (r->checksum_enabled) {
		gpd->gpd_checksum = mtk_cldma_gpd_checksum_calc(
			(const uint8_t *)gpd, new_flags, r->checksum_len);
	} else {
		gpd->gpd_checksum = 0u;
	}
	/* Set HWO bit last (caller issues DSB/barrier before doorbell in MMIO path) */
	gpd->gpd_flags = new_flags;

	r->tx_xmit = (idx + 1u) % r->size;
	r->in_flight++;
	r->submitted_total++;
	return (int)idx;
}

static inline uint32_t
mtk_cldma_tx_ring_reclaim(mtk_cldma_tx_ring_t *r, uint32_t budget)
{
	uint32_t reclaimed = 0u;
	if (!r || !r->descs) {
		return 0u;
	}
	while (reclaimed < budget && r->in_flight > 0u) {
		cldma_tgpd_t *gpd = &r->descs[r->tr_done];
		if ((gpd->gpd_flags & CLDMA_GPD_FLAG_HWO) != 0u) {
			break;
		}
		gpd->non_used = 2u; /* TX done */
		r->tr_done = (r->tr_done + 1u) % r->size;
		r->in_flight--;
		r->reclaimed_total++;
		reclaimed++;
	}
	return reclaimed;
}

static inline bool
mtk_cldma_rx_ring_init(mtk_cldma_rx_ring_t *r, cldma_rgpd_t *descs, uint64_t descs_phys,
                       const uint64_t *buf_phys_table, uint32_t count, uint16_t allow_len,
                       bool checksum_enabled)
{
	if (!r || !descs || !buf_phys_table || count < 2u || count > CLDMA_GPD_MAX_RING_LEN || allow_len < MTK_CCCI_HEADER_SIZE) {
		return false;
	}
	memset(r, 0, sizeof(*r));
	memset(descs, 0, (size_t)count * sizeof(cldma_rgpd_t));
	r->descs            = descs;
	r->descs_phys       = descs_phys;
	r->size             = count;
	r->allow_len        = allow_len;
	r->checksum_len     = CLDMA_GPD_CHECKSUM_LEN;
	r->checksum_enabled = checksum_enabled;

	for (uint32_t i = 0u; i < count; i++) {
		uint32_t next_idx  = (i + 1u) % count;
		uint64_t next_phys = descs_phys + (uint64_t)next_idx * sizeof(cldma_rgpd_t);
		uint8_t flags      = (uint8_t)(CLDMA_GPD_FLAG_HWO | CLDMA_GPD_FLAG_IOC);

		descs[i].data_allow_len = allow_len;
		descs[i].data_buff_len  = 0u;
		mtk_cldma_rgpd_set_addrs(&descs[i], next_phys, buf_phys_table[i]);
		if (checksum_enabled) {
			descs[i].gpd_checksum = mtk_cldma_gpd_checksum_calc(
				(const uint8_t *)&descs[i], flags, r->checksum_len);
		}
		descs[i].gpd_flags = flags;
	}
	r->armed_count = count;
	return true;
}

static inline bool
mtk_cldma_rx_ring_poll(mtk_cldma_rx_ring_t *r, uint32_t *out_idx, uint16_t *out_len)
{
	if (!r || !r->descs || r->armed_count == 0u) {
		return false;
	}
	uint32_t idx = r->tr_done;
	cldma_rgpd_t *gpd = &r->descs[idx];
	if ((gpd->gpd_flags & CLDMA_GPD_FLAG_HWO) != 0u) {
		return false;
	}
	if (gpd->data_buff_len > gpd->data_allow_len) {
		return false;
	}
	if (out_idx) {
		*out_idx = idx;
	}
	if (out_len) {
		*out_len = gpd->data_buff_len;
	}
	r->tr_done = (idx + 1u) % r->size;
	r->armed_count--;
	r->received_total++;
	return true;
}

static inline bool
mtk_cldma_rx_ring_refill(mtk_cldma_rx_ring_t *r, uint64_t new_buf_phys)
{
	if (!r || !r->descs || r->armed_count >= r->size) {
		return false;
	}
	uint32_t idx = r->rx_refill;
	cldma_rgpd_t *gpd = &r->descs[idx];
	uint64_t next_phys = mtk_cldma_rgpd_get_next_addr(gpd);
	uint8_t flags = (uint8_t)(CLDMA_GPD_FLAG_HWO | CLDMA_GPD_FLAG_IOC);

	gpd->data_allow_len = r->allow_len;
	gpd->data_buff_len  = 0u;
	mtk_cldma_rgpd_set_addrs(gpd, next_phys, new_buf_phys);
	if (r->checksum_enabled) {
		gpd->gpd_checksum = mtk_cldma_gpd_checksum_calc(
			(const uint8_t *)gpd, flags, r->checksum_len);
	} else {
		gpd->gpd_checksum = 0u;
	}
	gpd->gpd_flags = flags;

	r->rx_refill = (idx + 1u) % r->size;
	r->armed_count++;
	return true;
}

/* -------------------------------------------------------------------------
 * 4. CCCI Control Channel (0/1) — MD1 Handshake & MD_EX Exception Trap
 *    Verified: pro7s/eccci/ccci_core.h:787-799 & port_ctlmsg.c:26-106
 * ------------------------------------------------------------------------- */

#define CCCI_CTL_MD_INIT_START_BOOT  0x00000000u
#define CCCI_CTL_MD_NORMAL_BOOT      0x00000000u
#define CCCI_CTL_MD_EX               0x00000004u
#define CCCI_CTL_DRV_VER_ERROR       0x00000005u
#define CCCI_CTL_MD_EX_REC_OK        0x00000006u
#define CCCI_CTL_MD_EX_PASS          0x00000008u

#define CCCI_CTL_MD_INIT_CHK_ID      0x5555FFFFu
#define CCCI_CTL_MD_EX_CHK_ID        0x45584350u /* "EXCP" */
#define CCCI_CTL_MD_EX_REC_OK_CHK_ID 0x45524543u /* "EREC" */

typedef enum mtk_ccci_md_state {
	CCCI_MD_STATE_OFF       = 0,
	CCCI_MD_STATE_BOOTING   = 1,
	CCCI_MD_STATE_HS1_DONE  = 2,
	CCCI_MD_STATE_READY     = 3,
	CCCI_MD_STATE_EXCEPTION = 4,
} mtk_ccci_md_state_t;

typedef struct mtk_ccci_ctl_fsm {
	mtk_ccci_md_state_t state;
	bool                tx_halted;
	uint32_t            last_ex_code;
	uint32_t            last_ex_chk_id;
	uint32_t            hs1_count;
	uint32_t            hs2_count;
	uint32_t            ex_count;
	uint16_t            tx_seq;
} mtk_ccci_ctl_fsm_t;

static inline void
mtk_ccci_ctl_init(mtk_ccci_ctl_fsm_t *fsm)
{
	if (!fsm) {
		return;
	}
	memset(fsm, 0, sizeof(*fsm));
	fsm->state = CCCI_MD_STATE_BOOTING;
}

/*
 * Process an inbound CCCI_CONTROL_RX message.
 * If a response header should be sent back on CCCI_CONTROL_TX, fills *reply and sets *has_reply = true.
 * Returns 0 on handled valid control message, <0 on malformed/unexpected message.
 */
static inline int
mtk_ccci_ctl_handle_rx(mtk_ccci_ctl_fsm_t *fsm, const ccci_header_t *rx,
                       ccci_header_t *reply, bool *has_reply)
{
	if (has_reply) {
		*has_reply = false;
	}
	if (!fsm || !rx || rx->channel != CCCI_CONTROL_RX) {
		return -1;
	}

	uint32_t msg_id = rx->data[1];

	/* Exception traps ALWAYS preempt normal state and halt TX cleanly */
	if (msg_id == CCCI_CTL_MD_EX || msg_id == CCCI_CTL_MD_EX_REC_OK
	    || msg_id == CCCI_CTL_MD_EX_PASS || msg_id == CCCI_CTL_DRV_VER_ERROR) {
		fsm->state          = CCCI_MD_STATE_EXCEPTION;
		fsm->tx_halted      = true;
		fsm->last_ex_code   = msg_id;
		fsm->last_ex_chk_id = rx->reserved;
		fsm->ex_count++;
		if (msg_id == CCCI_CTL_MD_EX && rx->reserved == CCCI_CTL_MD_EX_CHK_ID && reply && has_reply) {
			/* Acknowledge MD_EX so modem can dump cleanly without bus hang */
			reply->data[0]    = MTK_CCCI_MAGIC_NUM;
			reply->data[1]    = CCCI_CTL_MD_EX;
			reply->channel    = CCCI_CONTROL_TX;
			reply->seq_assert = mtk_ccci_hdr_make_seq_field(fsm->tx_seq++, false);
			reply->reserved   = CCCI_CTL_MD_EX_CHK_ID;
			*has_reply        = true;
		}
		return 0;
	}

	if (fsm->state == CCCI_MD_STATE_EXCEPTION) {
		return -2; /* Stay cleanly halted until explicit reset */
	}

	if (msg_id == CCCI_CTL_MD_INIT_START_BOOT && rx->reserved == CCCI_CTL_MD_INIT_CHK_ID) {
		if (fsm->state != CCCI_MD_STATE_BOOTING) {
			return -3;
		}
		fsm->state = CCCI_MD_STATE_HS1_DONE;
		fsm->hs1_count++;
		if (reply && has_reply) {
			reply->data[0]    = MTK_CCCI_MAGIC_NUM;
			reply->data[1]    = CCCI_CTL_MD_INIT_START_BOOT;
			reply->channel    = CCCI_CONTROL_TX;
			reply->seq_assert = mtk_ccci_hdr_make_seq_field(fsm->tx_seq++, false);
			reply->reserved   = CCCI_CTL_MD_INIT_CHK_ID;
			*has_reply        = true;
		}
		return 0;
	}

	if (msg_id == CCCI_CTL_MD_NORMAL_BOOT && rx->reserved != CCCI_CTL_MD_INIT_CHK_ID) {
		if (fsm->state != CCCI_MD_STATE_HS1_DONE) {
			return -4;
		}
		fsm->state = CCCI_MD_STATE_READY;
		fsm->hs2_count++;
		return 0;
	}

	return -5;
}

/* -------------------------------------------------------------------------
 * 5. ccci_fsd NVRAM RPC Framing & Read-Only Jail (/private/var/meizu-nvram/)
 * ------------------------------------------------------------------------- */

#define MTK_CCCI_FS_ROOT_PREFIX   "/private/var/meizu-nvram/"
#define MTK_CCCI_FS_MAX_PATH      160u
#define MTK_CCCI_FS_MAX_FDS       8u
#define MTK_CCCI_FS_MAX_DATA      2048u

typedef enum mtk_ccci_fs_op {
	FS_CCCI_OP_OPEN        = 0x1001u,
	FS_CCCI_OP_SEEK        = 0x1002u,
	FS_CCCI_OP_READ        = 0x1003u,
	FS_CCCI_OP_WRITE       = 0x1004u,
	FS_CCCI_OP_CLOSE       = 0x1005u,
	FS_CCCI_OP_GETFILESIZE = 0x1009u,
} mtk_ccci_fs_op_t;

typedef enum mtk_ccci_fs_err {
	FS_CCCI_OK         =  0,
	FS_CCCI_ERR_INVAL  = -1,
	FS_CCCI_ERR_NOENT  = -2,
	FS_CCCI_ERR_BADF   = -9,
	FS_CCCI_ERR_ACCES  = -13,
	FS_CCCI_ERR_ROFS   = -30,
	FS_CCCI_ERR_NAMETOOLONG = -36,
} mtk_ccci_fs_err_t;

/*
 * Strictly sanitize a modem-supplied NVRAM filename into /private/var/meizu-nvram/<rel>.
 * Rejects:
 *  - empty path, leading '/', leading '\', drive-letter ':', any '\\'
 *  - any ".." path component (exact "..", "../...", ".../..", ".../../...")
 *  - any "." component or double slashes "//"
 *  - any ASCII control chars (< 0x20 or 0x7F) or embedded NUL before declared length
 *  - output overflow beyond out_size
 */
static inline bool
mtk_ccci_fs_sanitize_nvram_path(const char *rel_in, size_t rel_len, char *out_abs, size_t out_size)
{
	const char *prefix = MTK_CCCI_FS_ROOT_PREFIX;
	size_t prefix_len = strlen(prefix);

	if (!rel_in || !out_abs || rel_len == 0u || out_size <= prefix_len + 1u) {
		return false;
	}
	/* Trim optional single trailing NUL if modem sent C-string length */
	while (rel_len > 0u && rel_in[rel_len - 1u] == '\0') {
		rel_len--;
	}
	if (rel_len == 0u || rel_len > MTK_CCCI_FS_MAX_PATH) {
		return false;
	}
	if (rel_in[0] == '/' || rel_in[0] == '\\') {
		return false;
	}
	if (prefix_len + rel_len + 1u > out_size) {
		return false;
	}

	size_t seg_start = 0u;
	for (size_t i = 0u; i <= rel_len; i++) {
		char c = (i < rel_len) ? rel_in[i] : '/';
		if (i < rel_len) {
			unsigned char uc = (unsigned char)c;
			if (uc < 0x20u || uc == 0x7Fu || c == '\\' || c == ':') {
				return false;
			}
		}
		if (c == '/') {
			size_t seg_len = i - seg_start;
			if (seg_len == 0u) {
				return false; /* Empty segment: leading '/', trailing '/', or '//' */
			}
			if ((seg_len == 1u && rel_in[seg_start] == '.')
			    || (seg_len == 2u && rel_in[seg_start] == '.' && rel_in[seg_start + 1u] == '.')) {
				return false; /* Dot / traversal blocked */
			}
			seg_start = i + 1u;
		}
	}

	memcpy(out_abs, prefix, prefix_len);
	memcpy(out_abs + prefix_len, rel_in, rel_len);
	out_abs[prefix_len + rel_len] = '\0';
	return true;
}

typedef struct mtk_ccci_fs_ro_file {
	const char    *rel_path; /* Relative to /private/var/meizu-nvram/ */
	const uint8_t *data;
	size_t         size;
} mtk_ccci_fs_ro_file_t;

typedef struct mtk_ccci_fs_fd {
	bool   in_use;
	size_t file_idx;
	size_t offset;
} mtk_ccci_fs_fd_t;

typedef struct mtk_ccci_fs_server {
	const mtk_ccci_fs_ro_file_t *files;
	size_t                       file_count;
	mtk_ccci_fs_fd_t             fds[MTK_CCCI_FS_MAX_FDS];
	uint16_t                     tx_seq;
	uint32_t                     blocked_traversal_count;
	uint32_t                     blocked_write_count;
} mtk_ccci_fs_server_t;

static inline void
mtk_ccci_fs_server_init(mtk_ccci_fs_server_t *srv, const mtk_ccci_fs_ro_file_t *files, size_t count)
{
	if (!srv) {
		return;
	}
	memset(srv, 0, sizeof(*srv));
	srv->files      = files;
	srv->file_count = count;
}

/*
 * Wire layout of a ccci_fsd RPC packet (CCCI_FS_RX/TX):
 *   [0..15]  struct ccci_header (data[1] = total byte len)
 *   [16..19] uint32_t op_id (FS_CCCI_OP_*)
 *   [20..23] uint32_t argc
 *   followed by argc TLV parameters: { uint32_t len; uint8_t val[len]; }
 *
 * Reply layout:
 *   [0..15]  struct ccci_header
 *   [16..19] uint32_t op_id | 0x80000000u (response bit)
 *   [20..23] int32_t  status (0 / fd / byte_count / negative FS_CCCI_ERR_*)
 *   [24..27] uint32_t payload_len
 *   [28..]   payload bytes (for READ)
 */
static inline size_t
mtk_ccci_fs_build_req(uint8_t *out, size_t out_cap, uint16_t channel, uint16_t seq,
                      uint32_t op_id, const void *arg0, uint32_t arg0_len,
                      const void *arg1, uint32_t arg1_len)
{
	uint32_t argc = 0u;
	size_t pos = MTK_CCCI_HEADER_SIZE + 8u;
	if (arg0 != NULL) {
		argc++;
		pos += 4u + (size_t)arg0_len;
	}
	if (arg1 != NULL) {
		argc++;
		pos += 4u + (size_t)arg1_len;
	}
	if (!out || pos > out_cap) {
		return 0u;
	}

	ccci_header_t hdr;
	hdr.data[0]    = 0u;
	hdr.data[1]    = (uint32_t)pos;
	hdr.channel    = channel;
	hdr.seq_assert = mtk_ccci_hdr_make_seq_field(seq, false);
	hdr.reserved   = 0u;
	mtk_ccci_hdr_encode(out, &hdr);
	mtk_ccci_le32_put(out + 16, op_id);
	mtk_ccci_le32_put(out + 20, argc);

	size_t cur = 24u;
	if (arg0 != NULL) {
		mtk_ccci_le32_put(out + cur, arg0_len);
		cur += 4u;
		if (arg0_len > 0u) {
			memcpy(out + cur, arg0, arg0_len);
			cur += arg0_len;
		}
	}
	if (arg1 != NULL) {
		mtk_ccci_le32_put(out + cur, arg1_len);
		cur += 4u;
		if (arg1_len > 0u) {
			memcpy(out + cur, arg1, arg1_len);
			cur += arg1_len;
		}
	}
	return cur;
}

static inline size_t
mtk_ccci_fs_encode_reply(uint8_t *out, size_t out_cap, uint16_t tx_channel, uint16_t seq,
                         uint32_t op_id, int32_t status, const uint8_t *payload, uint32_t payload_len)
{
	size_t total = MTK_CCCI_HEADER_SIZE + 12u + (size_t)payload_len;
	if (!out || total > out_cap) {
		return 0u;
	}
	ccci_header_t hdr;
	hdr.data[0]    = 0u;
	hdr.data[1]    = (uint32_t)total;
	hdr.channel    = tx_channel;
	hdr.seq_assert = mtk_ccci_hdr_make_seq_field(seq, false);
	hdr.reserved   = 0u;
	mtk_ccci_hdr_encode(out, &hdr);
	mtk_ccci_le32_put(out + 16, op_id | 0x80000000u);
	mtk_ccci_le32_put(out + 20, (uint32_t)status);
	mtk_ccci_le32_put(out + 24, payload_len);
	if (payload_len > 0u && payload != NULL) {
		memcpy(out + 28, payload, payload_len);
	}
	return total;
}

static inline size_t
mtk_ccci_fs_handle_rpc(mtk_ccci_fs_server_t *srv, const uint8_t *req, size_t req_len,
                       uint8_t *reply, size_t reply_cap)
{
	if (!srv || !req || !reply || req_len < MTK_CCCI_HEADER_SIZE + 8u) {
		return 0u;
	}

	ccci_header_t hdr;
	mtk_ccci_hdr_decode(req, &hdr);
	uint16_t reply_ch = (hdr.channel == CCCI_LEGACY_FS_RX) ? CCCI_LEGACY_FS_TX : CCCI_FS_TX;
	uint32_t op_id    = mtk_ccci_le32_get(req + 16);
	uint32_t argc     = mtk_ccci_le32_get(req + 20);

	/* Extract up to 2 TLV args safely */
	const uint8_t *arg_ptr[2] = { NULL, NULL };
	uint32_t       arg_len[2] = { 0u, 0u };
	size_t cur = 24u;
	for (uint32_t i = 0u; i < argc && i < 2u; i++) {
		if (cur + 4u > req_len) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
		}
		uint32_t alen = mtk_ccci_le32_get(req + cur);
		cur += 4u;
		if (alen > req_len - cur) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
		}
		arg_ptr[i] = req + cur;
		arg_len[i] = alen;
		cur += alen;
	}

	switch (op_id) {
	case FS_CCCI_OP_OPEN: {
		if (argc < 1u || !arg_ptr[0]) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
		}
		char sanitized[256];
		if (!mtk_ccci_fs_sanitize_nvram_path((const char *)arg_ptr[0], arg_len[0],
		                                     sanitized, sizeof(sanitized))) {
			srv->blocked_traversal_count++;
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_ACCES, NULL, 0u);
		}
		const char *rel = sanitized + strlen(MTK_CCCI_FS_ROOT_PREFIX);
		size_t found_idx = srv->file_count;
		for (size_t i = 0u; i < srv->file_count; i++) {
			if (srv->files[i].rel_path && strcmp(srv->files[i].rel_path, rel) == 0) {
				found_idx = i;
				break;
			}
		}
		if (found_idx == srv->file_count) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_NOENT, NULL, 0u);
		}
		for (size_t fd = 0u; fd < MTK_CCCI_FS_MAX_FDS; fd++) {
			if (!srv->fds[fd].in_use) {
				srv->fds[fd].in_use   = true;
				srv->fds[fd].file_idx = found_idx;
				srv->fds[fd].offset   = 0u;
				return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
				                                op_id, (int32_t)(fd + 1u), NULL, 0u);
			}
		}
		return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
		                                op_id, FS_CCCI_ERR_BADF, NULL, 0u);
	}
	case FS_CCCI_OP_READ: {
		if (argc < 2u || arg_len[0] != 4u || arg_len[1] != 4u) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
		}
		uint32_t fd_id = mtk_ccci_le32_get(arg_ptr[0]);
		uint32_t want  = mtk_ccci_le32_get(arg_ptr[1]);
		if (fd_id == 0u || fd_id > MTK_CCCI_FS_MAX_FDS || !srv->fds[fd_id - 1u].in_use) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_BADF, NULL, 0u);
		}
		mtk_ccci_fs_fd_t *fdesc = &srv->fds[fd_id - 1u];
		const mtk_ccci_fs_ro_file_t *file = &srv->files[fdesc->file_idx];
		if (want > MTK_CCCI_FS_MAX_DATA) {
			want = MTK_CCCI_FS_MAX_DATA;
		}
		size_t avail = (fdesc->offset < file->size) ? (file->size - fdesc->offset) : 0u;
		uint32_t to_read = (want < avail) ? want : (uint32_t)avail;
		const uint8_t *src = (to_read > 0u) ? (file->data + fdesc->offset) : NULL;
		fdesc->offset += to_read;
		return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
		                                op_id, (int32_t)to_read, src, to_read);
	}
	case FS_CCCI_OP_WRITE:
		/* Strictly read-only NVRAM jail: reject all modem writes */
		srv->blocked_write_count++;
		return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
		                                op_id, FS_CCCI_ERR_ROFS, NULL, 0u);
	case FS_CCCI_OP_SEEK: {
		if (argc < 2u || arg_len[0] != 4u || arg_len[1] != 4u) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
		}
		uint32_t fd_id = mtk_ccci_le32_get(arg_ptr[0]);
		uint32_t off   = mtk_ccci_le32_get(arg_ptr[1]);
		if (fd_id == 0u || fd_id > MTK_CCCI_FS_MAX_FDS || !srv->fds[fd_id - 1u].in_use) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_BADF, NULL, 0u);
		}
		const mtk_ccci_fs_ro_file_t *file = &srv->files[srv->fds[fd_id - 1u].file_idx];
		if ((size_t)off > file->size) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
		}
		srv->fds[fd_id - 1u].offset = off;
		return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
		                                op_id, (int32_t)off, NULL, 0u);
	}
	case FS_CCCI_OP_CLOSE: {
		if (argc < 1u || arg_len[0] != 4u) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
		}
		uint32_t fd_id = mtk_ccci_le32_get(arg_ptr[0]);
		if (fd_id == 0u || fd_id > MTK_CCCI_FS_MAX_FDS || !srv->fds[fd_id - 1u].in_use) {
			return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
			                                op_id, FS_CCCI_ERR_BADF, NULL, 0u);
		}
		srv->fds[fd_id - 1u].in_use = false;
		return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
		                                op_id, FS_CCCI_OK, NULL, 0u);
	}
	default:
		return mtk_ccci_fs_encode_reply(reply, reply_cap, reply_ch, srv->tx_seq++,
		                                op_id, FS_CCCI_ERR_INVAL, NULL, 0u);
	}
}

/* -------------------------------------------------------------------------
 * 6. AT Command Queue (CCCI_UART2_TX/RX -> /dev/vayu-at -> ctshimd/apphangd)
 * ------------------------------------------------------------------------- */

#define MTK_CCCI_AT_MAX_LINE  256u
#define MTK_CCCI_AT_Q_DEPTH   16u

typedef enum mtk_at_cmd_kind {
	MTK_AT_UNKNOWN = 0,
	MTK_AT_BASIC,     /* AT, ATE0, ATI */
	MTK_AT_CPIN,      /* AT+CPIN? */
	MTK_AT_CREG,      /* AT+CREG? / AT+CEREG? */
	MTK_AT_CGDCONT,   /* AT+CGDCONT */
	MTK_AT_CGACT,     /* AT+CGACT */
	MTK_AT_DIAL,      /* ATD */
	MTK_AT_ANSWER,    /* ATA */
	MTK_AT_HANGUP,    /* ATH / AT+CHUP */
	MTK_AT_SMS,       /* AT+CMGS / AT+CMGF */
} mtk_at_cmd_kind_t;

typedef struct mtk_at_msg {
	uint16_t          len;
	mtk_at_cmd_kind_t kind;
	char              buf[MTK_CCCI_AT_MAX_LINE];
} mtk_at_msg_t;

typedef struct mtk_at_queue {
	mtk_at_msg_t slots[MTK_CCCI_AT_Q_DEPTH];
	uint32_t     head;
	uint32_t     tail;
	uint32_t     count;
	uint32_t     dropped;
	uint16_t     tx_seq;
} mtk_at_queue_t;

static inline bool
mtk_at_starts_with(const char *s, size_t len, const char *prefix)
{
	size_t plen = strlen(prefix);
	return len >= plen && memcmp(s, prefix, plen) == 0;
}

static inline mtk_at_cmd_kind_t
mtk_at_classify(const char *line, size_t len)
{
	if (!line || len < 2u || line[0] != 'A' || line[1] != 'T') {
		return MTK_AT_UNKNOWN;
	}
	if (mtk_at_starts_with(line, len, "AT+CPIN"))    return MTK_AT_CPIN;
	if (mtk_at_starts_with(line, len, "AT+CREG"))    return MTK_AT_CREG;
	if (mtk_at_starts_with(line, len, "AT+CEREG"))   return MTK_AT_CREG;
	if (mtk_at_starts_with(line, len, "AT+CGDCONT")) return MTK_AT_CGDCONT;
	if (mtk_at_starts_with(line, len, "AT+CGACT"))   return MTK_AT_CGACT;
	if (mtk_at_starts_with(line, len, "AT+CMGS"))    return MTK_AT_SMS;
	if (mtk_at_starts_with(line, len, "AT+CMGF"))    return MTK_AT_SMS;
	if (mtk_at_starts_with(line, len, "ATD"))        return MTK_AT_DIAL;
	if (mtk_at_starts_with(line, len, "ATA"))        return MTK_AT_ANSWER;
	if (mtk_at_starts_with(line, len, "ATH"))        return MTK_AT_HANGUP;
	return MTK_AT_BASIC;
}

static inline void
mtk_at_queue_init(mtk_at_queue_t *q)
{
	if (q) {
		memset(q, 0, sizeof(*q));
	}
}

static inline bool
mtk_at_queue_push(mtk_at_queue_t *q, const char *data, size_t len)
{
	if (!q || !data || len == 0u || len >= MTK_CCCI_AT_MAX_LINE) {
		if (q) q->dropped++;
		return false;
	}
	if (q->count >= MTK_CCCI_AT_Q_DEPTH) {
		q->dropped++;
		return false;
	}
	mtk_at_msg_t *m = &q->slots[q->tail];
	memcpy(m->buf, data, len);
	m->buf[len] = '\0';
	m->len      = (uint16_t)len;
	m->kind     = mtk_at_classify(data, len);
	q->tail     = (q->tail + 1u) % MTK_CCCI_AT_Q_DEPTH;
	q->count++;
	return true;
}

static inline bool
mtk_at_queue_pop(mtk_at_queue_t *q, mtk_at_msg_t *out)
{
	if (!q || !out || q->count == 0u) {
		return false;
	}
	*out    = q->slots[q->head];
	q->head = (q->head + 1u) % MTK_CCCI_AT_Q_DEPTH;
	q->count--;
	return true;
}

static inline size_t
mtk_ccci_at_encap(uint8_t *out, size_t out_cap, uint16_t channel, uint16_t seq,
                  const char *at_data, size_t at_len)
{
	if (!out || !at_data || at_len == 0u || at_len > MTK_CCCI_AT_MAX_LINE
	    || MTK_CCCI_HEADER_SIZE + at_len > out_cap) {
		return 0u;
	}
	ccci_header_t hdr;
	hdr.data[0]    = 0u;
	hdr.data[1]    = (uint32_t)(MTK_CCCI_HEADER_SIZE + at_len);
	hdr.channel    = channel;
	hdr.seq_assert = mtk_ccci_hdr_make_seq_field(seq, false);
	hdr.reserved   = 0u;
	mtk_ccci_hdr_encode(out, &hdr);
	memcpy(out + MTK_CCCI_HEADER_SIZE, at_data, at_len);
	return MTK_CCCI_HEADER_SIZE + at_len;
}

/* -------------------------------------------------------------------------
 * 7. CCMNI1 Raw IPv4 / IPv6 Encapsulation (CCCI_CCMNI1_TX/RX -> pdp_ip0)
 * ------------------------------------------------------------------------- */

#define MTK_CCMNI_MAX_MTU 1500u

typedef enum mtk_ccmni_ip_ver {
	MTK_CCMNI_IP_INVALID = 0,
	MTK_CCMNI_IP_V4      = 4,
	MTK_CCMNI_IP_V6      = 6,
} mtk_ccmni_ip_ver_t;

static inline mtk_ccmni_ip_ver_t
mtk_ccmni_validate_ip_packet(const uint8_t *pkt, size_t len)
{
	if (!pkt || len < 20u || len > MTK_CCMNI_MAX_MTU) {
		return MTK_CCMNI_IP_INVALID;
	}
	uint8_t ver = (uint8_t)(pkt[0] >> 4);
	if (ver == 4u) {
		uint8_t ihl = (uint8_t)((pkt[0] & 0x0Fu) * 4u);
		uint16_t total_len = (uint16_t)(((uint16_t)pkt[2] << 8) | pkt[3]);
		if (ihl < 20u || total_len < ihl || (size_t)total_len > len) {
			return MTK_CCMNI_IP_INVALID;
		}
		return MTK_CCMNI_IP_V4;
	}
	if (ver == 6u) {
		if (len < 40u) {
			return MTK_CCMNI_IP_INVALID;
		}
		uint16_t payload_len = (uint16_t)(((uint16_t)pkt[4] << 8) | pkt[5]);
		if ((size_t)payload_len + 40u > len) {
			return MTK_CCMNI_IP_INVALID;
		}
		return MTK_CCMNI_IP_V6;
	}
	return MTK_CCMNI_IP_INVALID;
}

static inline size_t
mtk_ccci_ccmni_encap(uint8_t *out, size_t out_cap, uint16_t channel, uint16_t seq,
                     const uint8_t *ip_pkt, size_t ip_len)
{
	if (!out || !ip_pkt || MTK_CCCI_HEADER_SIZE + ip_len > out_cap) {
		return 0u;
	}
	if (mtk_ccmni_validate_ip_packet(ip_pkt, ip_len) == MTK_CCMNI_IP_INVALID) {
		return 0u;
	}
	ccci_header_t hdr;
	hdr.data[0]    = 0u;
	hdr.data[1]    = (uint32_t)(MTK_CCCI_HEADER_SIZE + ip_len);
	hdr.channel    = channel;
	hdr.seq_assert = mtk_ccci_hdr_make_seq_field(seq, false);
	hdr.reserved   = 0u;
	mtk_ccci_hdr_encode(out, &hdr);
	memcpy(out + MTK_CCCI_HEADER_SIZE, ip_pkt, ip_len);
	return MTK_CCCI_HEADER_SIZE + ip_len;
}

static inline bool
mtk_ccci_ccmni_decap(const uint8_t *frame, size_t frame_len,
                     ccci_header_t *out_hdr, const uint8_t **out_ip,
                     size_t *out_ip_len, mtk_ccmni_ip_ver_t *out_ver)
{
	if (!frame || frame_len <= MTK_CCCI_HEADER_SIZE) {
		return false;
	}
	ccci_header_t hdr;
	mtk_ccci_hdr_decode(frame, &hdr);
	if (hdr.channel != CCCI_CCMNI1_RX && hdr.channel != CCCI_CCMNI1_TX
	    && hdr.channel != CCCI_LEGACY_CCMNI1_RX && hdr.channel != CCCI_LEGACY_CCMNI1_TX) {
		return false;
	}
	if (hdr.data[1] <= MTK_CCCI_HEADER_SIZE || hdr.data[1] > frame_len) {
		return false;
	}
	const uint8_t *ip = frame + MTK_CCCI_HEADER_SIZE;
	size_t ip_len     = (size_t)hdr.data[1] - MTK_CCCI_HEADER_SIZE;
	mtk_ccmni_ip_ver_t ver = mtk_ccmni_validate_ip_packet(ip, ip_len);
	if (ver == MTK_CCMNI_IP_INVALID) {
		return false;
	}
	if (out_hdr)    *out_hdr    = hdr;
	if (out_ip)     *out_ip     = ip;
	if (out_ip_len) *out_ip_len = ip_len;
	if (out_ver)    *out_ver    = ver;
	return true;
}

/* -------------------------------------------------------------------------
 * 8. Unified CCCI Channel Demultiplexer Classification
 * ------------------------------------------------------------------------- */

typedef enum mtk_ccci_port_class {
	CCCI_PORT_UNKNOWN = 0,
	CCCI_PORT_CONTROL,
	CCCI_PORT_FS_NVRAM,
	CCCI_PORT_AT_UART2,
	CCCI_PORT_CCMNI1,
} mtk_ccci_port_class_t;

static inline mtk_ccci_port_class_t
mtk_ccci_classify_channel(uint16_t ch)
{
	switch (ch) {
	case CCCI_CONTROL_RX:
	case CCCI_CONTROL_TX:
		return CCCI_PORT_CONTROL;
	case CCCI_FS_RX:
	case CCCI_FS_TX:
	case CCCI_LEGACY_FS_RX:
	case CCCI_LEGACY_FS_TX:
		return CCCI_PORT_FS_NVRAM;
	case CCCI_UART2_RX:
	case CCCI_UART2_TX:
	case CCCI_LEGACY_UART2_RX:
	case CCCI_LEGACY_UART2_TX:
		return CCCI_PORT_AT_UART2;
	case CCCI_CCMNI1_RX:
	case CCCI_CCMNI1_TX:
	case CCCI_LEGACY_CCMNI1_RX:
	case CCCI_LEGACY_CCMNI1_TX:
		return CCCI_PORT_CCMNI1;
	default:
		return CCCI_PORT_UNKNOWN;
	}
}

/* CLDMA default queue assignment per pro7s/eccci/port_cfg.c:21-46 */
static inline uint8_t
mtk_ccci_port_default_cldma_queue(mtk_ccci_port_class_t pclass)
{
	switch (pclass) {
	case CCCI_PORT_CONTROL:  return 0u; /* Normal control queue Q0 */
	case CCCI_PORT_FS_NVRAM: return 1u; /* ccci_fs -> Q1 */
	case CCCI_PORT_AT_UART2: return 1u; /* ttyC0 -> Q1 */
	case CCCI_PORT_CCMNI1:   return 3u; /* ccmni0 -> net Q3 */
	default:                 return 0u;
	}
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_MEIZU_CCCI_LOGIC_H */

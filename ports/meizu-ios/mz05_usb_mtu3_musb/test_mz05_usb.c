/*
 * Copyright (c) 2026 HakiOS (Meizu MediaTek port — Task MZ05).
 *
 * test_mz05_usb.c — Comprehensive Host C11 ASan+UBSan Test Suite for:
 *   - mtk_usb_udc_logic.h
 *   - mtk_mtu3.c  (PRO 7 MT6757CD & MX6 MT6797 SSUSB/MTU3 Polled-PIO UDC)
 *   - mtk_musb.c  (MediaTek MUSB Mentor HDRC Polled-PIO UDC)
 *   - mtk_usbnet_bridge.c (Zero-duplication TRB-to-PIO bridge for vayu_usbnet_{ecm,mux}.c)
 *
 * Compiles cleanly with GCC and Clang:
 *   -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined
 */
#include "mtk_usb_udc_logic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define CHECK(cond, msg)                                                           \
	do {                                                                           \
		if (!(cond)) {                                                             \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __func__, __LINE__, (msg));      \
			return 1;                                                              \
		}                                                                          \
	} while (0)

#define RUN_TEST(fn)                                                               \
	do {                                                                           \
		g_tests_run++;                                                             \
		int _rc = (fn)();                                                          \
		if (_rc != 0) {                                                            \
			g_tests_failed++;                                                      \
			fprintf(stderr, "  -> FAILED: %s\n", #fn);                             \
		} else {                                                                   \
			printf("  [PASS] %s\n", #fn);                                          \
		}                                                                          \
	} while (0)

/* ============================================================================
 * 1. Simulated MediaTek MTU3 (SSUSB/MU3D) MMIO Register Bank + Packet FIFOs
 * ============================================================================ */

#define SIM_PKT_MAX 1024U
#define SIM_QUEUE_MAX 32U

struct sim_pkt {
	uint8_t  data[SIM_PKT_MAX];
	uint32_t len;
	uint8_t  dev_addr_at_tx;
};

struct sim_ep_fifo {
	uint8_t  tx_buf[SIM_PKT_MAX];
	uint32_t tx_len;
	uint8_t  rx_buf[SIM_PKT_MAX];
	uint32_t rx_len;
	uint32_t rx_pos;
	struct sim_pkt host_in_log[SIM_QUEUE_MAX];
	uint32_t host_in_count;
};

struct mtu3_sim {
	/* IPPC registers */
	uint32_t ip_pw_ctrl0;
	uint32_t ip_pw_ctrl2;
	uint32_t ip_pw_sts1;
	uint32_t ip_pw_sts2;
	uint32_t u3_ctrl_0p;
	uint32_t u2_ctrl_0p;
	uint32_t dev_rst_ctrl;
	uint32_t hw_id;

	/* MAC registers */
	uint32_t lv1isr;
	uint32_t lv1ier;
	uint32_t risc_size;
	uint32_t episr;
	uint32_t epier;
	uint32_t ep0csr;
	uint32_t rxcount0;
	uint32_t txcsr0[MTK_USB_EP_MAX];
	uint32_t txcsr1[MTK_USB_EP_MAX];
	uint32_t txcsr2[MTK_USB_EP_MAX];
	uint32_t rxcsr0[MTK_USB_EP_MAX];
	uint32_t rxcsr1[MTK_USB_EP_MAX];
	uint32_t rxcsr2[MTK_USB_EP_MAX];
	uint32_t rxcsr3[MTK_USB_EP_MAX];
	uint32_t device_conf;
	uint32_t ep_rst;
	uint32_t dev_link_intr_en;
	uint32_t dev_link_intr;
	uint32_t power_mgmt;
	uint32_t common_usb_intr_en;
	uint32_t common_usb_intr;
	uint32_t cap_epinfo;

	struct sim_ep_fifo ep[MTK_USB_EP_MAX];
	uint32_t total_writes;
	uint32_t risc_size_violations;
	uint32_t dma_bit_violations;
	uint8_t  dev_addr_at_status_stage;
	bool     status_stage_seen;
};

static void
mtu3_sim_init(struct mtu3_sim *s)
{
	memset(s, 0, sizeof(*s));
	s->hw_id = 0x53320200U; /* SSUSB HW ID */
	s->cap_epinfo = (8U << 8) | 8U; /* 8 RX, 8 TX EPs */
	s->ip_pw_ctrl0 = MTU3_IP_SW_RST;
	s->ip_pw_ctrl2 = MTU3_IP_DEV_PDN;
	s->ip_pw_sts1 = MTU3_STS1_SYS125_RST_B | MTU3_STS1_DEV_RST_B | MTU3_STS1_DEV_BMU_RST_B;
	s->ip_pw_sts2 = MTU3_STS2_U2_MAC_SYS_RST_B;
	s->risc_size = MTU3_RISC_SIZE_4B;
	s->device_conf = MTU3_DEV_SPEED_HS;
	s->power_mgmt = MTU3_PM_HS_MODE;
}

static uint32_t
mtu3_sim_rd32(void *ctx, uint32_t region, uint32_t off)
{
	struct mtu3_sim *s = (struct mtu3_sim *)ctx;
	if (region == MTK_MMIO_SIF) {
		switch (off) {
		case MTU3_IP_PW_CTRL0: return s->ip_pw_ctrl0;
		case MTU3_IP_PW_CTRL2: return s->ip_pw_ctrl2;
		case MTU3_IP_PW_STS1:  return s->ip_pw_sts1;
		case MTU3_IP_PW_STS2:  return s->ip_pw_sts2;
		case MTU3_U3_CTRL_0P:  return s->u3_ctrl_0p;
		case MTU3_U2_CTRL_0P:  return s->u2_ctrl_0p;
		case MTU3_DEV_RST_CTRL: return s->dev_rst_ctrl;
		case MTU3_HW_ID:       return s->hw_id;
		default:               return 0U;
		}
	}
	if (off >= MTU3_FIFO(0U) && off < MTU3_FIFO(MTK_USB_EP_MAX) && ((off - MTU3_FIFO(0U)) % 0x10U) == 0U) {
		uint32_t ep = (off - MTU3_FIFO(0U)) / 0x10U;
		struct sim_ep_fifo *f = &s->ep[ep];
		uint32_t w = 0U;
		for (uint32_t b = 0U; b < 4U; b++) {
			if (f->rx_pos < f->rx_len) {
				w |= ((uint32_t)f->rx_buf[f->rx_pos++] << (b * 8U));
			}
		}
		return w;
	}
	for (uint8_t ep = 1U; ep < MTK_USB_EP_MAX; ep++) {
		if (off == MTU3_TXCSR0(ep)) return s->txcsr0[ep];
		if (off == MTU3_TXCSR1(ep)) return s->txcsr1[ep];
		if (off == MTU3_TXCSR2(ep)) return s->txcsr2[ep];
		if (off == MTU3_RXCSR0(ep)) return s->rxcsr0[ep];
		if (off == MTU3_RXCSR1(ep)) return s->rxcsr1[ep];
		if (off == MTU3_RXCSR2(ep)) return s->rxcsr2[ep];
		if (off == MTU3_RXCSR3(ep)) return s->rxcsr3[ep];
	}
	switch (off) {
	case MTU3_LV1ISR:              return s->lv1isr;
	case MTU3_LV1IER:              return s->lv1ier;
	case MTU3_RISC_SIZE:           return s->risc_size;
	case MTU3_EPISR:               return s->episr;
	case MTU3_EPIER:               return s->epier;
	case MTU3_EP0CSR:              return s->ep0csr;
	case MTU3_RXCOUNT0:            return s->rxcount0;
	case MTU3_DEVICE_CONF:         return s->device_conf;
	case MTU3_EP_RST:              return s->ep_rst;
	case MTU3_DEV_LINK_INTR_ENABLE:return s->dev_link_intr_en;
	case MTU3_DEV_LINK_INTR:       return s->dev_link_intr;
	case MTU3_POWER_MANAGEMENT:    return s->power_mgmt;
	case MTU3_COMMON_USB_INTR_EN:  return s->common_usb_intr_en;
	case MTU3_COMMON_USB_INTR:     return s->common_usb_intr;
	case MTU3_CAP_EPINFO:          return s->cap_epinfo;
	default:                       return 0U;
	}
}

static void
mtu3_sim_wr32(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
	struct mtu3_sim *s = (struct mtu3_sim *)ctx;
	s->total_writes++;

	if (region == MTK_MMIO_SIF) {
		switch (off) {
		case MTU3_IP_PW_CTRL0:  s->ip_pw_ctrl0 = val; break;
		case MTU3_IP_PW_CTRL2:  s->ip_pw_ctrl2 = val; break;
		case MTU3_U3_CTRL_0P:   s->u3_ctrl_0p = val; break;
		case MTU3_U2_CTRL_0P:   s->u2_ctrl_0p = val; break;
		case MTU3_DEV_RST_CTRL: s->dev_rst_ctrl = val; break;
		default: break;
		}
		return;
	}

	if (off >= MTU3_FIFO(0U) && off < MTU3_FIFO(MTK_USB_EP_MAX) && ((off - MTU3_FIFO(0U)) % 0x10U) == 0U) {
		uint32_t ep = (off - MTU3_FIFO(0U)) / 0x10U;
		if (s->risc_size != MTU3_RISC_SIZE_4B) {
			s->risc_size_violations++;
		}
		struct sim_ep_fifo *f = &s->ep[ep];
		for (uint32_t b = 0U; b < 4U; b++) {
			if (f->tx_len < SIM_PKT_MAX) {
				f->tx_buf[f->tx_len++] = (uint8_t)((val >> (b * 8U)) & 0xFFU);
			}
		}
		return;
	}

	for (uint8_t ep = 1U; ep < MTK_USB_EP_MAX; ep++) {
		if (off == MTU3_TXCSR0(ep)) {
			if ((val & MTU3_TX_DMAREQEN) != 0U) {
				s->dma_bit_violations++;
			}
			uint32_t prev = s->txcsr0[ep];
			uint32_t w1c = val & MTU3_TX_SENTSTALL;
			s->txcsr0[ep] = (val & ~MTU3_TX_SENTSTALL) | ((prev & MTU3_TX_SENTSTALL) & ~w1c);
			return;
		}
		if (off == MTU3_TXCSR1(ep)) { s->txcsr1[ep] = val; return; }
		if (off == MTU3_TXCSR2(ep)) { s->txcsr2[ep] = val; return; }
		if (off == MTU3_RXCSR0(ep)) {
			if ((val & MTU3_RX_DMAREQEN) != 0U) {
				s->dma_bit_violations++;
			}
			uint32_t prev = s->rxcsr0[ep];
			uint32_t w1c = val & (MTU3_RX_RXPKTRDY | MTU3_RX_SENTSTALL);
			s->rxcsr0[ep] = (val & ~(MTU3_RX_RXPKTRDY | MTU3_RX_SENTSTALL)) |
			                ((prev & (MTU3_RX_RXPKTRDY | MTU3_RX_SENTSTALL)) & ~w1c);
			if ((w1c & MTU3_RX_RXPKTRDY) != 0U) {
				s->rxcsr3[ep] = 0U;
				s->ep[ep].rx_len = 0U;
				s->ep[ep].rx_pos = 0U;
			}
			return;
		}
		if (off == MTU3_RXCSR1(ep)) { s->rxcsr1[ep] = val; return; }
		if (off == MTU3_RXCSR2(ep)) { s->rxcsr2[ep] = val; return; }
	}

	switch (off) {
	case MTU3_LV1IESR:             s->lv1ier |= val; break;
	case MTU3_LV1IECR:             s->lv1ier &= ~val; break;
	case MTU3_RISC_SIZE:           s->risc_size = val & 3U; break;
	case MTU3_EPISR:               s->episr &= ~val; break; /* W1C */
	case MTU3_EPIESR:              s->epier |= val; break;
	case MTU3_EPIECR:              s->epier &= ~val; break;
	case MTU3_EP0CSR: {
		if ((val & MTU3_EP0_DMAREQEN) != 0U) {
			s->dma_bit_violations++;
		}
		uint32_t prev = s->ep0csr;
		uint32_t w1c_bits = MTU3_EP0_RXPKTRDY | MTU3_EP0_SETUPPKTRDY | MTU3_EP0_SENTSTALL;
		uint32_t w1c = val & w1c_bits;
		s->ep0csr = (val & ~w1c_bits) | ((prev & w1c_bits) & ~w1c);
		if ((w1c & (MTU3_EP0_RXPKTRDY | MTU3_EP0_SETUPPKTRDY)) != 0U) {
			s->rxcount0 = 0U;
			s->ep[0].rx_len = 0U;
			s->ep[0].rx_pos = 0U;
		}
		break;
	}
	case MTU3_DEVICE_CONF:         s->device_conf = val; break;
	case MTU3_EP_RST:              s->ep_rst = val; break;
	case MTU3_DEV_LINK_INTR_ENABLE:s->dev_link_intr_en = val; break;
	case MTU3_DEV_LINK_INTR:       s->dev_link_intr &= ~val; break;
	case MTU3_POWER_MANAGEMENT:
		s->power_mgmt = (val & ~MTU3_PM_HS_MODE) | ((val & MTU3_PM_HS_ENABLE) != 0U ? MTU3_PM_HS_MODE : 0U);
		break;
	case MTU3_COMMON_USB_INTR_EN:  s->common_usb_intr_en = val; break;
	case MTU3_COMMON_USB_INTR:     s->common_usb_intr &= ~val; break;
	default: break;
	}
}

static uint16_t mtu3_sim_rd16(void *ctx, uint32_t region, uint32_t off)
{
	return (uint16_t)(mtu3_sim_rd32(ctx, region, off) & 0xFFFFU);
}

static void
mtu3_sim_wr16(void *ctx, uint32_t region, uint32_t off, uint16_t val)
{
	struct mtu3_sim *s = (struct mtu3_sim *)ctx;
	s->total_writes++;
	if (region == MTK_MMIO_MAC && off >= MTU3_FIFO(0U) && off < MTU3_FIFO(MTK_USB_EP_MAX) &&
	    ((off - MTU3_FIFO(0U)) % 0x10U) == 0U) {
		uint32_t ep = (off - MTU3_FIFO(0U)) / 0x10U;
		if (s->risc_size != MTU3_RISC_SIZE_2B) {
			s->risc_size_violations++;
		}
		struct sim_ep_fifo *f = &s->ep[ep];
		if (f->tx_len + 2U <= SIM_PKT_MAX) {
			f->tx_buf[f->tx_len++] = (uint8_t)(val & 0xFFU);
			f->tx_buf[f->tx_len++] = (uint8_t)(val >> 8);
		}
	}
}

static uint8_t mtu3_sim_rd8(void *ctx, uint32_t region, uint32_t off)
{
	return (uint8_t)(mtu3_sim_rd32(ctx, region, off) & 0xFFU);
}

static void
mtu3_sim_wr8(void *ctx, uint32_t region, uint32_t off, uint8_t val)
{
	struct mtu3_sim *s = (struct mtu3_sim *)ctx;
	s->total_writes++;
	if (region == MTK_MMIO_MAC && off >= MTU3_FIFO(0U) && off < MTU3_FIFO(MTK_USB_EP_MAX) &&
	    ((off - MTU3_FIFO(0U)) % 0x10U) == 0U) {
		uint32_t ep = (off - MTU3_FIFO(0U)) / 0x10U;
		if (s->risc_size != MTU3_RISC_SIZE_1B) {
			s->risc_size_violations++;
		}
		struct sim_ep_fifo *f = &s->ep[ep];
		if (f->tx_len < SIM_PKT_MAX) {
			f->tx_buf[f->tx_len++] = val;
		}
	}
}

static void sim_udelay(void *ctx, uint32_t us) { (void)ctx; (void)us; }

static const struct mtk_mmio_ops g_mtu3_sim_mmio = {
	.rd32   = mtu3_sim_rd32,
	.wr32   = mtu3_sim_wr32,
	.rd16   = mtu3_sim_rd16,
	.wr16   = mtu3_sim_wr16,
	.rd8    = mtu3_sim_rd8,
	.wr8    = mtu3_sim_wr8,
	.udelay = sim_udelay
};

/* Host-side stimulus helpers for MTU3 simulator */
static void
mtu3_host_bus_reset(struct mtu3_sim *s)
{
	s->common_usb_intr |= MTU3_USB2_INTR_RESET;
	s->dev_link_intr |= MTU3_LINK_SPEED_CHG_INTR;
	s->device_conf = (s->device_conf & ~MTU3_DEV_SPEED_MASK) | MTU3_DEV_SPEED_HS;
}

static void
mtu3_host_send_setup(struct mtu3_sim *s, const uint8_t setup[8])
{
	memcpy(s->ep[0].rx_buf, setup, 8U);
	s->ep[0].rx_len = 8U;
	s->ep[0].rx_pos = 0U;
	s->rxcount0 = 8U;
	s->ep0csr |= MTU3_EP0_SETUPPKTRDY;
	s->episr |= MTU3_EPISR_EP0;
}

static bool
mtu3_host_clock_ep0_in(struct mtu3_sim *s, uint8_t *out, uint32_t *out_len)
{
	if ((s->ep0csr & MTU3_EP0_SENDSTALL) != 0U) {
		s->ep0csr &= ~MTU3_EP0_SENDSTALL;
		s->ep0csr |= MTU3_EP0_SENTSTALL;
		s->episr |= MTU3_EPISR_EP0;
		return false;
	}
	if ((s->ep0csr & MTU3_EP0_TXPKTRDY) != 0U) {
		uint32_t n = s->ep[0].tx_len;
		if (out != NULL && n > 0U) {
			memcpy(out, s->ep[0].tx_buf, n);
		}
		if (out_len != NULL) {
			*out_len = n;
		}
		s->ep[0].tx_len = 0U;
		s->ep0csr &= ~(MTU3_EP0_TXPKTRDY | MTU3_EP0_DATAEND);
		s->episr |= MTU3_EPISR_EP0;
		return true;
	}
	if ((s->ep0csr & MTU3_EP0_DATAEND) != 0U) {
		/* Zero-data status stage ZLP clocked by host at CURRENT hardware DEV_ADDR */
		s->dev_addr_at_status_stage = (uint8_t)((s->device_conf & MTU3_DEV_ADDR_MASK) >> MTU3_DEV_ADDR_SHIFT);
		s->status_stage_seen = true;
		s->ep0csr &= ~MTU3_EP0_DATAEND;
		s->episr |= MTU3_EPISR_EP0;
		if (out_len != NULL) {
			*out_len = 0U;
		}
		return true;
	}
	return false;
}

static void
mtu3_host_send_out(struct mtu3_sim *s, uint8_t ep, const uint8_t *data, uint32_t len)
{
	memcpy(s->ep[ep].rx_buf, data, len);
	s->ep[ep].rx_len = len;
	s->ep[ep].rx_pos = 0U;
	s->rxcsr3[ep] = (len << MTU3_RX_COUNT_SHIFT);
	s->rxcsr0[ep] |= MTU3_RX_RXPKTRDY;
	s->episr |= MTU3_EPISR_RX(ep);
}

static bool
mtu3_host_pull_in(struct mtu3_sim *s, uint8_t ep, struct sim_pkt *pkt)
{
	if ((s->txcsr0[ep] & MTU3_TX_TXPKTRDY) == 0U) {
		return false;
	}
	uint32_t n = s->ep[ep].tx_len;
	if (pkt != NULL) {
		pkt->len = n;
		if (n > 0U) {
			memcpy(pkt->data, s->ep[ep].tx_buf, n);
		}
		pkt->dev_addr_at_tx = (uint8_t)((s->device_conf & MTU3_DEV_ADDR_MASK) >> MTU3_DEV_ADDR_SHIFT);
	}
	if (s->ep[ep].host_in_count < SIM_QUEUE_MAX) {
		struct sim_pkt *slot = &s->ep[ep].host_in_log[s->ep[ep].host_in_count++];
		slot->len = n;
		if (n > 0U) {
			memcpy(slot->data, s->ep[ep].tx_buf, n);
		}
	}
	s->ep[ep].tx_len = 0U;
	s->txcsr0[ep] &= ~MTU3_TX_TXPKTRDY;
	s->episr |= MTU3_EPISR_TX(ep);
	return true;
}

/* ============================================================================
 * 2. Simulated MediaTek MUSB (Mentor HDRC) MMIO Register Bank + Packet FIFOs
 * ============================================================================ */

struct musb_sim {
	uint8_t  faddr;
	uint8_t  power;
	uint16_t intrtx;
	uint16_t intrrx;
	uint16_t intrtxe;
	uint16_t intrrxe;
	uint8_t  intrusb;
	uint8_t  intrusbe;
	uint8_t  index;
	uint16_t hwvers;
	uint8_t  swrst;
	uint32_t l1ints;
	uint32_t l1intm;

	uint16_t csr0;
	uint16_t count0;
	uint16_t txmaxp[MTK_USB_EP_MAX];
	uint16_t txcsr[MTK_USB_EP_MAX];
	uint16_t rxmaxp[MTK_USB_EP_MAX];
	uint16_t rxcsr[MTK_USB_EP_MAX];
	uint16_t rxcount[MTK_USB_EP_MAX];
	uint8_t  txfifosz[MTK_USB_EP_MAX];
	uint8_t  rxfifosz[MTK_USB_EP_MAX];
	uint16_t txfifoadd[MTK_USB_EP_MAX];
	uint16_t rxfifoadd[MTK_USB_EP_MAX];
	uint16_t rxtog;
	uint16_t txtog;

	struct sim_ep_fifo ep[MTK_USB_EP_MAX];
	uint32_t total_writes;
	uint32_t dma_bit_violations;
	uint8_t  faddr_at_status_stage;
	bool     status_stage_seen;
};

static void
musb_sim_init(struct musb_sim *s)
{
	memset(s, 0, sizeof(*s));
	s->hwvers = 0x2000U;
	s->power = MUSB_PWR_HSMODE;
}

static uint8_t
musb_sim_rd8(void *ctx, uint32_t region, uint32_t off)
{
	struct musb_sim *s = (struct musb_sim *)ctx;
	(void)region;
	if (off >= MUSB_REG_FIFO(0U) && off < MUSB_REG_FIFO(MTK_USB_EP_MAX) &&
	    ((off - MUSB_REG_FIFO(0U)) % 4U) == 0U) {
		uint32_t ep = (off - MUSB_REG_FIFO(0U)) / 4U;
		struct sim_ep_fifo *f = &s->ep[ep];
		return f->rx_pos < f->rx_len ? f->rx_buf[f->rx_pos++] : 0U;
	}
	switch (off) {
	case MUSB_REG_FADDR:    return s->faddr;
	case MUSB_REG_POWER:    return s->power;
	case MUSB_REG_INTRUSB:  return s->intrusb;
	case MUSB_REG_INTRUSBE: return s->intrusbe;
	case MUSB_REG_INDEX:    return s->index;
	case MUSB_REG_TXFIFOSZ: return s->index < MTK_USB_EP_MAX ? s->txfifosz[s->index] : 0U;
	case MUSB_REG_RXFIFOSZ: return s->index < MTK_USB_EP_MAX ? s->rxfifosz[s->index] : 0U;
	case MUSB_REG_SWRST:    return s->swrst;
	default:                return 0U;
	}
}

static void
musb_sim_wr8(void *ctx, uint32_t region, uint32_t off, uint8_t val)
{
	struct musb_sim *s = (struct musb_sim *)ctx;
	(void)region;
	s->total_writes++;
	if (off >= MUSB_REG_FIFO(0U) && off < MUSB_REG_FIFO(MTK_USB_EP_MAX) &&
	    ((off - MUSB_REG_FIFO(0U)) % 4U) == 0U) {
		uint32_t ep = (off - MUSB_REG_FIFO(0U)) / 4U;
		struct sim_ep_fifo *f = &s->ep[ep];
		if (f->tx_len < SIM_PKT_MAX) {
			f->tx_buf[f->tx_len++] = val;
		}
		return;
	}
	switch (off) {
	case MUSB_REG_FADDR:    s->faddr = val & 0x7FU; break;
	case MUSB_REG_POWER:
		s->power = (uint8_t)((val & ~MUSB_PWR_HSMODE) | ((val & MUSB_PWR_HSENAB) ? MUSB_PWR_HSMODE : 0U));
		break;
	case MUSB_REG_INTRUSB:  s->intrusb = (uint8_t)(s->intrusb & ~val); break; /* MTK W1C */
	case MUSB_REG_INTRUSBE: s->intrusbe = val; break;
	case MUSB_REG_INDEX:    s->index = val; break;
	case MUSB_REG_TXFIFOSZ: if (s->index < MTK_USB_EP_MAX) s->txfifosz[s->index] = val; break;
	case MUSB_REG_RXFIFOSZ: if (s->index < MTK_USB_EP_MAX) s->rxfifosz[s->index] = val; break;
	case MUSB_REG_SWRST:    s->swrst = val; break;
	default: break;
	}
}

static uint16_t
musb_sim_rd16(void *ctx, uint32_t region, uint32_t off)
{
	struct musb_sim *s = (struct musb_sim *)ctx;
	(void)region;
	if (off >= MUSB_REG_FIFO(0U) && off < MUSB_REG_FIFO(MTK_USB_EP_MAX) &&
	    ((off - MUSB_REG_FIFO(0U)) % 4U) == 0U) {
		uint8_t b0 = musb_sim_rd8(ctx, region, off);
		uint8_t b1 = musb_sim_rd8(ctx, region, off);
		return (uint16_t)((uint16_t)b0 | ((uint16_t)b1 << 8));
	}
	uint8_t idx = s->index < MTK_USB_EP_MAX ? s->index : 0U;
	switch (off) {
	case MUSB_REG_INTRTX:    return s->intrtx;
	case MUSB_REG_INTRRX:    return s->intrrx;
	case MUSB_REG_INTRTXE:   return s->intrtxe;
	case MUSB_REG_INTRRXE:   return s->intrrxe;
	case MUSB_REG_TXMAXP:    return s->txmaxp[idx];
	case MUSB_REG_TXCSR:     return idx == 0U ? s->csr0 : s->txcsr[idx];
	case MUSB_REG_RXMAXP:    return s->rxmaxp[idx];
	case MUSB_REG_RXCSR:     return s->rxcsr[idx];
	case MUSB_REG_RXCOUNT:   return idx == 0U ? s->count0 : s->rxcount[idx];
	case MUSB_REG_TXFIFOADD: return s->txfifoadd[idx];
	case MUSB_REG_RXFIFOADD: return s->rxfifoadd[idx];
	case MUSB_REG_HWVERS:    return s->hwvers;
	case MUSB_REG_RXTOG:     return s->rxtog;
	case MUSB_REG_TXTOG:     return s->txtog;
	default:                 return 0U;
	}
}

static void
musb_sim_wr16(void *ctx, uint32_t region, uint32_t off, uint16_t val)
{
	struct musb_sim *s = (struct musb_sim *)ctx;
	(void)region;
	s->total_writes++;
	if (off >= MUSB_REG_FIFO(0U) && off < MUSB_REG_FIFO(MTK_USB_EP_MAX) &&
	    ((off - MUSB_REG_FIFO(0U)) % 4U) == 0U) {
		uint32_t ep = (off - MUSB_REG_FIFO(0U)) / 4U;
		struct sim_ep_fifo *f = &s->ep[ep];
		if (f->tx_len + 2U <= SIM_PKT_MAX) {
			f->tx_buf[f->tx_len++] = (uint8_t)(val & 0xFFU);
			f->tx_buf[f->tx_len++] = (uint8_t)(val >> 8);
		}
		return;
	}
	uint8_t idx = s->index < MTK_USB_EP_MAX ? s->index : 0U;
	switch (off) {
	case MUSB_REG_INTRTX:    s->intrtx = (uint16_t)(s->intrtx & ~val); break; /* MTK W1C */
	case MUSB_REG_INTRRX:    s->intrrx = (uint16_t)(s->intrrx & ~val); break; /* MTK W1C */
	case MUSB_REG_INTRTXE:   s->intrtxe = val; break;
	case MUSB_REG_INTRRXE:   s->intrrxe = val; break;
	case MUSB_REG_TXMAXP:    s->txmaxp[idx] = val; break;
	case MUSB_REG_TXCSR:
		if (idx == 0U) {
			if ((val & MUSB_CSR0_P_SVDRXPKTRDY) != 0U) {
				s->csr0 &= ~MUSB_CSR0_RXPKTRDY;
				s->count0 = 0U;
				s->ep[0].rx_len = 0U;
				s->ep[0].rx_pos = 0U;
			}
			if ((val & MUSB_CSR0_P_SVDSETUPEND) != 0U) {
				s->csr0 &= ~MUSB_CSR0_P_SETUPEND;
			}
			if ((val & MUSB_CSR0_P_SENTSTALL) == 0U) {
				s->csr0 &= ~MUSB_CSR0_P_SENTSTALL;
			}
			if ((val & MUSB_CSR0_TXPKTRDY) != 0U) {
				s->csr0 |= MUSB_CSR0_TXPKTRDY;
			}
			if ((val & MUSB_CSR0_P_DATAEND) != 0U) {
				s->csr0 |= MUSB_CSR0_P_DATAEND;
			}
			if ((val & MUSB_CSR0_P_SENDSTALL) != 0U) {
				s->csr0 |= MUSB_CSR0_P_SENDSTALL;
			}
		} else {
			if ((val & MUSB_TXCSR_DMAENAB) != 0U) {
				s->dma_bit_violations++;
			}
			uint16_t prev = s->txcsr[idx];
			/* WZC bits: cleared only when written as 0 */
			uint16_t kept_wzc = (uint16_t)(prev & MUSB_TXCSR_P_WZC_BITS & val);
			s->txcsr[idx] = (uint16_t)((val & ~MUSB_TXCSR_P_WZC_BITS) | kept_wzc);
		}
		break;
	case MUSB_REG_RXMAXP:    s->rxmaxp[idx] = val; break;
	case MUSB_REG_RXCSR:
		if (idx > 0U) {
			if ((val & MUSB_RXCSR_DMAENAB) != 0U) {
				s->dma_bit_violations++;
			}
			uint16_t prev = s->rxcsr[idx];
			uint16_t kept_wzc = (uint16_t)(prev & MUSB_RXCSR_P_WZC_BITS & val);
			s->rxcsr[idx] = (uint16_t)((val & ~MUSB_RXCSR_P_WZC_BITS) | kept_wzc);
			if ((prev & MUSB_RXCSR_RXPKTRDY) != 0U && (val & MUSB_RXCSR_RXPKTRDY) == 0U) {
				s->rxcount[idx] = 0U;
				s->ep[idx].rx_len = 0U;
				s->ep[idx].rx_pos = 0U;
			}
		}
		break;
	case MUSB_REG_TXFIFOADD: s->txfifoadd[idx] = val; break;
	case MUSB_REG_RXFIFOADD: s->rxfifoadd[idx] = val; break;
	case MUSB_REG_RXTOG:     s->rxtog = val; break;
	case MUSB_REG_TXTOG:     s->txtog = val; break;
	default: break;
	}
}

static uint32_t
musb_sim_rd32(void *ctx, uint32_t region, uint32_t off)
{
	struct musb_sim *s = (struct musb_sim *)ctx;
	if (off == MTK_MUSB_L1INTS) {
		uint32_t l1 = 0U;
		if (s->intrtx != 0U) l1 |= MTK_MUSB_L1_TX_INT;
		if (s->intrrx != 0U) l1 |= MTK_MUSB_L1_RX_INT;
		if (s->intrusb != 0U) l1 |= MTK_MUSB_L1_USBCOM_INT;
		return l1;
	}
	if (off == MTK_MUSB_L1INTM) {
		return s->l1intm;
	}
	uint32_t b0 = musb_sim_rd8(ctx, region, off);
	uint32_t b1 = musb_sim_rd8(ctx, region, off);
	uint32_t b2 = musb_sim_rd8(ctx, region, off);
	uint32_t b3 = musb_sim_rd8(ctx, region, off);
	return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

static void
musb_sim_wr32(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
	struct musb_sim *s = (struct musb_sim *)ctx;
	if (off == MTK_MUSB_L1INTM) {
		s->total_writes++;
		s->l1intm = val;
		return;
	}
	if (off >= MUSB_REG_FIFO(0U) && off < MUSB_REG_FIFO(MTK_USB_EP_MAX) &&
	    ((off - MUSB_REG_FIFO(0U)) % 4U) == 0U) {
		s->total_writes++;
		uint32_t ep = (off - MUSB_REG_FIFO(0U)) / 4U;
		struct sim_ep_fifo *f = &s->ep[ep];
		for (uint32_t b = 0U; b < 4U; b++) {
			if (f->tx_len < SIM_PKT_MAX) {
				f->tx_buf[f->tx_len++] = (uint8_t)((val >> (b * 8U)) & 0xFFU);
			}
		}
		return;
	}
	(void)region;
	s->total_writes++;
}

static const struct mtk_mmio_ops g_musb_sim_mmio = {
	.rd32   = musb_sim_rd32,
	.wr32   = musb_sim_wr32,
	.rd16   = musb_sim_rd16,
	.wr16   = musb_sim_wr16,
	.rd8    = musb_sim_rd8,
	.wr8    = musb_sim_wr8,
	.udelay = sim_udelay
};

static void
musb_host_bus_reset(struct musb_sim *s)
{
	s->intrusb |= MUSB_IUSB_RESET;
	s->power |= MUSB_PWR_HSMODE;
}

static void
musb_host_send_setup(struct musb_sim *s, const uint8_t setup[8])
{
	memcpy(s->ep[0].rx_buf, setup, 8U);
	s->ep[0].rx_len = 8U;
	s->ep[0].rx_pos = 0U;
	s->count0 = 8U;
	s->csr0 |= MUSB_CSR0_RXPKTRDY;
	s->intrtx |= 0x0001U;
}

static bool
musb_host_clock_ep0_in(struct musb_sim *s, uint8_t *out, uint32_t *out_len)
{
	if ((s->csr0 & MUSB_CSR0_P_SENDSTALL) != 0U) {
		s->csr0 &= ~MUSB_CSR0_P_SENDSTALL;
		s->csr0 |= MUSB_CSR0_P_SENTSTALL;
		s->intrtx |= 0x0001U;
		return false;
	}
	if ((s->csr0 & MUSB_CSR0_TXPKTRDY) != 0U) {
		uint32_t n = s->ep[0].tx_len;
		if (out != NULL && n > 0U) {
			memcpy(out, s->ep[0].tx_buf, n);
		}
		if (out_len != NULL) {
			*out_len = n;
		}
		s->ep[0].tx_len = 0U;
		s->csr0 &= ~(MUSB_CSR0_TXPKTRDY | MUSB_CSR0_P_DATAEND);
		s->intrtx |= 0x0001U;
		return true;
	}
	if ((s->csr0 & MUSB_CSR0_P_DATAEND) != 0U) {
		/* Record FADDR *during* status stage ZLP — MUST still be old address! */
		s->faddr_at_status_stage = s->faddr;
		s->status_stage_seen = true;
		s->csr0 &= ~MUSB_CSR0_P_DATAEND;
		s->intrtx |= 0x0001U;
		if (out_len != NULL) {
			*out_len = 0U;
		}
		return true;
	}
	return false;
}

static void
musb_host_send_out(struct musb_sim *s, uint8_t ep, const uint8_t *data, uint32_t len)
{
	memcpy(s->ep[ep].rx_buf, data, len);
	s->ep[ep].rx_len = len;
	s->ep[ep].rx_pos = 0U;
	s->rxcount[ep] = (uint16_t)len;
	s->rxcsr[ep] |= MUSB_RXCSR_RXPKTRDY;
	s->intrrx |= (uint16_t)(1U << ep);
}

static bool
musb_host_pull_in(struct musb_sim *s, uint8_t ep, struct sim_pkt *pkt)
{
	if ((s->txcsr[ep] & MUSB_TXCSR_TXPKTRDY) == 0U) {
		return false;
	}
	uint32_t n = s->ep[ep].tx_len;
	if (pkt != NULL) {
		pkt->len = n;
		if (n > 0U) {
			memcpy(pkt->data, s->ep[ep].tx_buf, n);
		}
		pkt->dev_addr_at_tx = s->faddr;
	}
	s->ep[ep].tx_len = 0U;
	s->txcsr[ep] &= ~MUSB_TXCSR_TXPKTRDY;
	s->intrtx |= (uint16_t)(1U << ep);
	return true;
}

/* ============================================================================
 * 3. Unified Test Harness Helpers (Run Same Scenarios on BOTH MTU3 and MUSB!)
 * ============================================================================ */

struct test_ctrl_env {
	bool is_musb;
	struct mtu3_sim mtu3;
	struct musb_sim musb;
	struct mtk_udc  udc;
	struct mtk_usb_enum_state usb_enum;

	/* Multi-packet bulk state for EP2 (ECM) and EP3 (USBMux) */
	struct mtk_bulk_tx_xfer  tx[MTK_USB_EP_MAX];
	struct mtk_bulk_rx_accum rx[MTK_USB_EP_MAX];
	uint8_t  rx_storage[MTK_USB_EP_MAX][MTK_USB_ETH_FRAME_MAX];
	uint8_t  completed_rx[MTK_USB_EP_MAX][MTK_USB_ETH_FRAME_MAX];
	uint32_t completed_rx_len[MTK_USB_EP_MAX];
	uint32_t completed_rx_count[MTK_USB_EP_MAX];
	uint32_t completed_tx_count[MTK_USB_EP_MAX];
};

static void env_cb_reset(void *ctx)
{
	struct test_ctrl_env *e = (struct test_ctrl_env *)ctx;
	mtk_usb_enum_on_reset(&e->usb_enum);
}

static void env_cb_setup(void *ctx, const uint8_t s[8])
{
	struct test_ctrl_env *e = (struct test_ctrl_env *)ctx;
	mtk_usb_enum_on_setup(&e->usb_enum, s);
}

static void env_cb_ep0_in_done(void *ctx)
{
	struct test_ctrl_env *e = (struct test_ctrl_env *)ctx;
	mtk_usb_enum_ep0_kick_next(&e->usb_enum);
}

static void env_cb_ep_tx_done(void *ctx, uint8_t ep)
{
	struct test_ctrl_env *e = (struct test_ctrl_env *)ctx;
	if (e->tx[ep].active) {
		int done = mtk_bulk_tx_step(&e->udc, ep, &e->tx[ep]);
		(void)done;
	} else {
		e->completed_tx_count[ep]++;
	}
}

static void env_cb_ep_rx_ready(void *ctx, uint8_t ep, uint16_t cnt)
{
	struct test_ctrl_env *e = (struct test_ctrl_env *)ctx;
	(void)cnt;
	uint32_t flen = 0U;
	int done = mtk_bulk_rx_step(&e->udc, ep, &e->rx[ep], &flen);
	if (done == 1) {
		memcpy(e->completed_rx[ep], e->rx_storage[ep], flen);
		e->completed_rx_len[ep] = flen;
		e->completed_rx_count[ep]++;
		mtk_bulk_rx_reset(&e->rx[ep], e->rx_storage[ep], MTK_USB_ETH_FRAME_MAX,
		                  MTK_USB_HS_BULK_MAXPKT);
	}
}

static const struct mtk_udc_callbacks g_env_cbs = {
	.on_reset       = env_cb_reset,
	.on_setup       = env_cb_setup,
	.on_ep0_in_done = env_cb_ep0_in_done,
	.on_ep_tx_done  = env_cb_ep_tx_done,
	.on_ep_rx_ready = env_cb_ep_rx_ready
};

static void
env_init(struct test_ctrl_env *e, bool is_musb)
{
	memset(e, 0, sizeof(*e));
	e->is_musb = is_musb;
	if (is_musb) {
		musb_sim_init(&e->musb);
		mtk_udc_bind(&e->udc, MTK_USB_MODE_MX6, true, false,
		             &g_musb_sim_mmio, &e->musb, &g_env_cbs, e,
		             &mtk_mtu3_udc_ops, &mtk_musb_udc_ops);
	} else {
		mtu3_sim_init(&e->mtu3);
		mtk_udc_bind(&e->udc, MTK_USB_MODE_PRO7_MTU3, false, false,
		             &g_mtu3_sim_mmio, &e->mtu3, &g_env_cbs, e,
		             &mtk_mtu3_udc_ops, &mtk_musb_udc_ops);
	}
	mtk_usb_enum_init(&e->usb_enum, &e->udc, true, true);
	for (uint8_t ep = 1U; ep < MTK_USB_EP_MAX; ep++) {
		mtk_bulk_rx_reset(&e->rx[ep], e->rx_storage[ep], MTK_USB_ETH_FRAME_MAX,
		                  MTK_USB_HS_BULK_MAXPKT);
	}
}

static void env_host_reset(struct test_ctrl_env *e)
{
	if (e->is_musb) musb_host_bus_reset(&e->musb);
	else            mtu3_host_bus_reset(&e->mtu3);
	(void)e->udc.ops->poll_events(&e->udc);
}

static void env_host_setup(struct test_ctrl_env *e, uint8_t bmReq, uint8_t bReq,
                           uint16_t wVal, uint16_t wIdx, uint16_t wLen)
{
	uint8_t pkt[8] = {
		bmReq, bReq,
		(uint8_t)(wVal & 0xFFU), (uint8_t)(wVal >> 8),
		(uint8_t)(wIdx & 0xFFU), (uint8_t)(wIdx >> 8),
		(uint8_t)(wLen & 0xFFU), (uint8_t)(wLen >> 8)
	};
	if (e->is_musb) musb_host_send_setup(&e->musb, pkt);
	else            mtu3_host_send_setup(&e->mtu3, pkt);
	(void)e->udc.ops->poll_events(&e->udc);
}

static bool env_host_ep0_in(struct test_ctrl_env *e, uint8_t *out, uint32_t *out_len)
{
	bool ok = e->is_musb ? musb_host_clock_ep0_in(&e->musb, out, out_len)
	                     : mtu3_host_clock_ep0_in(&e->mtu3, out, out_len);
	(void)e->udc.ops->poll_events(&e->udc);
	return ok;
}

static void env_host_send_bulk(struct test_ctrl_env *e, uint8_t ep,
                               const uint8_t *data, uint32_t len, bool send_zlp)
{
	uint32_t pos = 0U;
	while (pos < len) {
		uint32_t chunk = (len - pos) > 512U ? 512U : (len - pos);
		if (e->is_musb) musb_host_send_out(&e->musb, ep, data + pos, chunk);
		else            mtu3_host_send_out(&e->mtu3, ep, data + pos, chunk);
		(void)e->udc.ops->poll_events(&e->udc);
		pos += chunk;
	}
	if (send_zlp && len > 0U && (len % 512U) == 0U) {
		if (e->is_musb) musb_host_send_out(&e->musb, ep, data, 0U);
		else            mtu3_host_send_out(&e->mtu3, ep, data, 0U);
		(void)e->udc.ops->poll_events(&e->udc);
	}
}

static bool env_host_pull_in(struct test_ctrl_env *e, uint8_t ep, struct sim_pkt *pkt)
{
	bool ok = e->is_musb ? musb_host_pull_in(&e->musb, ep, pkt)
	                     : mtu3_host_pull_in(&e->mtu3, ep, pkt);
	if (ok) {
		(void)e->udc.ops->poll_events(&e->udc);
	}
	return ok;
}

static uint8_t env_hw_dev_addr(const struct test_ctrl_env *e)
{
	if (e->is_musb) {
		return e->musb.faddr;
	}
	return (uint8_t)((e->mtu3.device_conf & MTU3_DEV_ADDR_MASK) >> MTU3_DEV_ADDR_SHIFT);
}

/* ============================================================================
 * 4. Test Cases
 * ============================================================================ */

static int
test_bootarg_safety_gate(void)
{
	struct mtu3_sim mtu3;
	struct musb_sim musb;
	struct mtk_udc udc;

	/* meizu_usb=0 (default OFF): ZERO writes permitted */
	mtu3_sim_init(&mtu3);
	mtk_udc_bind(&udc, MTK_USB_MODE_OFF, false, false,
	             &g_mtu3_sim_mmio, &mtu3, NULL, NULL,
	             &mtk_mtu3_udc_ops, &mtk_musb_udc_ops);
	CHECK(udc.hw_write_armed == false, "mode=0 must not arm writes");
	CHECK(udc.ops == NULL, "mode=0 must leave ops NULL");
	mtk_udc_wr32(&udc, MTK_MMIO_MAC, MTU3_POWER_MANAGEMENT, 0xFFU);
	CHECK(mtu3.total_writes == 0U, "mode=0 must execute 0 MMIO writes");
	CHECK(udc.mmio_blocked_writes == 1U, "blocked write counter must increment");

	/* meizu_usb=1 + readonly_probe=true: reads HW_ID/CAP_EPINFO, 0 writes */
	mtk_udc_bind(&udc, MTK_USB_MODE_PRO7_MTU3, false, true,
	             &g_mtu3_sim_mmio, &mtu3, NULL, NULL,
	             &mtk_mtu3_udc_ops, &mtk_musb_udc_ops);
	CHECK(udc.ops->init(&udc) == 0, "readonly MTU3 init must succeed");
	CHECK(udc.hw_id == 0x53320200U, "readonly MTU3 probe must read HW_ID");
	CHECK(udc.cap_epinfo == ((8U << 8) | 8U), "readonly MTU3 probe must read CAP_EPINFO");
	CHECK(udc.ops->pullup(&udc, true) == 0, "readonly pullup must no-op");
	CHECK(mtu3.total_writes == 0U, "readonly MTU3 must execute 0 MMIO writes");

	/* meizu_usb=2 + force_musb + readonly_probe=true: 0 writes */
	musb_sim_init(&musb);
	mtk_udc_bind(&udc, MTK_USB_MODE_MX6, true, true,
	             &g_musb_sim_mmio, &musb, NULL, NULL,
	             &mtk_mtu3_udc_ops, &mtk_musb_udc_ops);
	CHECK(udc.ops->init(&udc) == 0, "readonly MUSB init must succeed");
	CHECK(udc.hw_id == 0x2000U, "readonly MUSB probe must read HWVERS");
	CHECK(udc.ops->pullup(&udc, true) == 0, "readonly MUSB pullup must no-op");
	CHECK(musb.total_writes == 0U, "readonly MUSB must execute 0 MMIO writes");
	return 0;
}

static int
run_enum_and_data_suite(bool is_musb)
{
	struct test_ctrl_env e;
	env_init(&e, is_musb);

	/* 1. Init & soft-connect */
	CHECK(e.udc.ops->init(&e.udc) == 0, "UDC init failed");
	CHECK(!e.udc.pullup_on, "pullup must start off");
	CHECK(e.udc.ops->pullup(&e.udc, true) == 0, "pullup(true) failed");
	CHECK(e.udc.pullup_on, "pullup must be active");
	if (is_musb) {
		CHECK((e.musb.power & (MUSB_PWR_SOFTCONN | MUSB_PWR_HSENAB)) ==
		      (MUSB_PWR_SOFTCONN | MUSB_PWR_HSENAB), "MUSB SOFTCONN|HSENAB must be set");
	} else {
		CHECK((e.mtu3.power_mgmt & (MTU3_PM_SOFT_CONN | MTU3_PM_HS_ENABLE)) ==
		      (MTU3_PM_SOFT_CONN | MTU3_PM_HS_ENABLE), "MTU3 SOFT_CONN|HS_ENABLE must be set");
		CHECK((e.mtu3.u3_ctrl_0p & (MTU3_PORT_DIS | MTU3_PORT_PDN)) ==
		      (MTU3_PORT_DIS | MTU3_PORT_PDN), "MTU3 U3 port must stay disabled in Day-1 HS mode");
		CHECK((e.mtu3.u2_ctrl_0p & (MTU3_PORT_DIS | MTU3_PORT_PDN | MTU3_PORT_HOST_SEL)) == 0U,
		      "MTU3 U2 port must be enabled in Device mode");
	}

	/* 2. Bus Reset -> GET_DESCRIPTOR(DEVICE) -> verify 05ac:12a8 */
	env_host_reset(&e);
	CHECK(e.usb_enum.reset_count == 1U, "reset callback not invoked");
	CHECK(env_hw_dev_addr(&e) == 0U, "hw addr must be 0 after reset");

	uint8_t dev_desc[64] = { 0 };
	uint32_t n = 0U;
	env_host_setup(&e, 0x80U, MTK_USB_REQ_GET_DESCRIPTOR, (MTK_USB_DT_DEVICE << 8), 0U, 18U);
	CHECK(env_host_ep0_in(&e, dev_desc, &n), "GET_DESCRIPTOR(DEVICE) IN failed");
	CHECK(n == 18U, "device descriptor length must be 18");
	CHECK(dev_desc[8] == 0xACU && dev_desc[9] == 0x05U, "Apple VID 0x05AC mismatch");
	CHECK(dev_desc[10] == 0xA8U && dev_desc[11] == 0x12U, "Apple PID 0x12A8 mismatch");

	/* 3. SET_ADDRESS(7) — STRICT post-status-stage timing verification! */
	if (is_musb) e.musb.status_stage_seen = false;
	else         e.mtu3.status_stage_seen = false;

	env_host_setup(&e, 0x00U, MTK_USB_REQ_SET_ADDRESS, 7U, 0U, 0U);
	CHECK(env_hw_dev_addr(&e) == 0U,
	      "CRITICAL QUIRK: hw address MUST NOT change before SET_ADDRESS status stage ZLP!");

	CHECK(env_host_ep0_in(&e, NULL, &n), "SET_ADDRESS status stage ZLP failed");
	CHECK(n == 0U, "SET_ADDRESS status stage must be ZLP");
	if (is_musb) {
		CHECK(e.musb.status_stage_seen && e.musb.faddr_at_status_stage == 0U,
		      "MUSB FADDR must still be 0 DURING status stage ZLP");
	} else {
		CHECK(e.mtu3.status_stage_seen && e.mtu3.dev_addr_at_status_stage == 0U,
		      "MTU3 DEV_ADDR must still be 0 DURING status stage ZLP");
	}
	CHECK(env_hw_dev_addr(&e) == 7U, "hw address MUST become 7 immediately AFTER status stage");

	/* 4. EP0 64-byte split read: 103-byte composite Config Descriptor (64B + 39B) */
	uint8_t cfg_desc[128] = { 0 };
	uint32_t c1 = 0U, c2 = 0U;
	env_host_setup(&e, 0x80U, MTK_USB_REQ_GET_DESCRIPTOR, (MTK_USB_DT_CONFIG << 8), 0U, 255U);
	CHECK(env_host_ep0_in(&e, cfg_desc, &c1), "config desc chunk 1 failed");
	CHECK(c1 == 64U, "config desc chunk 1 must be 64 bytes");
	CHECK(env_host_ep0_in(&e, cfg_desc + 64U, &c2), "config desc chunk 2 failed");
	CHECK(c2 == 39U, "config desc chunk 2 must be 39 bytes (total 103)");
	CHECK(cfg_desc[2] == 103U && cfg_desc[4] == 3U, "composite config must have wTotalLength=103, 3 interfaces");
	/* Verify Interface 2 is Apple USBMux ff/fe/02 */
	CHECK(cfg_desc[80U + 5U] == 0xFFU && cfg_desc[80U + 6U] == 0xFEU && cfg_desc[80U + 7U] == 0x02U,
	      "Interface 2 class/subclass/proto must be ff/fe/02");

	/* 5. EP0 exact 64-byte split read (wLength=64 -> 64B, no trailing ZLP) + 82B UDID string (64B + 18B) */
	uint8_t str_desc[128] = { 0 };
	uint32_t s1 = 0U, s2 = 0U;
	env_host_setup(&e, 0x80U, MTK_USB_REQ_GET_DESCRIPTOR, (MTK_USB_DT_STRING << 8) | 3U, 0x0409U, 255U);
	CHECK(env_host_ep0_in(&e, str_desc, &s1) && s1 == 64U, "UDID string chunk 1 must be 64B");
	CHECK(env_host_ep0_in(&e, str_desc + 64U, &s2) && s2 == 18U, "UDID string chunk 2 must be 18B (40-char UTF-16LE + 2)");

	/* 6. SET_CONFIGURATION(1) + SET_INTERFACE(1, 1) + GET_INTERFACE + Apple bRequest=0x52 */
	env_host_setup(&e, 0x00U, MTK_USB_REQ_SET_CONFIGURATION, 1U, 0U, 0U);
	CHECK(env_host_ep0_in(&e, NULL, &n) && n == 0U, "SET_CONFIGURATION(1) status failed");
	CHECK(e.usb_enum.configured && e.udc.tx_ep[1].configured &&
	      e.udc.tx_ep[2].configured && e.udc.rx_ep[2].configured &&
	      e.udc.tx_ep[3].configured && e.udc.rx_ep[3].configured,
	      "EP1 IN + EP2 OUT/IN + EP3 OUT/IN must all be configured");

	/* Verify MUSB FIFO RAM has ZERO overlaps across all configured endpoints */
	if (is_musb) {
		uint32_t ranges[5][2] = {
			{ (uint32_t)e.musb.txfifoadd[1] * 8U, 16U },
			{ (uint32_t)e.musb.rxfifoadd[2] * 8U, 512U },
			{ (uint32_t)e.musb.txfifoadd[2] * 8U, 512U },
			{ (uint32_t)e.musb.rxfifoadd[3] * 8U, 512U },
			{ (uint32_t)e.musb.txfifoadd[3] * 8U, 512U }
		};
		for (int i = 0; i < 5; i++) {
			CHECK(ranges[i][0] >= 64U, "MUSB EP FIFO must not overlap EP0 [0..63]");
			for (int j = i + 1; j < 5; j++) {
				bool disjoint = (ranges[i][0] + ranges[i][1] <= ranges[j][0]) ||
				                (ranges[j][0] + ranges[j][1] <= ranges[i][0]);
				CHECK(disjoint, "MUSB dynamic FIFO allocations must never overlap");
			}
		}
	}

	env_host_setup(&e, 0x01U, MTK_USB_REQ_SET_INTERFACE, 1U, 1U, 0U);
	CHECK(env_host_ep0_in(&e, NULL, &n) && n == 0U, "SET_INTERFACE(1,1) failed");
	CHECK(e.usb_enum.ecm_alt == 1U, "ECM alt must be 1");

	uint8_t alt_out = 0xFFU;
	env_host_setup(&e, 0x81U, MTK_USB_REQ_GET_INTERFACE, 0U, 1U, 1U);
	CHECK(env_host_ep0_in(&e, &alt_out, &n) && n == 1U && alt_out == 1U, "GET_INTERFACE(1) must return 1");

	uint8_t apple_resp = 0U;
	env_host_setup(&e, 0xC0U, MTK_USB_REQ_APPLE_MUX_MODE, 0U, 0U, 1U);
	CHECK(env_host_ep0_in(&e, &apple_resp, &n) && n == 1U && apple_resp == 1U, "Apple bRequest=0x52 failed");

	/* 7. CDC-ECM 1514-byte multi-packet TX (512 + 512 + 490) + RX (512 + 512 + 490) */
	uint8_t eth_tx[1514];
	for (uint32_t i = 0U; i < sizeof(eth_tx); i++) {
		eth_tx[i] = (uint8_t)((i * 37U + 0x5AU) & 0xFFU);
	}
	mtk_bulk_tx_start(&e.tx[2], eth_tx, sizeof(eth_tx), 512U, true);
	CHECK(mtk_bulk_tx_step(&e.udc, 2U, &e.tx[2]) == 0, "1514B chunk 1 kick failed");

	uint8_t eth_reasm[1514];
	uint32_t got_total = 0U;
	uint32_t pkt_lens[4] = { 0 };
	uint32_t pkt_cnt = 0U;
	struct sim_pkt p;
	while (env_host_pull_in(&e, 2U, &p)) {
		CHECK(pkt_cnt < 4U, "too many packets for 1514B frame");
		pkt_lens[pkt_cnt++] = p.len;
		if (p.len > 0U) {
			memcpy(eth_reasm + got_total, p.data, p.len);
			got_total += p.len;
		}
	}
	CHECK(pkt_cnt == 3U && pkt_lens[0] == 512U && pkt_lens[1] == 512U && pkt_lens[2] == 490U,
	      "1514B TX must split into 512 + 512 + 490");
	CHECK(got_total == 1514U && memcmp(eth_tx, eth_reasm, 1514U) == 0,
	      "1514B TX byte-for-byte integrity mismatch");

	/* 1514B RX (Host -> Phone) */
	env_host_send_bulk(&e, 2U, eth_tx, sizeof(eth_tx), true);
	CHECK(e.completed_rx_count[2] == 1U && e.completed_rx_len[2] == 1514U,
	      "1514B RX frame count/length mismatch");
	CHECK(memcmp(e.completed_rx[2], eth_tx, 1514U) == 0, "1514B RX integrity mismatch");

	/* 8. Exact 1024-byte TX & RX (512 + 512 + ZLP!) */
	uint8_t frame1024[1024];
	for (uint32_t i = 0U; i < sizeof(frame1024); i++) {
		frame1024[i] = (uint8_t)((i ^ 0xA5U) & 0xFFU);
	}
	mtk_bulk_tx_start(&e.tx[2], frame1024, sizeof(frame1024), 512U, true);
	CHECK(mtk_bulk_tx_step(&e.udc, 2U, &e.tx[2]) == 0, "1024B chunk 1 kick failed");

	uint8_t reasm1024[1024];
	got_total = 0U;
	pkt_cnt = 0U;
	while (env_host_pull_in(&e, 2U, &p)) {
		CHECK(pkt_cnt < 4U, "too many packets for 1024B+ZLP frame");
		pkt_lens[pkt_cnt++] = p.len;
		if (p.len > 0U) {
			memcpy(reasm1024 + got_total, p.data, p.len);
			got_total += p.len;
		}
	}
	CHECK(pkt_cnt == 3U && pkt_lens[0] == 512U && pkt_lens[1] == 512U && pkt_lens[2] == 0U,
	      "1024B TX MUST terminate with trailing ZLP (512 + 512 + 0)");
	CHECK(got_total == 1024U && memcmp(frame1024, reasm1024, 1024U) == 0,
	      "1024B TX integrity mismatch");

	env_host_send_bulk(&e, 2U, frame1024, sizeof(frame1024), true);
	CHECK(e.completed_rx_count[2] == 2U && e.completed_rx_len[2] == 1024U,
	      "1024B+ZLP RX must complete on trailing ZLP");
	CHECK(memcmp(e.completed_rx[2], frame1024, 1024U) == 0, "1024B RX integrity mismatch");

	/* 9. Concurrent CDC-ECM (EP1 Notify + EP2 Bulk) interleaved with 05ac:12a8 USBMux (EP3 Bulk)! */
	uint8_t notify_pkt[8] = { 0xA1U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
	uint8_t ecm_frame[700];
	uint8_t mux_frame[600];
	for (uint32_t i = 0U; i < sizeof(ecm_frame); i++) ecm_frame[i] = (uint8_t)(0x10U + (i & 0x7FU));
	for (uint32_t i = 0U; i < sizeof(mux_frame); i++) mux_frame[i] = (uint8_t)(0x80U + (i & 0x7FU));

	CHECK(e.udc.ops->ep_tx_pio(&e.udc, 1U, notify_pkt, sizeof(notify_pkt), true) == 8, "EP1 notify TX failed");
	mtk_bulk_tx_start(&e.tx[2], ecm_frame, sizeof(ecm_frame), 512U, true);
	mtk_bulk_tx_start(&e.tx[3], mux_frame, sizeof(mux_frame), 512U, true);
	CHECK(mtk_bulk_tx_step(&e.udc, 2U, &e.tx[2]) == 0, "EP2 concurrent chunk 1 failed");
	CHECK(mtk_bulk_tx_step(&e.udc, 3U, &e.tx[3]) == 0, "EP3 USBMux concurrent chunk 1 failed");

	/* Interleave Host OUT packets on EP2 and EP3 while pulling IN packets on EP1, EP2, EP3 */
	if (is_musb) {
		musb_host_send_out(&e.musb, 2U, ecm_frame, 512U);
		musb_host_send_out(&e.musb, 3U, mux_frame, 512U);
	} else {
		mtu3_host_send_out(&e.mtu3, 2U, ecm_frame, 512U);
		mtu3_host_send_out(&e.mtu3, 3U, mux_frame, 512U);
	}
	(void)e.udc.ops->poll_events(&e.udc);

	struct sim_pkt p1, p2a, p2b, p3a, p3b;
	CHECK(env_host_pull_in(&e, 1U, &p1) && p1.len == 8U && memcmp(p1.data, notify_pkt, 8U) == 0,
	      "EP1 notify mismatch");
	CHECK(env_host_pull_in(&e, 3U, &p3a) && p3a.len == 512U, "EP3 USBMux chunk 1 mismatch");
	CHECK(env_host_pull_in(&e, 2U, &p2a) && p2a.len == 512U, "EP2 ECM chunk 1 mismatch");
	CHECK(env_host_pull_in(&e, 3U, &p3b) && p3b.len == 88U,  "EP3 USBMux chunk 2 mismatch");
	CHECK(env_host_pull_in(&e, 2U, &p2b) && p2b.len == 188U, "EP2 ECM chunk 2 mismatch");
	CHECK(memcmp(p2a.data, ecm_frame, 512U) == 0 && memcmp(p2b.data, ecm_frame + 512U, 188U) == 0,
	      "Concurrent ECM TX corrupted");
	CHECK(memcmp(p3a.data, mux_frame, 512U) == 0 && memcmp(p3b.data, mux_frame + 512U, 88U) == 0,
	      "Concurrent USBMux TX corrupted");

	/* Finish interleaved OUT packets on EP3 then EP2 */
	if (is_musb) {
		musb_host_send_out(&e.musb, 3U, mux_frame + 512U, 88U);
		musb_host_send_out(&e.musb, 2U, ecm_frame + 512U, 188U);
	} else {
		mtu3_host_send_out(&e.mtu3, 3U, mux_frame + 512U, 88U);
		mtu3_host_send_out(&e.mtu3, 2U, ecm_frame + 512U, 188U);
	}
	(void)e.udc.ops->poll_events(&e.udc);
	CHECK(e.completed_rx_count[3] == 1U && e.completed_rx_len[3] == 600U &&
	      memcmp(e.completed_rx[3], mux_frame, 600U) == 0,
	      "Concurrent USBMux EP3 RX corrupted");
	CHECK(e.completed_rx_count[2] == 3U && e.completed_rx_len[2] == 700U &&
	      memcmp(e.completed_rx[2], ecm_frame, 700U) == 0,
	      "Concurrent ECM EP2 RX corrupted");

	/* 10. EP STALL / CLEAR_FEATURE + Unsupported EP0 STALL + Bus Reset Re-Enumeration */
	env_host_setup(&e, 0x02U, MTK_USB_REQ_SET_FEATURE, 0U, 0x83U, 0U); /* HALT EP3 IN */
	CHECK(env_host_ep0_in(&e, NULL, &n) && n == 0U, "SET_FEATURE(HALT EP3 IN) failed");
	CHECK(e.udc.tx_ep[3].stalled, "EP3 IN must be stalled");

	uint8_t ep_st[2] = { 0 };
	env_host_setup(&e, 0x82U, MTK_USB_REQ_GET_STATUS, 0U, 0x83U, 2U);
	CHECK(env_host_ep0_in(&e, ep_st, &n) && n == 2U && ep_st[0] == 1U, "GET_STATUS(EP3 IN) must report halted=1");

	env_host_setup(&e, 0x02U, MTK_USB_REQ_CLEAR_FEATURE, 0U, 0x83U, 0U);
	CHECK(env_host_ep0_in(&e, NULL, &n) && n == 0U, "CLEAR_FEATURE(HALT EP3 IN) failed");
	CHECK(!e.udc.tx_ep[3].stalled, "EP3 IN must be unstalled");

	/* Unsupported request -> EP0 STALL, then recover on next SETUP */
	env_host_setup(&e, 0x80U, 0xEEU, 0U, 0U, 4U);
	CHECK(!env_host_ep0_in(&e, ep_st, &n), "unsupported request MUST stall EP0");
	CHECK(e.usb_enum.stall_count == 1U, "stall counter must increment");

	/* Bus reset + re-address to NEW address 19 (catches OR-without-mask bug!) */
	env_host_reset(&e);
	CHECK(env_hw_dev_addr(&e) == 0U && !e.usb_enum.configured, "bus reset must clear addr & config");
	env_host_setup(&e, 0x00U, MTK_USB_REQ_SET_ADDRESS, 19U, 0U, 0U);
	CHECK(env_host_ep0_in(&e, NULL, &n) && n == 0U, "re-address status stage failed");
	CHECK(env_hw_dev_addr(&e) == 19U, "re-address must cleanly set addr=19 (not 7|19=23!)");

	/* Soft-reset & detach cleanly */
	CHECK(e.udc.ops->soft_reset(&e.udc) == 0, "soft_reset failed");
	CHECK(env_hw_dev_addr(&e) == 0U && !e.udc.pullup_on, "soft_reset must clear addr & pullup");

	/* Verify ZERO PIO/DMA hardware protocol violations! */
	if (is_musb) {
		CHECK(e.musb.dma_bit_violations == 0U, "MUSB DMAENAB must NEVER be set in PIO mode");
	} else {
		CHECK(e.mtu3.dma_bit_violations == 0U, "MTU3 DMAREQEN must NEVER be set in PIO mode");
		CHECK(e.mtu3.risc_size_violations == 0U, "MTU3 U3D_RISC_SIZE must match every 1B/2B/4B FIFO write");
	}
	return 0;
}

static int test_mtu3_full_lifecycle(void) { return run_enum_and_data_suite(false); }
static int test_musb_full_lifecycle(void) { return run_enum_and_data_suite(true); }

/* ============================================================================
 * 5. Software TRB-to-PIO Bridge End-to-End Test (vayu_usbnet_{ecm,mux}.c ABI!)
 * ============================================================================ */

struct mock_upper {
	uint32_t connects;
	uint32_t resets;
	uint32_t disconnects;
	uint32_t ticks;
	uint32_t ep_events[MTK_VAYU_PHYS_MAX];
	uint32_t last_event[MTK_VAYU_PHYS_MAX];
};

static void mock_connect(void *c) { ((struct mock_upper *)c)->connects++; }
static void mock_reset(void *c) { ((struct mock_upper *)c)->resets++; }
static void mock_disconnect(void *c) { ((struct mock_upper *)c)->disconnects++; }
static void mock_tick(void *c) { ((struct mock_upper *)c)->ticks++; }
static void mock_ep_event(void *c, unsigned int phys, uint32_t ev, uint32_t st, uint32_t p)
{
	(void)st; (void)p;
	struct mock_upper *u = (struct mock_upper *)c;
	if (phys < MTK_VAYU_PHYS_MAX) {
		u->ep_events[phys]++;
		u->last_event[phys] = ev;
	}
}

static const struct mtk_bridge_upper_ops g_mock_upper_ops = {
	.ecm_connect    = mock_connect,
	.ecm_reset      = mock_reset,
	.ecm_disconnect = mock_disconnect,
	.ecm_ep_event   = mock_ep_event,
	.ecm_tick       = mock_tick
};

static int
run_trb_bridge_suite(bool is_musb)
{
	static uint8_t arena[MTK_VAYU_DMA_SIZE];
	struct mtk_usbnet_bridge br;
	struct mock_upper upper;
	struct mtu3_sim mtu3;
	struct musb_sim musb;

	memset(arena, 0, sizeof(arena));
	memset(&upper, 0, sizeof(upper));

	if (is_musb) {
		musb_sim_init(&musb);
		CHECK(mtk_bridge_init(&br, MTK_USB_MODE_MX6, true, false,
		                      &g_musb_sim_mmio, &musb, &g_mock_upper_ops, &upper,
		                      arena, sizeof(arena)) == 0, "MUSB bridge init failed");
	} else {
		mtu3_sim_init(&mtu3);
		CHECK(mtk_bridge_init(&br, MTK_USB_MODE_PRO7_MTU3, false, false,
		                      &g_mtu3_sim_mmio, &mtu3, &g_mock_upper_ops, &upper,
		                      arena, sizeof(arena)) == 0, "MTU3 bridge init failed");
	}
	CHECK(mtk_bridge_start(&br) == 0, "bridge start failed");

	/* Arm EP0 SETUP just like vayu_usbnet.c does */
	mtk_bridge_setup_arm(&br);

	/* Host sends Bus Reset */
	if (is_musb) musb_host_bus_reset(&musb);
	else         mtu3_host_bus_reset(&mtu3);
	(void)mtk_bridge_poll(&br);
	CHECK(upper.resets == 1U && upper.connects >= 1U, "bridge must forward reset & connect");

	/* Host sends SET_ADDRESS(11) -> upper writes virtual USB_DCFG, starts STATUS2 IN TRB */
	uint8_t set_addr_pkt[8] = { 0x00U, 0x05U, 11U, 0U, 0U, 0U, 0U, 0U };
	if (is_musb) musb_host_send_setup(&musb, set_addr_pkt);
	else         mtu3_host_send_setup(&mtu3, set_addr_pkt);
	(void)mtk_bridge_poll(&br);
	CHECK(upper.ep_events[MTK_VAYU_EP_EP0OUT] == 1U, "bridge must deliver SETUP XFERCOMPLETE");
	CHECK(memcmp(arena + MTK_VAYU_DMA_EP0_SETUP, set_addr_pkt, 8U) == 0, "SETUP bytes in DMA arena mismatch");

	/* Exactly what vayu_usbnet_ecm.c:598 does: write USB_DCFG then start EP0 IN STATUS2 TRB */
	mtk_bridge_wr(&br, MTK_VAYU_DCFG, (mtk_bridge_rd(&br, MTK_VAYU_DCFG) & ~MTK_VAYU_DCFG_DEVADDR) | (11U << 3));
	mtk_bridge_trb(&br, 0x1000U, MTK_VAYU_DMA_EP0_SETUP, 0U,
	               MTK_VAYU_TRB_HWO | MTK_VAYU_TRB_LST | (MTK_VAYU_TRBCTL_CTRL_STAT2 << 4));
	uint32_t rsc = 0U;
	CHECK(mtk_bridge_ep_cmd_rsc(&br, MTK_VAYU_EP_EP0IN, MTK_VAYU_DEPCMD_STARTXFER, 0U, 0x1000U, 0U, &rsc) == 0,
	      "EP0 STATUS2 start failed");
	/* Verify address NOT committed before status ZLP! */
	if (is_musb) CHECK(musb.faddr == 0U, "bridge MUSB FADDR must wait until status ZLP finishes");
	else         CHECK(((mtu3.device_conf >> 24) & 0x7FU) == 0U, "bridge MTU3 DEV_ADDR must wait until status ZLP");

	uint32_t zlen = 99U;
	CHECK(is_musb ? musb_host_clock_ep0_in(&musb, NULL, &zlen)
	              : mtu3_host_clock_ep0_in(&mtu3, NULL, &zlen), "bridge status ZLP clock failed");
	(void)mtk_bridge_poll(&br);
	CHECK(zlen == 0U && upper.ep_events[MTK_VAYU_EP_EP0IN] == 1U, "bridge status completion mismatch");
	if (is_musb) CHECK(musb.faddr == 11U, "bridge MUSB FADDR must commit 11 post-status");
	else         CHECK(((mtu3.device_conf >> 24) & 0x7FU) == 11U, "bridge MTU3 DEV_ADDR must commit 11 post-status");

	/* Configure EP1 IN (notify), EP2 OUT/IN (ECM), EP3 OUT/IN (USBMux) exactly like ecm.c & mux.c */
	CHECK(mtk_bridge_ep_config(&br, MTK_VAYU_EP_NOTIFY, MTK_USB_XFER_INT, 16U, 1U, 9U, false, 0U) == 0, "cfg EP1");
	CHECK(mtk_bridge_ep_config(&br, MTK_VAYU_EP_OUT, MTK_USB_XFER_BULK, 512U, 0U, 0U, true, 0U) == 0, "cfg EP2 OUT");
	CHECK(mtk_bridge_ep_config(&br, MTK_VAYU_EP_IN, MTK_USB_XFER_BULK, 512U, 2U, 0U, true, 0U) == 0, "cfg EP2 IN");
	CHECK(mtk_bridge_ep_config(&br, MTK_VAYU_EP_MUX_OUT, MTK_USB_XFER_BULK, 512U, 0U, 0U, true, 0U) == 0, "cfg EP3 OUT");
	CHECK(mtk_bridge_ep_config(&br, MTK_VAYU_EP_MUX_IN, MTK_USB_XFER_BULK, 512U, 3U, 0U, true, 0U) == 0, "cfg EP3 IN");

	/* Set up 4-slot circular TRB ring + LINK TRB on EP2 OUT & EP2 IN to verify LINK wraparound over 10 frames! */
	const uint32_t out_ring = 0x1280U;
	const uint32_t in_ring  = 0x1480U;
	const uint32_t out_data = 0x2000U;
	const uint32_t in_data  = 0x12000U;
	for (uint32_t s = 0U; s < 4U; s++) {
		mtk_bridge_trb(&br, out_ring + s * 16U, out_data + s * 2048U, 2048U,
		               MTK_VAYU_TRB_HWO | (MTK_VAYU_TRBCTL_NORMAL << 4));
		mtk_bridge_trb(&br, in_ring + s * 16U, 0U, 0U, 0U);
	}
	mtk_bridge_trb(&br, out_ring + 4U * 16U, out_ring, 0U, MTK_VAYU_TRB_HWO | (MTK_VAYU_TRBCTL_LINK << 4));
	mtk_bridge_trb(&br, in_ring + 4U * 16U,  in_ring,  0U, MTK_VAYU_TRB_HWO | (MTK_VAYU_TRBCTL_LINK << 4));

	CHECK(mtk_bridge_ep_cmd_rsc(&br, MTK_VAYU_EP_OUT, MTK_VAYU_DEPCMD_STARTXFER, 0U, out_ring, 0U, &rsc) == 0,
	      "EP2 OUT ring start failed");

	/* Send 10 frames (mixing 1514B and 1024B+ZLP!) through the 4-slot ring -> forces 2.5x LINK wraparounds! */
	for (uint32_t f = 0U; f < 10U; f++) {
		uint32_t slot = f % 4U;
		uint32_t flen = (f % 2U == 0U) ? 1514U : 1024U;
		uint8_t frame[1514];
		for (uint32_t i = 0U; i < flen; i++) {
			frame[i] = (uint8_t)((f * 13U + i) & 0xFFU);
		}
		/* Host -> Phone (EP2 OUT) */
		uint32_t pos = 0U;
		while (pos < flen) {
			uint32_t chunk = (flen - pos) > 512U ? 512U : (flen - pos);
			if (is_musb) musb_host_send_out(&musb, 2U, frame + pos, chunk);
			else         mtu3_host_send_out(&mtu3, 2U, frame + pos, chunk);
			(void)mtk_bridge_poll(&br);
			pos += chunk;
		}
		if ((flen % 512U) == 0U) {
			if (is_musb) musb_host_send_out(&musb, 2U, frame, 0U);
			else         mtu3_host_send_out(&mtu3, 2U, frame, 0U);
			(void)mtk_bridge_poll(&br);
		}
		struct mtk_vayu_trb *rt = (struct mtk_vayu_trb *)(void *)(arena + out_ring + slot * 16U);
		CHECK((rt->ctrl & MTK_VAYU_TRB_HWO) == 0U, "RX TRB HWO must clear on frame completion");
		CHECK((2048U - rt->size) == flen, "RX TRB remaining size mismatch");
		CHECK(memcmp(arena + out_data + slot * 2048U, frame, flen) == 0, "RX TRB payload mismatch");
		/* Re-arm RX slot just like vayu_usbnet_ecm.c out_drain() */
		mtk_bridge_trb(&br, out_ring + slot * 16U, out_data + slot * 2048U, 2048U,
		               MTK_VAYU_TRB_HWO | (MTK_VAYU_TRBCTL_NORMAL << 4));

		/* Phone -> Host (EP2 IN) */
		memcpy(arena + in_data + slot * 2048U, frame, flen);
		mtk_bridge_trb(&br, in_ring + slot * 16U, in_data + slot * 2048U, flen,
		               MTK_VAYU_TRB_HWO | (MTK_VAYU_TRBCTL_NORMAL << 4));
		if (f == 0U) {
			CHECK(mtk_bridge_ep_cmd_rsc(&br, MTK_VAYU_EP_IN, MTK_VAYU_DEPCMD_STARTXFER, 0U, in_ring, 0U, &rsc) == 0,
			      "EP2 IN ring start failed");
		} else {
			CHECK(mtk_bridge_ep_cmd_rsc(&br, MTK_VAYU_EP_IN, MTK_VAYU_DEPCMD_UPDATEXFER, 0U, 0U, 0U, NULL) == 0,
			      "EP2 IN UPDATETRANSFER failed");
		}
		uint8_t got[1514];
		uint32_t got_len = 0U;
		uint32_t pkts = 0U;
		struct sim_pkt sp;
		while (is_musb ? musb_host_pull_in(&musb, 2U, &sp) : mtu3_host_pull_in(&mtu3, 2U, &sp)) {
			if (sp.len > 0U) {
				memcpy(got + got_len, sp.data, sp.len);
				got_len += sp.len;
			}
			pkts++;
			(void)mtk_bridge_poll(&br);
		}
		CHECK(got_len == flen && memcmp(got, frame, flen) == 0, "TX TRB payload mismatch");
		CHECK(pkts == 3U, "both 1514B (512+512+490) and 1024B (512+512+ZLP) must emit 3 USB packets");
		struct mtk_vayu_trb *tt = (struct mtk_vayu_trb *)(void *)(arena + in_ring + slot * 16U);
		CHECK((tt->ctrl & MTK_VAYU_TRB_HWO) == 0U && tt->size == 0U, "TX TRB must retire with HWO=0");
	}
	CHECK(upper.ep_events[MTK_VAYU_EP_OUT] == 10U && upper.ep_events[MTK_VAYU_EP_IN] == 10U,
	      "must deliver exactly 10 RX and 10 TX ring events across LINK wraparounds");

	/* Also verify EP3 USBMux TRB ring (05ac:12a8) simultaneously on the bridge */
	const uint32_t mux_in_trb = 0x22300U;
	const uint32_t mux_in_buf = 0x28000U;
	const uint8_t usbmux_hdr[16] = {
		16U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 8U, 0U, 0U, 0U, 1U, 0U, 0U, 0U /* USBMux v1/v2 plist msg */
	};
	memcpy(arena + mux_in_buf, usbmux_hdr, sizeof(usbmux_hdr));
	mtk_bridge_trb(&br, mux_in_trb, mux_in_buf, sizeof(usbmux_hdr),
	               MTK_VAYU_TRB_HWO | MTK_VAYU_TRB_LST | (MTK_VAYU_TRBCTL_NORMAL << 4));
	CHECK(mtk_bridge_ep_cmd_rsc(&br, MTK_VAYU_EP_MUX_IN, MTK_VAYU_DEPCMD_STARTXFER, 0U, mux_in_trb, 0U, &rsc) == 0,
	      "EP3 USBMux STARTTRANSFER failed");
	struct sim_pkt mp;
	CHECK(is_musb ? musb_host_pull_in(&musb, 3U, &mp) : mtu3_host_pull_in(&mtu3, 3U, &mp),
	      "EP3 USBMux pull failed");
	(void)mtk_bridge_poll(&br);
	CHECK(mp.len == 16U && memcmp(mp.data, usbmux_hdr, 16U) == 0, "EP3 USBMux payload mismatch");
	CHECK(upper.ep_events[MTK_VAYU_EP_MUX_IN] == 1U, "EP3 USBMux XFERCOMPLETE not delivered");

	mtk_bridge_quiesce(&br);
	CHECK(!br.udc.pullup_on, "quiesce must drop pullup");
	return 0;
}

static int test_bridge_mtu3(void) { return run_trb_bridge_suite(false); }
static int test_bridge_musb(void) { return run_trb_bridge_suite(true); }

static int
run_edge_cases_suite(bool is_musb)
{
	struct test_ctrl_env e;
	env_init(&e, is_musb);
	if (!is_musb) {
		/* Explicitly test MX6 default MTU3 binding (meizu_usb=2, force_musb=false) */
		mtu3_sim_init(&e.mtu3);
		mtk_udc_bind(&e.udc, MTK_USB_MODE_MX6, false, false,
		             &g_mtu3_sim_mmio, &e.mtu3, &g_env_cbs, &e,
		             &mtk_mtu3_udc_ops, &mtk_musb_udc_ops);
		CHECK(e.udc.ctrl_kind == MTK_USB_CTRL_MTU3, "MX6 default must bind MTU3 per mx6-stock-boot-dtb.dts");
	}
	CHECK(e.udc.ops->init(&e.udc) == 0 && e.udc.ops->pullup(&e.udc, true) == 0, "edge init failed");
	env_host_reset(&e);

	/* Configure EP2 OUT/IN */
	env_host_setup(&e, 0x00U, MTK_USB_REQ_SET_CONFIGURATION, 1U, 0U, 0U);
	uint32_t n = 0U;
	CHECK(env_host_ep0_in(&e, NULL, &n) && n == 0U, "edge SET_CONFIGURATION failed");

	/* 1. Odd PIO tail sizes: 1B, 2B, 3B, 5B, 7B, 17B, 511B, 512B+ZLP, 513B
	 *    Exercises EVERY MTU3 RISC_SIZE (4B/2B/1B) and MUSB 32/16/8b FIFO tail path! */
	static const uint32_t sizes[] = { 1U, 2U, 3U, 5U, 7U, 17U, 511U, 512U, 513U };
	for (size_t idx = 0; idx < sizeof(sizes) / sizeof(sizes[0]); idx++) {
		uint32_t len = sizes[idx];
		uint8_t payload[520];
		for (uint32_t i = 0U; i < len; i++) {
			payload[i] = (uint8_t)((len * 7U + i * 19U + 3U) & 0xFFU);
		}
		mtk_bulk_tx_start(&e.tx[2], payload, len, 512U, true);
		(void)mtk_bulk_tx_step(&e.udc, 2U, &e.tx[2]);

		uint8_t got[520];
		uint32_t got_len = 0U;
		uint32_t pkts = 0U;
		struct sim_pkt sp;
		while (env_host_pull_in(&e, 2U, &sp)) {
			if (sp.len > 0U) {
				memcpy(got + got_len, sp.data, sp.len);
				got_len += sp.len;
			}
			pkts++;
		}
		CHECK(got_len == len && memcmp(got, payload, len) == 0, "odd-size TX integrity mismatch");
		if (len == 512U) {
			CHECK(pkts == 2U, "exact 512B TX MUST emit 512B + trailing ZLP (2 packets)");
		} else if (len == 513U) {
			CHECK(pkts == 2U, "513B TX must emit 512B + 1B (2 packets)");
		} else {
			CHECK(pkts == 1U, "short packet TX must emit 1 packet");
		}

		/* RX direction for same odd size */
		uint32_t before = e.completed_rx_count[2];
		env_host_send_bulk(&e, 2U, payload, len, true);
		CHECK(e.completed_rx_count[2] == before + 1U && e.completed_rx_len[2] == len,
		      "odd-size RX completion/len mismatch");
		CHECK(memcmp(e.completed_rx[2], payload, len) == 0, "odd-size RX integrity mismatch");
	}

	/* 2. Exact 64-byte EP0 transfer when host requests wLength=128 -> MUST send 64B + ZLP! */
	uint8_t exact64[64];
	for (uint32_t i = 0U; i < 64U; i++) {
		exact64[i] = (uint8_t)(0xC0U ^ i);
	}
	memcpy(e.usb_enum.ep0_buf, exact64, 64U);
	mtk_usb_enum_ep0_send(&e.usb_enum, 64U, 128U);
	uint8_t ep0_p1[64] = { 0 };
	uint32_t l1 = 99U, l2 = 99U;
	CHECK(env_host_ep0_in(&e, ep0_p1, &l1) && l1 == 64U, "EP0 exact-64B packet 1 must be 64B");
	CHECK(memcmp(ep0_p1, exact64, 64U) == 0, "EP0 exact-64B payload mismatch");
	CHECK(env_host_ep0_in(&e, NULL, &l2) && l2 == 0U, "EP0 exact-64B (< wLength) MUST emit trailing ZLP");

	/* 3. Suspend / Resume / Disconnect interrupt handling */
	if (is_musb) {
		e.musb.intrusb |= MUSB_IUSB_SUSPEND | MUSB_IUSB_RESUME | MUSB_IUSB_DISCONNECT;
	} else {
		e.mtu3.common_usb_intr |= MTU3_USB2_INTR_SUSPEND | MTU3_USB2_INTR_RESUME | MTU3_USB2_INTR_DISCONN;
	}
	CHECK(e.udc.ops->poll_events(&e.udc) >= 3, "suspend/resume/disconnect events not polled");
	if (!is_musb) {
		CHECK(e.mtu3.risc_size_violations == 0U, "odd-size MTU3 RISC_SIZE violations detected");
		CHECK(e.mtu3.risc_size == MTU3_RISC_SIZE_4B, "MTU3 RISC_SIZE must be restored to 4B");
	}
	return 0;
}

static int test_edge_cases_mx6_mtu3(void) { return run_edge_cases_suite(false); }
static int test_edge_cases_musb(void)     { return run_edge_cases_suite(true); }

int
main(void)
{
	printf("=== MZ05 MediaTek Polled-PIO USB UDC (MTU3 + MUSB) & TRB Bridge Test Suite ===\n");
	RUN_TEST(test_bootarg_safety_gate);
	RUN_TEST(test_mtu3_full_lifecycle);
	RUN_TEST(test_musb_full_lifecycle);
	RUN_TEST(test_bridge_mtu3);
	RUN_TEST(test_bridge_musb);
	RUN_TEST(test_edge_cases_mx6_mtu3);
	RUN_TEST(test_edge_cases_musb);

	printf("\nResult: %d/%d tests passed (%d failed)\n",
	       g_tests_run - g_tests_failed, g_tests_run, g_tests_failed);
	return g_tests_failed == 0 ? 0 : 1;
}

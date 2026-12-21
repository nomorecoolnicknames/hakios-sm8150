/*
 * Copyright (c) 2026 HakiOS (Meizu MediaTek port — Task MZ05).
 *
 * mtk_musb.c — MediaTek MUSB (Mentor HDRC) Polled-PIO USB Device Controller
 * Bottom-Half for MediaTek MT67xx MUSB blocks (0x11200000 / SIF 0x11210000, SPI 73;
 * verified against meizu_mx6_m95 drivers/misc/mediatek/usb20/mtk_musb_reg.h,
 * musb_core.c, musb_gadget_ep0.c).
 *
 * Design:
 *   - 100% Polled PIO FIFO (ZERO DMA / QMU, ZERO IOMMU/cache-coherency hazards).
 *   - Exact Mentor HDRC SET_ADDRESS post-status-stage quirk: latches pending_addr
 *     on SETUP and commits MUSB_REG_FADDR ONLY after the EP0 ZLP status stage
 *     completes (MUSB_CSR0_P_DATAEND clears).
 *   - Exact MediaTek W1C interrupt status clearing (INTRTX/INTRRX/INTRUSB) and
 *     Mentor WZC bit preservation on CSR0/TXCSR/RXCSR.
 *   - Unified dynamic FIFO RAM allocator (byte 0..63 reserved for EP0, 8B units
 *     in TXFIFOADD/RXFIFOADD).
 *   - Strictly gated behind meizu_usb=1|2 (meizu_usb=0 => zero MMIO writes).
 */
#include "mtk_usb_udc_logic.h"

#ifdef KERNEL
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <sys/systm.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
#endif

static uint8_t
musb_fifosz_encode(uint16_t maxpkt)
{
	/* Mentor HDRC encoding: size = 2^(sz + 3) bytes (0=8B, 3=64B, 6=512B, 7=1024B) */
	uint32_t sz = 8U;
	uint8_t code = 0U;
	while (sz < (uint32_t)maxpkt && code < 9U) {
		sz <<= 1;
		code++;
	}
	return code;
}

static uint32_t
musb_fifo_round_bytes(uint16_t maxpkt)
{
	uint32_t sz = 8U;
	while (sz < (uint32_t)maxpkt && sz < 4096U) {
		sz <<= 1;
	}
	return sz;
}

static inline void
musb_ep_select(struct mtk_udc *udc, uint8_t ep_num)
{
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_INDEX, ep_num);
}

static void
musb_fifo_write_pio(struct mtk_udc *udc, uint8_t ep_num, const uint8_t *buf, uint32_t len)
{
	uint32_t fifo_off = MUSB_REG_FIFO(ep_num);
	uint32_t pos = 0U;

	while (pos + 4U <= len) {
		uint32_t w = (uint32_t)buf[pos] |
		             ((uint32_t)buf[pos + 1U] << 8) |
		             ((uint32_t)buf[pos + 2U] << 16) |
		             ((uint32_t)buf[pos + 3U] << 24);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, fifo_off, w);
		pos += 4U;
	}
	if (pos + 2U <= len) {
		uint16_t h = (uint16_t)((uint16_t)buf[pos] | ((uint16_t)buf[pos + 1U] << 8));
		mtk_udc_wr16(udc, MTK_MMIO_MAC, fifo_off, h);
		pos += 2U;
	}
	if (pos < len) {
		mtk_udc_wr8(udc, MTK_MMIO_MAC, fifo_off, buf[pos]);
	}
}

static void
musb_fifo_read_pio(struct mtk_udc *udc, uint8_t ep_num, uint8_t *buf, uint32_t count, uint32_t cap)
{
	uint32_t fifo_off = MUSB_REG_FIFO(ep_num);
	uint32_t pos = 0U;

	while (pos + 4U <= count) {
		uint32_t w = mtk_udc_rd32(udc, MTK_MMIO_MAC, fifo_off);
		for (uint32_t b = 0U; b < 4U; b++) {
			if (pos + b < cap && buf != NULL) {
				buf[pos + b] = (uint8_t)((w >> (b * 8U)) & 0xFFU);
			}
		}
		pos += 4U;
	}
	if (pos + 2U <= count) {
		uint16_t h = mtk_udc_rd16(udc, MTK_MMIO_MAC, fifo_off);
		if (pos < cap && buf != NULL) {
			buf[pos] = (uint8_t)(h & 0xFFU);
		}
		if (pos + 1U < cap && buf != NULL) {
			buf[pos + 1U] = (uint8_t)((h >> 8) & 0xFFU);
		}
		pos += 2U;
	}
	if (pos < count) {
		uint8_t v = mtk_udc_rd8(udc, MTK_MMIO_MAC, fifo_off);
		if (pos < cap && buf != NULL) {
			buf[pos] = v;
		}
	}
}

static void
musb_reset_ep_bookkeeping(struct mtk_udc *udc)
{
	/* MUSB uses ONE unified FIFO RAM; bytes [0..63] are fixed to EP0 */
	udc->tx_fifo_next = MTK_USB_EP0_MAXPKT;
	udc->rx_fifo_next = MTK_USB_EP0_MAXPKT;
	udc->ep0_phase = MTK_EP0_HW_IDLE;
	udc->addr_pending = false;
	udc->pending_addr = 0U;
	for (uint32_t i = 0; i < MTK_USB_EP_MAX; i++) {
		udc->tx_ep[i].configured = false;
		udc->tx_ep[i].stalled = false;
		udc->tx_ep[i].fifo_addr = 0U;
		udc->rx_ep[i].configured = false;
		udc->rx_ep[i].stalled = false;
		udc->rx_ep[i].fifo_addr = 0U;
	}
	udc->tx_ep[0].configured = true;
	udc->tx_ep[0].maxpkt = MTK_USB_EP0_MAXPKT;
	udc->rx_ep[0].configured = true;
	udc->rx_ep[0].maxpkt = MTK_USB_EP0_MAXPKT;
}

static int
mtk_musb_init(struct mtk_udc *udc)
{
	if (udc == NULL) {
		return -1;
	}
	udc->hw_id = (uint32_t)mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_HWVERS);

	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		return 0;
	}

	/* 1. Disable interrupts & flush W1C pending status (musb_generic_disable) */
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_INTRUSBE, 0U);
	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRTXE, 0U);
	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRRXE, 0U);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTK_MUSB_L1INTM, 0U);

	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRRX, 0xFFFFU);
	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRTX, 0xFFFFU);
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_INTRUSB, 0xEFU);

	/* 2. Drop pullup cleanly, reset function address to 0 */
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_POWER, MUSB_PWR_HSENAB);
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_FADDR, 0U);
	udc->dev_addr = 0U;

	/* 3. Enable EP0 + common USB bus interrupt sources for polling (GIC stays masked) */
	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRTXE, 0x0001U);
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_INTRUSBE,
	            MUSB_IUSB_RESET | MUSB_IUSB_DISCONNECT | MUSB_IUSB_SUSPEND | MUSB_IUSB_RESUME);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTK_MUSB_L1INTM,
	             MTK_MUSB_L1_TX_INT | MTK_MUSB_L1_RX_INT | MTK_MUSB_L1_USBCOM_INT);

	musb_reset_ep_bookkeeping(udc);
	udc->speed = MTK_USB_SPEED_HIGH;
	udc->pullup_on = false;
	udc->initialized = true;
	return 0;
}

static int
mtk_musb_pullup(struct mtk_udc *udc, bool enable)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	if (enable) {
		mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_POWER,
		            MUSB_PWR_SOFTCONN | MUSB_PWR_HSENAB | MUSB_PWR_ENSUSPEND);
	} else {
		uint8_t pwr = mtk_udc_rd8(udc, MTK_MMIO_MAC, MUSB_REG_POWER);
		mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_POWER, (uint8_t)(pwr & ~MUSB_PWR_SOFTCONN));
	}
	udc->pullup_on = enable;
	return 0;
}

static int
mtk_musb_set_addr(struct mtk_udc *udc, uint8_t addr, bool after_status)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	/* CRITICAL MUSB QUIRK: NEVER write MUSB_FADDR before the SET_ADDRESS ZLP
	 * status stage finishes! Latch pending_addr and commit after DATAEND clears. */
	if (after_status) {
		udc->pending_addr = (uint8_t)(addr & 0x7FU);
		udc->addr_pending = true;
		return 0;
	}
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_FADDR, (uint8_t)(addr & 0x7FU));
	udc->dev_addr = (uint8_t)(addr & 0x7FU);
	udc->addr_pending = false;
	return 0;
}

int
mtk_musb_ep0_status_ack(struct mtk_udc *udc)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	musb_ep_select(udc, 0U);
	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0,
	             MUSB_CSR0_P_SVDRXPKTRDY | MUSB_CSR0_P_DATAEND);
	udc->ep0_phase = MTK_EP0_HW_STATUS_IN;
	return 0;
}

static int
mtk_musb_ep_cfg(struct mtk_udc *udc, uint8_t ep_num, bool is_in,
                uint8_t xfer_type, uint16_t maxpkt, uint8_t binterval)
{
	(void)binterval;
	if (udc == NULL || ep_num >= MTK_USB_EP_MAX) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	if (ep_num == 0U) {
		return 0;
	}

	uint8_t sz_code = musb_fifosz_encode(maxpkt);
	uint32_t alloc_bytes = musb_fifo_round_bytes(maxpkt);
	struct mtk_udc_ep_state *ep = is_in ? &udc->tx_ep[ep_num] : &udc->rx_ep[ep_num];

	if (!ep->configured) {
		/* MUSB shares ONE unified FIFO RAM across all TX and RX EPs */
		uint32_t byte_off = udc->tx_fifo_next;
		ep->fifo_addr = (uint16_t)(byte_off >> 3); /* 8-byte units */
		udc->tx_fifo_next += alloc_bytes;
		udc->rx_fifo_next = udc->tx_fifo_next;
	}
	ep->configured = true;
	ep->stalled = false;
	ep->xfer_type = xfer_type;
	ep->maxpkt = maxpkt;
	ep->fifo_sz_code = sz_code;

	musb_ep_select(udc, ep_num);
	if (is_in) {
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXMAXP, maxpkt);
		mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_TXFIFOSZ, sz_code);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXFIFOADD, ep->fifo_addr);
		uint16_t csr = MUSB_TXCSR_MODE | MUSB_TXCSR_CLRDATATOG | MUSB_TXCSR_FLUSHFIFO;
		if (xfer_type == MTK_USB_XFER_ISOC) {
			csr |= MUSB_TXCSR_P_ISO;
		}
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR, csr);
		/* Reset MediaTek TX data-toggle register for this EP */
		uint16_t bit = (uint16_t)(1U << ep_num);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXTOGEN, bit);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXTOG, 0U);
		uint16_t txe = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_INTRTXE);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRTXE, (uint16_t)(txe | bit));
	} else {
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXMAXP, maxpkt);
		mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_RXFIFOSZ, sz_code);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXFIFOADD, ep->fifo_addr);
		uint16_t csr = MUSB_RXCSR_CLRDATATOG | MUSB_RXCSR_FLUSHFIFO;
		if (xfer_type == MTK_USB_XFER_ISOC) {
			csr |= MUSB_RXCSR_P_ISO;
		}
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR, csr);
		/* Reset MediaTek RX data-toggle register for this EP */
		uint16_t bit = (uint16_t)(1U << ep_num);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXTOGEN, bit);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXTOG, 0U);
		uint16_t rxe = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_INTRRXE);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRRXE, (uint16_t)(rxe | bit));
	}
	return 0;
}

static int
mtk_musb_ep_tx_pio(struct mtk_udc *udc, uint8_t ep_num,
                   const uint8_t *buf, uint32_t len, bool is_last)
{
	if (udc == NULL || ep_num >= MTK_USB_EP_MAX) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return -1;
	}
	if (len > 0U && buf == NULL) {
		return -1;
	}

	musb_ep_select(udc, ep_num);
	if (ep_num == 0U) {
		uint16_t csr0 = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0);
		if ((csr0 & MUSB_CSR0_TXPKTRDY) != 0U) {
			return -2;
		}
		if (len > 0U) {
			musb_fifo_write_pio(udc, 0U, buf, len);
		}
		uint16_t w = MUSB_CSR0_TXPKTRDY;
		if (is_last) {
			w |= MUSB_CSR0_P_DATAEND;
			udc->ep0_phase = MTK_EP0_HW_STATUS_OUT;
		} else {
			udc->ep0_phase = MTK_EP0_HW_DATA_IN;
		}
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0, w);
		return (int)len;
	}

	uint16_t txcsr = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR);
	if ((txcsr & MUSB_TXCSR_TXPKTRDY) != 0U) {
		return -2;
	}
	if (len > 0U) {
		musb_fifo_write_pio(udc, ep_num, buf, len);
	}
	/* Preserve WZC bits, never enable DMAENAB */
	uint16_t w = (uint16_t)((txcsr & ~(MUSB_TXCSR_DMAENAB | MUSB_TXCSR_P_UNDERRUN)) |
	                        MUSB_TXCSR_P_WZC_BITS | MUSB_TXCSR_TXPKTRDY);
	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR, w);
	return (int)len;
}

static int
mtk_musb_ep_rx_pio(struct mtk_udc *udc, uint8_t ep_num,
                   uint8_t *buf, uint32_t cap, uint32_t *out_len)
{
	if (udc == NULL || ep_num >= MTK_USB_EP_MAX) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return -1;
	}

	musb_ep_select(udc, ep_num);
	if (ep_num == 0U) {
		uint16_t csr0 = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0);
		if ((csr0 & MUSB_CSR0_RXPKTRDY) == 0U) {
			if (out_len != NULL) {
				*out_len = 0U;
			}
			return -2;
		}
		uint32_t cnt = (uint32_t)(mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_COUNT0) & 0x7FU);
		musb_fifo_read_pio(udc, 0U, buf, cnt, cap);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0, MUSB_CSR0_P_SVDRXPKTRDY);
		if (out_len != NULL) {
			*out_len = cnt < cap ? cnt : cap;
		}
		return 0;
	}

	uint16_t rxcsr = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR);
	if ((rxcsr & MUSB_RXCSR_RXPKTRDY) == 0U) {
		if (out_len != NULL) {
			*out_len = 0U;
		}
		return -2;
	}
	uint32_t cnt = (uint32_t)(mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_RXCOUNT) & 0x1FFFU);
	musb_fifo_read_pio(udc, ep_num, buf, cnt, cap);
	/* Write 0 to RXPKTRDY while keeping other WZC bits 1 so SENTSTALL/OVERRUN aren't cleared */
	uint16_t w = (uint16_t)((rxcsr | MUSB_RXCSR_P_WZC_BITS) & ~MUSB_RXCSR_RXPKTRDY);
	mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR, w);
	if (out_len != NULL) {
		*out_len = cnt < cap ? cnt : cap;
	}
	return 0;
}

static int
mtk_musb_ep_stall(struct mtk_udc *udc, uint8_t ep_num, bool is_in, bool stall)
{
	if (udc == NULL || ep_num >= MTK_USB_EP_MAX) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}

	musb_ep_select(udc, ep_num);
	if (ep_num == 0U) {
		if (stall) {
			mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0,
			             MUSB_CSR0_P_SVDRXPKTRDY | MUSB_CSR0_P_SENDSTALL);
			udc->ep0_phase = MTK_EP0_HW_IDLE;
		} else {
			uint16_t csr0 = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0);
			mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0,
			             (uint16_t)(csr0 & ~(MUSB_CSR0_P_SENDSTALL | MUSB_CSR0_P_SENTSTALL)));
		}
		udc->tx_ep[0].stalled = stall;
		udc->rx_ep[0].stalled = stall;
		return 0;
	}

	if (is_in) {
		uint16_t csr = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR);
		if (stall) {
			mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR,
			             (uint16_t)(csr | MUSB_TXCSR_P_WZC_BITS | MUSB_TXCSR_P_SENDSTALL));
		} else {
			mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR,
			             (uint16_t)((csr & ~(MUSB_TXCSR_P_SENDSTALL | MUSB_TXCSR_P_SENTSTALL)) |
			                        MUSB_TXCSR_CLRDATATOG));
		}
		udc->tx_ep[ep_num].stalled = stall;
	} else {
		uint16_t csr = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR);
		if (stall) {
			mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR,
			             (uint16_t)(csr | MUSB_RXCSR_P_WZC_BITS | MUSB_RXCSR_P_SENDSTALL));
		} else {
			mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR,
			             (uint16_t)((csr & ~(MUSB_RXCSR_P_SENDSTALL | MUSB_RXCSR_P_SENTSTALL)) |
			                        MUSB_RXCSR_CLRDATATOG));
		}
		udc->rx_ep[ep_num].stalled = stall;
	}
	return 0;
}

static int
mtk_musb_poll_events(struct mtk_udc *udc)
{
	int handled = 0;

	if (udc == NULL || !udc->initialized) {
		return 0;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		return 0;
	}

	/* Read MediaTek Level-1 status + core W1C status registers */
	(void)mtk_udc_rd32(udc, MTK_MMIO_MAC, MTK_MUSB_L1INTS);

	uint8_t intrusb = mtk_udc_rd8(udc, MTK_MMIO_MAC, MUSB_REG_INTRUSB);
	if (intrusb != 0U) {
		/* MediaTek MUSB uses W1C on INTRUSB */
		mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_INTRUSB, intrusb);

		if ((intrusb & MUSB_IUSB_RESET) != 0U) {
			mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_FADDR, 0U);
			udc->dev_addr = 0U;
			musb_reset_ep_bookkeeping(udc);
			uint8_t pwr = mtk_udc_rd8(udc, MTK_MMIO_MAC, MUSB_REG_POWER);
			udc->speed = (pwr & MUSB_PWR_HSMODE) != 0U ? MTK_USB_SPEED_HIGH : MTK_USB_SPEED_FULL;
			if (udc->cb != NULL && udc->cb->on_reset != NULL) {
				udc->cb->on_reset(udc->cb_ctx);
			}
			if (udc->cb != NULL && udc->cb->on_connect != NULL) {
				udc->cb->on_connect(udc->cb_ctx, udc->speed);
			}
			handled++;
		}
		if ((intrusb & MUSB_IUSB_DISCONNECT) != 0U) {
			if (udc->cb != NULL && udc->cb->on_disconnect != NULL) {
				udc->cb->on_disconnect(udc->cb_ctx);
			}
			handled++;
		}
		if ((intrusb & MUSB_IUSB_SUSPEND) != 0U) {
			if (udc->cb != NULL && udc->cb->on_suspend != NULL) {
				udc->cb->on_suspend(udc->cb_ctx);
			}
			handled++;
		}
		if ((intrusb & MUSB_IUSB_RESUME) != 0U) {
			if (udc->cb != NULL && udc->cb->on_resume != NULL) {
				udc->cb->on_resume(udc->cb_ctx);
			}
			handled++;
		}
	}

	uint16_t intrtx = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_INTRTX);
	if (intrtx != 0U) {
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRTX, intrtx);

		if ((intrtx & 0x0001U) != 0U) {
			musb_ep_select(udc, 0U);
			uint16_t csr0 = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0);

			if ((csr0 & MUSB_CSR0_P_SENTSTALL) != 0U) {
				mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0,
				             (uint16_t)(csr0 & ~MUSB_CSR0_P_SENTSTALL));
				udc->ep0_phase = MTK_EP0_HW_IDLE;
				csr0 = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0);
			}
			if ((csr0 & MUSB_CSR0_P_SETUPEND) != 0U) {
				mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0, MUSB_CSR0_P_SVDSETUPEND);
				udc->ep0_phase = MTK_EP0_HW_IDLE;
				csr0 = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0);
			}

			/* CRITICAL: Post-status-stage SET_ADDRESS commit ONLY after DATAEND clears! */
			if (udc->ep0_phase == MTK_EP0_HW_STATUS_IN && (csr0 & MUSB_CSR0_P_DATAEND) == 0U) {
				if (udc->addr_pending) {
					mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_FADDR, udc->pending_addr);
					udc->dev_addr = udc->pending_addr;
					udc->addr_pending = false;
				}
				udc->ep0_phase = MTK_EP0_HW_IDLE;
				if (udc->cb != NULL && udc->cb->on_ep0_in_done != NULL) {
					udc->cb->on_ep0_in_done(udc->cb_ctx);
				}
				handled++;
			}

			if ((csr0 & MUSB_CSR0_RXPKTRDY) != 0U) {
				uint16_t cnt = (uint16_t)(mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_COUNT0) & 0x7FU);
				if (udc->ep0_phase == MTK_EP0_HW_DATA_OUT) {
					if (udc->cb != NULL && udc->cb->on_ep0_out_ready != NULL) {
						udc->cb->on_ep0_out_ready(udc->cb_ctx, cnt);
					}
					handled++;
				} else if (cnt == 8U) {
					uint8_t setup_bytes[8] = { 0 };
					musb_fifo_read_pio(udc, 0U, setup_bytes, 8U, 8U);
					struct mtk_usb_setup s;
					mtk_usb_parse_setup(setup_bytes, &s);
					if (s.wLength == 0U) {
						udc->ep0_phase = MTK_EP0_HW_SETUP_NO_DATA;
						/* SVDRXPKTRDY + DATAEND written by mtk_musb_ep0_status_ack */
					} else if ((s.bmRequestType & 0x80U) != 0U) {
						udc->ep0_phase = MTK_EP0_HW_DATA_IN;
						mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0,
						             MUSB_CSR0_P_SVDRXPKTRDY);
					} else {
						udc->ep0_phase = MTK_EP0_HW_DATA_OUT;
						mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_CSR0,
						             MUSB_CSR0_P_SVDRXPKTRDY);
					}
					if (udc->cb != NULL && udc->cb->on_setup != NULL) {
						udc->cb->on_setup(udc->cb_ctx, setup_bytes);
					}
					handled++;
				}
			} else if ((udc->ep0_phase == MTK_EP0_HW_DATA_IN ||
			            udc->ep0_phase == MTK_EP0_HW_STATUS_OUT) &&
			           (csr0 & MUSB_CSR0_TXPKTRDY) == 0U) {
				if (udc->ep0_phase == MTK_EP0_HW_STATUS_OUT) {
					udc->ep0_phase = MTK_EP0_HW_IDLE;
				}
				if (udc->cb != NULL && udc->cb->on_ep0_in_done != NULL) {
					udc->cb->on_ep0_in_done(udc->cb_ctx);
				}
				handled++;
			}
		}

		for (uint8_t ep = 1U; ep < MTK_USB_EP_MAX; ep++) {
			if ((intrtx & (uint16_t)(1U << ep)) != 0U) {
				musb_ep_select(udc, ep);
				uint16_t csr = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR);
				if ((csr & MUSB_TXCSR_P_SENTSTALL) != 0U) {
					mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_TXCSR,
					             (uint16_t)(csr & ~MUSB_TXCSR_P_SENTSTALL));
				}
				if (udc->cb != NULL && udc->cb->on_ep_tx_done != NULL) {
					udc->cb->on_ep_tx_done(udc->cb_ctx, ep);
				}
				handled++;
			}
		}
	}

	uint16_t intrrx = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_INTRRX);
	if (intrrx != 0U) {
		mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_INTRRX, intrrx);
		for (uint8_t ep = 1U; ep < MTK_USB_EP_MAX; ep++) {
			if ((intrrx & (uint16_t)(1U << ep)) != 0U) {
				musb_ep_select(udc, ep);
				uint16_t csr = mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR);
				if ((csr & MUSB_RXCSR_P_SENTSTALL) != 0U) {
					mtk_udc_wr16(udc, MTK_MMIO_MAC, MUSB_REG_RXCSR,
					             (uint16_t)((csr | MUSB_RXCSR_P_WZC_BITS) & ~MUSB_RXCSR_P_SENTSTALL));
				}
				if ((csr & MUSB_RXCSR_RXPKTRDY) != 0U) {
					uint16_t cnt = (uint16_t)(mtk_udc_rd16(udc, MTK_MMIO_MAC, MUSB_REG_RXCOUNT) & 0x1FFFU);
					if (udc->cb != NULL && udc->cb->on_ep_rx_ready != NULL) {
						udc->cb->on_ep_rx_ready(udc->cb_ctx, ep, cnt);
					}
				}
				handled++;
			}
		}
	}

	udc->events_polled += (uint64_t)handled;
	return handled;
}

static int
mtk_musb_soft_reset(struct mtk_udc *udc)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	(void)mtk_musb_pullup(udc, false);
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_SWRST, MUSB_SWRST_SWRST);
	mtk_udc_udelay(udc, 100U);
	mtk_udc_wr8(udc, MTK_MMIO_MAC, MUSB_REG_SWRST, 0U);
	musb_reset_ep_bookkeeping(udc);
	return mtk_musb_init(udc);
}

const struct mtk_udc_ops mtk_musb_udc_ops = {
	.name        = "mtk-musb-pio",
	.init        = mtk_musb_init,
	.pullup      = mtk_musb_pullup,
	.set_addr    = mtk_musb_set_addr,
	.ep_cfg      = mtk_musb_ep_cfg,
	.ep_tx_pio   = mtk_musb_ep_tx_pio,
	.ep_rx_pio   = mtk_musb_ep_rx_pio,
	.ep_stall    = mtk_musb_ep_stall,
	.poll_events = mtk_musb_poll_events,
	.soft_reset  = mtk_musb_soft_reset
};

#ifdef KERNEL
/* XNU-8796 MMIO mapping context for MediaTek MUSB (0x11200000 / SIF 0x11210000) */
struct mtk_musb_xnu_mmio {
	vm_offset_t mac_va;
	vm_offset_t sif_va;
};

static inline vm_offset_t
musb_xnu_region_va(struct mtk_musb_xnu_mmio *m, uint32_t region)
{
	return region == MTK_MMIO_SIF ? m->sif_va : m->mac_va;
}

static uint32_t
musb_xnu_rd32(void *ctx, uint32_t region, uint32_t off)
{
	vm_offset_t base = musb_xnu_region_va((struct mtk_musb_xnu_mmio *)ctx, region);
	return base != 0 ? *(volatile uint32_t *)(base + off) : 0U;
}

static void
musb_xnu_wr32(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
	vm_offset_t base = musb_xnu_region_va((struct mtk_musb_xnu_mmio *)ctx, region);
	if (base != 0) {
		*(volatile uint32_t *)(base + off) = val;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
}

static uint16_t
musb_xnu_rd16(void *ctx, uint32_t region, uint32_t off)
{
	vm_offset_t base = musb_xnu_region_va((struct mtk_musb_xnu_mmio *)ctx, region);
	return base != 0 ? *(volatile uint16_t *)(base + off) : 0U;
}

static void
musb_xnu_wr16(void *ctx, uint32_t region, uint32_t off, uint16_t val)
{
	vm_offset_t base = musb_xnu_region_va((struct mtk_musb_xnu_mmio *)ctx, region);
	if (base != 0) {
		*(volatile uint16_t *)(base + off) = val;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
}

static uint8_t
musb_xnu_rd8(void *ctx, uint32_t region, uint32_t off)
{
	vm_offset_t base = musb_xnu_region_va((struct mtk_musb_xnu_mmio *)ctx, region);
	return base != 0 ? *(volatile uint8_t *)(base + off) : 0U;
}

static void
musb_xnu_wr8(void *ctx, uint32_t region, uint32_t off, uint8_t val)
{
	vm_offset_t base = musb_xnu_region_va((struct mtk_musb_xnu_mmio *)ctx, region);
	if (base != 0) {
		*(volatile uint8_t *)(base + off) = val;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
}

static void
musb_xnu_udelay(void *ctx, uint32_t us)
{
	(void)ctx;
	delay((int)us);
}

static struct mtk_musb_xnu_mmio g_musb_xnu_mmio;

const struct mtk_mmio_ops mtk_musb_xnu_mmio_ops = {
	.rd32   = musb_xnu_rd32,
	.wr32   = musb_xnu_wr32,
	.rd16   = musb_xnu_rd16,
	.wr16   = musb_xnu_wr16,
	.rd8    = musb_xnu_rd8,
	.wr8    = musb_xnu_wr8,
	.udelay = musb_xnu_udelay
};

void *
mtk_musb_xnu_map(void)
{
	if (g_musb_xnu_mmio.mac_va == 0) {
		g_musb_xnu_mmio.mac_va = ml_io_map(MTK_MUSB_MAC_PHYS, MTK_MUSB_MAC_SIZE);
		g_musb_xnu_mmio.sif_va = ml_io_map(MTK_MUSB_SIF_PHYS, MTK_MUSB_SIF_SIZE);
	}
	if (g_musb_xnu_mmio.mac_va == 0) {
		return NULL;
	}
	return &g_musb_xnu_mmio;
}
#endif /* KERNEL */

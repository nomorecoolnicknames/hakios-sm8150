/*
 * Copyright (c) 2026 HakiOS (Meizu MediaTek port — Task MZ05).
 *
 * mtk_mtu3.c — MediaTek SSUSB / MTU3 (MU3D) Polled-PIO USB Device Controller
 * Bottom-Half for:
 *   - Meizu PRO 7 Standard (MT6757CD): usb3@11270000, sif@11280000, sif2@11290000 (SPI 72)
 *   - Meizu MX6            (MT6797):   usb3@11270000, sif@11280000, sif2@11290000 (SPI 127)
 *
 * Design:
 *   - 100% Polled PIO FIFO (ZERO QMU/GPD DMA, ZERO IOMMU/cache-coherency hazards).
 *   - USB 2.0 High-Speed (480 Mbps) device mode on Day 1 (U3 port disabled/powered-down
 *     to avoid SuperSpeed LTSSM & Type-C lane-mux bring-up complexity).
 *   - Every hardware MMIO write goes through mtk_udc_wr*() and is strictly gated behind
 *     meizu_usb=1|2 (meizu_usb=0 => zero writes).
 *   - Compiles cleanly both as freestanding XNU-8796 (-DKERNEL) and host C11 (-Wpedantic -Werror).
 */
#include "mtk_usb_udc_logic.h"

#ifdef KERNEL
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <sys/systm.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
#endif

static uint8_t
mtu3_fifosz_encode(uint16_t maxpkt)
{
	if (maxpkt <= 16U) {
		return MTU3_FIFOSZ_16;
	}
	if (maxpkt <= 32U) {
		return MTU3_FIFOSZ_32;
	}
	if (maxpkt <= 64U) {
		return MTU3_FIFOSZ_64;
	}
	if (maxpkt <= 128U) {
		return MTU3_FIFOSZ_128;
	}
	if (maxpkt <= 256U) {
		return MTU3_FIFOSZ_256;
	}
	if (maxpkt <= 512U) {
		return MTU3_FIFOSZ_512;
	}
	return MTU3_FIFOSZ_1024;
}

static uint32_t
mtu3_fifo_round_bytes(uint16_t maxpkt)
{
	uint32_t sz = 16U;
	while (sz < (uint32_t)maxpkt && sz < 1024U) {
		sz <<= 1;
	}
	return sz;
}

static bool
mtu3_wait_mask(struct mtk_udc *udc, uint32_t region, uint32_t off,
               uint32_t mask, uint32_t expect, uint32_t tries)
{
	for (uint32_t i = 0; i < tries; i++) {
		if ((mtk_udc_rd32(udc, region, off) & mask) == expect) {
			return true;
		}
		mtk_udc_udelay(udc, 100U);
	}
	return false;
}

static void
mtu3_commit_dev_addr(struct mtk_udc *udc, uint8_t addr)
{
	uint32_t conf = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_DEVICE_CONF);
	conf &= ~MTU3_DEV_ADDR_MASK;
	conf |= ((uint32_t)(addr & 0x7FU) << MTU3_DEV_ADDR_SHIFT);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_DEVICE_CONF, conf);
	udc->dev_addr = (uint8_t)(addr & 0x7FU);
	udc->addr_pending = false;
}

static void
mtu3_fifo_write_pio(struct mtk_udc *udc, uint8_t ep_num, const uint8_t *buf, uint32_t len)
{
	uint32_t fifo_off = MTU3_FIFO(ep_num);
	uint32_t pos = 0U;

	if (len >= 4U) {
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RISC_SIZE, MTU3_RISC_SIZE_4B);
		while (pos + 4U <= len) {
			uint32_t w = (uint32_t)buf[pos] |
			             ((uint32_t)buf[pos + 1U] << 8) |
			             ((uint32_t)buf[pos + 2U] << 16) |
			             ((uint32_t)buf[pos + 3U] << 24);
			mtk_udc_wr32(udc, MTK_MMIO_MAC, fifo_off, w);
			pos += 4U;
		}
	}
	if (pos + 2U <= len) {
		uint16_t h = (uint16_t)((uint16_t)buf[pos] | ((uint16_t)buf[pos + 1U] << 8));
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RISC_SIZE, MTU3_RISC_SIZE_2B);
		mtk_udc_wr16(udc, MTK_MMIO_MAC, fifo_off, h);
		pos += 2U;
	}
	if (pos < len) {
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RISC_SIZE, MTU3_RISC_SIZE_1B);
		mtk_udc_wr8(udc, MTK_MMIO_MAC, fifo_off, buf[pos]);
	}
	/* Always restore default 4-byte RISC width */
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RISC_SIZE, MTU3_RISC_SIZE_4B);
}

static void
mtu3_fifo_read_pio(struct mtk_udc *udc, uint8_t ep_num, uint8_t *buf, uint32_t count, uint32_t cap)
{
	uint32_t fifo_off = MTU3_FIFO(ep_num);
	uint32_t rem = count;
	uint32_t pos = 0U;

	while (rem > 0U) {
		uint32_t w = mtk_udc_rd32(udc, MTK_MMIO_MAC, fifo_off);
		uint32_t chunk = rem >= 4U ? 4U : rem;
		for (uint32_t b = 0U; b < chunk; b++) {
			if (pos < cap && buf != NULL) {
				buf[pos] = (uint8_t)((w >> (b * 8U)) & 0xFFU);
			}
			pos++;
		}
		rem -= chunk;
	}
}

static void
mtu3_reset_ep_bookkeeping(struct mtk_udc *udc)
{
	udc->tx_fifo_next = 0U;
	udc->rx_fifo_next = 0U;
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
mtk_mtu3_init(struct mtk_udc *udc)
{
	if (udc == NULL) {
		return -1;
	}
	/* Read-only hardware identification (safe even before write gate) */
	udc->hw_id = mtk_udc_rd32(udc, MTK_MMIO_SIF, MTU3_HW_ID);
	udc->cap_epinfo = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_CAP_EPINFO);

	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		return 0;
	}

	/* 1. Release SSUSB IP SW reset & Device power-down in IPPC (0x11280700) */
	uint32_t pw0 = mtk_udc_rd32(udc, MTK_MMIO_SIF, MTU3_IP_PW_CTRL0);
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_IP_PW_CTRL0, pw0 & ~MTU3_IP_SW_RST);

	uint32_t pw2 = mtk_udc_rd32(udc, MTK_MMIO_SIF, MTU3_IP_PW_CTRL2);
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_IP_PW_CTRL2, pw2 & ~MTU3_IP_DEV_PDN);

	/* 2. Force USB 2.0 HS Device mode: keep U3 port disabled/PDN, enable U2 port in Device mode */
	uint32_t u3c = mtk_udc_rd32(udc, MTK_MMIO_SIF, MTU3_U3_CTRL_0P);
	u3c |= (MTU3_PORT_DIS | MTU3_PORT_PDN);
	u3c &= ~MTU3_PORT_HOST_SEL;
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_U3_CTRL_0P, u3c);

	uint32_t u2c = mtk_udc_rd32(udc, MTK_MMIO_SIF, MTU3_U2_CTRL_0P);
	u2c &= ~(MTU3_PORT_DIS | MTU3_PORT_PDN | MTU3_PORT_HOST_SEL | MTU3_PORT_U2_CG_EN);
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_U2_CTRL_0P, u2c);

	/* Wait for sys125 and U2 MAC clock stability */
	(void)mtu3_wait_mask(udc, MTK_MMIO_SIF, MTU3_IP_PW_STS1,
	                     MTU3_STS1_SYS125_RST_B, MTU3_STS1_SYS125_RST_B, 100U);
	(void)mtu3_wait_mask(udc, MTK_MMIO_SIF, MTU3_IP_PW_STS2,
	                     MTU3_STS2_U2_MAC_SYS_RST_B, MTU3_STS2_U2_MAC_SYS_RST_B, 100U);

	/* 3. Pulse Device SW reset & verify BMU/DEV out of reset */
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_DEV_RST_CTRL, MTU3_DEV_SW_RST);
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_DEV_RST_CTRL, 0U);
	(void)mtu3_wait_mask(udc, MTK_MMIO_SIF, MTU3_IP_PW_STS1,
	                     MTU3_STS1_DEV_RST_B | MTU3_STS1_DEV_BMU_RST_B,
	                     MTU3_STS1_DEV_RST_B | MTU3_STS1_DEV_BMU_RST_B, 100U);

	/* 4. Disconnect pullup cleanly, zero device address, set 4B RISC width */
	uint32_t pm = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_POWER_MANAGEMENT);
	pm &= ~(MTU3_PM_SOFT_CONN | MTU3_PM_SUSPENDM_EN);
	pm |= MTU3_PM_HS_ENABLE;
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_POWER_MANAGEMENT, pm);

	mtu3_commit_dev_addr(udc, 0U);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RISC_SIZE, MTU3_RISC_SIZE_4B);

	/* 5. Clear all W1C interrupt status registers & configure EP0 for pure PIO */
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EPIECR, 0xFFFFFFFFU);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EPISR, 0xFFFFFFFFU);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_COMMON_USB_INTR, 0xFFFFFFFFU);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_DEV_LINK_INTR, 0xFFFFFFFFU);

	/* EP0: maxpkt 64, DMAREQEN=0, AUTOSET=0, AUTOCLEAR=0 */
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR, MTK_USB_EP0_MAXPKT);

	/* 6. Enable polling interrupt sources (GIC stays masked — polled thread only) */
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EPIESR, MTU3_EPISR_EP0 | MTU3_EPISR_SETUPEND);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_COMMON_USB_INTR_EN,
	             MTU3_USB2_INTR_SUSPEND | MTU3_USB2_INTR_RESUME |
	             MTU3_USB2_INTR_RESET | MTU3_USB2_INTR_CONN | MTU3_USB2_INTR_DISCONN);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_DEV_LINK_INTR_ENABLE, MTU3_LINK_SPEED_CHG_INTR);
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_LV1IESR,
	             MTU3_LV1_BMU_INTR | MTU3_LV1_MAC2_INTR | MTU3_LV1_EP_CTRL_INTR);

	mtu3_reset_ep_bookkeeping(udc);
	udc->speed = MTK_USB_SPEED_HIGH;
	udc->pullup_on = false;
	udc->initialized = true;
	return 0;
}

static int
mtk_mtu3_pullup(struct mtk_udc *udc, bool enable)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	uint32_t pm = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_POWER_MANAGEMENT);
	if (enable) {
		pm |= (MTU3_PM_HS_ENABLE | MTU3_PM_SOFT_CONN | MTU3_PM_SUSPENDM_EN);
	} else {
		pm &= ~(MTU3_PM_SOFT_CONN | MTU3_PM_SUSPENDM_EN);
	}
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_POWER_MANAGEMENT, pm);
	udc->pullup_on = enable;
	return 0;
}

static int
mtk_mtu3_set_addr(struct mtk_udc *udc, uint8_t addr, bool after_status)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	if (after_status) {
		udc->pending_addr = (uint8_t)(addr & 0x7FU);
		udc->addr_pending = true;
		return 0;
	}
	mtu3_commit_dev_addr(udc, addr);
	return 0;
}

int
mtk_mtu3_ep0_status_ack(struct mtk_udc *udc)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR) & MTU3_EP0_W1C_MASK;
	/* W1C-clear SETUPPKTRDY + assert DATAEND for zero-data IN status stage */
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR, csr | MTU3_EP0_SETUPPKTRDY | MTU3_EP0_DATAEND);
	udc->ep0_phase = MTK_EP0_HW_STATUS_IN;
	return 0;
}

static int
mtk_mtu3_ep_cfg(struct mtk_udc *udc, uint8_t ep_num, bool is_in,
                uint8_t xfer_type, uint16_t maxpkt, uint8_t binterval)
{
	if (udc == NULL || ep_num >= MTK_USB_EP_MAX) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	if (ep_num == 0U) {
		uint32_t csr0 = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR) & MTU3_EP0_W1C_MASK;
		csr0 = (csr0 & ~MTU3_EP0_MAXPKTSZ_MASK) | ((uint32_t)maxpkt & MTU3_EP0_MAXPKTSZ_MASK);
		csr0 &= ~MTU3_EP0_DMAREQEN;
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR, csr0);
		udc->tx_ep[0].maxpkt = maxpkt;
		udc->rx_ep[0].maxpkt = maxpkt;
		return 0;
	}

	uint8_t sz_code = mtu3_fifosz_encode(maxpkt);
	uint32_t alloc_bytes = mtu3_fifo_round_bytes(maxpkt);
	uint32_t type_bits = MTU3_EP_TYPE_BULK;
	if (xfer_type == MTK_USB_XFER_INT) {
		type_bits = MTU3_EP_TYPE_INT;
	} else if (xfer_type == MTK_USB_XFER_ISOC) {
		type_bits = MTU3_EP_TYPE_ISO;
	}

	struct mtk_udc_ep_state *ep = is_in ? &udc->tx_ep[ep_num] : &udc->rx_ep[ep_num];
	if (!ep->configured) {
		uint32_t fifo_byte_off = is_in ? udc->tx_fifo_next : udc->rx_fifo_next;
		ep->fifo_addr = (uint16_t)(fifo_byte_off >> 4); /* 16-byte units */
		if (is_in) {
			udc->tx_fifo_next += alloc_bytes;
		} else {
			udc->rx_fifo_next += alloc_bytes;
		}
	}
	ep->configured = true;
	ep->stalled = false;
	ep->xfer_type = xfer_type;
	ep->maxpkt = maxpkt;
	ep->fifo_sz_code = sz_code;

	if (is_in) {
		/* Reset TX EP toggle & FIFO */
		uint32_t rst = MTU3_EP_RST_IN(ep_num);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, rst);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, 0U);

		uint32_t csr0 = (uint32_t)maxpkt & MTU3_TX_MAXPKTSZ_MASK; /* DMAREQEN=0, AUTOSET=0 */
		uint32_t csr1 = type_bits; /* burst=0, slot=0, max_pkt=0, mult=0 */
		uint32_t csr2 = ((uint32_t)ep->fifo_addr & MTU3_FIFOADDR_MASK) |
		                ((uint32_t)sz_code << MTU3_FIFOSEGSIZE_SHIFT);
		if (xfer_type == MTK_USB_XFER_INT || xfer_type == MTK_USB_XFER_ISOC) {
			csr2 |= ((uint32_t)binterval << MTU3_BINTERVAL_SHIFT);
		}
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep_num), csr0);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_TXCSR1(ep_num), csr1);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_TXCSR2(ep_num), csr2);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EPIESR, MTU3_EPISR_TX(ep_num));
	} else {
		/* Reset RX EP toggle & FIFO */
		uint32_t rst = MTU3_EP_RST_OUT(ep_num);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, rst);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, 0U);

		uint32_t csr0 = (uint32_t)maxpkt & MTU3_RX_MAXPKTSZ_MASK; /* DMAREQEN=0, AUTOCLEAR=0 */
		uint32_t csr1 = type_bits;
		uint32_t csr2 = ((uint32_t)ep->fifo_addr & MTU3_FIFOADDR_MASK) |
		                ((uint32_t)sz_code << MTU3_FIFOSEGSIZE_SHIFT);
		if (xfer_type == MTK_USB_XFER_INT || xfer_type == MTK_USB_XFER_ISOC) {
			csr2 |= ((uint32_t)binterval << MTU3_BINTERVAL_SHIFT);
		}
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep_num), csr0);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RXCSR1(ep_num), csr1);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RXCSR2(ep_num), csr2);
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EPIESR, MTU3_EPISR_RX(ep_num));
	}
	return 0;
}

static int
mtk_mtu3_ep_tx_pio(struct mtk_udc *udc, uint8_t ep_num,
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

	if (ep_num == 0U) {
		uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR);
		if ((csr & MTU3_EP0_TXPKTRDY) != 0U) {
			return -2; /* busy */
		}
		if (len > 0U) {
			mtu3_fifo_write_pio(udc, 0U, buf, len);
		}
		uint32_t w = (csr & MTU3_EP0_W1C_MASK) | MTU3_EP0_DPHTX | MTU3_EP0_TXPKTRDY;
		if (is_last) {
			w |= MTU3_EP0_DATAEND;
			udc->ep0_phase = MTK_EP0_HW_STATUS_OUT;
		} else {
			udc->ep0_phase = MTK_EP0_HW_DATA_IN;
		}
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR, w);
		return (int)len;
	}

	uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep_num));
	if ((csr & MTU3_TX_TXPKTRDY) != 0U) {
		return -2; /* FIFO busy */
	}
	if (len > 0U) {
		mtu3_fifo_write_pio(udc, ep_num, buf, len);
	}
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep_num),
	             (csr & MTU3_TX_W1C_MASK) | MTU3_TX_TXPKTRDY);
	return (int)len;
}

static int
mtk_mtu3_ep_rx_pio(struct mtk_udc *udc, uint8_t ep_num,
                   uint8_t *buf, uint32_t cap, uint32_t *out_len)
{
	if (udc == NULL || ep_num >= MTK_USB_EP_MAX) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return -1;
	}

	if (ep_num == 0U) {
		uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR);
		if ((csr & MTU3_EP0_RXPKTRDY) == 0U) {
			if (out_len != NULL) {
				*out_len = 0U;
			}
			return -2;
		}
		uint32_t cnt = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCOUNT0) & 0x3FFU;
		mtu3_fifo_read_pio(udc, 0U, buf, cnt, cap);
		/* W1C clear EP0_RXPKTRDY */
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR,
		             (csr & MTU3_EP0_W1C_MASK) | MTU3_EP0_RXPKTRDY);
		if (out_len != NULL) {
			*out_len = cnt < cap ? cnt : cap;
		}
		return 0;
	}

	uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep_num));
	if ((csr & MTU3_RX_RXPKTRDY) == 0U) {
		if (out_len != NULL) {
			*out_len = 0U;
		}
		return -2;
	}
	uint32_t csr3 = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCSR3(ep_num));
	uint32_t cnt = (csr3 >> MTU3_RX_COUNT_SHIFT) & MTU3_RX_COUNT_MASK;
	mtu3_fifo_read_pio(udc, ep_num, buf, cnt, cap);
	/* W1C clear RX_RXPKTRDY */
	mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep_num),
	             (csr & MTU3_RX_W1C_MASK) | MTU3_RX_RXPKTRDY);
	if (out_len != NULL) {
		*out_len = cnt < cap ? cnt : cap;
	}
	return 0;
}

static int
mtk_mtu3_ep_stall(struct mtk_udc *udc, uint8_t ep_num, bool is_in, bool stall)
{
	if (udc == NULL || ep_num >= MTK_USB_EP_MAX) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	if (ep_num == 0U) {
		uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR) & MTU3_EP0_W1C_MASK;
		if (stall) {
			/* Clear SETUPPKTRDY if set and assert SENDSTALL */
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR,
			             csr | MTU3_EP0_SETUPPKTRDY | MTU3_EP0_SENDSTALL);
			udc->ep0_phase = MTK_EP0_HW_IDLE;
		} else {
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR,
			             (csr & ~MTU3_EP0_SENDSTALL) | MTU3_EP0_SENTSTALL);
		}
		udc->tx_ep[0].stalled = stall;
		udc->rx_ep[0].stalled = stall;
		return 0;
	}

	if (is_in) {
		uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep_num)) & MTU3_TX_W1C_MASK;
		if (stall) {
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep_num), csr | MTU3_TX_SENDSTALL);
		} else {
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep_num),
			             (csr & ~MTU3_TX_SENDSTALL) | MTU3_TX_SENTSTALL);
			uint32_t rst = MTU3_EP_RST_IN(ep_num);
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, rst);
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, 0U);
		}
		udc->tx_ep[ep_num].stalled = stall;
	} else {
		uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep_num)) & MTU3_RX_W1C_MASK;
		if (stall) {
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep_num), csr | MTU3_RX_SENDSTALL);
		} else {
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep_num),
			             (csr & ~MTU3_RX_SENDSTALL) | MTU3_RX_SENTSTALL);
			uint32_t rst = MTU3_EP_RST_OUT(ep_num);
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, rst);
			mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP_RST, 0U);
		}
		udc->rx_ep[ep_num].stalled = stall;
	}
	return 0;
}

static int
mtk_mtu3_poll_events(struct mtk_udc *udc)
{
	int handled = 0;

	if (udc == NULL || !udc->initialized) {
		return 0;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		return 0;
	}

	/* 1. Common USB 2.0 bus interrupts (W1C) */
	uint32_t u2_intr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_COMMON_USB_INTR);
	if (u2_intr != 0U) {
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_COMMON_USB_INTR, u2_intr);
		if ((u2_intr & MTU3_USB2_INTR_RESET) != 0U) {
			mtu3_commit_dev_addr(udc, 0U);
			mtu3_reset_ep_bookkeeping(udc);
			uint32_t pm = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_POWER_MANAGEMENT);
			udc->speed = (pm & MTU3_PM_HS_MODE) != 0U ? MTK_USB_SPEED_HIGH : MTK_USB_SPEED_FULL;
			if (udc->cb != NULL && udc->cb->on_reset != NULL) {
				udc->cb->on_reset(udc->cb_ctx);
			}
			handled++;
		}
		if ((u2_intr & MTU3_USB2_INTR_CONN) != 0U) {
			uint32_t pm = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_POWER_MANAGEMENT);
			udc->speed = (pm & MTU3_PM_HS_MODE) != 0U ? MTK_USB_SPEED_HIGH : MTK_USB_SPEED_FULL;
			if (udc->cb != NULL && udc->cb->on_connect != NULL) {
				udc->cb->on_connect(udc->cb_ctx, udc->speed);
			}
			handled++;
		}
		if ((u2_intr & MTU3_USB2_INTR_DISCONN) != 0U) {
			if (udc->cb != NULL && udc->cb->on_disconnect != NULL) {
				udc->cb->on_disconnect(udc->cb_ctx);
			}
			handled++;
		}
		if ((u2_intr & MTU3_USB2_INTR_SUSPEND) != 0U) {
			if (udc->cb != NULL && udc->cb->on_suspend != NULL) {
				udc->cb->on_suspend(udc->cb_ctx);
			}
			handled++;
		}
		if ((u2_intr & MTU3_USB2_INTR_RESUME) != 0U) {
			if (udc->cb != NULL && udc->cb->on_resume != NULL) {
				udc->cb->on_resume(udc->cb_ctx);
			}
			handled++;
		}
	}

	/* 2. Device link speed-change interrupt (W1C) */
	uint32_t link_intr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_DEV_LINK_INTR);
	if ((link_intr & MTU3_LINK_SPEED_CHG_INTR) != 0U) {
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_DEV_LINK_INTR, MTU3_LINK_SPEED_CHG_INTR);
		uint32_t conf = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_DEVICE_CONF);
		uint32_t spd = conf & MTU3_DEV_SPEED_MASK;
		udc->speed = (spd == MTU3_DEV_SPEED_FS) ? MTK_USB_SPEED_FULL : MTK_USB_SPEED_HIGH;
		if (udc->cb != NULL && udc->cb->on_connect != NULL) {
			udc->cb->on_connect(udc->cb_ctx, udc->speed);
		}
		handled++;
	}

	/* 3. Deferred SET_ADDRESS post-status-stage commit once EP0_DATAEND clears */
	if (udc->ep0_phase == MTK_EP0_HW_STATUS_IN) {
		uint32_t csr0 = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR);
		if ((csr0 & MTU3_EP0_DATAEND) == 0U) {
			if (udc->addr_pending) {
				mtu3_commit_dev_addr(udc, udc->pending_addr);
			}
			udc->ep0_phase = MTK_EP0_HW_IDLE;
			if (udc->cb != NULL && udc->cb->on_ep0_in_done != NULL) {
				udc->cb->on_ep0_in_done(udc->cb_ctx);
			}
			handled++;
		}
	}

	/* 4. Per-endpoint interrupts (U3D_EPISR, W1C) */
	uint32_t episr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EPISR);
	if (episr != 0U) {
		mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EPISR, episr);

		if ((episr & MTU3_EPISR_SETUPEND) != 0U) {
			udc->ep0_phase = MTK_EP0_HW_IDLE;
			handled++;
		}

		if ((episr & MTU3_EPISR_EP0) != 0U) {
			uint32_t csr0 = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR);
			if ((csr0 & MTU3_EP0_SENTSTALL) != 0U) {
				mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR,
				             (csr0 & MTU3_EP0_W1C_MASK) | MTU3_EP0_SENTSTALL);
				udc->ep0_phase = MTK_EP0_HW_IDLE;
				csr0 = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_EP0CSR);
			}
			if ((csr0 & MTU3_EP0_SETUPPKTRDY) != 0U) {
				uint8_t setup_bytes[8] = { 0 };
				uint32_t cnt = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCOUNT0) & 0x3FFU;
				if (cnt == 8U) {
					mtu3_fifo_read_pio(udc, 0U, setup_bytes, 8U, 8U);
					struct mtk_usb_setup s;
					mtk_usb_parse_setup(setup_bytes, &s);
					uint32_t base = csr0 & MTU3_EP0_W1C_MASK;
					if (s.wLength == 0U) {
						udc->ep0_phase = MTK_EP0_HW_SETUP_NO_DATA;
						/* Leave SETUPPKTRDY for mtk_mtu3_ep0_status_ack or ep_stall */
					} else if ((s.bmRequestType & 0x80U) != 0U) {
						udc->ep0_phase = MTK_EP0_HW_DATA_IN;
						mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR,
						             base | MTU3_EP0_SETUPPKTRDY | MTU3_EP0_DPHTX);
					} else {
						udc->ep0_phase = MTK_EP0_HW_DATA_OUT;
						mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_EP0CSR,
						             (base & ~MTU3_EP0_DPHTX) | MTU3_EP0_SETUPPKTRDY);
					}
					if (udc->cb != NULL && udc->cb->on_setup != NULL) {
						udc->cb->on_setup(udc->cb_ctx, setup_bytes);
					}
				}
				handled++;
			} else if ((csr0 & MTU3_EP0_RXPKTRDY) != 0U) {
				uint16_t cnt = (uint16_t)(mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCOUNT0) & 0x3FFU);
				if (udc->cb != NULL && udc->cb->on_ep0_out_ready != NULL) {
					udc->cb->on_ep0_out_ready(udc->cb_ctx, cnt);
				}
				handled++;
			} else if ((udc->ep0_phase == MTK_EP0_HW_DATA_IN ||
			            udc->ep0_phase == MTK_EP0_HW_STATUS_OUT) &&
			           (csr0 & MTU3_EP0_TXPKTRDY) == 0U) {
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
			if ((episr & MTU3_EPISR_TX(ep)) != 0U) {
				uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep));
				if ((csr & MTU3_TX_SENTSTALL) != 0U) {
					mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_TXCSR0(ep),
					             (csr & MTU3_TX_W1C_MASK) | MTU3_TX_SENTSTALL);
				}
				if (udc->cb != NULL && udc->cb->on_ep_tx_done != NULL) {
					udc->cb->on_ep_tx_done(udc->cb_ctx, ep);
				}
				handled++;
			}
			if ((episr & MTU3_EPISR_RX(ep)) != 0U) {
				uint32_t csr = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep));
				if ((csr & MTU3_RX_SENTSTALL) != 0U) {
					mtk_udc_wr32(udc, MTK_MMIO_MAC, MTU3_RXCSR0(ep),
					             (csr & MTU3_RX_W1C_MASK) | MTU3_RX_SENTSTALL);
				}
				if ((csr & MTU3_RX_RXPKTRDY) != 0U) {
					uint32_t csr3 = mtk_udc_rd32(udc, MTK_MMIO_MAC, MTU3_RXCSR3(ep));
					uint16_t cnt = (uint16_t)((csr3 >> MTU3_RX_COUNT_SHIFT) & MTU3_RX_COUNT_MASK);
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
mtk_mtu3_soft_reset(struct mtk_udc *udc)
{
	if (udc == NULL) {
		return -1;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return 0;
	}
	(void)mtk_mtu3_pullup(udc, false);
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_DEV_RST_CTRL, MTU3_DEV_SW_RST);
	mtk_udc_wr32(udc, MTK_MMIO_SIF, MTU3_DEV_RST_CTRL, 0U);
	mtu3_commit_dev_addr(udc, 0U);
	mtu3_reset_ep_bookkeeping(udc);
	return mtk_mtu3_init(udc);
}

const struct mtk_udc_ops mtk_mtu3_udc_ops = {
	.name        = "mtk-mtu3-pio",
	.init        = mtk_mtu3_init,
	.pullup      = mtk_mtu3_pullup,
	.set_addr    = mtk_mtu3_set_addr,
	.ep_cfg      = mtk_mtu3_ep_cfg,
	.ep_tx_pio   = mtk_mtu3_ep_tx_pio,
	.ep_rx_pio   = mtk_mtu3_ep_rx_pio,
	.ep_stall    = mtk_mtu3_ep_stall,
	.poll_events = mtk_mtu3_poll_events,
	.soft_reset  = mtk_mtu3_soft_reset
};

#ifdef KERNEL
/* XNU-8796 MMIO mapping context for PRO 7 (MT6757CD) and MX6 (MT6797) SSUSB/MTU3 */
struct mtk_mtu3_xnu_mmio {
	vm_offset_t mac_va;
	vm_offset_t sif_va;
	vm_offset_t sif2_va;
};

static inline vm_offset_t
mtu3_xnu_region_va(struct mtk_mtu3_xnu_mmio *m, uint32_t region)
{
	if (region == MTK_MMIO_SIF) {
		return m->sif_va;
	}
	if (region == MTK_MMIO_SIF2) {
		return m->sif2_va;
	}
	return m->mac_va;
}

static uint32_t
mtu3_xnu_rd32(void *ctx, uint32_t region, uint32_t off)
{
	vm_offset_t base = mtu3_xnu_region_va((struct mtk_mtu3_xnu_mmio *)ctx, region);
	return base != 0 ? *(volatile uint32_t *)(base + off) : 0U;
}

static void
mtu3_xnu_wr32(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
	vm_offset_t base = mtu3_xnu_region_va((struct mtk_mtu3_xnu_mmio *)ctx, region);
	if (base != 0) {
		*(volatile uint32_t *)(base + off) = val;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
}

static uint16_t
mtu3_xnu_rd16(void *ctx, uint32_t region, uint32_t off)
{
	vm_offset_t base = mtu3_xnu_region_va((struct mtk_mtu3_xnu_mmio *)ctx, region);
	return base != 0 ? *(volatile uint16_t *)(base + off) : 0U;
}

static void
mtu3_xnu_wr16(void *ctx, uint32_t region, uint32_t off, uint16_t val)
{
	vm_offset_t base = mtu3_xnu_region_va((struct mtk_mtu3_xnu_mmio *)ctx, region);
	if (base != 0) {
		*(volatile uint16_t *)(base + off) = val;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
}

static uint8_t
mtu3_xnu_rd8(void *ctx, uint32_t region, uint32_t off)
{
	vm_offset_t base = mtu3_xnu_region_va((struct mtk_mtu3_xnu_mmio *)ctx, region);
	return base != 0 ? *(volatile uint8_t *)(base + off) : 0U;
}

static void
mtu3_xnu_wr8(void *ctx, uint32_t region, uint32_t off, uint8_t val)
{
	vm_offset_t base = mtu3_xnu_region_va((struct mtk_mtu3_xnu_mmio *)ctx, region);
	if (base != 0) {
		*(volatile uint8_t *)(base + off) = val;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
}

static void
mtu3_xnu_udelay(void *ctx, uint32_t us)
{
	(void)ctx;
	delay((int)us);
}

static struct mtk_mtu3_xnu_mmio g_mtu3_xnu_mmio;

const struct mtk_mmio_ops mtk_mtu3_xnu_mmio_ops = {
	.rd32   = mtu3_xnu_rd32,
	.wr32   = mtu3_xnu_wr32,
	.rd16   = mtu3_xnu_rd16,
	.wr16   = mtu3_xnu_wr16,
	.rd8    = mtu3_xnu_rd8,
	.wr8    = mtu3_xnu_wr8,
	.udelay = mtu3_xnu_udelay
};

void *
mtk_mtu3_xnu_map(void)
{
	if (g_mtu3_xnu_mmio.mac_va == 0) {
		g_mtu3_xnu_mmio.mac_va  = ml_io_map(MTK_MTU3_SSUSB_PHYS, MTK_MTU3_SSUSB_SIZE);
		g_mtu3_xnu_mmio.sif_va  = ml_io_map(MTK_MTU3_SIF_PHYS, MTK_MTU3_SIF_SIZE);
		g_mtu3_xnu_mmio.sif2_va = ml_io_map(MTK_MTU3_SIF2_PHYS, MTK_MTU3_SIF2_SIZE);
	}
	if (g_mtu3_xnu_mmio.mac_va == 0 || g_mtu3_xnu_mmio.sif_va == 0) {
		return NULL;
	}
	return &g_mtu3_xnu_mmio;
}
#endif /* KERNEL */

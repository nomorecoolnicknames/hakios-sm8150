/*
 * Copyright (c) 2026 HakiOS (Meizu MediaTek port — Task MZ05).
 *
 * mtk_usbnet_bridge.c — Zero-Duplication Software TRB-to-PIO Bridge wiring
 * mtk_mtu3.c / mtk_musb.c (struct mtk_udc_ops) directly into existing HakiOS
 * bsd/dev/vayu_usbnet_ecm.c (CDC-ECM en2 10.11.0.2, TCP 5140/5141/5143) AND
 * bsd/dev/vayu_usbnet_mux.c (05ac:12a8 Apple USBMux/Lockdown/AFC Interface 2).
 *
 * Key properties:
 *   - ZERO duplication of the 5,175-LOC upper USB stack (descriptors, EP0 state
 *     machine, en2 ifnet, NCM/ECM, USBMux loopback TCP mux remain untouched).
 *   - Uses normal kernel RAM (dma_arena[MTK_VAYU_DMA_SIZE]) as the software TRB
 *     and frame ring: ZERO uncached VM_WIMG_WCOMB, ZERO IOMMU/SMMU setup.
 *   - Handles 64B EP0 split descriptors, post-status SET_ADDRESS quirk,
 *     512B multi-packet HS bulk TX/RX chunking + ZLP, and LINK TRB wraparound.
 *   - Strictly gated behind boot-arg meizu_usb=0|1|2 (default 0 = off / 0 writes).
 */
#include "mtk_usb_udc_logic.h"

#ifdef KERNEL
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/vayu_usbnet.h>

extern void IOSleep(unsigned int milliseconds);
extern kern_return_t thread_terminate(thread_t thread);
extern const struct mtk_mmio_ops mtk_mtu3_xnu_mmio_ops;
extern const struct mtk_mmio_ops mtk_musb_xnu_mmio_ops;
extern void *mtk_mtu3_xnu_map(void);
extern void *mtk_musb_xnu_map(void);
#endif

static inline struct mtk_vayu_trb *
bridge_trb_ptr(struct mtk_usbnet_bridge *br, uint32_t off)
{
	if (br == NULL || br->dma_arena == NULL || off + sizeof(struct mtk_vayu_trb) > br->dma_size) {
		return NULL;
	}
	return (struct mtk_vayu_trb *)(void *)(br->dma_arena + off);
}

static inline uint32_t
bridge_pa_to_off(const struct mtk_usbnet_bridge *br, uint64_t pa)
{
	uintptr_t base = (uintptr_t)br->dma_arena;
	uintptr_t addr = (uintptr_t)pa;
	if (addr >= base && addr < base + br->dma_size) {
		return (uint32_t)(addr - base);
	}
	/* Also accept relative offsets directly (used by unit tests) */
	if (pa < (uint64_t)br->dma_size) {
		return (uint32_t)pa;
	}
	return 0xFFFFFFFFU;
}

static inline void
bridge_emit_ep_event(struct mtk_usbnet_bridge *br, unsigned int phys,
                     uint32_t event, uint32_t status)
{
	br->events_delivered++;
	if (br->upper != NULL && br->upper->ecm_ep_event != NULL) {
		br->upper->ecm_ep_event(br->upper_ctx, phys, event, status, 0U);
	}
}

/* Follow LINK TRBs until we land on a data TRB (max 4 hops to prevent cycles) */
static struct mtk_vayu_trb *
bridge_resolve_ring_trb(struct mtk_usbnet_bridge *br, struct mtk_bridge_ep_ring *ring)
{
	for (uint32_t hop = 0U; hop < 4U; hop++) {
		struct mtk_vayu_trb *t = bridge_trb_ptr(br, ring->cur_trb_off);
		if (t == NULL) {
			return NULL;
		}
		if ((t->ctrl & MTK_VAYU_TRB_HWO) == 0U) {
			return NULL;
		}
		if (MTK_VAYU_TRB_TYPE_GET(t->ctrl) == MTK_VAYU_TRBCTL_LINK) {
			uint64_t target_pa = (uint64_t)t->bpl | ((uint64_t)t->bph << 32);
			uint32_t next_off = bridge_pa_to_off(br, target_pa);
			if (next_off == 0xFFFFFFFFU) {
				return NULL;
			}
			ring->cur_trb_off = next_off;
			continue;
		}
		return t;
	}
	return NULL;
}

/* Kick the next 512B (or <=maxpkt) PIO chunk on a bulk/interrupt IN endpoint */
static void
bridge_pump_in_ring(struct mtk_usbnet_bridge *br, unsigned int phys)
{
	if (phys >= MTK_VAYU_PHYS_MAX || (phys & 1U) == 0U || phys < 2U) {
		return;
	}
	struct mtk_bridge_ep_ring *ring = &br->rings[phys];
	uint8_t ep_num = (uint8_t)(phys >> 1);

	if (!ring->running) {
		return;
	}

	if (!ring->tx_state.active) {
		struct mtk_vayu_trb *t = bridge_resolve_ring_trb(br, ring);
		if (t == NULL) {
			return;
		}
		uint64_t buf_pa = (uint64_t)t->bpl | ((uint64_t)t->bph << 32);
		uint32_t buf_off = bridge_pa_to_off(br, buf_pa);
		uint32_t len = t->size & 0x00FFFFFFU;
		if (buf_off == 0xFFFFFFFFU || buf_off + len > br->dma_size) {
			return;
		}
		bool send_zlp = (ep_num != MTK_USB_EP_NOTIFY_NUM);
		mtk_bulk_tx_start(&ring->tx_state, br->dma_arena + buf_off, len,
		                  ring->maxpkt, send_zlp);
	}

	if (ring->tx_state.active) {
		(void)mtk_bulk_tx_step(&br->udc, ep_num, &ring->tx_state);
	}
}

/* Kick next 64B chunk of an EP0 IN data TRB */
static void
bridge_ep0_kick_in(struct mtk_usbnet_bridge *br)
{
	if (!br->ep0_tx_active || br->udc.ops == NULL) {
		return;
	}
	struct mtk_vayu_trb *t = bridge_trb_ptr(br, br->ep0_tx_trb_off);
	if (t == NULL) {
		br->ep0_tx_active = false;
		return;
	}
	uint64_t buf_pa = (uint64_t)t->bpl | ((uint64_t)t->bph << 32);
	uint32_t buf_off = bridge_pa_to_off(br, buf_pa);
	if (buf_off == 0xFFFFFFFFU || buf_off + br->ep0_tx_len > br->dma_size) {
		br->ep0_tx_active = false;
		return;
	}
	uint32_t rem = br->ep0_tx_len - br->ep0_tx_pos;
	uint32_t chunk = rem > MTK_USB_EP0_MAXPKT ? MTK_USB_EP0_MAXPKT : rem;
	bool is_last = (br->ep0_tx_pos + chunk >= br->ep0_tx_len);
	int rc = br->udc.ops->ep_tx_pio(&br->udc, 0U,
	                                br->dma_arena + buf_off + br->ep0_tx_pos,
	                                chunk, is_last);
	if (rc >= 0) {
		br->ep0_tx_pos += chunk;
	}
}

/* ---- UDC -> Bridge Event Callbacks ---- */

static void
bridge_cb_reset(void *ctx)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	br->virt_dcfg &= ~MTK_VAYU_DCFG_DEVADDR;
	br->ep0_tx_active = false;
	br->ep0_rx_active = false;
	br->ep0_status_pending = false;
	br->ep0_setup_pending = false;
	for (uint32_t p = 0U; p < MTK_VAYU_PHYS_MAX; p++) {
		br->rings[p].running = false;
		br->rings[p].tx_state.active = false;
		br->rings[p].rx_state.pos = 0U;
	}
	if (br->upper != NULL && br->upper->ecm_reset != NULL) {
		br->upper->ecm_reset(br->upper_ctx);
	}
}

static void
bridge_cb_connect(void *ctx, uint8_t speed)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	br->virt_dcfg = (br->virt_dcfg & ~7U) |
	                (speed == MTK_USB_SPEED_FULL ? MTK_VAYU_DCFG_SPEED_FS : MTK_VAYU_DCFG_SPEED_HS);
	if (br->upper != NULL && br->upper->ecm_connect != NULL) {
		br->upper->ecm_connect(br->upper_ctx);
	}
}

static void
bridge_cb_disconnect(void *ctx)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	for (uint32_t p = 0U; p < MTK_VAYU_PHYS_MAX; p++) {
		br->rings[p].running = false;
		br->rings[p].tx_state.active = false;
	}
	if (br->upper != NULL && br->upper->ecm_disconnect != NULL) {
		br->upper->ecm_disconnect(br->upper_ctx);
	}
}

static void
bridge_cb_suspend(void *ctx)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	if (br->upper != NULL && br->upper->ecm_link != NULL) {
		br->upper->ecm_link(br->upper_ctx, 3U); /* USB_LINK_SUSPEND */
	}
}

static void
bridge_cb_resume(void *ctx)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	if (br->upper != NULL && br->upper->ecm_link != NULL) {
		br->upper->ecm_link(br->upper_ctx, 0U); /* U0 active */
	}
}

static void
bridge_deliver_setup(struct mtk_usbnet_bridge *br, const uint8_t setup_bytes[8])
{
	if (br->dma_arena != NULL && MTK_VAYU_DMA_EP0_SETUP + 8U <= br->dma_size) {
		for (uint32_t i = 0U; i < 8U; i++) {
			br->dma_arena[MTK_VAYU_DMA_EP0_SETUP + i] = setup_bytes[i];
		}
	}
	br->setup_armed = false;
	br->ep0_setup_pending = false;
	bridge_emit_ep_event(br, MTK_VAYU_EP_EP0OUT, MTK_VAYU_DEPEVT_XFERCOMPLETE, 0U);
}

static void
bridge_cb_setup(void *ctx, const uint8_t setup_bytes[8])
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	br->ep0_tx_active = false;
	br->ep0_rx_active = false;
	br->ep0_status_pending = false;
	if (br->setup_armed) {
		bridge_deliver_setup(br, setup_bytes);
	} else {
		for (uint32_t i = 0U; i < 8U; i++) {
			br->ep0_setup_latch[i] = setup_bytes[i];
		}
		br->ep0_setup_pending = true;
	}
}

static void
bridge_cb_ep0_in_done(void *ctx)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;

	if (br->ep0_status_pending) {
		uint8_t sphys = br->ep0_status_phys;
		br->ep0_status_pending = false;
		bridge_emit_ep_event(br, sphys, MTK_VAYU_DEPEVT_XFERCOMPLETE, 0U);
		return;
	}
	if (br->ep0_tx_active) {
		if (br->ep0_tx_pos < br->ep0_tx_len) {
			bridge_ep0_kick_in(br);
		} else {
			struct mtk_vayu_trb *t = bridge_trb_ptr(br, br->ep0_tx_trb_off);
			if (t != NULL) {
				t->size = 0U;
				t->ctrl &= ~MTK_VAYU_TRB_HWO;
			}
			br->ep0_tx_active = false;
			bridge_emit_ep_event(br, MTK_VAYU_EP_EP0IN, MTK_VAYU_DEPEVT_XFERCOMPLETE, 0U);
		}
	}
}

static void
bridge_cb_ep0_out_ready(void *ctx, uint16_t rx_count)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	(void)rx_count;
	if (!br->ep0_rx_active || br->udc.ops == NULL) {
		return;
	}
	struct mtk_vayu_trb *t = bridge_trb_ptr(br, br->ep0_rx_trb_off);
	if (t == NULL) {
		br->ep0_rx_active = false;
		return;
	}
	uint64_t buf_pa = (uint64_t)t->bpl | ((uint64_t)t->bph << 32);
	uint32_t buf_off = bridge_pa_to_off(br, buf_pa);
	uint32_t got = 0U;
	uint32_t space = br->ep0_rx_cap > br->ep0_rx_pos ? (br->ep0_rx_cap - br->ep0_rx_pos) : 0U;
	if (buf_off != 0xFFFFFFFFU && buf_off + br->ep0_rx_cap <= br->dma_size) {
		(void)br->udc.ops->ep_rx_pio(&br->udc, 0U,
		                             br->dma_arena + buf_off + br->ep0_rx_pos,
		                             space, &got);
		br->ep0_rx_pos += got;
	}
	if (got < MTK_USB_EP0_MAXPKT || br->ep0_rx_pos >= br->ep0_rx_cap) {
		t->size = br->ep0_rx_cap > br->ep0_rx_pos ? (br->ep0_rx_cap - br->ep0_rx_pos) : 0U;
		t->ctrl &= ~MTK_VAYU_TRB_HWO;
		br->ep0_rx_active = false;
		bridge_emit_ep_event(br, MTK_VAYU_EP_EP0OUT, MTK_VAYU_DEPEVT_XFERCOMPLETE, 0U);
	}
}

static void
bridge_cb_ep_tx_done(void *ctx, uint8_t ep_num)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	unsigned int phys = (unsigned int)ep_num * 2U + 1U;
	if (phys >= MTK_VAYU_PHYS_MAX) {
		return;
	}
	struct mtk_bridge_ep_ring *ring = &br->rings[phys];
	if (!ring->running) {
		return;
	}
	if (ring->tx_state.active) {
		/* More 512B chunks or trailing ZLP remain for the current TRB */
		(void)mtk_bulk_tx_step(&br->udc, ep_num, &ring->tx_state);
		return;
	}
	/* Current TRB finished: retire TRB (HWO=0, size=0), advance ring, emit event */
	struct mtk_vayu_trb *t = bridge_trb_ptr(br, ring->cur_trb_off);
	if (t != NULL && (t->ctrl & MTK_VAYU_TRB_HWO) != 0U) {
		bool is_lst = (t->ctrl & MTK_VAYU_TRB_LST) != 0U;
		t->size = 0U;
		t->ctrl &= ~MTK_VAYU_TRB_HWO;
		ring->cur_trb_off += (uint32_t)sizeof(struct mtk_vayu_trb);
		if (is_lst) {
			ring->running = false;
		}
		bridge_emit_ep_event(br, phys,
		                     is_lst ? MTK_VAYU_DEPEVT_XFERCOMPLETE : MTK_VAYU_DEPEVT_XFERINPROGRESS,
		                     0U);
	}
	if (ring->running) {
		bridge_pump_in_ring(br, phys);
	}
}

static void
bridge_cb_ep_rx_ready(void *ctx, uint8_t ep_num, uint16_t rx_count)
{
	struct mtk_usbnet_bridge *br = (struct mtk_usbnet_bridge *)ctx;
	(void)rx_count;
	unsigned int phys = (unsigned int)ep_num * 2U;
	if (phys >= MTK_VAYU_PHYS_MAX) {
		return;
	}
	struct mtk_bridge_ep_ring *ring = &br->rings[phys];
	if (!ring->running) {
		return;
	}
	struct mtk_vayu_trb *t = bridge_resolve_ring_trb(br, ring);
	if (t == NULL) {
		return;
	}
	uint64_t buf_pa = (uint64_t)t->bpl | ((uint64_t)t->bph << 32);
	uint32_t buf_off = bridge_pa_to_off(br, buf_pa);
	uint32_t orig_len = t->size & 0x00FFFFFFU;
	if (buf_off == 0xFFFFFFFFU || buf_off + orig_len > br->dma_size) {
		return;
	}
	if (ring->rx_state.buf != br->dma_arena + buf_off) {
		mtk_bulk_rx_reset(&ring->rx_state, br->dma_arena + buf_off, orig_len, ring->maxpkt);
	}
	uint32_t frame_len = 0U;
	int done = mtk_bulk_rx_step(&br->udc, ep_num, &ring->rx_state, &frame_len);
	if (done == 1) {
		bool is_lst = (t->ctrl & MTK_VAYU_TRB_LST) != 0U;
		t->size = orig_len > frame_len ? (orig_len - frame_len) : 0U;
		t->ctrl &= ~MTK_VAYU_TRB_HWO;
		ring->rx_state.buf = NULL;
		ring->rx_state.pos = 0U;
		ring->cur_trb_off += (uint32_t)sizeof(struct mtk_vayu_trb);
		if (is_lst) {
			ring->running = false;
		}
		bridge_emit_ep_event(br, phys,
		                     is_lst ? MTK_VAYU_DEPEVT_XFERCOMPLETE : MTK_VAYU_DEPEVT_XFERINPROGRESS,
		                     0U);
	}
}

static const struct mtk_udc_callbacks g_bridge_udc_cbs = {
	.on_reset         = bridge_cb_reset,
	.on_connect       = bridge_cb_connect,
	.on_disconnect    = bridge_cb_disconnect,
	.on_suspend       = bridge_cb_suspend,
	.on_resume        = bridge_cb_resume,
	.on_setup         = bridge_cb_setup,
	.on_ep0_in_done   = bridge_cb_ep0_in_done,
	.on_ep0_out_ready = bridge_cb_ep0_out_ready,
	.on_ep_tx_done    = bridge_cb_ep_tx_done,
	.on_ep_rx_ready   = bridge_cb_ep_rx_ready
};

/* ---- Public Bridge API ---- */

int
mtk_bridge_init(struct mtk_usbnet_bridge *br, enum mtk_usb_mode mode,
                bool force_musb, bool readonly_probe,
                const struct mtk_mmio_ops *mmio, void *mmio_ctx,
                const struct mtk_bridge_upper_ops *upper, void *upper_ctx,
                uint8_t *dma_arena, uint32_t dma_size)
{
	if (br == NULL) {
		return -1;
	}
	uint8_t *raw = (uint8_t *)br;
	for (size_t i = 0; i < sizeof(*br); i++) {
		raw[i] = 0U;
	}
	br->upper = upper;
	br->upper_ctx = upper_ctx;
	br->dma_arena = dma_arena;
	br->dma_size = dma_size;
	br->virt_dcfg = MTK_VAYU_DCFG_SPEED_HS;

	mtk_udc_bind(&br->udc, mode, force_musb, readonly_probe,
	             mmio, mmio_ctx, &g_bridge_udc_cbs, br,
	             &mtk_mtu3_udc_ops, &mtk_musb_udc_ops);

	if (mode == MTK_USB_MODE_OFF || br->udc.ops == NULL) {
		return 0;
	}
	return br->udc.ops->init(&br->udc);
}

int
mtk_bridge_start(struct mtk_usbnet_bridge *br)
{
	if (br == NULL || br->udc.ops == NULL || !br->udc.hw_write_armed) {
		return 0;
	}
	return br->udc.ops->pullup(&br->udc, true);
}

void
mtk_bridge_quiesce(struct mtk_usbnet_bridge *br)
{
	if (br == NULL || br->udc.ops == NULL || !br->udc.hw_write_armed) {
		return;
	}
	(void)br->udc.ops->pullup(&br->udc, false);
}

int
mtk_bridge_poll(struct mtk_usbnet_bridge *br)
{
	if (br == NULL || br->udc.ops == NULL || !br->udc.hw_write_armed) {
		return 0;
	}
	int n = br->udc.ops->poll_events(&br->udc);
	if (br->upper != NULL && br->upper->ecm_tick != NULL) {
		br->upper->ecm_tick(br->upper_ctx);
	}
	return n;
}

uint32_t
mtk_bridge_rd(struct mtk_usbnet_bridge *br, uint32_t offset)
{
	if (br == NULL) {
		return 0U;
	}
	if (offset == MTK_VAYU_DCFG) {
		return br->virt_dcfg;
	}
	if (offset == MTK_VAYU_DALEPENA) {
		return br->virt_dalepena;
	}
	return 0U;
}

void
mtk_bridge_wr(struct mtk_usbnet_bridge *br, uint32_t offset, uint32_t value)
{
	if (br == NULL) {
		return;
	}
	if (offset == MTK_VAYU_DCFG) {
		uint8_t old_addr = (uint8_t)((br->virt_dcfg & MTK_VAYU_DCFG_DEVADDR) >> 3);
		uint8_t new_addr = (uint8_t)((value & MTK_VAYU_DCFG_DEVADDR) >> 3);
		br->virt_dcfg = value;
		if (br->udc.ops != NULL && new_addr != old_addr) {
			/* vayu_usbnet_ecm.c writes DCFG during SETUP handling before status stage:
			 * pass after_status=true when non-zero so MUSB & MTU3 apply it post-status! */
			(void)br->udc.ops->set_addr(&br->udc, new_addr, new_addr != 0U);
		}
		return;
	}
	if (offset == MTK_VAYU_DALEPENA) {
		br->virt_dalepena = value;
	}
}

int
mtk_bridge_ep_config(struct mtk_usbnet_bridge *br, unsigned int phys,
                     uint32_t type, uint32_t maxpacket, uint32_t fifo,
                     uint32_t binterval, bool xfer_in_progress, uint32_t action)
{
	(void)fifo;
	(void)xfer_in_progress;
	(void)action;
	if (br == NULL || br->udc.ops == NULL || phys >= MTK_VAYU_PHYS_MAX) {
		return -1;
	}
	uint8_t ep_num = (uint8_t)(phys >> 1);
	bool is_in = (phys & 1U) != 0U;
	br->rings[phys].maxpkt = (uint16_t)maxpacket;
	return br->udc.ops->ep_cfg(&br->udc, ep_num, is_in, (uint8_t)type,
	                           (uint16_t)maxpacket, (uint8_t)binterval);
}

void
mtk_bridge_trb(struct mtk_usbnet_bridge *br, uint32_t trb_off,
               uint64_t buffer_pa, uint32_t size, uint32_t ctrl)
{
	struct mtk_vayu_trb *t = bridge_trb_ptr(br, trb_off);
	if (t == NULL) {
		return;
	}
	t->bpl  = (uint32_t)(buffer_pa & 0xFFFFFFFFULL);
	t->bph  = (uint32_t)(buffer_pa >> 32);
	t->size = size;
	t->ctrl = ctrl;
}

void
mtk_bridge_setup_arm(struct mtk_usbnet_bridge *br)
{
	if (br == NULL) {
		return;
	}
	br->setup_armed = true;
	if (br->ep0_setup_pending) {
		bridge_deliver_setup(br, br->ep0_setup_latch);
	}
}

void
mtk_bridge_setup_done(struct mtk_usbnet_bridge *br)
{
	if (br == NULL) {
		return;
	}
	br->setup_armed = false;
}

int
mtk_bridge_ep_cmd_rsc(struct mtk_usbnet_bridge *br, unsigned int phys,
                      uint32_t cmd, uint32_t param0, uint32_t param1,
                      uint32_t param2, uint32_t *rsc)
{
	(void)param2;
	if (br == NULL || br->udc.ops == NULL || phys >= MTK_VAYU_PHYS_MAX) {
		return -1;
	}
	uint32_t op = cmd & MTK_VAYU_DEPCMD_CMD_MASK;
	uint8_t ep_num = (uint8_t)(phys >> 1);
	bool is_in = (phys & 1U) != 0U;

	switch (op) {
	case MTK_VAYU_DEPCMD_DEPSTARTCFG:
	case MTK_VAYU_DEPCMD_SETXFRRSC:
		return 0;

	case MTK_VAYU_DEPCMD_SETSTALL:
		return br->udc.ops->ep_stall(&br->udc, ep_num, is_in, true);

	case MTK_VAYU_DEPCMD_CLEARSTALL:
		return br->udc.ops->ep_stall(&br->udc, ep_num, is_in, false);

	case MTK_VAYU_DEPCMD_ENDXFER:
		br->rings[phys].running = false;
		br->rings[phys].tx_state.active = false;
		br->rings[phys].rx_state.buf = NULL;
		br->rings[phys].rx_state.pos = 0U;
		if (phys == MTK_VAYU_EP_EP0IN) {
			br->ep0_tx_active = false;
		} else if (phys == MTK_VAYU_EP_EP0OUT) {
			br->ep0_rx_active = false;
		}
		return 0;

	case MTK_VAYU_DEPCMD_STARTXFER: {
		uint64_t trb_pa = ((uint64_t)param0 << 32) | (uint64_t)param1;
		uint32_t trb_off = bridge_pa_to_off(br, trb_pa);
		if (trb_off == 0xFFFFFFFFU) {
			return -1;
		}
		if (rsc != NULL) {
			*rsc = phys + 1U;
		}
		if (ep_num == 0U) {
			struct mtk_vayu_trb *t = bridge_trb_ptr(br, trb_off);
			if (t == NULL) {
				return -1;
			}
			uint32_t kind = MTK_VAYU_TRB_TYPE_GET(t->ctrl);
			if (kind == MTK_VAYU_TRBCTL_CTRL_DATA && is_in) {
				br->ep0_tx_trb_off = trb_off;
				br->ep0_tx_len = t->size & 0x00FFFFFFU;
				br->ep0_tx_pos = 0U;
				br->ep0_tx_active = true;
				bridge_ep0_kick_in(br);
			} else if (kind == MTK_VAYU_TRBCTL_CTRL_DATA && !is_in) {
				br->ep0_rx_trb_off = trb_off;
				br->ep0_rx_cap = t->size & 0x00FFFFFFU;
				br->ep0_rx_pos = 0U;
				br->ep0_rx_active = true;
			} else if (kind == MTK_VAYU_TRBCTL_CTRL_STAT2 ||
			           kind == MTK_VAYU_TRBCTL_CTRL_STAT3) {
				if (is_in) {
					br->ep0_status_pending = true;
					br->ep0_status_phys = (uint8_t)phys;
					if (br->udc.ctrl_kind == MTK_USB_CTRL_MTU3) {
						(void)mtk_mtu3_ep0_status_ack(&br->udc);
					} else if (br->udc.ctrl_kind == MTK_USB_CTRL_MUSB) {
						(void)mtk_musb_ep0_status_ack(&br->udc);
					}
				} else {
					/* STATUS3 OUT after IN data stage: already completed by DATAEND */
					t->ctrl &= ~MTK_VAYU_TRB_HWO;
					bridge_emit_ep_event(br, phys, MTK_VAYU_DEPEVT_XFERCOMPLETE, 0U);
				}
			}
			return 0;
		}
		struct mtk_bridge_ep_ring *ring = &br->rings[phys];
		ring->cur_trb_off = trb_off;
		ring->rsc = phys + 1U;
		ring->running = true;
		ring->tx_state.active = false;
		ring->rx_state.buf = NULL;
		ring->rx_state.pos = 0U;
		if (is_in) {
			bridge_pump_in_ring(br, phys);
		}
		return 0;
	}

	case MTK_VAYU_DEPCMD_UPDATEXFER:
		if (ep_num > 0U && is_in) {
			bridge_pump_in_ring(br, phys);
		}
		return 0;

	default:
		return 0;
	}
}

/* ============================================================================
 * XNU-8796 Kernel Module Entry Points (#ifdef KERNEL)
 *
 * Boot-args:
 *   meizu_usb=0|1|2      0=OFF (default, zero MMIO writes),
 *                        1=PRO 7 MT6757CD MTU3, 2=MX6 MT6797 MTU3
 *   meizu_usb_musb=1     When meizu_usb=2, select MUSB @ 0x11200000 instead of MTU3
 *   meizu_usb_readonly=1 Safe read-only HW ID/CAP probe (zero MMIO writes)
 * ============================================================================ */
#ifdef KERNEL

static struct mtk_usbnet_bridge g_mtk_bridge;
static uint8_t g_mtk_dma_arena[MTK_VAYU_DMA_SIZE];
static bool g_mtk_active;
static bool g_mtk_quiesced;

static void xnu_ecm_connect(void *ctx)    { (void)ctx; vayu_usbnet_ecm_connect(); }
static void xnu_ecm_reset(void *ctx)      { (void)ctx; vayu_usbnet_ecm_reset(); }
static void xnu_ecm_disconnect(void *ctx) { (void)ctx; vayu_usbnet_ecm_disconnect(); }
static void xnu_ecm_link(void *ctx, uint32_t s) { (void)ctx; vayu_usbnet_ecm_link(s); }
static void xnu_ecm_tick(void *ctx)       { (void)ctx; vayu_usbnet_ecm_tick(); }
static void xnu_ecm_ep_event(void *ctx, unsigned int phys, uint32_t ev, uint32_t st, uint32_t p)
{
	(void)ctx;
	vayu_usbnet_ecm_ep_event(phys, ev, st, p);
}

static const struct mtk_bridge_upper_ops g_xnu_upper_ops = {
	.ecm_connect    = xnu_ecm_connect,
	.ecm_reset      = xnu_ecm_reset,
	.ecm_disconnect = xnu_ecm_disconnect,
	.ecm_link       = xnu_ecm_link,
	.ecm_ep_event   = xnu_ecm_ep_event,
	.ecm_tick       = xnu_ecm_tick
};

bool        mtk_usbnet_is_active(void) { return g_mtk_active; }
uint32_t    mtk_usbnet_rd(vm_offset_t off) { return mtk_bridge_rd(&g_mtk_bridge, (uint32_t)off); }
void        mtk_usbnet_wr(vm_offset_t off, uint32_t v) { mtk_bridge_wr(&g_mtk_bridge, (uint32_t)off, v); }
vm_offset_t mtk_usbnet_dma_va(vm_offset_t off) { return (vm_offset_t)(g_mtk_dma_arena + off); }
uint64_t    mtk_usbnet_dma_pa(vm_offset_t off) { return (uint64_t)(uintptr_t)(g_mtk_dma_arena + off); }
void        mtk_usbnet_setup_arm(void)  { mtk_bridge_setup_arm(&g_mtk_bridge); }
void        mtk_usbnet_setup_done(void) { mtk_bridge_setup_done(&g_mtk_bridge); }
uint64_t    mtk_usbnet_events(void)     { return g_mtk_bridge.events_delivered; }

int
mtk_usbnet_ep_config(unsigned int phys, uint32_t type, uint32_t maxpkt, uint32_t fifo,
                     uint32_t binterval, bool xip, uint32_t action)
{
	return mtk_bridge_ep_config(&g_mtk_bridge, phys, type, maxpkt, fifo, binterval, xip, action);
}

int
mtk_usbnet_ep_cmd_rsc(unsigned int phys, uint32_t cmd, uint32_t p0, uint32_t p1,
                      uint32_t p2, uint32_t *rsc)
{
	return mtk_bridge_ep_cmd_rsc(&g_mtk_bridge, phys, cmd, p0, p1, p2, rsc);
}

void
mtk_usbnet_trb(vm_offset_t trb, uint64_t buf_pa, uint32_t size, uint32_t ctrl)
{
	mtk_bridge_trb(&g_mtk_bridge, (uint32_t)trb, buf_pa, size, ctrl);
}

void
mtk_usbnet_quiesce(void)
{
	if (!g_mtk_active) {
		return;
	}
	g_mtk_quiesced = true;
	mtk_bridge_quiesce(&g_mtk_bridge);
}

static void
mtk_usbnet_thread(void *parameter, __unused wait_result_t result)
{
	(void)parameter;
	uint32_t quiet = 0U;
	uint32_t ticks = 0U;

	vayu_usbnet_ecm_init();
	mtk_bridge_setup_arm(&g_mtk_bridge);
	(void)mtk_bridge_start(&g_mtk_bridge);

	for (;;) {
		if (g_mtk_quiesced) {
			thread_terminate(current_thread());
		}
		int n = mtk_bridge_poll(&g_mtk_bridge);
		if (n > 0) {
			quiet = 0U;
		} else if (quiet < 1000U) {
			quiet++;
		}
		if (++ticks >= 6000U) {
			ticks = 0U;
			vayu_usbnet_ecm_counters();
		}
		IOSleep(quiet < 1000U ? 1U : 5U);
	}
}

bool
mtk_usbnet_init(void)
{
	uint32_t mode = 0U;
	uint32_t force_musb = 0U;
	uint32_t readonly = 0U;

	if (!PE_parse_boot_argn("meizu_usb", &mode, sizeof(mode)) || mode == 0U || mode > 2U) {
		return false; /* Default OFF: ZERO MMIO writes */
	}
	(void)PE_parse_boot_argn("meizu_usb_musb", &force_musb, sizeof(force_musb));
	(void)PE_parse_boot_argn("meizu_usb_readonly", &readonly, sizeof(readonly));

	bool use_musb = (mode == (uint32_t)MTK_USB_MODE_MX6) && (force_musb != 0U);
	void *mmio_ctx = use_musb ? mtk_musb_xnu_map() : mtk_mtu3_xnu_map();
	if (mmio_ctx == NULL) {
		printf("mtk-usbnet: ml_io_map failed (mode=%u musb=%u)\n", mode, use_musb ? 1U : 0U);
		return false;
	}

	int rc = mtk_bridge_init(&g_mtk_bridge, (enum mtk_usb_mode)mode, use_musb, readonly != 0U,
	                         use_musb ? &mtk_musb_xnu_mmio_ops : &mtk_mtu3_xnu_mmio_ops,
	                         mmio_ctx, &g_xnu_upper_ops, NULL,
	                         g_mtk_dma_arena, (uint32_t)sizeof(g_mtk_dma_arena));
	if (rc != 0) {
		printf("mtk-usbnet: init failed (%d)\n", rc);
		return false;
	}
	printf("mtk-usbnet: mode=%u ctrl=%s hw_id=0x%08x epinfo=0x%08x readonly=%u\n",
	       mode, g_mtk_bridge.udc.ops->name, g_mtk_bridge.udc.hw_id,
	       g_mtk_bridge.udc.cap_epinfo, readonly ? 1U : 0U);
	if (readonly != 0U) {
		return true; /* Read-only probe completed with zero writes */
	}

	g_mtk_active = true;
	thread_t th = NULL;
	if (kernel_thread_start(mtk_usbnet_thread, NULL, &th) != KERN_SUCCESS) {
		printf("mtk-usbnet: failed to start polling thread\n");
		g_mtk_active = false;
		return false;
	}
	thread_deallocate(th);
	return true;
}
#endif /* KERNEL */

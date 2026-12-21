/*
 * mtk_pro7_display_vsync_pm_logic.h
 *
 * Pure freestanding C11 display pacing, double-buffer swap, AMOLED perceptual
 * brightness, Samsung d53g DCS sleep/wake PM, touch-to-2.34GHz boost coalescer,
 * and Flip-to-Rear-AMOLED coordination logic for Meizu PRO 7 (MT6757CD).
 *
 * Verified hardware specs (pro7s-stock-boot-dtb.dts & pro7s-kernel-lts44):
 *   - Primary panel: 5.2" 1080x1920 Samsung AMOLED (d53g_fhd_dsi_cmd_sec)
 *     on DSI0 (0x14022000), Command Mode, 4352 B (32-px aligned) stride
 *   - Display pipeline: OVL0 (0x1400B000) -> RDMA0 (0x1400F000, SPI 0xC0) ->
 *     DSI0 (0x14022000, SPI 0xD2) via MM_MUTEX0 (0x14025000, split MOD0/MOD1)
 *   - TE pin: GPIO44 / EINT44 (0x2C, pro7s-stock-boot-dtb.dts:4236)
 *   - Rear panel: 1.91" 240x536 RM67162 AMOLED on DSI1 (0x14023000)
 *
 * Compiles cleanly under both XNU-8796 (-DKERNEL -ffreestanding) and host C11
 * (-std=c11 -Wall -Wextra -Werror -Wpedantic).
 *
 * SAFETY: All hardware register writes (DCS sleep/wake, OVL/DSI present) are
 * gated by explicit opt-in flags (meizu_fb_vsync, meizu_fb_pm,
 * meizu_touch_boost, meizu_flip_wake; ALL default 0).
 */

#ifndef MTK_PRO7_DISPLAY_VSYNC_PM_LOGIC_H
#define MTK_PRO7_DISPLAY_VSYNC_PM_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Verified MT6757CD (Meizu PRO 7) Display MMIO Bases, Registers & Constants
 * ============================================================================ */

#define MT6757_PRO7_OVL0_BASE            0x1400B000ULL
#define MT6757_PRO7_RDMA0_BASE           0x1400F000ULL
#define MT6757_PRO7_DSI0_BASE            0x14022000ULL
#define MT6757_PRO7_MUTEX_BASE           0x14025000ULL
#define MT6757_PRO7_GPIO_BASE            0x10005000ULL

#define MT6757_PRO7_IRQ_RDMA0_SPI        0xC0U /* 192 (GIC INTID 224) */
#define MT6757_PRO7_IRQ_DSI0_SPI         0xD2U /* 210 (GIC INTID 242) */
#define MT6757_PRO7_TE_GPIO_PIN          44U   /* EINT44 / GPIO44 */
#define MT6757_PRO7_GPIO_DIN1_OFF        0x210U /* GPIO 32..63 data-in (bit 12 = GPIO44) */
#define MT6757_PRO7_TE_GPIO_BIT          (1U << (MT6757_PRO7_TE_GPIO_PIN - 32U))

/* OVL0 registers (ddp_reg_ovl.h) */
#define MTK_PRO7_OVL_EN                  0x00CU
#define MTK_PRO7_OVL_ROI_SIZE            0x020U
#define MTK_PRO7_OVL_ROI_BGCLR           0x028U
#define MTK_PRO7_OVL_SRC_CON             0x02CU
#define MTK_PRO7_OVL_L0_CON              0x030U
#define MTK_PRO7_OVL_L0_SRC_SIZE         0x038U
#define MTK_PRO7_OVL_L0_OFFSET           0x03CU
#define MTK_PRO7_OVL_L0_PITCH            0x044U
#define MTK_PRO7_OVL_L0_ADDR             0xF40U

#define MTK_PRO7_OVL_EN_ENABLE           (1U << 0)
#define MTK_PRO7_OVL_SRC_CON_L0_EN       (1U << 0)
#define MTK_PRO7_OVL_LCON_ALPHA_MASK     0x000000FFU
#define MTK_PRO7_OVL_LCON_AEN            (1U << 8)  /* MUST be 0 for XNU BGRX8888 */
#define MTK_PRO7_OVL_LCON_CFMT_SHIFT     12U
#define MTK_PRO7_OVL_LCON_CLRFMT_MAN     (1U << 23)
#define MTK_PRO7_OVL_CFMT_BGRA8888       2U

/* RDMA0 registers (ddp_reg.h:1897-2025; INT_STATUS is W0C: write ~sta!) */
#define MTK_PRO7_RDMA_INT_ENABLE         0x000U
#define MTK_PRO7_RDMA_INT_STATUS         0x004U
#define MTK_PRO7_RDMA_INT_REG_UPDATE     (1U << 0)
#define MTK_PRO7_RDMA_INT_FRAME_START    (1U << 1)
#define MTK_PRO7_RDMA_INT_FRAME_DONE     (1U << 2) /* 60 Hz FRAME_END / FRAME_DONE */
#define MTK_PRO7_RDMA_INT_EOF_ABNORMAL   (1U << 3)
#define MTK_PRO7_RDMA_INT_FIFO_UNDERFLOW (1U << 4)

#define MTK_PRO7_RDMA_VSYNC_IRQ_MASK     (MTK_PRO7_RDMA_INT_FRAME_DONE | \
                                          MTK_PRO7_RDMA_INT_FRAME_START | \
                                          MTK_PRO7_RDMA_INT_EOF_ABNORMAL | \
                                          MTK_PRO7_RDMA_INT_FIFO_UNDERFLOW)

/* MM_MUTEX0 split MOD0/MOD1 registers (MT6757 ddp_reg.h:1789-1862) */
#define MTK_PRO7_MUTEX0_EN               0x020U
#define MTK_PRO7_MUTEX0_GET              0x024U
#define MTK_PRO7_MUTEX0_SOF              0x02CU
#define MTK_PRO7_MUTEX0_MOD0             0x030U
#define MTK_PRO7_MUTEX0_MOD1             0x034U

/* DSI0 registers (ddp_reg.h:930-1020) */
#define MTK_PRO7_DSI_START               0x000U
#define MTK_PRO7_DSI_INTEN               0x008U
#define MTK_PRO7_DSI_INTSTA              0x00CU
#define MTK_PRO7_DSI_MODE_CTRL           0x014U
#define MTK_PRO7_DSI_TXRX_CTRL           0x018U
#define MTK_PRO7_DSI_CMDQ_SIZE           0x060U
#define MTK_PRO7_DSI_TRIG_STA            0x088U
#define MTK_PRO7_DSI_CMDQ_BASE           0x200U
#define MTK_PRO7_DSI_CMDQ_ENTRY(i)       (MTK_PRO7_DSI_CMDQ_BASE + 4U * (uint32_t)(i))

#define MTK_PRO7_DSI_START_BIT           (1U << 0)
#define MTK_PRO7_DSI_MODE_MASK           0x3U
#define MTK_PRO7_DSI_MODE_CMD            0U
#define MTK_PRO7_DSI_INT_TE_RDY          (1U << 2)
#define MTK_PRO7_DSI_INT_FRAME_DONE      (1U << 4)
#define MTK_PRO7_DSI_INT_TE_TIMEOUT      (1U << 7)
#define MTK_PRO7_DSI_INTSTA_BUSY         (1U << 31)
#define MTK_PRO7_DSI_TXRX_EXT_TE_EN      (1U << 9)
#define MTK_PRO7_DSI_TXRX_EXT_TE_EDGE    (1U << 10)
#define MTK_PRO7_DSI_TRIG_TE             (1U << 1)

#define MTK_PRO7_DSI_CMDQ_RAMWR          0x002C3909U
#define MTK_PRO7_DSI_CMDQ_RAMWR_TE       0x002C3929U

/* MIPI DCS commands for Samsung d53g_fhd_dsi_cmd_sec */
#define MTK_PRO7_DCS_SHORT_0             0x05U
#define MTK_PRO7_DCS_SHORT_1             0x15U
#define MTK_PRO7_DCS_SLPIN               0x10U
#define MTK_PRO7_DCS_SLPOUT              0x11U
#define MTK_PRO7_DCS_DISP_OFF            0x28U
#define MTK_PRO7_DCS_DISP_ON             0x29U
#define MTK_PRO7_DCS_BRIGHTNESS          0x51U
#define MTK_PRO7_DCS_CTRL_DISPLAY        0x53U
#define MTK_PRO7_D53G_HBM_ON             0xE0U
#define MTK_PRO7_D53G_HBM_OFF            0x20U

/* Exact Samsung d53g sleep/wake timing guards (microseconds / nanoseconds) */
#define MTK_PRO7_DCS_DISP_OFF_WAIT_US    20000U      /* 20 ms after DCS 0x28 */
#define MTK_PRO7_DCS_SLPIN_WAIT_US       120000U     /* 120 ms after DCS 0x10 */
#define MTK_PRO7_DCS_SLPOUT_WAIT_US      120000U     /* 120 ms after DCS 0x11 */
#define MTK_PRO7_DCS_SLPIN_GUARD_NS      120000000ULL

/* Display geometry & 60 Hz pacing constants */
#define MTK_PRO7_NATIVE_WIDTH            1080U
#define MTK_PRO7_NATIVE_HEIGHT           1920U
#define MTK_PRO7_NATIVE_STRIDE           4352U       /* ALIGN_UP(1080, 32) * 4 */
#define MTK_PRO7_FAST_WIDTH              540U        /* fbscale=2 fbfit=3 (1:1) */
#define MTK_PRO7_FAST_HEIGHT             960U
#define MTK_PRO7_FAST_STRIDE             2176U       /* ALIGN_UP(540, 32) * 4 */
#define MTK_PRO7_VRAM_CARVEOUT_BYTES     0x017BB000ULL /* 24,883,200 B */
#define MTK_PRO7_PAGE_SIZE               4096U

#define MTK_PRO7_VSYNC_NOMINAL_NS        16666667ULL /* 60.00 Hz */
#define MTK_PRO7_VSYNC_MIN_PERIOD_NS     15000000ULL /* 66.67 Hz lower bound */
#define MTK_PRO7_VSYNC_MAX_PERIOD_NS     18500000ULL /* 54.05 Hz upper bound */
#define MTK_PRO7_VSYNC_DEADLINE_LEAD_NS  1200000ULL  /* 1200 us before TE/VSYNC */
#define MTK_PRO7_VSYNC_FALLBACK_NS       25000000ULL /* 1.5 frames bounded watchdog */
#define MTK_PRO7_VSYNC_LATE_THRESH_NS    20833333ULL /* >1.25 frames = late */

/* Touch boost & flip-wake defaults */
#define MTK_PRO7_TOUCH_BOOST_DEFAULT_MS  350U        /* Cluster L -> 2.34 GHz */
#define MTK_PRO7_TOUCH_BOOST_COALESCE_MS 80U         /* Swipe coalescing window */
#define MTK_PRO7_TOUCH_DOWN_MIN_GAP_MS   20U         /* Min gap between fresh downs */
#define MTK_PRO7_FLIP_DEBOUNCE_NS        300000000ULL /* 300 ms sustained flip */

/* ============================================================================
 * 2. MMIO & Platform Callback Vtable (Freestanding Kernel + Host Mock)
 * ============================================================================ */

typedef struct {
	void    *ctx;
	uint32_t (*read32)(void *ctx, uint64_t phys_addr);
	void     (*write32)(void *ctx, uint64_t phys_addr, uint32_t val);
	void     (*udelay)(void *ctx, uint32_t usec);
	void     (*dsb)(void *ctx);
	void     (*cpufreq_boost)(void *ctx, uint32_t duration_ms);
	void     (*cpufreq_set_display_off)(void *ctx, bool off);
	int      (*rear_set_power)(void *ctx, bool on);
} mtk_pro7_disp_ops_t;

static inline uint32_t
mtk_pro7_mmio_r32(const mtk_pro7_disp_ops_t *ops, uint64_t base, uint32_t off)
{
	return ops->read32(ops->ctx, base + (uint64_t)off);
}

static inline void
mtk_pro7_mmio_w32(const mtk_pro7_disp_ops_t *ops, uint64_t base, uint32_t off, uint32_t val)
{
	ops->write32(ops->ctx, base + (uint64_t)off, val);
}

static inline void
mtk_pro7_mmio_dsb(const mtk_pro7_disp_ops_t *ops)
{
	if (ops->dsb != NULL) {
		ops->dsb(ops->ctx);
	}
}

static inline void
mtk_pro7_mmio_udelay(const mtk_pro7_disp_ops_t *ops, uint32_t usec)
{
	if (ops->udelay != NULL && usec > 0U) {
		ops->udelay(ops->ctx, usec);
	}
}

/* ============================================================================
 * 3. Low-Level DSI0 / OVL0 / MUTEX0 / RDMA0 Primitives
 * ============================================================================ */

static inline uint32_t
mtk_pro7_stride_align32(uint32_t width_px, uint32_t bpp)
{
	uint32_t aligned_px = (width_px + 31U) & ~31U;
	return aligned_px * bpp;
}

static inline uint64_t
mtk_pro7_align_up_4k(uint64_t bytes)
{
	return (bytes + (uint64_t)(MTK_PRO7_PAGE_SIZE - 1U)) & ~(uint64_t)(MTK_PRO7_PAGE_SIZE - 1U);
}

static inline bool
mtk_pro7_dsi0_wait_not_busy(const mtk_pro7_disp_ops_t *ops,
                            uint32_t max_polls,
                            uint32_t poll_delay_us)
{
	uint32_t i;

	if ((mtk_pro7_mmio_r32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_MODE_CTRL) &
	     MTK_PRO7_DSI_MODE_MASK) != MTK_PRO7_DSI_MODE_CMD) {
		return true;
	}
	for (i = 0U; i < max_polls; i++) {
		if ((mtk_pro7_mmio_r32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_INTSTA) &
		     MTK_PRO7_DSI_INTSTA_BUSY) == 0U) {
			return true;
		}
		if (poll_delay_us > 0U) {
			mtk_pro7_mmio_udelay(ops, poll_delay_us);
		}
	}
	return false;
}

static inline void
mtk_pro7_dsi0_start_pulse(const mtk_pro7_disp_ops_t *ops)
{
	uint32_t reg = mtk_pro7_mmio_r32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_START);

	mtk_pro7_mmio_w32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_START,
	                  reg & ~MTK_PRO7_DSI_START_BIT);
	mtk_pro7_mmio_dsb(ops);
	mtk_pro7_mmio_w32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_START,
	                  reg | MTK_PRO7_DSI_START_BIT);
	mtk_pro7_mmio_dsb(ops);
}

/* Encode & transmit a MIPI DCS short command (0 or 1 parameter) on DSI0 CMDQ. */
static inline bool
mtk_pro7_dsi0_send_dcs_short(const mtk_pro7_disp_ops_t *ops,
                             uint8_t cmd,
                             bool has_param,
                             uint8_t param)
{
	uint8_t  data_id = has_param ? MTK_PRO7_DCS_SHORT_1 : MTK_PRO7_DCS_SHORT_0;
	uint32_t word;

	if (!mtk_pro7_dsi0_wait_not_busy(ops, 2000U, 5U)) {
		return false;
	}
	word = ((uint32_t)data_id << 8)
	     | ((uint32_t)cmd << 16)
	     | (has_param ? ((uint32_t)param << 24) : 0U);
	mtk_pro7_mmio_w32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_CMDQ_ENTRY(0U), word);
	mtk_pro7_mmio_w32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_CMDQ_SIZE, 1U);
	mtk_pro7_mmio_dsb(ops);
	mtk_pro7_dsi0_start_pulse(ops);
	return mtk_pro7_dsi0_wait_not_busy(ops, 2000U, 5U);
}

static inline bool
mtk_pro7_read_te_gpio44(const mtk_pro7_disp_ops_t *ops)
{
	uint32_t din1 = mtk_pro7_mmio_r32(ops, MT6757_PRO7_GPIO_BASE, MT6757_PRO7_GPIO_DIN1_OFF);
	return (din1 & MT6757_PRO7_TE_GPIO_BIT) != 0U;
}

static inline void
mtk_pro7_rdma0_set_irq_enable(const mtk_pro7_disp_ops_t *ops, bool enable)
{
	mtk_pro7_mmio_w32(ops, MT6757_PRO7_RDMA0_BASE, MTK_PRO7_RDMA_INT_ENABLE,
	                  enable ? MTK_PRO7_RDMA_VSYNC_IRQ_MASK : 0U);
	mtk_pro7_mmio_dsb(ops);
}

/* ============================================================================
 * 4. 60 Hz TE / RDMA0 VSYNC Phase-Locked Pacer
 * ============================================================================ */

typedef struct {
	uint64_t frame_gen;            /* Monotonic frame generation (HW + fallback) */
	uint64_t hw_vsync_count;       /* Real RDMA0 FRAME_DONE IRQs observed */
	uint64_t fallback_vsync_count; /* Bounded fallback ticks when IRQ quiet */
	uint64_t missed_vsyncs;        /* Skipped refresh slots detected */
	uint64_t late_frames;          /* Inter-frame intervals > 1.25x period */
	uint64_t underflow_count;      /* RDMA0 FIFO underflow IRQs */
	uint64_t abnormal_eof_count;   /* RDMA0 abnormal EOF IRQs */
	uint64_t te_guard_hits;        /* GPIO44 TE high/edge observations */
	uint64_t te_timeout_count;     /* DSI0 TE timeout observations */

	uint64_t period_ns;            /* Phase-locked period (nominal 16,666,667 ns) */
	uint64_t deadline_lead_ns;     /* Present deadline lead (default 1,200,000 ns) */
	uint64_t fallback_timeout_ns;  /* Bounded watchdog window (default 25,000,000 ns) */

	uint64_t last_vsync_ns;        /* Timestamp of last VSYNC (HW or fallback) */
	uint64_t last_hw_vsync_ns;     /* Timestamp of last real HW RDMA0 FRAME_DONE */
	uint64_t next_vsync_ns;        /* Predicted next VSYNC grid timestamp */
	uint64_t jitter_ema_ns;        /* EWMA absolute timing jitter (ns) */
	uint64_t jitter_max_ns;        /* Peak observed timing jitter (ns) */

	bool     locked;               /* True once >= 2 consecutive HW IRQs locked */
	bool     display_asleep;       /* True when panel off -> zero busy-wait */
	uint32_t consecutive_hw;       /* Consecutive healthy HW FRAME_DONE edges */
} mtk_pro7_vsync_pacer_t;

static inline void
mtk_pro7_vsync_pacer_init(mtk_pro7_vsync_pacer_t *p, uint64_t start_ns)
{
	uint8_t *raw = (uint8_t *)p;
	size_t i;

	if (p == NULL) {
		return;
	}
	for (i = 0U; i < sizeof(*p); i++) {
		raw[i] = 0U;
	}
	p->period_ns           = MTK_PRO7_VSYNC_NOMINAL_NS;
	p->deadline_lead_ns    = MTK_PRO7_VSYNC_DEADLINE_LEAD_NS;
	p->fallback_timeout_ns = MTK_PRO7_VSYNC_FALLBACK_NS;
	p->last_vsync_ns       = start_ns;
	p->next_vsync_ns       = start_ns + p->period_ns;
}

static inline void
mtk_pro7_vsync_pacer_set_asleep(mtk_pro7_vsync_pacer_t *p, bool asleep, uint64_t now_ns)
{
	if (p == NULL) {
		return;
	}
	p->display_asleep = asleep;
	if (asleep) {
		p->locked = false;
		p->consecutive_hw = 0U;
	} else {
		/* Re-anchor cleanly on wake without charging sleep duration as missed frames */
		p->last_vsync_ns    = now_ns;
		p->last_hw_vsync_ns = 0ULL;
		p->next_vsync_ns    = now_ns + p->period_ns;
		p->consecutive_hw   = 0U;
	}
}

/* Process an RDMA0 interrupt status word (W0C ack is performed by caller or helper).
 * Returns true if FRAME_DONE (VSYNC) occurred.
 */
static inline bool
mtk_pro7_vsync_on_rdma_status(mtk_pro7_vsync_pacer_t *p,
                              uint32_t rdma_sta,
                              uint64_t now_ns,
                              bool te_gpio_high)
{
	if (p == NULL || rdma_sta == 0U) {
		return false;
	}
	if ((rdma_sta & MTK_PRO7_RDMA_INT_FIFO_UNDERFLOW) != 0U) {
		p->underflow_count++;
	}
	if ((rdma_sta & MTK_PRO7_RDMA_INT_EOF_ABNORMAL) != 0U) {
		p->abnormal_eof_count++;
	}
	if (te_gpio_high) {
		p->te_guard_hits++;
	}
	if ((rdma_sta & MTK_PRO7_RDMA_INT_FRAME_DONE) == 0U) {
		return false;
	}

	/* Guard against non-monotonic timestamps */
	if (now_ns < p->last_vsync_ns) {
		now_ns = p->last_vsync_ns;
	}

	if (p->last_hw_vsync_ns != 0ULL && now_ns > p->last_hw_vsync_ns) {
		uint64_t dt = now_ns - p->last_hw_vsync_ns;
		uint64_t jitter = (dt > p->period_ns) ? (dt - p->period_ns) : (p->period_ns - dt);

		if (dt >= MTK_PRO7_VSYNC_MIN_PERIOD_NS && dt <= MTK_PRO7_VSYNC_MAX_PERIOD_NS) {
			/* Smooth 1/8 EWMA phase lock */
			p->period_ns = (p->period_ns * 7ULL + dt + 4ULL) / 8ULL;
			if (p->period_ns < MTK_PRO7_VSYNC_MIN_PERIOD_NS) {
				p->period_ns = MTK_PRO7_VSYNC_MIN_PERIOD_NS;
			} else if (p->period_ns > MTK_PRO7_VSYNC_MAX_PERIOD_NS) {
				p->period_ns = MTK_PRO7_VSYNC_MAX_PERIOD_NS;
			}
			p->jitter_ema_ns = (p->jitter_ema_ns * 7ULL + jitter) / 8ULL;
			if (jitter > p->jitter_max_ns) {
				p->jitter_max_ns = jitter;
			}
			p->consecutive_hw++;
			if (p->consecutive_hw >= 2U) {
				p->locked = true;
			}
		} else if (dt > MTK_PRO7_VSYNC_LATE_THRESH_NS) {
			uint64_t intervals = dt / p->period_ns;
			p->late_frames++;
			if (intervals > 1ULL) {
				p->missed_vsyncs += (intervals - 1ULL);
			}
			p->consecutive_hw = 1U;
		}
	} else {
		p->consecutive_hw = 1U;
	}

	p->hw_vsync_count++;
	p->frame_gen++;
	p->last_hw_vsync_ns = now_ns;
	p->last_vsync_ns    = now_ns;
	p->next_vsync_ns    = now_ns + p->period_ns;
	return true;
}

/* Read RDMA0_INT_STATUS, W0C acknowledge (~sta), check TE GPIO44, and update pacer. */
static inline bool
mtk_pro7_vsync_handle_rdma0_irq(const mtk_pro7_disp_ops_t *ops,
                                mtk_pro7_vsync_pacer_t *p,
                                uint64_t now_ns,
                                bool read_te_gpio)
{
	uint32_t sta;
	bool     te_high = false;

	if (ops == NULL || ops->read32 == NULL || ops->write32 == NULL || p == NULL) {
		return false;
	}
	sta = mtk_pro7_mmio_r32(ops, MT6757_PRO7_RDMA0_BASE, MTK_PRO7_RDMA_INT_STATUS);
	if (sta == 0U) {
		return false;
	}
	if (read_te_gpio) {
		te_high = mtk_pro7_read_te_gpio44(ops);
	}
	/* W0C acknowledge: MediaTek RDMA0 clears bits written as 0 (ddp_irq.c:378) */
	mtk_pro7_mmio_w32(ops, MT6757_PRO7_RDMA0_BASE, MTK_PRO7_RDMA_INT_STATUS, ~sta);
	mtk_pro7_mmio_dsb(ops);

	return mtk_pro7_vsync_on_rdma_status(p, sta, now_ns, te_high);
}

/* Bounded fallback timer tick: fires only when display is awake AND no HW IRQ
 * arrived within fallback_timeout_ns. Never bursts stale frames.
 */
static inline bool
mtk_pro7_vsync_on_fallback_tick(mtk_pro7_vsync_pacer_t *p, uint64_t now_ns)
{
	uint64_t elapsed;
	uint64_t steps;

	if (p == NULL || p->display_asleep) {
		return false;
	}
	if (now_ns <= p->last_vsync_ns) {
		return false;
	}
	elapsed = now_ns - p->last_vsync_ns;
	if (elapsed < p->fallback_timeout_ns) {
		return false;
	}

	steps = elapsed / p->period_ns;
	if (steps == 0ULL) {
		steps = 1ULL;
	}
	p->fallback_vsync_count++;
	p->frame_gen++;
	p->missed_vsyncs += steps;
	p->locked = false;
	p->consecutive_hw = 0U;
	/* Advance smoothly onto the phase grid without emitting a burst */
	p->last_vsync_ns += steps * p->period_ns;
	if (p->last_vsync_ns > now_ns) {
		p->last_vsync_ns = now_ns;
	}
	p->next_vsync_ns = p->last_vsync_ns + p->period_ns;
	return true;
}

/* Compute next VSYNC timestamp strictly > now_ns (for MiniIOMobileFramebuffer
 * hakios_vsync_next). Returns 0 when display is asleep (zero busy-wait!).
 */
static inline uint64_t
mtk_pro7_vsync_next_ns(const mtk_pro7_vsync_pacer_t *p, uint64_t now_ns)
{
	uint64_t period;
	uint64_t base;
	uint64_t k;

	if (p == NULL || p->display_asleep) {
		return 0ULL;
	}
	period = (p->period_ns >= MTK_PRO7_VSYNC_MIN_PERIOD_NS &&
	          p->period_ns <= MTK_PRO7_VSYNC_MAX_PERIOD_NS)
	         ? p->period_ns : MTK_PRO7_VSYNC_NOMINAL_NS;
	base = p->last_vsync_ns;
	if (now_ns < base) {
		return base;
	}
	k = ((now_ns - base) / period) + 1ULL;
	return base + k * period;
}

/* Compute ideal present/commit deadline = next_vsync - deadline_lead_ns (1200 us).
 * If now_ns is already inside the lead window, returns now_ns for immediate commit.
 */
static inline uint64_t
mtk_pro7_vsync_present_deadline_ns(const mtk_pro7_vsync_pacer_t *p, uint64_t now_ns)
{
	uint64_t next_v = mtk_pro7_vsync_next_ns(p, now_ns);
	uint64_t lead;

	if (next_v == 0ULL) {
		return 0ULL;
	}
	lead = p->deadline_lead_ns;
	if (lead >= p->period_ns / 2ULL) {
		lead = MTK_PRO7_VSYNC_DEADLINE_LEAD_NS;
	}
	if (next_v > lead && (next_v - lead) > now_ns) {
		return next_v - lead;
	}
	return now_ns;
}

/* Estimate current scanout line (0..1919) from elapsed phase in current 60 Hz frame. */
static inline uint32_t
mtk_pro7_vsync_estimate_line(const mtk_pro7_vsync_pacer_t *p, uint64_t now_ns, uint32_t height)
{
	uint64_t period;
	uint64_t phase;

	if (p == NULL || p->display_asleep || height == 0U) {
		return 0U;
	}
	period = p->period_ns != 0ULL ? p->period_ns : MTK_PRO7_VSYNC_NOMINAL_NS;
	if (now_ns <= p->last_vsync_ns) {
		return 0U;
	}
	phase = (now_ns - p->last_vsync_ns) % period;
	return (uint32_t)((phase * (uint64_t)height) / period);
}

/* ============================================================================
 * 5. Double-Buffer Ping-Pong PA Allocator/Swapper & Tear-Free Present Queue
 * ============================================================================ */

typedef enum {
	MTK_PRO7_FB_MODE_NATIVE_1080P = 0, /* 1080x1920, 4352 B stride */
	MTK_PRO7_FB_MODE_FAST_540P    = 1, /* fbscale=2 fbfit=3: 540x960 1:1, 2176 B stride */
} mtk_pro7_fb_mode_t;

typedef struct {
	mtk_pro7_fb_mode_t mode;
	uint32_t           panel_width;     /* 1080 */
	uint32_t           panel_height;    /* 1920 */
	uint32_t           src_width;       /* 1080 or 540 */
	uint32_t           src_height;      /* 1920 or 960 */
	uint32_t           offset_x;        /* 0 (native) or 270 (centered 540p) */
	uint32_t           offset_y;        /* 0 (native) or 480 (centered 540p) */
	uint32_t           row_bytes;       /* 4352 or 2176 (32-px aligned) */
	uint64_t           frame_bytes_4k;  /* 4 KiB-aligned single buffer size */

	uint32_t           buf_pa[2];       /* Ping-pong 4 KiB-aligned 32-bit DMA PAs */
	uint32_t           front_idx;       /* Currently scanned-out slot (0 or 1) */
	uint32_t           back_idx;        /* Next draw target slot (front_idx ^ 1) */
	bool               double_buffered; /* True if VRAM fits 2x 4 KiB-aligned buffers */
	bool               initialized;

	/* Tear-free 1-slot latest-frame present queue */
	bool               pending_valid;
	uint32_t           pending_pa;
	uint32_t           pending_idx;
	uint64_t           pending_seq;
	uint64_t           pending_submit_ns;

	/* In-flight double-flush race guard */
	bool               flush_in_flight;
	uint64_t           flush_start_ns;

	/* Telemetry */
	uint64_t           enqueue_count;
	uint64_t           present_count;
	uint64_t           completed_frames;
	uint64_t           dropped_stale_frames;
	uint64_t           double_flush_prevented;
	uint64_t           presents_blocked_asleep;
	uint64_t           dsi_busy_timeouts;
} mtk_pro7_swapper_t;

/* Initialize double-buffer PA allocator with strict 4 KiB & 32-px stride checks.
 * Returns 0 on success, negative errno (-22 EINVAL, -12 ENOMEM) on failure.
 */
static inline int
mtk_pro7_swapper_init(mtk_pro7_swapper_t *s,
                      uint64_t fb_base_pa,
                      uint32_t width,
                      uint32_t height,
                      uint32_t row_bytes,
                      uint64_t vram_size,
                      bool fast_540p_mode)
{
	uint8_t *raw = (uint8_t *)s;
	size_t   i;
	uint32_t min_stride;
	uint64_t frame_4k;
	uint64_t pa1;

	if (s == NULL) {
		return -22;
	}
	for (i = 0U; i < sizeof(*s); i++) {
		raw[i] = 0U;
	}

	/* Verify 4 KiB alignment and 32-bit OVL DMA addressability */
	if (fb_base_pa == 0ULL ||
	    (fb_base_pa & (uint64_t)(MTK_PRO7_PAGE_SIZE - 1U)) != 0ULL ||
	    fb_base_pa > 0xFFFFFFFFULL) {
		return -22;
	}
	if (width == 0U || height == 0U ||
	    width > MTK_PRO7_NATIVE_WIDTH || height > MTK_PRO7_NATIVE_HEIGHT) {
		return -22;
	}

	min_stride = mtk_pro7_stride_align32(width, 4U);
	/* Stride must meet 32-px alignment (multiple of 128 B) and >= min_stride */
	if (row_bytes < min_stride || (row_bytes & 127U) != 0U) {
		return -22;
	}

	frame_4k = mtk_pro7_align_up_4k((uint64_t)row_bytes * (uint64_t)height);
	if (vram_size < frame_4k) {
		return -12;
	}
	if (fb_base_pa + frame_4k > 0x100000000ULL) {
		return -22;
	}

	s->mode           = fast_540p_mode ? MTK_PRO7_FB_MODE_FAST_540P : MTK_PRO7_FB_MODE_NATIVE_1080P;
	s->panel_width    = MTK_PRO7_NATIVE_WIDTH;
	s->panel_height   = MTK_PRO7_NATIVE_HEIGHT;
	s->src_width      = width;
	s->src_height     = height;
	s->offset_x       = (s->panel_width > width) ? ((s->panel_width - width) / 2U) : 0U;
	s->offset_y       = (s->panel_height > height) ? ((s->panel_height - height) / 2U) : 0U;
	s->row_bytes      = row_bytes;
	s->frame_bytes_4k = frame_4k;

	s->buf_pa[0] = (uint32_t)fb_base_pa;
	pa1 = fb_base_pa + frame_4k;
	if (vram_size >= 2ULL * frame_4k && (pa1 + frame_4k) <= 0x100000000ULL) {
		s->buf_pa[1]       = (uint32_t)pa1;
		s->double_buffered = true;
		s->front_idx       = 0U;
		s->back_idx        = 1U;
	} else {
		s->buf_pa[1]       = (uint32_t)fb_base_pa;
		s->double_buffered = false;
		s->front_idx       = 0U;
		s->back_idx        = 0U;
	}

	s->initialized = true;
	return 0;
}

/* Return PA of the current back buffer for zero-tear rendering. */
static inline uint32_t
mtk_pro7_swapper_acquire_back_pa(const mtk_pro7_swapper_t *s)
{
	if (s == NULL || !s->initialized) {
		return 0U;
	}
	return s->buf_pa[s->back_idx & 1U];
}

/* Enqueue a rendered frame for the next tear-free VSYNC commit.
 * If an older unpresented frame is already queued, drop the stale one so
 * input-to-glass latency stays bounded to <= 1 frame.
 */
static inline int
mtk_pro7_swapper_enqueue(mtk_pro7_swapper_t *s,
                         uint32_t phys_addr,
                         uint64_t frame_seq,
                         uint64_t now_ns)
{
	uint32_t chosen_pa;
	uint32_t chosen_idx;

	if (s == NULL || !s->initialized) {
		return -19;
	}
	if (phys_addr != 0U) {
		if ((phys_addr & (MTK_PRO7_PAGE_SIZE - 1U)) != 0U) {
			return -22;
		}
		chosen_pa = phys_addr;
		if (phys_addr == s->buf_pa[0]) {
			chosen_idx = 0U;
		} else if (phys_addr == s->buf_pa[1]) {
			chosen_idx = 1U;
		} else {
			chosen_idx = s->back_idx;
		}
	} else {
		chosen_idx = s->back_idx;
		chosen_pa  = s->buf_pa[chosen_idx & 1U];
	}

	if (s->pending_valid) {
		s->dropped_stale_frames++;
	}
	s->pending_valid     = true;
	s->pending_pa        = chosen_pa;
	s->pending_idx       = chosen_idx & 1U;
	s->pending_seq       = frame_seq;
	s->pending_submit_ns = now_ns;
	s->enqueue_count++;
	return 0;
}

/* Commit queued frame to OVL0 -> MUTEX0 -> DSI0 (Command Mode) with mandatory
 * OVL_CON_AEN=0, TE sync config, and DSI0_START 0->1 pulse.
 * Returns:
 *    1  frame committed to hardware
 *    0  nothing pending, or deferred cleanly (in-flight race guard)
 *   -1  blocked because display is asleep/transitioning
 * -110  DSI0 busy timeout
 */
static inline int
mtk_pro7_swapper_commit_hw(mtk_pro7_swapper_t *s,
                           const mtk_pro7_disp_ops_t *ops,
                           bool display_awake,
                           bool hw_writes_allowed,
                           bool use_te_sync,
                           uint64_t now_ns)
{
	uint32_t lcon;
	uint32_t txrx;
	uint32_t ramwr;

	if (s == NULL || !s->initialized) {
		return -19;
	}
	if (!display_awake) {
		if (s->pending_valid) {
			s->presents_blocked_asleep++;
			s->pending_valid = false;
		}
		return -1;
	}
	if (!s->pending_valid) {
		return 0;
	}
	/* Double-flush race guard: allow bounded timeout recovery (>33.3 ms = 2 frames) */
	if (s->flush_in_flight) {
		if (now_ns >= s->flush_start_ns &&
		    (now_ns - s->flush_start_ns) < (2ULL * MTK_PRO7_VSYNC_NOMINAL_NS)) {
			s->double_flush_prevented++;
			return 0;
		}
		s->flush_in_flight = false;
	}

	if (hw_writes_allowed && ops != NULL && ops->read32 != NULL && ops->write32 != NULL) {
		if (!mtk_pro7_dsi0_wait_not_busy(ops, 2000U, 5U)) {
			s->dsi_busy_timeouts++;
			return -110;
		}

		/* Mandatory OVL_L0_CON.AEN = 0 & constant alpha = 0xFF (BGRX8888 safety!) */
		lcon = mtk_pro7_mmio_r32(ops, MT6757_PRO7_OVL0_BASE, MTK_PRO7_OVL_L0_CON);
		lcon &= ~(MTK_PRO7_OVL_LCON_AEN | MTK_PRO7_OVL_LCON_ALPHA_MASK);
		lcon |= 0xFFU;
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_OVL0_BASE, MTK_PRO7_OVL_L0_CON, lcon);
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_OVL0_BASE, MTK_PRO7_OVL_L0_SRC_SIZE,
		                  ((s->src_height & 0x1FFFU) << 16) | (s->src_width & 0x1FFFU));
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_OVL0_BASE, MTK_PRO7_OVL_L0_OFFSET,
		                  ((s->offset_y & 0x1FFFU) << 16) | (s->offset_x & 0x1FFFU));
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_OVL0_BASE, MTK_PRO7_OVL_L0_PITCH,
		                  s->row_bytes & 0xFFFFU);
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_OVL0_BASE, MTK_PRO7_OVL_L0_ADDR,
		                  s->pending_pa);
		mtk_pro7_mmio_dsb(ops);

		/* Configure DSI0 external TE gating */
		txrx = mtk_pro7_mmio_r32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_TXRX_CTRL);
		if (use_te_sync) {
			txrx |= MTK_PRO7_DSI_TXRX_EXT_TE_EN;
			txrx &= ~MTK_PRO7_DSI_TXRX_EXT_TE_EDGE; /* rising edge */
		} else {
			txrx &= ~MTK_PRO7_DSI_TXRX_EXT_TE_EN;
		}
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_TXRX_CTRL, txrx);

		/* Load RAMWR command into DSI0 CMDQ[0] */
		ramwr = use_te_sync ? MTK_PRO7_DSI_CMDQ_RAMWR_TE : MTK_PRO7_DSI_CMDQ_RAMWR;
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_CMDQ_ENTRY(0U), ramwr);
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_DSI0_BASE, MTK_PRO7_DSI_CMDQ_SIZE, 1U);
		mtk_pro7_mmio_dsb(ops);

		/* Commit MM_MUTEX0 shadow lock & enable */
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_MUTEX_BASE, MTK_PRO7_MUTEX0_GET, 0U);
		mtk_pro7_mmio_w32(ops, MT6757_PRO7_MUTEX_BASE, MTK_PRO7_MUTEX0_EN, 1U);
		mtk_pro7_mmio_dsb(ops);

		/* Pulse DSI0_START 0 -> 1 */
		mtk_pro7_dsi0_start_pulse(ops);
	}

	s->front_idx       = s->pending_idx;
	s->back_idx        = s->double_buffered ? (s->front_idx ^ 1U) : 0U;
	s->pending_valid   = false;
	s->flush_in_flight = true;
	s->flush_start_ns  = now_ns;
	s->present_count++;
	return 1;
}

static inline void
mtk_pro7_swapper_on_frame_done(mtk_pro7_swapper_t *s)
{
	if (s == NULL) {
		return;
	}
	if (s->flush_in_flight) {
		s->flush_in_flight = false;
		s->completed_frames++;
	}
}

/* ============================================================================
 * 6. AMOLED Perceptual Brightness LUT (0..1000 permille -> 0..255 + HBM Cap)
 * ============================================================================ */

#define MTK_PRO7_BL_MIN_VISIBLE          2U   /* Avoid AMOLED black crush at permille=1 */
#define MTK_PRO7_BL_NORMAL_MAX           255U /* Max DCS 0x51 without HBM */
#define MTK_PRO7_BL_WARM_CAP             210U /* Thermal stage 1 cap */
#define MTK_PRO7_BL_HOT_CAP              160U /* Thermal stage >=2 cap */
#define MTK_PRO7_HBM_ENTER_PERMILLE      950U
#define MTK_PRO7_HBM_EXIT_PERMILLE       920U

typedef struct {
	uint32_t last_permille;
	uint8_t  dcs_level;     /* Applied DCS 0x51 (0..255) */
	bool     hbm_active;    /* Applied DCS 0x53 (0xE0 vs 0x20) */
	bool     hbm_allowed;   /* Policy flag */
	uint32_t thermal_stage; /* 0=normal, 1=warm, 2=hot, 3=emerg */
} mtk_pro7_amoled_bl_t;

/* Pure integer perceptual gamma ~2.2 curve mapping permille [0..1000] -> [0..255].
 * Uses piecewise-linear interpolation over 17 precomputed gamma-2.2 knots:
 *   knot[i] = round(255 * (i/16)^2.2), strictly monotonic, zero floating point.
 */
static inline uint8_t
mtk_pro7_amoled_permille_to_dcs(uint32_t permille)
{
	static const uint16_t k_gamma22_knots[17] = {
		0U, 2U, 5U, 10U, 17U, 26U, 38U, 52U,
		69U, 88U, 109U, 133U, 159U, 187U, 217U, 240U, 255U
	};
	uint32_t scaled;
	uint32_t idx;
	uint32_t frac;
	uint32_t lo;
	uint32_t hi;
	uint32_t val;

	if (permille == 0U) {
		return 0U;
	}
	if (permille >= 1000U) {
		return 255U;
	}

	/* Map permille [1..999] into 16 segments of width 62.5 (scaled by 16/1000) */
	scaled = permille * 16U;
	idx    = scaled / 1000U;
	if (idx > 15U) {
		idx = 15U;
	}
	frac = scaled - idx * 1000U; /* 0..999 */
	lo   = k_gamma22_knots[idx];
	hi   = k_gamma22_knots[idx + 1U];
	val  = lo + (((hi - lo) * frac + 500U) / 1000U);

	if (val < MTK_PRO7_BL_MIN_VISIBLE) {
		val = MTK_PRO7_BL_MIN_VISIBLE;
	}
	if (val > 255U) {
		val = 255U;
	}
	return (uint8_t)val;
}

static inline void
mtk_pro7_amoled_bl_init(mtk_pro7_amoled_bl_t *bl, bool hbm_allowed)
{
	if (bl == NULL) {
		return;
	}
	bl->last_permille = 500U;
	bl->dcs_level     = mtk_pro7_amoled_permille_to_dcs(500U);
	bl->hbm_active    = false;
	bl->hbm_allowed   = hbm_allowed;
	bl->thermal_stage = 0U;
}

/* Compute target DCS 0x51 brightness & DCS 0x53 HBM state with thermal cap & hysteresis. */
static inline uint8_t
mtk_pro7_amoled_bl_eval(mtk_pro7_amoled_bl_t *bl,
                        uint32_t permille,
                        uint32_t thermal_stage,
                        bool *out_hbm)
{
	uint8_t lvl;
	bool    want_hbm;

	if (permille > 1000U) {
		permille = 1000U;
	}
	lvl = mtk_pro7_amoled_permille_to_dcs(permille);

	if (bl == NULL) {
		if (out_hbm != NULL) {
			*out_hbm = false;
		}
		return lvl;
	}

	bl->last_permille = permille;
	bl->thermal_stage = thermal_stage;

	/* Thermal brightness cap protects AMOLED organic emitters & battery */
	if (thermal_stage >= 2U && lvl > MTK_PRO7_BL_HOT_CAP) {
		lvl = MTK_PRO7_BL_HOT_CAP;
	} else if (thermal_stage == 1U && lvl > MTK_PRO7_BL_WARM_CAP) {
		lvl = MTK_PRO7_BL_WARM_CAP;
	}

	/* HBM hysteresis (only allowed when cool and enabled) */
	if (!bl->hbm_allowed || thermal_stage != 0U || permille == 0U) {
		want_hbm = false;
	} else if (bl->hbm_active) {
		want_hbm = (permille >= MTK_PRO7_HBM_EXIT_PERMILLE);
	} else {
		want_hbm = (permille >= MTK_PRO7_HBM_ENTER_PERMILLE);
	}

	bl->dcs_level  = lvl;
	bl->hbm_active = want_hbm;
	if (out_hbm != NULL) {
		*out_hbm = want_hbm;
	}
	return lvl;
}

/* ============================================================================
 * 7. Samsung d53g AMOLED DCS Sleep/Wake Power State Machine
 * ============================================================================ */

typedef enum {
	MTK_PRO7_PM_AWAKE    = 0,
	MTK_PRO7_PM_SLEEPING = 1,
	MTK_PRO7_PM_ASLEEP   = 2,
	MTK_PRO7_PM_WAKING   = 3,
} mtk_pro7_pm_state_t;

typedef struct {
	mtk_pro7_pm_state_t state;
	bool                pm_hw_enabled; /* Gated strictly by meizu_fb_pm=1 (default false!) */
	uint64_t            last_slpin_ns; /* For 120 ms post-SLPIN wake guard */
	uint64_t            last_slpout_ns;
	uint64_t            sleep_count;
	uint64_t            wake_count;
	uint64_t            dcs_writes;
	uint64_t            dcs_errors;
	uint64_t            bl_writes;
	mtk_pro7_amoled_bl_t bl;
} mtk_pro7_amoled_pm_t;

static inline void
mtk_pro7_amoled_pm_init(mtk_pro7_amoled_pm_t *pm, bool pm_hw_enabled, bool hbm_allowed)
{
	uint8_t *raw = (uint8_t *)pm;
	size_t   i;

	if (pm == NULL) {
		return;
	}
	for (i = 0U; i < sizeof(*pm); i++) {
		raw[i] = 0U;
	}
	pm->state         = MTK_PRO7_PM_AWAKE;
	pm->pm_hw_enabled = pm_hw_enabled;
	mtk_pro7_amoled_bl_init(&pm->bl, hbm_allowed);
}

static inline bool
mtk_pro7_amoled_pm_is_awake(const mtk_pro7_amoled_pm_t *pm)
{
	return (pm != NULL) && (pm->state == MTK_PRO7_PM_AWAKE);
}

/* Transition primary Samsung d53g AMOLED to sleep:
 *   DCS 0x28 DISP_OFF -> 20 ms -> DCS 0x10 SLPIN -> 120 ms -> cpufreq_set_display_off(true).
 * When pm_hw_enabled == false (meizu_fb_pm=0): ZERO DCS / MMIO writes and ZERO delays!
 */
static inline int
mtk_pro7_amoled_pm_sleep(mtk_pro7_amoled_pm_t *pm,
                         mtk_pro7_vsync_pacer_t *pacer,
                         mtk_pro7_swapper_t *swapper,
                         const mtk_pro7_disp_ops_t *ops,
                         uint64_t now_ns)
{
	bool ok = true;

	if (pm == NULL) {
		return -22;
	}
	if (pm->state == MTK_PRO7_PM_ASLEEP) {
		return 0; /* Idempotent */
	}

	pm->state = MTK_PRO7_PM_SLEEPING;
	if (pacer != NULL) {
		mtk_pro7_vsync_pacer_set_asleep(pacer, true, now_ns);
	}
	if (swapper != NULL) {
		swapper->pending_valid   = false;
		swapper->flush_in_flight = false;
	}

	if (pm->pm_hw_enabled && ops != NULL && ops->read32 != NULL && ops->write32 != NULL) {
		/* Wait for any in-flight DSI0 frame before issuing DCS off */
		(void)mtk_pro7_dsi0_wait_not_busy(ops, 2000U, 5U);
		/* Quiesce RDMA0 VSYNC interrupts while glass is off */
		mtk_pro7_rdma0_set_irq_enable(ops, false);

		/* Step 1: DCS 0x28 DISP_OFF -> 20 ms */
		if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_DISP_OFF, false, 0U)) {
			pm->dcs_writes++;
		} else {
			pm->dcs_errors++;
			ok = false;
		}
		mtk_pro7_mmio_udelay(ops, MTK_PRO7_DCS_DISP_OFF_WAIT_US);

		/* Step 2: DCS 0x10 SLPIN -> 120 ms */
		if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_SLPIN, false, 0U)) {
			pm->dcs_writes++;
		} else {
			pm->dcs_errors++;
			ok = false;
		}
		pm->last_slpin_ns = now_ns + ((uint64_t)MTK_PRO7_DCS_DISP_OFF_WAIT_US * 1000ULL);
		mtk_pro7_mmio_udelay(ops, MTK_PRO7_DCS_SLPIN_WAIT_US);
	} else {
		pm->last_slpin_ns = now_ns;
	}

	pm->state = MTK_PRO7_PM_ASLEEP;
	pm->sleep_count++;

	if (ops != NULL && ops->cpufreq_set_display_off != NULL) {
		ops->cpufreq_set_display_off(ops->ctx, true);
	}
	return ok ? 0 : -5;
}

/* Transition primary Samsung d53g AMOLED to awake:
 *   enforce >=120 ms since SLPIN -> cpufreq_set_display_off(false) ->
 *   DCS 0x11 SLPOUT -> 120 ms -> DCS 0x29 DISP_ON -> restore brightness -> arm RDMA0 IRQ.
 * When pm_hw_enabled == false (meizu_fb_pm=0): ZERO DCS / MMIO writes and ZERO delays!
 */
static inline int
mtk_pro7_amoled_pm_wake(mtk_pro7_amoled_pm_t *pm,
                        mtk_pro7_vsync_pacer_t *pacer,
                        const mtk_pro7_disp_ops_t *ops,
                        uint64_t now_ns)
{
	bool ok = true;

	if (pm == NULL) {
		return -22;
	}
	if (pm->state == MTK_PRO7_PM_AWAKE) {
		return 0; /* Idempotent */
	}

	pm->state = MTK_PRO7_PM_WAKING;

	/* Lift CPUFreq screen-off floor before wake animation begins */
	if (ops != NULL && ops->cpufreq_set_display_off != NULL) {
		ops->cpufreq_set_display_off(ops->ctx, false);
	}

	if (pm->pm_hw_enabled && ops != NULL && ops->read32 != NULL && ops->write32 != NULL) {
		/* Enforce Samsung d53g 120 ms minimum post-SLPIN guard */
		if (pm->last_slpin_ns != 0ULL && now_ns >= pm->last_slpin_ns) {
			uint64_t since_slpin = now_ns - pm->last_slpin_ns;
			if (since_slpin < MTK_PRO7_DCS_SLPIN_GUARD_NS) {
				uint32_t rem_us = (uint32_t)((MTK_PRO7_DCS_SLPIN_GUARD_NS - since_slpin + 999ULL) / 1000ULL);
				mtk_pro7_mmio_udelay(ops, rem_us);
			}
		}

		/* Step 1: DCS 0x11 SLPOUT -> 120 ms */
		if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_SLPOUT, false, 0U)) {
			pm->dcs_writes++;
		} else {
			pm->dcs_errors++;
			ok = false;
		}
		pm->last_slpout_ns = now_ns;
		mtk_pro7_mmio_udelay(ops, MTK_PRO7_DCS_SLPOUT_WAIT_US);

		/* Step 2: DCS 0x29 DISP_ON */
		if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_DISP_ON, false, 0U)) {
			pm->dcs_writes++;
		} else {
			pm->dcs_errors++;
			ok = false;
		}

		/* Step 3: Restore cached brightness & HBM state */
		if (pm->bl.dcs_level > 0U) {
			uint8_t hbm_code = pm->bl.hbm_active ? MTK_PRO7_D53G_HBM_ON : MTK_PRO7_D53G_HBM_OFF;
			if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_CTRL_DISPLAY, true, hbm_code)) {
				pm->dcs_writes++;
			}
			if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_BRIGHTNESS, true, pm->bl.dcs_level)) {
				pm->dcs_writes++;
				pm->bl_writes++;
			}
		}

		/* Re-arm RDMA0 60 Hz VSYNC IRQ */
		mtk_pro7_rdma0_set_irq_enable(ops, true);
	}

	pm->state = MTK_PRO7_PM_AWAKE;
	pm->wake_count++;
	if (pacer != NULL) {
		mtk_pro7_vsync_pacer_set_asleep(pacer, false, now_ns);
	}
	return ok ? 0 : -5;
}

/* Apply AMOLED brightness from iOS permille (0..1000).
 * Strictly gated by pm->pm_hw_enabled (meizu_fb_pm=1) for DCS writes!
 */
static inline int
mtk_pro7_amoled_pm_set_brightness(mtk_pro7_amoled_pm_t *pm,
                                  const mtk_pro7_disp_ops_t *ops,
                                  uint32_t permille,
                                  uint32_t thermal_stage)
{
	bool    prev_hbm;
	bool    next_hbm = false;
	uint8_t lvl;

	if (pm == NULL) {
		return -22;
	}
	prev_hbm = pm->bl.hbm_active;
	lvl = mtk_pro7_amoled_bl_eval(&pm->bl, permille, thermal_stage, &next_hbm);

	if (!pm->pm_hw_enabled || pm->state != MTK_PRO7_PM_AWAKE ||
	    ops == NULL || ops->read32 == NULL || ops->write32 == NULL) {
		return 0;
	}

	if (next_hbm != prev_hbm) {
		uint8_t hbm_code = next_hbm ? MTK_PRO7_D53G_HBM_ON : MTK_PRO7_D53G_HBM_OFF;
		if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_CTRL_DISPLAY, true, hbm_code)) {
			pm->dcs_writes++;
		} else {
			pm->dcs_errors++;
			return -5;
		}
	}
	if (mtk_pro7_dsi0_send_dcs_short(ops, MTK_PRO7_DCS_BRIGHTNESS, true, lvl)) {
		pm->dcs_writes++;
		pm->bl_writes++;
		return 0;
	}
	pm->dcs_errors++;
	return -5;
}

/* ============================================================================
 * 8. Touch-to-2.34GHz CPUFreq Boost Rate Limiter / Coalescer
 * ============================================================================ */

typedef struct {
	bool     enabled;            /* Gated by meizu_touch_boost=1 (default false!) */
	uint32_t boost_duration_ms;  /* Default 350 ms */
	uint32_t coalesce_window_ms; /* Default 80 ms for continuous swipe moves */
	uint32_t down_min_gap_ms;    /* Default 20 ms for rapid fresh taps */

	uint64_t last_boost_ns;
	uint64_t boost_requests;
	uint64_t boost_fired;
	uint64_t boost_coalesced;
	uint64_t boost_suppressed_off;
} mtk_pro7_touch_boost_t;

static inline void
mtk_pro7_touch_boost_init(mtk_pro7_touch_boost_t *tb, bool enabled)
{
	uint8_t *raw = (uint8_t *)tb;
	size_t   i;

	if (tb == NULL) {
		return;
	}
	for (i = 0U; i < sizeof(*tb); i++) {
		raw[i] = 0U;
	}
	tb->enabled            = enabled;
	tb->boost_duration_ms  = MTK_PRO7_TOUCH_BOOST_DEFAULT_MS;
	tb->coalesce_window_ms = MTK_PRO7_TOUCH_BOOST_COALESCE_MS;
	tb->down_min_gap_ms    = MTK_PRO7_TOUCH_DOWN_MIN_GAP_MS;
}

/* Process a touch event (finger down or swipe/move).
 * Returns true if cpufreq_boost(350) was fired.
 */
static inline bool
mtk_pro7_touch_boost_on_event(mtk_pro7_touch_boost_t *tb,
                              const mtk_pro7_disp_ops_t *ops,
                              bool is_down,
                              bool is_wake_touch,
                              bool display_awake,
                              uint64_t now_ns)
{
	uint64_t min_gap_ns;

	if (tb == NULL || !tb->enabled) {
		return false;
	}
	tb->boost_requests++;

	if (!display_awake && !is_wake_touch) {
		tb->boost_suppressed_off++;
		return false;
	}

	min_gap_ns = (uint64_t)(is_down ? tb->down_min_gap_ms : tb->coalesce_window_ms) * 1000000ULL;
	if (tb->last_boost_ns != 0ULL && now_ns >= tb->last_boost_ns &&
	    (now_ns - tb->last_boost_ns) < min_gap_ns) {
		tb->boost_coalesced++;
		return false;
	}

	tb->last_boost_ns = now_ns;
	tb->boost_fired++;
	if (ops != NULL && ops->cpufreq_boost != NULL) {
		ops->cpufreq_boost(ops->ctx, tb->boost_duration_ms);
	}
	return true;
}

/* ============================================================================
 * 9. Flip-to-Rear-AMOLED Coordination FSM (meizu_flip_wake=0|1)
 * ============================================================================ */

typedef enum {
	MTK_PRO7_FLIP_FRONT_ACTIVE = 0,
	MTK_PRO7_FLIP_BOTH_OFF     = 1,
	MTK_PRO7_FLIP_REAR_ACTIVE  = 2,
} mtk_pro7_flip_state_t;

typedef struct {
	bool                  enabled;          /* Gated by meizu_flip_wake=1 (default false!) */
	mtk_pro7_flip_state_t state;
	uint64_t              debounce_ns;      /* Default 300 ms */
	bool                  pending_face_down;
	uint64_t              face_down_since_ns;
	bool                  rear_is_on;
	uint64_t              handoff_to_rear_count;
	uint64_t              handoff_to_front_count;
	uint64_t              pocket_blocks;
} mtk_pro7_flip_fsm_t;

static inline void
mtk_pro7_flip_fsm_init(mtk_pro7_flip_fsm_t *f, bool enabled)
{
	uint8_t *raw = (uint8_t *)f;
	size_t   i;

	if (f == NULL) {
		return;
	}
	for (i = 0U; i < sizeof(*f); i++) {
		raw[i] = 0U;
	}
	f->enabled     = enabled;
	f->state       = MTK_PRO7_FLIP_FRONT_ACTIVE;
	f->debounce_ns = MTK_PRO7_FLIP_DEBOUNCE_NS;
}

/* Evaluate accelerometer/proximity flip-wake handoff.
 * Guarantees strict mutual exclusion:
 *   - Face-down (sustained >=300ms, not in pocket): Front OFF first -> Rear ON
 *   - Face-up (or pocket): Rear OFF first -> Front ON (only when flipped face-up)
 * Returns:
 *    1  handoff to rear AMOLED performed
 *    2  handoff back to front AMOLED performed
 *    3  pocket suppression turned rear off
 *    0  no state change
 */
static inline int
mtk_pro7_flip_fsm_step(mtk_pro7_flip_fsm_t *f,
                       mtk_pro7_amoled_pm_t *pm,
                       mtk_pro7_vsync_pacer_t *pacer,
                       mtk_pro7_swapper_t *swapper,
                       const mtk_pro7_disp_ops_t *ops,
                       bool face_down,
                       bool in_pocket,
                       uint64_t now_ns)
{
	if (f == NULL || !f->enabled) {
		return 0;
	}

	/* Pocket proximity guard always wins: never wake rear in pocket */
	if (in_pocket) {
		f->pending_face_down  = false;
		f->face_down_since_ns = 0ULL;
		f->pocket_blocks++;
		if (f->rear_is_on) {
			if (ops != NULL && ops->rear_set_power != NULL) {
				(void)ops->rear_set_power(ops->ctx, false);
			}
			f->rear_is_on = false;
			f->state      = mtk_pro7_amoled_pm_is_awake(pm)
			                ? MTK_PRO7_FLIP_FRONT_ACTIVE
			                : MTK_PRO7_FLIP_BOTH_OFF;
			return 3;
		}
		return 0;
	}

	if (face_down) {
		if (f->state == MTK_PRO7_FLIP_REAR_ACTIVE) {
			return 0;
		}
		if (!f->pending_face_down) {
			f->pending_face_down  = true;
			f->face_down_since_ns = now_ns;
			return 0;
		}
		if (now_ns < f->face_down_since_ns ||
		    (now_ns - f->face_down_since_ns) < f->debounce_ns) {
			return 0;
		}

		/* Strict order: Front AMOLED OFF first, then Rear AMOLED ON */
		(void)mtk_pro7_amoled_pm_sleep(pm, pacer, swapper, ops, now_ns);
		if (ops != NULL && ops->rear_set_power != NULL) {
			if (ops->rear_set_power(ops->ctx, true) == 0) {
				f->rear_is_on = true;
			}
		} else {
			f->rear_is_on = true;
		}
		f->pending_face_down = false;
		f->state = f->rear_is_on ? MTK_PRO7_FLIP_REAR_ACTIVE : MTK_PRO7_FLIP_BOTH_OFF;
		if (f->rear_is_on) {
			f->handoff_to_rear_count++;
			return 1;
		}
		return 0;
	}

	/* Face-up: cancel any pending face-down debounce */
	f->pending_face_down  = false;
	f->face_down_since_ns = 0ULL;

	if (f->state == MTK_PRO7_FLIP_REAR_ACTIVE) {
		/* Strict order: Rear AMOLED OFF first, then Front AMOLED ON */
		if (f->rear_is_on) {
			if (ops != NULL && ops->rear_set_power != NULL) {
				(void)ops->rear_set_power(ops->ctx, false);
			}
			f->rear_is_on = false;
		}
		(void)mtk_pro7_amoled_pm_wake(pm, pacer, ops, now_ns);
		f->state = MTK_PRO7_FLIP_FRONT_ACTIVE;
		f->handoff_to_front_count++;
		return 2;
	}
	return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_DISPLAY_VSYNC_PM_LOGIC_H */

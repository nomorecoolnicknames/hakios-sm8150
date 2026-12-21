/*
 * test_p7w3_08_display_pm.c
 *
 * Host C11 ASan/UBSan verification suite for Meizu PRO 7 (MT6757CD)
 * 60 Hz TE/RDMA0 VSYNC pacer, double-buffer ping-pong swapper, AMOLED
 * perceptual brightness/HBM LUT, Samsung d53g DCS sleep/wake PM,
 * touch-to-2.34GHz boost coalescer, and Flip-to-Rear-AMOLED handoff FSM.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_display_vsync_pm_logic.h"

/* ============================================================================
 * Minimal Assertion Harness
 * ============================================================================ */

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

#define CHECK_EQ(a, b) do { \
	unsigned long long _a = (unsigned long long)(a); \
	unsigned long long _b = (unsigned long long)(b); \
	if (_a == _b) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s (%llu) != %s (%llu)\n", \
		        __FILE__, __LINE__, #a, _a, #b, _b); \
	} \
} while (0)

/* ============================================================================
 * Mock Hardware Register Bank & Ordered Event Log
 * ============================================================================ */

typedef enum {
	EVT_MMIO_WRITE = 1,
	EVT_UDELAY     = 2,
	EVT_DCS_SEND   = 3,
	EVT_DSI_START  = 4,
	EVT_CPUFREQ_BOOST = 5,
	EVT_CPUFREQ_OFF   = 6,
	EVT_REAR_POWER    = 7,
} mock_evt_kind_t;

typedef struct {
	mock_evt_kind_t kind;
	uint64_t        arg0;
	uint32_t        arg1;
} mock_evt_t;

#define MOCK_MAX_EVTS 512U

typedef struct {
	uint32_t ovl_l0_con;
	uint32_t ovl_l0_src_size;
	uint32_t ovl_l0_offset;
	uint32_t ovl_l0_pitch;
	uint32_t ovl_l0_addr;

	uint32_t rdma_int_en;
	uint32_t rdma_int_sta;
	uint32_t last_rdma_ack_written;

	uint32_t mutex0_get;
	uint32_t mutex0_en;

	uint32_t dsi_start;
	uint32_t dsi_mode_ctrl;
	uint32_t dsi_intsta;
	uint32_t dsi_txrx_ctrl;
	uint32_t dsi_cmdq0;
	uint32_t dsi_cmdq_size;
	uint32_t gpio_din1;

	uint32_t dsi_busy_polls_left;
	bool     dsi_stuck_busy;

	uint32_t write_count;
	uint32_t udelay_count;
	uint64_t total_udelay_us;
	uint32_t dsi_start_pulses;
	uint32_t cpufreq_boost_calls;
	uint32_t last_boost_ms;
	uint32_t cpufreq_off_calls;
	bool     last_cpufreq_off;
	uint32_t rear_power_calls;
	bool     last_rear_on;

	uint32_t   evt_count;
	mock_evt_t evts[MOCK_MAX_EVTS];
} mock_hw_t;

static void
mock_push_evt(mock_hw_t *m, mock_evt_kind_t kind, uint64_t arg0, uint32_t arg1)
{
	if (m->evt_count < MOCK_MAX_EVTS) {
		m->evts[m->evt_count].kind = kind;
		m->evts[m->evt_count].arg0 = arg0;
		m->evts[m->evt_count].arg1 = arg1;
		m->evt_count++;
	}
}

static uint32_t
mock_read32(void *ctx, uint64_t phys)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	uint64_t page = phys & ~0xFFFULL;
	uint32_t off  = (uint32_t)(phys & 0xFFFULL);

	if (page == MT6757_PRO7_OVL0_BASE) {
		if (off == MTK_PRO7_OVL_L0_CON)      return m->ovl_l0_con;
		if (off == MTK_PRO7_OVL_L0_SRC_SIZE) return m->ovl_l0_src_size;
		if (off == MTK_PRO7_OVL_L0_OFFSET)   return m->ovl_l0_offset;
		if (off == MTK_PRO7_OVL_L0_PITCH)    return m->ovl_l0_pitch;
		if (off == MTK_PRO7_OVL_L0_ADDR)     return m->ovl_l0_addr;
	} else if (page == MT6757_PRO7_RDMA0_BASE) {
		if (off == MTK_PRO7_RDMA_INT_ENABLE) return m->rdma_int_en;
		if (off == MTK_PRO7_RDMA_INT_STATUS) return m->rdma_int_sta;
	} else if (page == MT6757_PRO7_MUTEX_BASE) {
		if (off == MTK_PRO7_MUTEX0_GET)      return m->mutex0_get;
		if (off == MTK_PRO7_MUTEX0_EN)       return m->mutex0_en;
	} else if (page == MT6757_PRO7_DSI0_BASE) {
		if (off == MTK_PRO7_DSI_START)       return m->dsi_start;
		if (off == MTK_PRO7_DSI_MODE_CTRL)   return m->dsi_mode_ctrl;
		if (off == MTK_PRO7_DSI_TXRX_CTRL)   return m->dsi_txrx_ctrl;
		if (off == MTK_PRO7_DSI_CMDQ_ENTRY(0U)) return m->dsi_cmdq0;
		if (off == MTK_PRO7_DSI_CMDQ_SIZE)   return m->dsi_cmdq_size;
		if (off == MTK_PRO7_DSI_INTSTA) {
			if (m->dsi_stuck_busy) {
				return m->dsi_intsta | MTK_PRO7_DSI_INTSTA_BUSY;
			}
			if (m->dsi_busy_polls_left > 0U) {
				m->dsi_busy_polls_left--;
				return m->dsi_intsta | MTK_PRO7_DSI_INTSTA_BUSY;
			}
			return m->dsi_intsta & ~MTK_PRO7_DSI_INTSTA_BUSY;
		}
	} else if (page == MT6757_PRO7_GPIO_BASE) {
		if (off == MT6757_PRO7_GPIO_DIN1_OFF) return m->gpio_din1;
	}
	return 0U;
}

static void
mock_write32(void *ctx, uint64_t phys, uint32_t val)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	uint64_t page = phys & ~0xFFFULL;
	uint32_t off  = (uint32_t)(phys & 0xFFFULL);

	m->write_count++;
	mock_push_evt(m, EVT_MMIO_WRITE, phys, val);

	if (page == MT6757_PRO7_OVL0_BASE) {
		if (off == MTK_PRO7_OVL_L0_CON)      m->ovl_l0_con = val;
		if (off == MTK_PRO7_OVL_L0_SRC_SIZE) m->ovl_l0_src_size = val;
		if (off == MTK_PRO7_OVL_L0_OFFSET)   m->ovl_l0_offset = val;
		if (off == MTK_PRO7_OVL_L0_PITCH)    m->ovl_l0_pitch = val;
		if (off == MTK_PRO7_OVL_L0_ADDR)     m->ovl_l0_addr = val;
	} else if (page == MT6757_PRO7_RDMA0_BASE) {
		if (off == MTK_PRO7_RDMA_INT_ENABLE) m->rdma_int_en = val;
		if (off == MTK_PRO7_RDMA_INT_STATUS) {
			/* Hardware W0C: clear bits that are 0 in written value */
			m->last_rdma_ack_written = val;
			m->rdma_int_sta &= val;
		}
	} else if (page == MT6757_PRO7_MUTEX_BASE) {
		if (off == MTK_PRO7_MUTEX0_GET) m->mutex0_get = val;
		if (off == MTK_PRO7_MUTEX0_EN)  m->mutex0_en  = val;
	} else if (page == MT6757_PRO7_DSI0_BASE) {
		if (off == MTK_PRO7_DSI_START) {
			uint32_t prev = m->dsi_start;
			m->dsi_start = val;
			if ((prev & MTK_PRO7_DSI_START_BIT) == 0U &&
			    (val & MTK_PRO7_DSI_START_BIT) != 0U) {
				m->dsi_start_pulses++;
				mock_push_evt(m, EVT_DSI_START, m->dsi_cmdq0, m->dsi_cmdq_size);
				if ((m->dsi_cmdq0 & 0xFFU) == 0U) {
					/* Short DCS packet */
					uint8_t cmd = (uint8_t)((m->dsi_cmdq0 >> 16) & 0xFFU);
					uint8_t prm = (uint8_t)((m->dsi_cmdq0 >> 24) & 0xFFU);
					mock_push_evt(m, EVT_DCS_SEND, cmd, prm);
				}
			}
		} else if (off == MTK_PRO7_DSI_TXRX_CTRL) {
			m->dsi_txrx_ctrl = val;
		} else if (off == MTK_PRO7_DSI_CMDQ_ENTRY(0U)) {
			m->dsi_cmdq0 = val;
		} else if (off == MTK_PRO7_DSI_CMDQ_SIZE) {
			m->dsi_cmdq_size = val;
		}
	}
}

static void
mock_udelay(void *ctx, uint32_t us)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->udelay_count++;
	m->total_udelay_us += us;
	mock_push_evt(m, EVT_UDELAY, us, 0U);
}

static void
mock_dsb(void *ctx)
{
	(void)ctx;
}

static void
mock_cpufreq_boost(void *ctx, uint32_t ms)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->cpufreq_boost_calls++;
	m->last_boost_ms = ms;
	mock_push_evt(m, EVT_CPUFREQ_BOOST, ms, 0U);
}

static void
mock_cpufreq_off(void *ctx, bool off)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->cpufreq_off_calls++;
	m->last_cpufreq_off = off;
	mock_push_evt(m, EVT_CPUFREQ_OFF, off ? 1ULL : 0ULL, 0U);
}

static int
mock_rear_power(void *ctx, bool on)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->rear_power_calls++;
	m->last_rear_on = on;
	mock_push_evt(m, EVT_REAR_POWER, on ? 1ULL : 0ULL, 0U);
	return 0;
}

static void
mock_init(mock_hw_t *m, mtk_pro7_disp_ops_t *ops)
{
	memset(m, 0, sizeof(*m));
	m->dsi_mode_ctrl = MTK_PRO7_DSI_MODE_CMD;
	/* Simulate LK leaving AEN=1 hazard on OVL0 L0_CON */
	m->ovl_l0_con    = MTK_PRO7_OVL_LCON_AEN | (MTK_PRO7_OVL_CFMT_BGRA8888 << 12) | 0x80U;
	m->gpio_din1     = MT6757_PRO7_TE_GPIO_BIT;

	ops->ctx                     = m;
	ops->read32                  = mock_read32;
	ops->write32                 = mock_write32;
	ops->udelay                  = mock_udelay;
	ops->dsb                     = mock_dsb;
	ops->cpufreq_boost           = mock_cpufreq_boost;
	ops->cpufreq_set_display_off = mock_cpufreq_off;
	ops->rear_set_power          = mock_rear_power;
}

/* ============================================================================
 * Test 1: 60 Hz TE/RDMA0 VSYNC Pacer, Jitter Absorption & Bounded Fallback
 * ============================================================================ */

static void
test_vsync_pacer_and_jitter(void)
{
	mock_hw_t              hw;
	mtk_pro7_disp_ops_t    ops;
	mtk_pro7_vsync_pacer_t p;
	uint64_t               t = 1000000000ULL; /* 1.0 s */
	int                    i;

	mock_init(&hw, &ops);
	mtk_pro7_vsync_pacer_init(&p, t);

	CHECK_EQ(p.period_ns, MTK_PRO7_VSYNC_NOMINAL_NS);
	CHECK_EQ(p.deadline_lead_ns, 1200000ULL);
	CHECK_EQ(p.frame_gen, 0ULL);
	CHECK(!p.locked);
	CHECK(!p.display_asleep);

	/* Simulate 10 real 60 Hz RDMA0 FRAME_DONE IRQs with realistic +-600 us jitter */
	{
		static const int64_t jitter_ns[10] = {
			0, 400000, -350000, 600000, -550000, 200000, -150000, 500000, -400000, 100000
		};
		for (i = 0; i < 10; i++) {
			t += (uint64_t)((int64_t)MTK_PRO7_VSYNC_NOMINAL_NS + jitter_ns[i]);
			hw.rdma_int_sta = MTK_PRO7_RDMA_INT_FRAME_DONE | MTK_PRO7_RDMA_INT_FRAME_START;
			CHECK(mtk_pro7_vsync_handle_rdma0_irq(&ops, &p, t, true));
			/* Verify W0C ack cleared status by writing ~sta */
			CHECK_EQ(hw.rdma_int_sta, 0U);
			CHECK_EQ(hw.last_rdma_ack_written, ~(MTK_PRO7_RDMA_INT_FRAME_DONE | MTK_PRO7_RDMA_INT_FRAME_START));
		}
	}

	CHECK(p.locked);
	CHECK_EQ(p.hw_vsync_count, 10ULL);
	CHECK_EQ(p.frame_gen, 10ULL);
	CHECK_EQ(p.te_guard_hits, 10ULL);
	CHECK_EQ(p.missed_vsyncs, 0ULL);
	CHECK_EQ(p.late_frames, 0ULL);
	CHECK(p.period_ns >= 16400000ULL && p.period_ns <= 16950000ULL);
	CHECK(p.jitter_max_ns >= 350000ULL && p.jitter_max_ns <= 1000000ULL);
	CHECK(p.jitter_ema_ns > 0ULL && p.jitter_ema_ns < p.jitter_max_ns);

	/* Verify 1200 us deadline lead before next VSYNC */
	{
		uint64_t query_t  = t + 5000000ULL; /* 5 ms into frame */
		uint64_t next_v   = mtk_pro7_vsync_next_ns(&p, query_t);
		uint64_t deadline = mtk_pro7_vsync_present_deadline_ns(&p, query_t);
		uint32_t est_line = mtk_pro7_vsync_estimate_line(&p, query_t, 1920U);

		CHECK_EQ(next_v, t + p.period_ns);
		CHECK_EQ(deadline, next_v - 1200000ULL);
		CHECK(deadline > query_t);
		CHECK(est_line > 500U && est_line < 650U);

		/* Inside lead window (<1.2 ms left): deadline clamps to now for immediate commit */
		uint64_t near_v = next_v - 400000ULL;
		CHECK_EQ(mtk_pro7_vsync_present_deadline_ns(&p, near_v), near_v);
	}

	/* Underflow + abnormal EOF only (no FRAME_DONE): increments counters without advancing frame_gen */
	hw.rdma_int_sta = MTK_PRO7_RDMA_INT_FIFO_UNDERFLOW | MTK_PRO7_RDMA_INT_EOF_ABNORMAL;
	CHECK(!mtk_pro7_vsync_handle_rdma0_irq(&ops, &p, t + 1000000ULL, false));
	CHECK_EQ(p.underflow_count, 1ULL);
	CHECK_EQ(p.abnormal_eof_count, 1ULL);
	CHECK_EQ(p.frame_gen, 10ULL);
	CHECK_EQ(hw.rdma_int_sta, 0U);

	/* 3-frame stall -> late_frames +1, missed_vsyncs +2 */
	t += 3ULL * p.period_ns;
	hw.rdma_int_sta = MTK_PRO7_RDMA_INT_FRAME_DONE;
	CHECK(mtk_pro7_vsync_handle_rdma0_irq(&ops, &p, t, true));
	CHECK_EQ(p.late_frames, 1ULL);
	CHECK_EQ(p.missed_vsyncs, 2ULL);
	CHECK_EQ(p.frame_gen, 11ULL);

	/* Bounded fallback timer: does NOT fire before fallback_timeout_ns (25 ms) */
	CHECK(!mtk_pro7_vsync_on_fallback_tick(&p, t + 20000000ULL));
	CHECK_EQ(p.fallback_vsync_count, 0ULL);

	/* Fires cleanly at +30 ms without bursting */
	CHECK(mtk_pro7_vsync_on_fallback_tick(&p, t + 30000000ULL));
	CHECK_EQ(p.fallback_vsync_count, 1ULL);
	CHECK_EQ(p.frame_gen, 12ULL);
	CHECK(!p.locked);
	/* Immediate retry 2 ms later does NOT fire again */
	CHECK(!mtk_pro7_vsync_on_fallback_tick(&p, t + 32000000ULL));

	/* Screen-off silence: zero busy-wait, next_ns == 0, fallback suppressed */
	mtk_pro7_vsync_pacer_set_asleep(&p, true, t + 40000000ULL);
	CHECK(p.display_asleep);
	CHECK_EQ(mtk_pro7_vsync_next_ns(&p, t + 50000000ULL), 0ULL);
	CHECK_EQ(mtk_pro7_vsync_present_deadline_ns(&p, t + 50000000ULL), 0ULL);
	CHECK_EQ(mtk_pro7_vsync_estimate_line(&p, t + 50000000ULL, 1920U), 0U);
	CHECK(!mtk_pro7_vsync_on_fallback_tick(&p, t + 500000000ULL));
	CHECK_EQ(p.fallback_vsync_count, 1ULL);

	/* Wake re-anchors cleanly without charging sleep duration as missed frames */
	{
		uint64_t wake_t = t + 5000000000ULL;
		uint64_t missed_before = p.missed_vsyncs;
		mtk_pro7_vsync_pacer_set_asleep(&p, false, wake_t);
		CHECK(!p.display_asleep);
		CHECK_EQ(mtk_pro7_vsync_next_ns(&p, wake_t + 1000000ULL), wake_t + p.period_ns);
		hw.rdma_int_sta = MTK_PRO7_RDMA_INT_FRAME_DONE;
		CHECK(mtk_pro7_vsync_handle_rdma0_irq(&ops, &p, wake_t + p.period_ns, true));
		CHECK_EQ(p.missed_vsyncs, missed_before);
	}
}

/* ============================================================================
 * Test 2: Double-Buffer PA Allocator, 1080p & 540p Modes, Swap & Stale-Frame Drop
 * ============================================================================ */

static void
test_swapper_and_present_queue(void)
{
	mock_hw_t           hw;
	mtk_pro7_disp_ops_t ops;
	mtk_pro7_swapper_t  s;
	const uint64_t      base_pa = 0x7E000000ULL;
	uint64_t            t = 2000000000ULL;

	mock_init(&hw, &ops);

	/* Native 1080x1920 (4352 B stride) in stock 0x17BB000 VRAM -> double-buffered! */
	CHECK_EQ(mtk_pro7_stride_align32(1080U, 4U), 4352U);
	CHECK_EQ(mtk_pro7_stride_align32(540U, 4U), 2176U);
	CHECK_EQ(mtk_pro7_swapper_init(&s, base_pa, 1080U, 1920U, 4352U,
	                               MTK_PRO7_VRAM_CARVEOUT_BYTES, false), 0);
	CHECK(s.initialized);
	CHECK(s.double_buffered);
	CHECK_EQ(s.mode, MTK_PRO7_FB_MODE_NATIVE_1080P);
	CHECK_EQ(s.offset_x, 0U);
	CHECK_EQ(s.offset_y, 0U);
	CHECK_EQ(s.frame_bytes_4k, 0x7F8000ULL);
	CHECK_EQ(s.buf_pa[0], (uint32_t)base_pa);
	CHECK_EQ(s.buf_pa[1], (uint32_t)(base_pa + 0x7F8000ULL));
	CHECK_EQ(s.buf_pa[0] & 0xFFFU, 0U);
	CHECK_EQ(s.buf_pa[1] & 0xFFFU, 0U);
	CHECK_EQ(mtk_pro7_swapper_acquire_back_pa(&s), s.buf_pa[1]);

	/* Enqueue 3 frames before VSYNC -> 2 stale frames dropped, latest (seq 3) wins */
	CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 1ULL, t), 0);
	CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 2ULL, t + 1000000ULL), 0);
	CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 3ULL, t + 2000000ULL), 0);
	CHECK_EQ(s.enqueue_count, 3ULL);
	CHECK_EQ(s.dropped_stale_frames, 2ULL);
	CHECK_EQ(s.pending_seq, 3ULL);
	CHECK_EQ(s.pending_pa, s.buf_pa[1]);

	/* Commit to HW: verify OVL_CON_AEN=0 forced, OVL_L0_ADDR=buf_pa[1], MUTEX0, RAMWR_TE, DSI_START */
	CHECK_EQ(mtk_pro7_swapper_commit_hw(&s, &ops, true, true, true, t + 3000000ULL), 1);
	CHECK_EQ(s.present_count, 1ULL);
	CHECK_EQ(s.front_idx, 1U);
	CHECK_EQ(s.back_idx, 0U);
	CHECK(s.flush_in_flight);
	CHECK_EQ(hw.ovl_l0_con & MTK_PRO7_OVL_LCON_AEN, 0U);
	CHECK_EQ(hw.ovl_l0_con & 0xFFU, 0xFFU);
	CHECK_EQ(hw.ovl_l0_addr, s.buf_pa[1]);
	CHECK_EQ(hw.ovl_l0_pitch, 4352U);
	CHECK_EQ(hw.ovl_l0_src_size, (1920U << 16) | 1080U);
	CHECK_EQ(hw.ovl_l0_offset, 0U);
	CHECK_EQ(hw.mutex0_get, 0U);
	CHECK_EQ(hw.mutex0_en, 1U);
	CHECK_EQ(hw.dsi_cmdq0, MTK_PRO7_DSI_CMDQ_RAMWR_TE);
	CHECK_EQ(hw.dsi_cmdq_size, 1U);
	CHECK((hw.dsi_txrx_ctrl & MTK_PRO7_DSI_TXRX_EXT_TE_EN) != 0U);
	CHECK_EQ(hw.dsi_start_pulses, 1U);

	/* Double-flush race guard: enqueue new back buffer (buf_pa[0]) while flush_in_flight */
	CHECK_EQ(mtk_pro7_swapper_acquire_back_pa(&s), s.buf_pa[0]);
	CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 4ULL, t + 5000000ULL), 0);
	CHECK_EQ(mtk_pro7_swapper_commit_hw(&s, &ops, true, true, true, t + 6000000ULL), 0);
	CHECK_EQ(s.double_flush_prevented, 1ULL);
	CHECK_EQ(hw.dsi_start_pulses, 1U);
	CHECK(s.pending_valid);

	/* RDMA0 FRAME_DONE clears flush_in_flight -> commit now succeeds and flips back to buf_pa[0] */
	mtk_pro7_swapper_on_frame_done(&s);
	CHECK(!s.flush_in_flight);
	CHECK_EQ(s.completed_frames, 1ULL);
	CHECK_EQ(mtk_pro7_swapper_commit_hw(&s, &ops, true, true, false, t + 16666667ULL), 1);
	CHECK_EQ(s.present_count, 2ULL);
	CHECK_EQ(s.front_idx, 0U);
	CHECK_EQ(s.back_idx, 1U);
	CHECK_EQ(hw.ovl_l0_addr, s.buf_pa[0]);
	CHECK_EQ(hw.dsi_cmdq0, MTK_PRO7_DSI_CMDQ_RAMWR);
	CHECK_EQ(hw.dsi_txrx_ctrl & MTK_PRO7_DSI_TXRX_EXT_TE_EN, 0U);
	CHECK_EQ(hw.dsi_start_pulses, 2U);

	/* Bounded in-flight timeout recovery (> 2 frames = 33.3 ms) */
	CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 5ULL, t + 60000000ULL), 0);
	CHECK_EQ(mtk_pro7_swapper_commit_hw(&s, &ops, true, true, true, t + 60000000ULL), 1);
	CHECK_EQ(s.present_count, 3ULL);
	mtk_pro7_swapper_on_frame_done(&s);

	/* Present strictly blocked while display is asleep -> ZERO MMIO writes! */
	{
		uint32_t writes_before = hw.write_count;
		CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 6ULL, t + 70000000ULL), 0);
		CHECK_EQ(mtk_pro7_swapper_commit_hw(&s, &ops, false, true, true, t + 70000000ULL), -1);
		CHECK_EQ(s.presents_blocked_asleep, 1ULL);
		CHECK_EQ(hw.write_count, writes_before);
		CHECK(!s.pending_valid);
	}

	/* DSI busy timeout path */
	hw.dsi_stuck_busy = true;
	CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 7ULL, t + 80000000ULL), 0);
	CHECK_EQ(mtk_pro7_swapper_commit_hw(&s, &ops, true, true, true, t + 80000000ULL), -110);
	CHECK_EQ(s.dsi_busy_timeouts, 1ULL);
	hw.dsi_stuck_busy = false;

	/* Fast fbscale=2 fbfit=3 (540x960 1:1, 2176 B stride, centered 270,480) */
	mock_init(&hw, &ops);
	CHECK_EQ(mtk_pro7_swapper_init(&s, base_pa, 540U, 960U, 2176U,
	                               MTK_PRO7_VRAM_CARVEOUT_BYTES, true), 0);
	CHECK_EQ(s.mode, MTK_PRO7_FB_MODE_FAST_540P);
	CHECK(s.double_buffered);
	CHECK_EQ(s.offset_x, 270U);
	CHECK_EQ(s.offset_y, 480U);
	CHECK_EQ(s.frame_bytes_4k, 0x1FE000ULL);
	CHECK_EQ(mtk_pro7_swapper_enqueue(&s, 0U, 1ULL, t), 0);
	CHECK_EQ(mtk_pro7_swapper_commit_hw(&s, &ops, true, true, true, t), 1);
	CHECK_EQ(hw.ovl_l0_src_size, (960U << 16) | 540U);
	CHECK_EQ(hw.ovl_l0_offset, (480U << 16) | 270U);
	CHECK_EQ(hw.ovl_l0_pitch, 2176U);
	CHECK_EQ(hw.ovl_l0_con & MTK_PRO7_OVL_LCON_AEN, 0U);

	/* Invalid parameter rejections (unaligned PA, bad stride, >32b PA, tiny VRAM) */
	CHECK_EQ(mtk_pro7_swapper_init(&s, base_pa + 0x100ULL, 1080U, 1920U, 4352U,
	                               MTK_PRO7_VRAM_CARVEOUT_BYTES, false), -22);
	CHECK_EQ(mtk_pro7_swapper_init(&s, base_pa, 1080U, 1920U, 4320U,
	                               MTK_PRO7_VRAM_CARVEOUT_BYTES, false), -22);
	CHECK_EQ(mtk_pro7_swapper_init(&s, 0x100000000ULL, 1080U, 1920U, 4352U,
	                               MTK_PRO7_VRAM_CARVEOUT_BYTES, false), -22);
	CHECK_EQ(mtk_pro7_swapper_init(&s, base_pa, 1080U, 1920U, 4352U,
	                               0x100000ULL, false), -12);
	/* Single-buffer fallback when VRAM fits 1 frame (0x800000) but not 2 */
	CHECK_EQ(mtk_pro7_swapper_init(&s, base_pa, 1080U, 1920U, 4352U,
	                               0x800000ULL, false), 0);
	CHECK(!s.double_buffered);
	CHECK_EQ(s.buf_pa[0], s.buf_pa[1]);
}

/* ============================================================================
 * Test 3: AMOLED Perceptual Brightness LUT (0..255) & HBM / Thermal Cap
 * ============================================================================ */

static void
test_amoled_brightness_and_hbm(void)
{
	mtk_pro7_amoled_bl_t bl;
	uint8_t prev = 0U;
	uint32_t pm;
	bool hbm = false;

	/* Strict monotonicity across all 0..1000 permille values */
	CHECK_EQ(mtk_pro7_amoled_permille_to_dcs(0U), 0U);
	CHECK(mtk_pro7_amoled_permille_to_dcs(1U) >= MTK_PRO7_BL_MIN_VISIBLE);
	for (pm = 0U; pm <= 1000U; pm++) {
		uint8_t v = mtk_pro7_amoled_permille_to_dcs(pm);
		CHECK(v >= prev);
		prev = v;
	}
	CHECK_EQ(mtk_pro7_amoled_permille_to_dcs(1000U), 255U);
	/* Gamma ~2.2 curve at 50% permille is perceptually darker than linear 128 (~69) */
	{
		uint8_t mid = mtk_pro7_amoled_permille_to_dcs(500U);
		CHECK(mid >= 50U && mid <= 85U);
	}

	/* HBM disallowed policy -> never enables HBM */
	mtk_pro7_amoled_bl_init(&bl, false);
	CHECK_EQ(mtk_pro7_amoled_bl_eval(&bl, 1000U, 0U, &hbm), 255U);
	CHECK(!hbm);

	/* HBM allowed policy with hysteresis & thermal cap */
	mtk_pro7_amoled_bl_init(&bl, true);
	(void)mtk_pro7_amoled_bl_eval(&bl, 940U, 0U, &hbm);
	CHECK(!hbm);
	(void)mtk_pro7_amoled_bl_eval(&bl, 960U, 0U, &hbm);
	CHECK(hbm);
	/* Hysteresis holds HBM at 930 (>= 920) */
	(void)mtk_pro7_amoled_bl_eval(&bl, 930U, 0U, &hbm);
	CHECK(hbm);
	/* Drops HBM below 920 */
	(void)mtk_pro7_amoled_bl_eval(&bl, 910U, 0U, &hbm);
	CHECK(!hbm);

	/* Thermal stage 1 (warm) disables HBM and caps DCS <= 210 */
	(void)mtk_pro7_amoled_bl_eval(&bl, 1000U, 0U, &hbm);
	CHECK(hbm);
	CHECK_EQ(mtk_pro7_amoled_bl_eval(&bl, 1000U, 1U, &hbm), MTK_PRO7_BL_WARM_CAP);
	CHECK(!hbm);
	/* Thermal stage 2 (hot) caps DCS <= 160 */
	CHECK_EQ(mtk_pro7_amoled_bl_eval(&bl, 1000U, 2U, &hbm), MTK_PRO7_BL_HOT_CAP);
	CHECK(!hbm);
}

/* ============================================================================
 * Test 4: Samsung d53g DCS Sleep/Wake FSM & Strict 0-Write Safety (meizu_fb_pm=0)
 * ============================================================================ */

static void
test_dcs_sleep_wake_and_zero_write_safety(void)
{
	mock_hw_t              hw;
	mtk_pro7_disp_ops_t    ops;
	mtk_pro7_vsync_pacer_t pacer;
	mtk_pro7_swapper_t     swapper;
	mtk_pro7_amoled_pm_t   pm;
	uint64_t               t = 5000000000ULL;

	/* --- Part A: meizu_fb_pm=0 (STRICT ZERO HARDWARE WRITES & ZERO DELAYS) --- */
	mock_init(&hw, &ops);
	mtk_pro7_vsync_pacer_init(&pacer, t);
	CHECK_EQ(mtk_pro7_swapper_init(&swapper, 0x7E000000ULL, 1080U, 1920U, 4352U,
	                               MTK_PRO7_VRAM_CARVEOUT_BYTES, false), 0);
	mtk_pro7_amoled_pm_init(&pm, false, true);

	CHECK_EQ(mtk_pro7_amoled_pm_set_brightness(&pm, &ops, 800U, 0U), 0);
	CHECK_EQ(mtk_pro7_amoled_pm_sleep(&pm, &pacer, &swapper, &ops, t), 0);
	CHECK_EQ(pm.state, MTK_PRO7_PM_ASLEEP);
	CHECK(pacer.display_asleep);
	CHECK(hw.last_cpufreq_off);
	CHECK_EQ(mtk_pro7_amoled_pm_wake(&pm, &pacer, &ops, t + 50000000ULL), 0);
	CHECK_EQ(pm.state, MTK_PRO7_PM_AWAKE);
	CHECK(!pacer.display_asleep);
	CHECK(!hw.last_cpufreq_off);

	/* Strict 0-write guarantee when meizu_fb_pm=0! */
	CHECK_EQ(hw.write_count, 0U);
	CHECK_EQ(hw.udelay_count, 0U);
	CHECK_EQ(hw.total_udelay_us, 0ULL);
	CHECK_EQ(hw.dsi_start_pulses, 0U);
	CHECK_EQ(pm.dcs_writes, 0ULL);

	/* --- Part B: meizu_fb_pm=1 (Exact Samsung d53g Sleep & Wake Timing) --- */
	mock_init(&hw, &ops);
	hw.rdma_int_en = MTK_PRO7_RDMA_VSYNC_IRQ_MASK;
	mtk_pro7_vsync_pacer_init(&pacer, t);
	mtk_pro7_amoled_pm_init(&pm, true, false);
	/* Cache brightness 750 permille before sleep */
	CHECK_EQ(mtk_pro7_amoled_pm_set_brightness(&pm, &ops, 750U, 0U), 0);
	CHECK_EQ(pm.bl_writes, 1ULL);
	hw.evt_count = 0U;
	hw.total_udelay_us = 0ULL;

	/* Sleep: RDMA IRQ off -> DCS 0x28 -> 20ms -> DCS 0x10 -> 120ms -> cpufreq off(true) */
	CHECK_EQ(mtk_pro7_amoled_pm_sleep(&pm, &pacer, &swapper, &ops, t), 0);
	CHECK_EQ(pm.state, MTK_PRO7_PM_ASLEEP);
	CHECK_EQ(hw.rdma_int_en, 0U);
	CHECK_EQ(hw.total_udelay_us, 140000ULL); /* 20ms + 120ms */
	CHECK(hw.last_cpufreq_off);

	/* Verify exact event ordering in sleep trace */
	{
		int idx_28 = -1, idx_20ms = -1, idx_10 = -1, idx_120ms = -1, idx_cpufreq = -1;
		uint32_t i;
		for (i = 0U; i < hw.evt_count; i++) {
			if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_DISP_OFF) {
				idx_28 = (int)i;
			} else if (hw.evts[i].kind == EVT_UDELAY && hw.evts[i].arg0 == 20000ULL && idx_20ms < 0) {
				idx_20ms = (int)i;
			} else if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_SLPIN) {
				idx_10 = (int)i;
			} else if (hw.evts[i].kind == EVT_UDELAY && hw.evts[i].arg0 == 120000ULL && idx_120ms < 0) {
				idx_120ms = (int)i;
			} else if (hw.evts[i].kind == EVT_CPUFREQ_OFF && hw.evts[i].arg0 == 1ULL) {
				idx_cpufreq = (int)i;
			}
		}
		CHECK(idx_28 >= 0);
		CHECK(idx_20ms > idx_28);
		CHECK(idx_10 > idx_20ms);
		CHECK(idx_120ms > idx_10);
		CHECK(idx_cpufreq > idx_120ms);
	}

	/* Idempotent second sleep writes nothing */
	{
		uint32_t w_before = hw.write_count;
		CHECK_EQ(mtk_pro7_amoled_pm_sleep(&pm, &pacer, &swapper, &ops, t + 50000000ULL), 0);
		CHECK_EQ(hw.write_count, w_before);
	}

	/* Early wake at only +40 ms after SLPIN -> must wait remaining 80 ms guard + 120 ms SLPOUT! */
	hw.evt_count = 0U;
	hw.total_udelay_us = 0ULL;
	{
		uint64_t early_wake_t = pm.last_slpin_ns + 40000000ULL;
		CHECK_EQ(mtk_pro7_amoled_pm_wake(&pm, &pacer, &ops, early_wake_t), 0);
	}
	CHECK_EQ(pm.state, MTK_PRO7_PM_AWAKE);
	CHECK(!hw.last_cpufreq_off);
	CHECK_EQ(hw.rdma_int_en, MTK_PRO7_RDMA_VSYNC_IRQ_MASK);
	/* 80 ms post-SLPIN remainder + 120 ms SLPOUT = 200 ms */
	CHECK_EQ(hw.total_udelay_us, 200000ULL);

	/* Verify exact event ordering in wake trace:
	 * cpufreq off(false) -> 80ms guard -> DCS 0x11 -> 120ms -> DCS 0x29 -> DCS 0x51 restore
	 */
	{
		int idx_cpu = -1, idx_guard = -1, idx_11 = -1, idx_120 = -1, idx_29 = -1, idx_51 = -1;
		uint32_t i;
		for (i = 0U; i < hw.evt_count; i++) {
			if (hw.evts[i].kind == EVT_CPUFREQ_OFF && hw.evts[i].arg0 == 0ULL) {
				idx_cpu = (int)i;
			} else if (hw.evts[i].kind == EVT_UDELAY && hw.evts[i].arg0 == 80000ULL) {
				idx_guard = (int)i;
			} else if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_SLPOUT) {
				idx_11 = (int)i;
			} else if (hw.evts[i].kind == EVT_UDELAY && hw.evts[i].arg0 == 120000ULL) {
				idx_120 = (int)i;
			} else if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_DISP_ON) {
				idx_29 = (int)i;
			} else if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_BRIGHTNESS) {
				idx_51 = (int)i;
			}
		}
		CHECK(idx_cpu >= 0);
		CHECK(idx_guard > idx_cpu);
		CHECK(idx_11 > idx_guard);
		CHECK(idx_120 > idx_11);
		CHECK(idx_29 > idx_120);
		CHECK(idx_51 > idx_29);
	}

	/* Idempotent second wake writes nothing */
	{
		uint32_t w_before = hw.write_count;
		CHECK_EQ(mtk_pro7_amoled_pm_wake(&pm, &pacer, &ops, t + 500000000ULL), 0);
		CHECK_EQ(hw.write_count, w_before);
	}
}

/* ============================================================================
 * Test 5: Touch-to-2.34GHz CPUFreq Boost Coalescing
 * ============================================================================ */

static void
test_touch_boost_coalescing(void)
{
	mock_hw_t              hw;
	mtk_pro7_disp_ops_t    ops;
	mtk_pro7_touch_boost_t tb;
	uint64_t               t = 10000000000ULL;
	int                    i;

	mock_init(&hw, &ops);

	/* Disabled by default (meizu_touch_boost=0) -> zero boosts */
	mtk_pro7_touch_boost_init(&tb, false);
	CHECK(!mtk_pro7_touch_boost_on_event(&tb, &ops, true, false, true, t));
	CHECK_EQ(hw.cpufreq_boost_calls, 0U);

	/* Enabled (meizu_touch_boost=1): finger-down triggers 350 ms boost immediately */
	mtk_pro7_touch_boost_init(&tb, true);
	CHECK(mtk_pro7_touch_boost_on_event(&tb, &ops, true, false, true, t));
	CHECK_EQ(hw.cpufreq_boost_calls, 1U);
	CHECK_EQ(hw.last_boost_ms, 350U);
	CHECK_EQ(tb.boost_fired, 1ULL);

	/* Simulate 9 rapid 125 Hz (8 ms) swipe MOVE events (t+8ms .. t+72ms): all coalesce! */
	for (i = 1; i <= 9; i++) {
		CHECK(!mtk_pro7_touch_boost_on_event(&tb, &ops, false, false, true,
		                                     t + (uint64_t)i * 8000000ULL));
	}
	CHECK_EQ(hw.cpufreq_boost_calls, 1U);
	CHECK_EQ(tb.boost_coalesced, 9ULL);

	/* Move at t+80ms crosses coalescing window -> fires second 350 ms boost */
	CHECK(mtk_pro7_touch_boost_on_event(&tb, &ops, false, false, true, t + 80000000ULL));
	CHECK_EQ(hw.cpufreq_boost_calls, 2U);
	CHECK_EQ(hw.last_boost_ms, 350U);

	/* Fresh finger-down 25 ms later (>= 20 ms down gap, < 80 ms move window) fires immediately! */
	CHECK(mtk_pro7_touch_boost_on_event(&tb, &ops, true, false, true, t + 105000000ULL));
	CHECK_EQ(hw.cpufreq_boost_calls, 3U);

	/* Touch while screen asleep suppressed unless wake-touch */
	CHECK(!mtk_pro7_touch_boost_on_event(&tb, &ops, true, false, false, t + 500000000ULL));
	CHECK_EQ(tb.boost_suppressed_off, 1ULL);
	CHECK_EQ(hw.cpufreq_boost_calls, 3U);

	CHECK(mtk_pro7_touch_boost_on_event(&tb, &ops, true, true, false, t + 550000000ULL));
	CHECK_EQ(hw.cpufreq_boost_calls, 4U);
	CHECK_EQ(hw.last_boost_ms, 350U);
}

/* ============================================================================
 * Test 6: Flip-to-Rear-AMOLED Coordination FSM (Front-OFF <-> Rear-ON Handoff)
 * ============================================================================ */

static void
test_flip_wake_handoff_fsm(void)
{
	mock_hw_t              hw;
	mtk_pro7_disp_ops_t    ops;
	mtk_pro7_vsync_pacer_t pacer;
	mtk_pro7_swapper_t     swapper;
	mtk_pro7_amoled_pm_t   pm;
	mtk_pro7_flip_fsm_t    flip;
	uint64_t               t = 20000000000ULL;

	mock_init(&hw, &ops);
	mtk_pro7_vsync_pacer_init(&pacer, t);
	CHECK_EQ(mtk_pro7_swapper_init(&swapper, 0x7E000000ULL, 1080U, 1920U, 4352U,
	                               MTK_PRO7_VRAM_CARVEOUT_BYTES, false), 0);
	mtk_pro7_amoled_pm_init(&pm, true, false);

	/* Disabled (meizu_flip_wake=0) -> never hands off to rear */
	mtk_pro7_flip_fsm_init(&flip, false);
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t), 0);
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t + 500000000ULL), 0);
	CHECK_EQ(hw.rear_power_calls, 0U);
	CHECK_EQ(pm.state, MTK_PRO7_PM_AWAKE);

	/* Enabled (meizu_flip_wake=1): short 200 ms face-down bump ignored */
	mtk_pro7_flip_fsm_init(&flip, true);
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t), 0);
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t + 200000000ULL), 0);
	CHECK_EQ(hw.rear_power_calls, 0U);
	/* Back face-up cancels debounce */
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, false, false, t + 250000000ULL), 0);
	CHECK(!flip.pending_face_down);

	/* Sustained >= 300 ms face-down -> Front OFF FIRST, then Rear ON! */
	hw.evt_count = 0U;
	t += 1000000000ULL;
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t), 0);
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t + 350000000ULL), 1);
	CHECK_EQ(flip.state, MTK_PRO7_FLIP_REAR_ACTIVE);
	CHECK(flip.rear_is_on);
	CHECK_EQ(pm.state, MTK_PRO7_PM_ASLEEP);
	CHECK(hw.last_rear_on);
	CHECK_EQ(flip.handoff_to_rear_count, 1ULL);

	/* Strict mutual-exclusion order check: DCS 0x10 SLPIN occurred BEFORE EVT_REAR_POWER(1) */
	{
		int idx_slpin = -1, idx_rear_on = -1;
		uint32_t i;
		for (i = 0U; i < hw.evt_count; i++) {
			if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_SLPIN) {
				idx_slpin = (int)i;
			} else if (hw.evts[i].kind == EVT_REAR_POWER && hw.evts[i].arg0 == 1ULL) {
				idx_rear_on = (int)i;
			}
		}
		CHECK(idx_slpin >= 0);
		CHECK(idx_rear_on > idx_slpin);
	}

	/* Pocket/proximity active while rear is ON -> turns Rear OFF immediately */
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, true, t + 500000000ULL), 3);
	CHECK(!flip.rear_is_on);
	CHECK(!hw.last_rear_on);
	CHECK_EQ(flip.state, MTK_PRO7_FLIP_BOTH_OFF);
	CHECK_EQ(flip.pocket_blocks, 1ULL);

	/* Out of pocket, sustained face-down wakes rear again */
	t += 1000000000ULL;
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t), 0);
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, true, false, t + 350000000ULL), 1);
	CHECK_EQ(flip.state, MTK_PRO7_FLIP_REAR_ACTIVE);

	/* Flip face-up -> Rear OFF FIRST, then Front ON! */
	hw.evt_count = 0U;
	t += 1000000000ULL;
	CHECK_EQ(mtk_pro7_flip_fsm_step(&flip, &pm, &pacer, &swapper, &ops, false, false, t), 2);
	CHECK_EQ(flip.state, MTK_PRO7_FLIP_FRONT_ACTIVE);
	CHECK(!flip.rear_is_on);
	CHECK(!hw.last_rear_on);
	CHECK_EQ(pm.state, MTK_PRO7_PM_AWAKE);
	CHECK_EQ(flip.handoff_to_front_count, 1ULL);

	{
		int idx_rear_off = -1, idx_slpout = -1, idx_disp_on = -1;
		uint32_t i;
		for (i = 0U; i < hw.evt_count; i++) {
			if (hw.evts[i].kind == EVT_REAR_POWER && hw.evts[i].arg0 == 0ULL) {
				idx_rear_off = (int)i;
			} else if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_SLPOUT) {
				idx_slpout = (int)i;
			} else if (hw.evts[i].kind == EVT_DCS_SEND && hw.evts[i].arg0 == MTK_PRO7_DCS_DISP_ON) {
				idx_disp_on = (int)i;
			}
		}
		CHECK(idx_rear_off >= 0);
		CHECK(idx_slpout > idx_rear_off);
		CHECK(idx_disp_on > idx_slpout);
	}
}

int
main(void)
{
	test_vsync_pacer_and_jitter();
	test_swapper_and_present_queue();
	test_amoled_brightness_and_hbm();
	test_dcs_sleep_wake_and_zero_write_safety();
	test_touch_boost_coalescing();
	test_flip_wake_handoff_fsm();

	printf("P7W3-08 Display VSYNC/PM Test Suite: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

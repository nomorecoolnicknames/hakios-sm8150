/*
 * test_p7_06_spi_mback.c -- Comprehensive host C11 ASan+UBSan verification suite for
 *   Task P7-06: Meizu PRO 7 (MT6757CD) SPI0 PIO Master + Goodix Probe + mBack Gesture Engine.
 *
 * Build & run (GCC + Clang):
 *   gcc   -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined test_p7_06_spi_mback.c -o test_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined test_p7_06_spi_mback.c -o test_clang
 *   setarch $(uname -m) -R ./test_gcc
 *   setarch $(uname -m) -R ./test_clang
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_spi_mback_logic.h"

static uint32_t g_tests_run = 0u;
static uint32_t g_tests_passed = 0u;
static uint32_t g_assertions = 0u;

#define EXPECT(cond) do { \
	g_assertions++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

#define RUN_TEST(fn) do { \
	g_tests_run++; \
	fn(); \
	g_tests_passed++; \
	printf("[PASS] %s\n", #fn); \
} while (0)

/* ============================================================================
 * Simulated MT6757 SPI0 Hardware Controller + Slave Responder
 * ============================================================================ */

enum sim_slave_mode {
	SIM_SLAVE_XOR_ECHO = 0,   /* rx[i] = tx[i] ^ 0x5A */
	SIM_SLAVE_GOODIX_OK,      /* Responds to 0xF0 addr / 0xF1 read for 0x0000 & 0x4220 */
	SIM_SLAVE_ALL_ZERO,       /* Floating-low dead bus */
	SIM_SLAVE_ALL_FF          /* Pull-up-only dead bus */
};

typedef struct sim_mtk_spi0 {
	uint32_t regs[16];           /* 0x00..0x3c */
	uint32_t mmio_writes;
	uint32_t mmio_reads;
	uint32_t dma_bit_violations;
	uint32_t cs_assert_count;
	uint32_t cs_deassert_count;
	bool     cs_asserted;
	bool     paused;
	bool     inject_timeout;
	uint32_t status_poll_delay;  /* Number of STATUS0 reads before ready */
	uint32_t polls_remaining;
	uint32_t pending_status0;

	/* 32-byte TX / RX FIFOs (8 x 32-bit words) */
	uint32_t tx_fifo[MTK_SPI_FIFO_WORDS];
	uint32_t tx_wptr;
	uint32_t rx_fifo[MTK_SPI_FIFO_WORDS];
	uint32_t rx_rptr;
	uint32_t rx_wcount;

	/* Full-frame CS-bounded transaction capture */
	uint8_t  last_frame_tx[MTK_SPI_MAX_XFER_BYTES];
	size_t   last_frame_len;
	uint8_t  cur_frame_tx[MTK_SPI_MAX_XFER_BYTES];
	size_t   cur_frame_len;

	/* Goodix virtual register state */
	enum sim_slave_mode slave_mode;
	uint16_t gf_latched_addr;
	uint8_t  gf_vendor_id;
	uint8_t  gf_chip_ver[4];
	uint8_t  gf_scratch[64];
} sim_mtk_spi0_t;

static void
sim_spi0_init(sim_mtk_spi0_t *s, enum sim_slave_mode mode)
{
	memset(s, 0, sizeof(*s));
	s->regs[MTK_SPI_STATUS1_REG >> 2] = MTK_SPI_STATUS1_IDLE;
	s->slave_mode = mode;
	s->gf_vendor_id = 0x0au; /* Stock PRO 7 Goodix vendorID */
	s->gf_chip_ver[0] = 0x00u;
	s->gf_chip_ver[1] = 0x52u;
	s->gf_chip_ver[2] = 0x16u;
	s->gf_chip_ver[3] = 0x01u;
}

static uint8_t
sim_slave_xfer_byte(sim_mtk_spi0_t *s, uint8_t tx_b, size_t frame_pos)
{
	switch (s->slave_mode) {
	case SIM_SLAVE_XOR_ECHO:
		return (uint8_t)(tx_b ^ 0x5Au);

	case SIM_SLAVE_ALL_ZERO:
		return 0x00u;

	case SIM_SLAVE_ALL_FF:
		return 0xffu;

	case SIM_SLAVE_GOODIX_OK:
		if (frame_pos == 0u) {
			return 0x00u; /* Command echo/dummy byte */
		}
		if (s->cur_frame_tx[0] == GF_PRO7_SPI_CMD_READ_DATA) {
			size_t reg_ofs = frame_pos - 1u;
			if (s->gf_latched_addr == GF_PRO7_REG_VENDOR_ID && reg_ofs == 0u) {
				return s->gf_vendor_id;
			}
			if (s->gf_latched_addr == GF_PRO7_REG_CHIP_VERSION_9P && reg_ofs < 4u) {
				return s->gf_chip_ver[reg_ofs];
			}
			if (s->gf_latched_addr == 0x8000u && reg_ofs < sizeof(s->gf_scratch)) {
				return s->gf_scratch[reg_ofs];
			}
			return 0xA5u;
		}
		return 0x00u;
	}
	return 0x00u;
}

static void
sim_spi0_execute_chunk(sim_mtk_spi0_t *s, uint32_t cmd)
{
	uint32_t cfg1 = s->regs[MTK_SPI_CFG1_REG >> 2];
	uint32_t pkt_len = ((cfg1 & MTK_SPI_CFG1_PKT_LEN_MASK) >> MTK_SPI_CFG1_PKT_LEN_SHIFT) + 1u;
	uint32_t words = (pkt_len + 3u) / 4u;
	bool pause_en = (cmd & MTK_SPI_CMD_PAUSE_EN) != 0u;

	EXPECT(pkt_len >= 1u && pkt_len <= MTK_SPI_FIFO_BYTES);
	EXPECT(s->tx_wptr == words);

	if (!s->cs_asserted) {
		s->cs_asserted = true;
		s->cs_assert_count++;
		s->cur_frame_len = 0u;
	}

	s->rx_rptr = 0u;
	s->rx_wcount = words;
	for (uint32_t w = 0u; w < words; w++) {
		uint32_t txw = s->tx_fifo[w];
		uint32_t rxw = 0u;
		for (uint32_t b = 0u; b < 4u; b++) {
			uint32_t idx = w * 4u + b;
			if (idx < pkt_len) {
				uint8_t tb = (uint8_t)((txw >> (8u * b)) & 0xffu);
				size_t fpos = s->cur_frame_len;
				if (fpos < sizeof(s->cur_frame_tx)) {
					s->cur_frame_tx[fpos] = tb;
				}
				s->cur_frame_len++;
				uint8_t rb = sim_slave_xfer_byte(s, tb, fpos);
				rxw |= ((uint32_t)rb << (8u * b));
			}
		}
		s->rx_fifo[w] = rxw;
	}
	s->tx_wptr = 0u;

	if (s->inject_timeout) {
		s->pending_status0 = 0u;
		s->polls_remaining = 0u;
		s->regs[MTK_SPI_STATUS1_REG >> 2] = 0u; /* busy */
		return;
	}

	if (pause_en) {
		s->paused = true;
		s->pending_status0 = MTK_SPI_STATUS0_PAUSE;
		s->regs[MTK_SPI_STATUS1_REG >> 2] = 0u;
	} else {
		/* Frame completes and CS deasserts */
		if (s->slave_mode == SIM_SLAVE_GOODIX_OK &&
		    s->cur_frame_len >= 3u &&
		    s->cur_frame_tx[0] == GF_PRO7_SPI_CMD_WRITE_ADDR) {
			s->gf_latched_addr = (uint16_t)(((uint16_t)s->cur_frame_tx[1] << 8) |
			    (uint16_t)s->cur_frame_tx[2]);
			if (s->cur_frame_len > 3u && s->gf_latched_addr == 0x8000u) {
				size_t wlen = s->cur_frame_len - 3u;
				if (wlen > sizeof(s->gf_scratch)) {
					wlen = sizeof(s->gf_scratch);
				}
				memcpy(s->gf_scratch, &s->cur_frame_tx[3], wlen);
			}
		}
		memcpy(s->last_frame_tx, s->cur_frame_tx, s->cur_frame_len);
		s->last_frame_len = s->cur_frame_len;
		s->cs_asserted = false;
		s->cs_deassert_count++;
		s->paused = false;
		s->pending_status0 = MTK_SPI_STATUS0_FINISH;
		s->regs[MTK_SPI_STATUS1_REG >> 2] = MTK_SPI_STATUS1_IDLE;
	}
	s->polls_remaining = s->status_poll_delay;
}

static uint32_t
sim_spi0_rd32(void *opaque, uint32_t offset)
{
	sim_mtk_spi0_t *s = (sim_mtk_spi0_t *)opaque;
	s->mmio_reads++;

	if (offset == MTK_SPI_STATUS0_REG) {
		if (s->inject_timeout) {
			return 0u;
		}
		if (s->polls_remaining > 0u) {
			s->polls_remaining--;
			return 0u;
		}
		/* Clear-on-read hardware semantics (spi.c:1222-1223) */
		uint32_t st = s->pending_status0;
		s->pending_status0 = 0u;
		return st;
	}
	if (offset == MTK_SPI_RX_DATA_REG) {
		EXPECT(s->rx_rptr < s->rx_wcount);
		return s->rx_fifo[s->rx_rptr++];
	}
	return s->regs[offset >> 2];
}

static void
sim_spi0_wr32(void *opaque, uint32_t offset, uint32_t val)
{
	sim_mtk_spi0_t *s = (sim_mtk_spi0_t *)opaque;
	s->mmio_writes++;

	if (offset == MTK_SPI_TX_DATA_REG) {
		EXPECT(s->tx_wptr < MTK_SPI_FIFO_WORDS);
		s->tx_fifo[s->tx_wptr++] = val;
		return;
	}

	s->regs[offset >> 2] = val;

	if (offset == MTK_SPI_CMD_REG) {
		if ((val & (MTK_SPI_CMD_TX_DMA | MTK_SPI_CMD_RX_DMA)) != 0u) {
			s->dma_bit_violations++;
		}
		if ((val & MTK_SPI_CMD_RST) != 0u) {
			s->tx_wptr = 0u;
			s->rx_rptr = 0u;
			s->rx_wcount = 0u;
			s->paused = false;
			if (s->cs_asserted) {
				s->cs_asserted = false;
				s->cs_deassert_count++;
			}
			s->pending_status0 = 0u;
			s->regs[MTK_SPI_STATUS1_REG >> 2] = MTK_SPI_STATUS1_IDLE;
			return;
		}
		if ((val & MTK_SPI_CMD_ACT) != 0u) {
			EXPECT(!s->paused);
			sim_spi0_execute_chunk(s, val);
		} else if ((val & MTK_SPI_CMD_RESUME) != 0u) {
			EXPECT(s->paused);
			sim_spi0_execute_chunk(s, val);
		}
	}
}

/* ============================================================================
 * Test Cases
 * ============================================================================ */

static void
test_boot_arg_zero_write_gate(void)
{
	sim_mtk_spi0_t sim;
	mtk_pro7_spi_ctx_t ctx;
	mtk_pro7_spi_timing_t timing;
	gf_pro7_probe_info_t probe;
	meizu_pro7_boot_cfg_t bcfg;
	uint8_t tx[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	uint8_t rx[8] = { 0 };

	meizu_pro7_boot_cfg_init(&bcfg);
	EXPECT(!bcfg.spi_enabled);
	EXPECT(!bcfg.mback_cap_enabled);
	EXPECT(!bcfg.mback_phys_enabled);
	EXPECT(!bcfg.mback_tap_as_home);
	EXPECT(!bcfg.mback_long_as_lock);

	sim_spi0_init(&sim, SIM_SLAVE_GOODIX_OK);
	mtk_pro7_spi_init(&ctx, bcfg.spi_enabled, sim_spi0_rd32, sim_spi0_wr32, &sim);
	mtk_pro7_spi_default_goodix_timing(&timing);

	EXPECT(mtk_pro7_spi_reset(&ctx) == MTK_SPI_ERR_DISABLED);
	EXPECT(mtk_pro7_spi_configure(&ctx, &timing) == MTK_SPI_ERR_DISABLED);
	EXPECT(mtk_pro7_spi_xfer(&ctx, tx, rx, sizeof(tx), 100u) == MTK_SPI_ERR_DISABLED);
	EXPECT(gf_pro7_spi_read_reg(&ctx, GF_PRO7_REG_VENDOR_ID, rx, 1u) == MTK_SPI_ERR_DISABLED);
	EXPECT(gf_pro7_spi_write_reg(&ctx, 0x8000u, tx, 4u) == MTK_SPI_ERR_DISABLED);
	EXPECT(gf_pro7_probe_sensor(&ctx, &probe) == MTK_SPI_ERR_DISABLED);

	/* Strictly ZERO MMIO reads or writes when meizu_spi=0! */
	EXPECT(sim.mmio_writes == 0u);
	EXPECT(sim.mmio_reads == 0u);
	EXPECT(ctx.stats.blocked_disabled == 6u);
}

static void
test_spi0_register_programming_and_validation(void)
{
	sim_mtk_spi0_t sim;
	mtk_pro7_spi_ctx_t ctx;
	mtk_pro7_spi_timing_t t;

	sim_spi0_init(&sim, SIM_SLAVE_XOR_ECHO);
	mtk_pro7_spi_init(&ctx, true, sim_spi0_rd32, sim_spi0_wr32, &sim);
	mtk_pro7_spi_default_goodix_timing(&t);

	/* Reject invalid timing (0 ticks or out-of-range fields) */
	t.high_time = 0u;
	EXPECT(mtk_pro7_spi_configure(&ctx, &t) == MTK_SPI_ERR_INVAL);
	mtk_pro7_spi_default_goodix_timing(&t);
	t.tckdly = 8u;
	EXPECT(mtk_pro7_spi_configure(&ctx, &t) == MTK_SPI_ERR_INVAL);

	/* Program Goodix Mode 0 (CPOL=0, CPHA=0, MSB first, LE, 50/50 ticks) */
	mtk_pro7_spi_default_goodix_timing(&t);
	t.tckdly = 2u;
	EXPECT(mtk_pro7_spi_configure(&ctx, &t) == MTK_SPI_OK);

	/* Verify exact MT6757 enhance_timing register layout */
	EXPECT(sim.regs[MTK_SPI_CFG0_REG >> 2] == ((9u << 16) | 9u));      /* setup=10-1, hold=10-1 */
	EXPECT(sim.regs[MTK_SPI_CFG2_REG >> 2] == ((49u << 16) | 49u));    /* low=50-1, high=50-1 */
	EXPECT(sim.regs[MTK_SPI_CFG1_REG >> 2] == ((2u << 29) | 9u));      /* tckdly=2, cs_idle=10-1 */
	EXPECT(sim.regs[MTK_SPI_PAD_SEL_REG >> 2] == 0u);                  /* SPI0 pad_macro=0 */
	EXPECT(sim.regs[MTK_SPI_CMD_REG >> 2] == (MTK_SPI_CMD_TXMSBF | MTK_SPI_CMD_RXMSBF));
	EXPECT(sim.dma_bit_violations == 0u);

	/* Verify Mode 3 (CPOL=1, CPHA=1) + big-endian bits */
	t.cpol = true;
	t.cpha = true;
	t.tx_big_endian = true;
	t.rx_big_endian = true;
	EXPECT(mtk_pro7_spi_configure(&ctx, &t) == MTK_SPI_OK);
	EXPECT((sim.regs[MTK_SPI_CMD_REG >> 2] & MTK_SPI_CMD_CPOL) != 0u);
	EXPECT((sim.regs[MTK_SPI_CMD_REG >> 2] & MTK_SPI_CMD_CPHA) != 0u);
	EXPECT((sim.regs[MTK_SPI_CMD_REG >> 2] & MTK_SPI_CMD_TX_ENDIAN) != 0u);
	EXPECT((sim.regs[MTK_SPI_CMD_REG >> 2] & MTK_SPI_CMD_RX_ENDIAN) != 0u);
	EXPECT(sim.dma_bit_violations == 0u);
}

static void
test_spi0_pio_1b_to_128b_multichunk(void)
{
	static const size_t test_lens[] = {
		1u, 2u, 3u, 4u, 5u, 7u, 15u, 16u, 17u, 31u, 32u,
		33u, 36u, 63u, 64u, 65u, 96u, 97u, 127u, 128u
	};
	sim_mtk_spi0_t sim;
	mtk_pro7_spi_ctx_t ctx;
	mtk_pro7_spi_timing_t t;
	uint8_t tx[128];
	uint8_t rx[128];

	sim_spi0_init(&sim, SIM_SLAVE_XOR_ECHO);
	sim.status_poll_delay = 3u; /* Exercise bounded polling loop */
	mtk_pro7_spi_init(&ctx, true, sim_spi0_rd32, sim_spi0_wr32, &sim);
	mtk_pro7_spi_default_goodix_timing(&t);
	EXPECT(mtk_pro7_spi_configure(&ctx, &t) == MTK_SPI_OK);

	for (size_t k = 0u; k < sizeof(test_lens) / sizeof(test_lens[0]); k++) {
		size_t len = test_lens[k];
		uint32_t cs_before = sim.cs_assert_count;

		for (size_t i = 0u; i < len; i++) {
			tx[i] = (uint8_t)((i * 13u + k * 7u + 3u) & 0xffu);
			rx[i] = 0xEEu;
		}
		EXPECT(mtk_pro7_spi_xfer(&ctx, tx, rx, len, 1000u) == MTK_SPI_OK);

		/* Single CS assertion held across ALL 32-byte FIFO chunks! */
		EXPECT(sim.cs_assert_count == cs_before + 1u);
		EXPECT(sim.cs_deassert_count == sim.cs_assert_count);
		EXPECT(!sim.cs_asserted);
		EXPECT(!sim.paused);
		EXPECT(sim.last_frame_len == len);
		for (size_t i = 0u; i < len; i++) {
			EXPECT(sim.last_frame_tx[i] == tx[i]);
			EXPECT(rx[i] == (uint8_t)(tx[i] ^ 0x5Au));
		}
	}

	/* Also verify NULL tx / NULL rx and invalid length bounds */
	EXPECT(mtk_pro7_spi_xfer(&ctx, NULL, rx, 16u, 100u) == MTK_SPI_OK);
	for (size_t i = 0u; i < 16u; i++) {
		EXPECT(rx[i] == 0x5Au);
	}
	EXPECT(mtk_pro7_spi_xfer(&ctx, tx, NULL, 33u, 100u) == MTK_SPI_OK);
	EXPECT(mtk_pro7_spi_xfer(&ctx, tx, rx, 0u, 100u) == MTK_SPI_ERR_INVAL);
	EXPECT(mtk_pro7_spi_xfer(&ctx, tx, rx, MTK_SPI_MAX_XFER_BYTES + 1u, 100u) == MTK_SPI_ERR_INVAL);
	EXPECT(sim.dma_bit_violations == 0u);
}

static void
test_spi0_timeout_recovery(void)
{
	sim_mtk_spi0_t sim;
	mtk_pro7_spi_ctx_t ctx;
	mtk_pro7_spi_timing_t t;
	uint8_t tx[64];
	uint8_t rx[64];

	for (size_t i = 0u; i < sizeof(tx); i++) {
		tx[i] = (uint8_t)(0x10u + i);
	}

	sim_spi0_init(&sim, SIM_SLAVE_XOR_ECHO);
	mtk_pro7_spi_init(&ctx, true, sim_spi0_rd32, sim_spi0_wr32, &sim);
	mtk_pro7_spi_default_goodix_timing(&t);
	EXPECT(mtk_pro7_spi_configure(&ctx, &t) == MTK_SPI_OK);

	/* Stall controller mid multi-chunk transfer */
	sim.inject_timeout = true;
	uint64_t resets_before = ctx.stats.resets;
	EXPECT(mtk_pro7_spi_xfer(&ctx, tx, rx, 64u, 25u) == MTK_SPI_ERR_TIMEOUT);
	EXPECT(ctx.stats.xfer_timeouts == 1u);
	EXPECT(ctx.stats.resets > resets_before);
	EXPECT(!sim.cs_asserted);
	EXPECT(!sim.paused);

	/* Clear stall and confirm controller recovers cleanly for next transfer */
	sim.inject_timeout = false;
	memset(rx, 0, sizeof(rx));
	EXPECT(mtk_pro7_spi_xfer(&ctx, tx, rx, 64u, 500u) == MTK_SPI_OK);
	for (size_t i = 0u; i < sizeof(tx); i++) {
		EXPECT(rx[i] == (uint8_t)(tx[i] ^ 0x5Au));
	}
}

static void
test_goodix_spi_probe_and_bus_garbage_rejection(void)
{
	sim_mtk_spi0_t sim;
	mtk_pro7_spi_ctx_t ctx;
	gf_pro7_probe_info_t info;
	uint8_t wbuf[8] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x11, 0x22, 0x33, 0x44 };
	uint8_t rbuf[8] = { 0 };

	/* 1. Valid Goodix GF5216 probe (vendorID 0x0a, chipVer 00:52:16:01) */
	sim_spi0_init(&sim, SIM_SLAVE_GOODIX_OK);
	mtk_pro7_spi_init(&ctx, true, sim_spi0_rd32, sim_spi0_wr32, &sim);
	EXPECT(gf_pro7_probe_sensor(&ctx, &info) == MTK_SPI_OK);
	EXPECT(info.vendor_valid && info.vendor_id == 0x0au);
	EXPECT(info.chip_ver_valid);
	EXPECT(info.chip_ver[1] == 0x52u && info.chip_ver[2] == 0x16u);

	/* Also test Goodix register write + readback round-trip */
	EXPECT(gf_pro7_spi_write_reg(&ctx, 0x8000u, wbuf, sizeof(wbuf)) == MTK_SPI_OK);
	EXPECT(gf_pro7_spi_read_reg(&ctx, 0x8000u, rbuf, sizeof(rbuf)) == MTK_SPI_OK);
	EXPECT(memcmp(wbuf, rbuf, sizeof(wbuf)) == 0);

	/* 2. All-0x00 dead bus -> MTK_SPI_ERR_BUS_GARBAGE */
	sim_spi0_init(&sim, SIM_SLAVE_ALL_ZERO);
	mtk_pro7_spi_init(&ctx, true, sim_spi0_rd32, sim_spi0_wr32, &sim);
	EXPECT(gf_pro7_probe_sensor(&ctx, &info) == MTK_SPI_ERR_BUS_GARBAGE);
	EXPECT(!info.vendor_valid && !info.chip_ver_valid);

	/* 3. All-0xFF floating MISO -> MTK_SPI_ERR_BUS_GARBAGE */
	sim_spi0_init(&sim, SIM_SLAVE_ALL_FF);
	mtk_pro7_spi_init(&ctx, true, sim_spi0_rd32, sim_spi0_wr32, &sim);
	EXPECT(gf_pro7_probe_sensor(&ctx, &info) == MTK_SPI_ERR_BUS_GARBAGE);
	EXPECT(!info.vendor_valid && !info.chip_ver_valid);
}

/* Helper to feed `n` ticks spaced by `step_ms` and return any non-NONE event */
static meizu_mback_event_t
run_ticks(meizu_mback_fsm_t *fsm, uint64_t *t_ms, uint32_t n, uint32_t step_ms,
    int phys, int cap, uint32_t *evt_count)
{
	meizu_mback_event_t last = MEIZU_MBACK_EVT_NONE;

	for (uint32_t i = 0u; i < n; i++) {
		*t_ms += step_ms;
		meizu_mback_event_t e = meizu_mback_fsm_tick(fsm, *t_ms, phys, cap);
		if (e != MEIZU_MBACK_EVT_NONE) {
			last = e;
			if (evt_count != NULL) {
				(*evt_count)++;
			}
		}
	}
	return last;
}

static void
test_mback_all_five_gestures(void)
{
	meizu_mback_policy_t pol;
	meizu_mback_fsm_t fsm;
	uint64_t t = 0u;
	uint32_t cnt = 0u;
	meizu_mback_event_t evt;

	meizu_mback_policy_default(&pol);
	pol.cap_enabled = true;
	pol.phys_enabled = true;
	meizu_mback_fsm_init(&fsm, &pol);

	/* Boot settle: 5 idle ticks (arms both WAIT_LIFT and phys_seen_released) */
	EXPECT(run_ticks(&fsm, &t, 5u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(fsm.cap_state == MBACK_CAP_ARMED);
	EXPECT(fsm.phys_seen_released);

	/* 1. Light capacitive tap -> MEIZU_MBACK_EVT_BACK_SWIPE */
	cnt = 0u;
	EXPECT(run_ticks(&fsm, &t, 6u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	evt = run_ticks(&fsm, &t, 35u, 10u, 0, 0, &cnt);
	EXPECT(evt == MEIZU_MBACK_EVT_BACK_SWIPE && cnt == 1u);

	/* 1b. Configurable tap_as_home=1 -> MEIZU_MBACK_EVT_HOME_CLICK */
	fsm.policy.tap_as_home = true;
	cnt = 0u;
	EXPECT(run_ticks(&fsm, &t, 5u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	evt = run_ticks(&fsm, &t, 35u, 10u, 0, 0, &cnt);
	EXPECT(evt == MEIZU_MBACK_EVT_HOME_CLICK && cnt == 1u);
	fsm.policy.tap_as_home = false;

	/* 2. Double light capacitive tap -> MEIZU_MBACK_EVT_REACHABILITY */
	cnt = 0u;
	EXPECT(run_ticks(&fsm, &t, 5u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 8u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 5u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	evt = run_ticks(&fsm, &t, 6u, 10u, 0, 0, &cnt);
	EXPECT(evt == MEIZU_MBACK_EVT_REACHABILITY && cnt == 1u);
	/* Ensure no lingering single tap fires after double-tap */
	EXPECT(run_ticks(&fsm, &t, 40u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE && cnt == 1u);

	/* 3. Single physical click (with realistic preceding capacitive touch!) -> HOME_CLICK ONLY */
	cnt = 0u;
	EXPECT(run_ticks(&fsm, &t, 3u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE); /* finger lands */
	EXPECT(run_ticks(&fsm, &t, 8u, 10u, 1, 1, &cnt) == MEIZU_MBACK_EVT_NONE); /* dome clicks */
	EXPECT(run_ticks(&fsm, &t, 3u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE); /* dome releases */
	evt = run_ticks(&fsm, &t, 40u, 10u, 0, 0, &cnt);                          /* finger lifts */
	EXPECT(evt == MEIZU_MBACK_EVT_HOME_CLICK && cnt == 1u);
	EXPECT(fsm.stats.cap_suppressed_by_phys >= 1u);

	/* 4. Double physical click (with capacitive touch) -> APP_SWITCHER ONLY */
	cnt = 0u;
	EXPECT(run_ticks(&fsm, &t, 2u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 6u, 10u, 1, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 6u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 6u, 10u, 1, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	evt = run_ticks(&fsm, &t, 5u, 10u, 0, 0, &cnt);
	EXPECT(evt == MEIZU_MBACK_EVT_APP_SWITCHER && cnt == 1u);
	EXPECT(run_ticks(&fsm, &t, 40u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE && cnt == 1u);

	/* 5a. Long physical press (>= 600 ms) -> LONG_PRESS_SIRI (fires while held; 0 short click on up) */
	cnt = 0u;
	evt = run_ticks(&fsm, &t, 65u, 10u, 1, 1, &cnt);
	EXPECT(evt == MEIZU_MBACK_EVT_LONG_PRESS_SIRI && cnt == 1u);
	EXPECT(run_ticks(&fsm, &t, 40u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE && cnt == 1u);

	/* 5b. Long physical press with long_as_lock=1 -> LONG_PRESS_LOCK */
	fsm.policy.long_as_lock = true;
	cnt = 0u;
	evt = run_ticks(&fsm, &t, 65u, 10u, 1, 1, &cnt);
	EXPECT(evt == MEIZU_MBACK_EVT_LONG_PRESS_LOCK && cnt == 1u);
	EXPECT(run_ticks(&fsm, &t, 40u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE && cnt == 1u);

	/* Also verify direct Goodix HAL tap injection */
	cnt = 0u;
	EXPECT(meizu_mback_fsm_inject_gf_tap(&fsm, t, MEIZU_GF_KEY_ID_BACK) == MEIZU_MBACK_EVT_NONE);
	evt = run_ticks(&fsm, &t, 35u, 10u, 0, 0, &cnt);
	EXPECT(evt == MEIZU_MBACK_EVT_BACK_SWIPE && cnt == 1u);
}

static void
test_mback_wait_lift_anti_phantom_air_and_gate(void)
{
	meizu_mback_policy_t pol;
	meizu_mback_fsm_t fsm;
	uint64_t t = 0u;
	uint32_t cnt = 0u;

	/* A. Boot-arg meizu_mback_cap=0 strictly blocks capacitive taps while phys HOMEKEY works */
	meizu_mback_policy_default(&pol);
	pol.cap_enabled = false;
	pol.phys_enabled = true;
	meizu_mback_fsm_init(&fsm, &pol);

	EXPECT(run_ticks(&fsm, &t, 5u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 6u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 40u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(meizu_mback_fsm_inject_gf_tap(&fsm, t, MEIZU_GF_KEY_ID_BACK) == MEIZU_MBACK_EVT_NONE);
	EXPECT(cnt == 0u);
	/* Physical click still works with cap=0 */
	EXPECT(run_ticks(&fsm, &t, 6u, 10u, 1, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 40u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_HOME_CLICK);
	EXPECT(cnt == 1u);

	/* B. Boot with stuck-HIGH IRQ & stuck-HIGH physical key -> ZERO phantom triggers */
	meizu_mback_policy_default(&pol);
	pol.cap_enabled = true;
	pol.phys_enabled = true;
	meizu_mback_fsm_init(&fsm, &pol);
	t = 0u;
	cnt = 0u;
	EXPECT(run_ticks(&fsm, &t, 50u, 10u, 1, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(cnt == 0u);
	EXPECT(fsm.cap_state == MBACK_CAP_STUCK_HIGH);
	EXPECT(fsm.stats.cap_stuck_faults == 1u);
	EXPECT(!fsm.phys_seen_released);

	/* Release both -> clean recovery to ARMED, still ZERO phantom triggers! */
	EXPECT(run_ticks(&fsm, &t, 50u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(cnt == 0u);
	EXPECT(fsm.cap_state == MBACK_CAP_ARMED);
	EXPECT(fsm.phys_seen_released);

	/* C. Single-sample EMI/air glitches (0->1->0) repeated 200 times -> ZERO triggers */
	for (uint32_t i = 0u; i < 200u; i++) {
		EXPECT(run_ticks(&fsm, &t, 1u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
		EXPECT(run_ticks(&fsm, &t, 3u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	}
	EXPECT(cnt == 0u);
	EXPECT(fsm.stats.cap_glitch_rejects == 200u);

	/* D. Pocket continuous hold (> 4000 ms) -> STUCK_HIGH fault, ZERO triggers on lift! */
	EXPECT(run_ticks(&fsm, &t, 420u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(fsm.cap_state == MBACK_CAP_STUCK_HIGH);
	EXPECT(run_ticks(&fsm, &t, 50u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(cnt == 0u);
	EXPECT(fsm.cap_state == MBACK_CAP_ARMED);

	/* E. 10,000 idle air ticks -> ZERO false triggers */
	EXPECT(run_ticks(&fsm, &t, 10000u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(cnt == 0u);

	/* F. Genuine light tap still works cleanly after all fault recoveries */
	EXPECT(run_ticks(&fsm, &t, 5u, 10u, 0, 1, &cnt) == MEIZU_MBACK_EVT_NONE);
	EXPECT(run_ticks(&fsm, &t, 35u, 10u, 0, 0, &cnt) == MEIZU_MBACK_EVT_BACK_SWIPE);
	EXPECT(cnt == 1u);
}

int
main(void)
{
	RUN_TEST(test_boot_arg_zero_write_gate);
	RUN_TEST(test_spi0_register_programming_and_validation);
	RUN_TEST(test_spi0_pio_1b_to_128b_multichunk);
	RUN_TEST(test_spi0_timeout_recovery);
	RUN_TEST(test_goodix_spi_probe_and_bus_garbage_rejection);
	RUN_TEST(test_mback_all_five_gestures);
	RUN_TEST(test_mback_wait_lift_anti_phantom_air_and_gate);

	printf("\nP7-06 HOST SUITE PASSED: %u/%u tests (%u assertions)\n",
	    g_tests_passed, g_tests_run, g_assertions);
	return 0;
}

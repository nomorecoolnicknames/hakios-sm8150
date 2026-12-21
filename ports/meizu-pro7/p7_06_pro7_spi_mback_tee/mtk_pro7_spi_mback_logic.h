/*
 * mtk_pro7_spi_mback_logic.h -- Pure freestanding C11 logic for Meizu PRO 7 (MT6757CD)
 *   SPI0 Controller (0x1100A000) + Goodix mTouch (GF5216) Probe + mBack Gesture Engine.
 *
 * Verified hardware & register citations (read-only audit of real stock DTB & kernel):
 *   - Stock DTB: /home/vlad/brawl2/meizu-ios-research/pro7s-stock-boot-dtb.dts
 *       spi@1100a000 (L2786-2807), fingerprint@ (L4305-4320), pinctrl (L1372-1435),
 *       keypad@10010000 (L2128-2144), infracfg_ao@10001000 (L757-764).
 *   - Vendor kernel: /srv/forge/android/pro7s-kernel-lts44/
 *       drivers/spi/mediatek/mt6757/{mtk_spi_hal.h, mtk_spi.h, spi.c}
 *       drivers/input/fingerprint/goodix/{gf_spi_tee.h, gf_spi_tee.c}
 *       drivers/pinctrl/mediatek/{pinctrl-mt6757.c, pinctrl-mtk-mt6757.h}
 *       drivers/clk/mediatek/clk-mt6757.c
 *   - Upstream HakiOS reference:
 *       wt-upstream-main remotes/upstream/mtk:mtkloader/mtkspi.h
 *   - F45-01 anti-phantom-air WAIT_LIFT invariant:
 *       f45-work/f45_01_touchid_fix/vayu_fp_f45_logic.h
 *
 * Safety invariants:
 *   1. ZERO MMIO / GPIO writes unless explicitly enabled by boot-args
 *      (`meizu_spi=1` for SPI0, `meizu_mback_cap=1` for Goodix capacitive path).
 *   2. Polled PIO FIFO only (32-byte hardware FIFO, DMA bits strictly cleared).
 *   3. Multi-chunk (>32B) transfers hold CS via MT6757 PAUSE_EN + ACT/RESUME and
 *      recover cleanly via SPI_CMD_RST on any poll timeout.
 *   4. Capacitive mBack input enforces WAIT_LIFT + rising-edge debounce + stuck-HIGH
 *      fault suppression (0 phantom air/pocket triggers).
 *   5. Physical PMIC HOMEKEY click suppresses overlapping capacitive tap (anti-collision).
 *
 * Compiles cleanly in both XNU-8796 (`-DKERNEL -mcpu=cortex-a53`) and host C11
 * (`-std=c11 -Wall -Wextra -Wpedantic -Werror`).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _MTK_PRO7_SPI_MBACK_LOGIC_H_
#define _MTK_PRO7_SPI_MBACK_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define MTK_PRO7_INLINE static inline __attribute__((unused))
#else
#define MTK_PRO7_INLINE static inline
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Verified MT6757CD (Meizu PRO 7) MMIO Bases, Clocks, Pins & SPI0 Registers
 * ============================================================================ */

#define MTK_PRO7_TOPCKGEN_BASE          0x10000000ULL
#define MTK_PRO7_INFRACFG_AO_BASE       0x10001000ULL
#define MTK_PRO7_GPIO_BASE              0x10005000ULL
#define MTK_PRO7_SPI0_BASE              0x1100A000ULL
#define MTK_PRO7_SPI0_MMIO_SIZE         0x00001000ULL

/* GIC SPI numbers from pro7s-stock-boot-dtb.dts */
#define MTK_PRO7_SPI0_GIC_SPI           0x76u  /* 118 -> GIC INTID 150, level-low */
#define MTK_PRO7_SPI0_PAD_MACRO         0u     /* spi-padmacro = <0> */
#define MTK_PRO7_SPI0_SRC_CLK_HZ        109000000u /* DTB clock-frequency = 0x67f3540 */
#define MTK_PRO7_SPI0_CLK26M_HZ         26000000u  /* TOP_MUX_SPI parent 0 (clk26m) */
#define MTK_PRO7_GOODIX_MAX_HZ          8000000u   /* DTB spi-max-frequency = 0x7a1200 */

/* TOPCKGEN SPI mux (drivers/clk/mediatek/clk-mt6757.c:206-216, 366-371, 574-575) */
#define MTK_PRO7_CLK_CFG_UPDATE         0x0004u
#define MTK_PRO7_CLK_CFG_UPDATE_SPI_BIT (1u << 10)
#define MTK_PRO7_CLK_CFG_2              0x0060u
#define MTK_PRO7_CLK_CFG_2_SET          0x0064u
#define MTK_PRO7_CLK_CFG_2_CLR          0x0068u
#define MTK_PRO7_SPI_SEL_SHIFT          16u
#define MTK_PRO7_SPI_SEL_MASK           (0x3u << MTK_PRO7_SPI_SEL_SHIFT)
#define MTK_PRO7_SPI_SEL_PDN_BIT        (1u << 23)

/* INFRACFG_AO SPI0 clock gate (clk-mt6757.c:838-842, 909-910; clock ID 30 = 0x1e) */
#define MTK_PRO7_INFRA_SW_CG1_SET       0x0088u /* write 1 to gate (disable) */
#define MTK_PRO7_INFRA_SW_CG1_CLR       0x008cu /* write 1 to ungate (enable) */
#define MTK_PRO7_INFRA_SW_CG1_STA       0x0094u /* 0 = clock enabled, 1 = gated */
#define MTK_PRO7_INFRA_SPI0_CG_BIT      (1u << 1)

/* MT6757 GPIO controller offsets (pinctrl-mt6757.c:320-329) */
#define MTK_PRO7_GPIO_DIR_BASE          0x0000u
#define MTK_PRO7_GPIO_DOUT_BASE         0x0100u
#define MTK_PRO7_GPIO_DIN_BASE          0x0200u
#define MTK_PRO7_GPIO_MODE_BASE         0x0300u
#define MTK_PRO7_GPIO_REG_STRIDE        0x0010u
#define MTK_PRO7_GPIO_SET_OFS           0x0004u
#define MTK_PRO7_GPIO_CLR_OFS           0x0008u

/* Verified PRO 7 Goodix & SPI0 GPIO pins (pro7s-stock-boot-dtb.dts + pinctrl-mtk-mt6757.h) */
#define MTK_PRO7_FP_PIN_IRQ             10u    /* GPIO10 / EINT10, rising edge, mode 0 */
#define MTK_PRO7_FP_PIN_RESET           115u   /* GPIO115 (0x73), active-low, mode 0 */
#define MTK_PRO7_SPI0_PIN_MI            95u    /* GPIO95 (0x5f), mode 1 = SPI0_MI */
#define MTK_PRO7_SPI0_PIN_CS            96u    /* GPIO96 (0x60), mode 1 = SPI0_CSB */
#define MTK_PRO7_SPI0_PIN_MO            97u    /* GPIO97 (0x61), mode 1 = SPI0_MO */
#define MTK_PRO7_SPI0_PIN_CLK           98u    /* GPIO98 (0x62), mode 1 = SPI0_CLK */
#define MTK_PRO7_SPI0_PIN_FUNC          1u

/* Exact MT6757 SPI0 registers (drivers/spi/mediatek/mt6757/mtk_spi_hal.h:20-97) */
#define MTK_SPI_CFG0_REG                0x0000u /* CS_HOLD [15:0], CS_SETUP [31:16] */
#define MTK_SPI_CFG1_REG                0x0004u /* CS_IDLE [7:0], PKT_LOOP [15:8], PKT_LEN [25:16], TICK_DLY [31:29] */
#define MTK_SPI_TX_SRC_REG              0x0008u /* DMA only (unused in PIO) */
#define MTK_SPI_RX_DST_REG              0x000cu /* DMA only (unused in PIO) */
#define MTK_SPI_TX_DATA_REG             0x0010u /* 32-bit FIFO write port */
#define MTK_SPI_RX_DATA_REG             0x0014u /* 32-bit FIFO read port */
#define MTK_SPI_CMD_REG                 0x0018u /* Control & mode register */
#define MTK_SPI_STATUS0_REG             0x001cu /* FINISH [0], PAUSE [1] (clear-on-read) */
#define MTK_SPI_STATUS1_REG             0x0020u /* IDLE [0] (1 = idle, 0 = busy) */
#define MTK_SPI_PAD_SEL_REG             0x0024u /* Pad macro select (0 for SPI0) */
#define MTK_SPI_CFG2_REG                0x0028u /* enhance_timing: SCK_HIGH [15:0], SCK_LOW [31:16] */

/* SPI_CFG0 / SPI_CFG2 bitfields (mtk_spi_hal.h:37-45, spi.c:1300-1304, 1369-1373) */
#define MTK_SPI_CFG0_CS_HOLD_SHIFT      0u
#define MTK_SPI_CFG0_CS_HOLD_MASK       0x0000ffffu
#define MTK_SPI_CFG0_CS_SETUP_SHIFT     16u
#define MTK_SPI_CFG0_CS_SETUP_MASK      0xffff0000u

#define MTK_SPI_CFG2_SCK_HIGH_SHIFT     0u
#define MTK_SPI_CFG2_SCK_HIGH_MASK      0x0000ffffu
#define MTK_SPI_CFG2_SCK_LOW_SHIFT      16u
#define MTK_SPI_CFG2_SCK_LOW_MASK       0xffff0000u

/* SPI_CFG1 bitfields (mtk_spi_hal.h:47-55) */
#define MTK_SPI_CFG1_CS_IDLE_SHIFT      0u
#define MTK_SPI_CFG1_CS_IDLE_MASK       0x000000ffu
#define MTK_SPI_CFG1_PKT_LOOP_SHIFT     8u
#define MTK_SPI_CFG1_PKT_LOOP_MASK      0x0000ff00u
#define MTK_SPI_CFG1_PKT_LEN_SHIFT      16u
#define MTK_SPI_CFG1_PKT_LEN_MASK       0x03ff0000u
#define MTK_SPI_CFG1_TICK_DLY_SHIFT     29u
#define MTK_SPI_CFG1_TICK_DLY_MASK      0xe0000000u

/* SPI_CMD bitfields (mtk_spi_hal.h:57-91) */
#define MTK_SPI_CMD_ACT                 (1u << 0)
#define MTK_SPI_CMD_RESUME              (1u << 1)
#define MTK_SPI_CMD_RST                 (1u << 2)
#define MTK_SPI_CMD_PAUSE_EN            (1u << 4)
#define MTK_SPI_CMD_DEASSERT            (1u << 5)
#define MTK_SPI_CMD_SAMPLE_SEL          (1u << 6)
#define MTK_SPI_CMD_CS_POL              (1u << 7)
#define MTK_SPI_CMD_CPHA                (1u << 8)
#define MTK_SPI_CMD_CPOL                (1u << 9)
#define MTK_SPI_CMD_RX_DMA              (1u << 10)
#define MTK_SPI_CMD_TX_DMA              (1u << 11)
#define MTK_SPI_CMD_TXMSBF              (1u << 12)
#define MTK_SPI_CMD_RXMSBF              (1u << 13)
#define MTK_SPI_CMD_RX_ENDIAN           (1u << 14)
#define MTK_SPI_CMD_TX_ENDIAN           (1u << 15)
#define MTK_SPI_CMD_FINISH_IE           (1u << 16)
#define MTK_SPI_CMD_PAUSE_IE            (1u << 17)

/* SPI_STATUS0 & SPI_STATUS1 bitfields (spi.c:732, 1223-1243) */
#define MTK_SPI_STATUS0_FINISH          (1u << 0)
#define MTK_SPI_STATUS0_PAUSE           (1u << 1)
#define MTK_SPI_STATUS1_IDLE            (1u << 0)

#define MTK_SPI_FIFO_BYTES              32u
#define MTK_SPI_FIFO_WORDS              8u
#define MTK_SPI_MAX_XFER_BYTES          4096u
#define MTK_SPI_DEFAULT_POLL_LIMIT      200000u

/* Return codes (freestanding, no <errno.h> dependency) */
#define MTK_SPI_OK                      0
#define MTK_SPI_ERR_DISABLED            (-1)  /* Boot-arg gate is 0 (zero writes) */
#define MTK_SPI_ERR_INVAL               (-2)  /* Bad pointer, length, or timing */
#define MTK_SPI_ERR_TIMEOUT             (-3)  /* Bounded STATUS0 poll expired */
#define MTK_SPI_ERR_BUS_GARBAGE         (-4)  /* All-0x00 or all-0xFF dead MISO */

/* ============================================================================
 * 2. Boot-Arg Opt-In Gate Configuration (Default: Everything OFF / 0 Writes)
 * ============================================================================ */

typedef struct meizu_pro7_boot_cfg {
	bool spi_enabled;         /* boot-arg meizu_spi=0|1 (default 0) */
	bool mback_cap_enabled;   /* boot-arg meizu_mback_cap=0|1 (default 0) */
	bool mback_phys_enabled;  /* boot-arg meizu_mback_phys=0|1 (default 0) */
	bool mback_tap_as_home;   /* boot-arg meizu_mback_tap_home=0|1 (default 0 = Back) */
	bool mback_long_as_lock;  /* boot-arg meizu_mback_long_lock=0|1 (default 0 = Siri) */
} meizu_pro7_boot_cfg_t;

MTK_PRO7_INLINE void
meizu_pro7_boot_cfg_init(meizu_pro7_boot_cfg_t *cfg)
{
	if (cfg == NULL) {
		return;
	}
	cfg->spi_enabled = false;
	cfg->mback_cap_enabled = false;
	cfg->mback_phys_enabled = false;
	cfg->mback_tap_as_home = false;
	cfg->mback_long_as_lock = false;
}

/* ============================================================================
 * 3. MT6757 SPI0 Polled-PIO Full-Duplex Master
 * ============================================================================ */

typedef uint32_t (*mtk_spi_rd32_fn)(void *opaque, uint32_t offset);
typedef void     (*mtk_spi_wr32_fn)(void *opaque, uint32_t offset, uint32_t val);

typedef struct mtk_pro7_spi_timing {
	uint16_t setuptime;    /* CS setup ticks (>= 1, stored as N-1 in CFG0[31:16]) */
	uint16_t holdtime;     /* CS hold ticks  (>= 1, stored as N-1 in CFG0[15:0]) */
	uint16_t high_time;    /* SCK high ticks (>= 1, stored as N-1 in CFG2[15:0]) */
	uint16_t low_time;     /* SCK low ticks  (>= 1, stored as N-1 in CFG2[31:16]) */
	uint8_t  cs_idletime;  /* CS idle ticks  (>= 1, stored as N-1 in CFG1[7:0]) */
	uint8_t  tckdly;       /* Sample tick delay 0..7 (CFG1[31:29]) */
	uint8_t  pad_macro;    /* SPI_PAD_SEL_REG (0 for SPI0 on MT6757) */
	bool     cpol;         /* false = CPOL 0, true = CPOL 1 */
	bool     cpha;         /* false = CPHA 0, true = CPHA 1 */
	bool     tx_msbf;      /* true = MSB first (standard) */
	bool     rx_msbf;      /* true = MSB first (standard) */
	bool     tx_big_endian;/* false = little-endian word layout (ARM64 default) */
	bool     rx_big_endian;/* false = little-endian word layout (ARM64 default) */
	bool     cs_active_high;/* false = active low (standard) */
	bool     sample_negedge;/* false = posedge */
	bool     deassert_byte; /* false = keep CS asserted across packet */
} mtk_pro7_spi_timing_t;

typedef struct mtk_pro7_spi_stats {
	uint64_t xfer_ok;
	uint64_t xfer_bytes;
	uint64_t xfer_chunks;
	uint64_t xfer_timeouts;
	uint64_t resets;
	uint64_t blocked_disabled;
} mtk_pro7_spi_stats_t;

typedef struct mtk_pro7_spi_ctx {
	bool                 enabled;     /* Strict gate from meizu_spi=0|1 */
	bool                 configured;
	mtk_spi_rd32_fn      rd32;
	mtk_spi_wr32_fn      wr32;
	void                *opaque;
	uint32_t             base_cmd;    /* Cached SPI_CMD without ACT/RESUME/PAUSE/RST */
	uint32_t             base_cfg1;   /* Cached CS_IDLE | TICK_DLY */
	mtk_pro7_spi_timing_t timing;
	mtk_pro7_spi_stats_t  stats;
} mtk_pro7_spi_ctx_t;

/* Default Goodix GF5216 SPI Mode 0 timing (gf_spi_tee.c:136-161, 1 MHz @ ~109 MHz) */
MTK_PRO7_INLINE void
mtk_pro7_spi_default_goodix_timing(mtk_pro7_spi_timing_t *t)
{
	if (t == NULL) {
		return;
	}
	t->setuptime = 10u;
	t->holdtime = 10u;
	t->high_time = 50u;
	t->low_time = 50u;
	t->cs_idletime = 10u;
	t->tckdly = 0u;
	t->pad_macro = MTK_PRO7_SPI0_PAD_MACRO;
	t->cpol = false;          /* SPI_CPOL_0 */
	t->cpha = false;          /* SPI_CPHA_0 */
	t->tx_msbf = true;        /* SPI_MSB */
	t->rx_msbf = true;        /* SPI_MSB */
	t->tx_big_endian = false; /* SPI_LENDIAN */
	t->rx_big_endian = false; /* SPI_LENDIAN */
	t->cs_active_high = false;/* ACTIVE_LOW */
	t->sample_negedge = false;/* POSEDGE */
	t->deassert_byte = false; /* DEASSERT_DISABLE */
}

MTK_PRO7_INLINE void
mtk_pro7_spi_init(mtk_pro7_spi_ctx_t *ctx, bool enabled,
    mtk_spi_rd32_fn rd32, mtk_spi_wr32_fn wr32, void *opaque)
{
	if (ctx == NULL) {
		return;
	}
	ctx->enabled = enabled;
	ctx->configured = false;
	ctx->rd32 = rd32;
	ctx->wr32 = wr32;
	ctx->opaque = opaque;
	ctx->base_cmd = 0u;
	ctx->base_cfg1 = 0u;
	mtk_pro7_spi_default_goodix_timing(&ctx->timing);
	ctx->stats.xfer_ok = 0u;
	ctx->stats.xfer_bytes = 0u;
	ctx->stats.xfer_chunks = 0u;
	ctx->stats.xfer_timeouts = 0u;
	ctx->stats.resets = 0u;
	ctx->stats.blocked_disabled = 0u;
}

/* Software reset of MT6757 SPI0 controller (spi.c:767-781). Zero writes if disabled. */
MTK_PRO7_INLINE int
mtk_pro7_spi_reset(mtk_pro7_spi_ctx_t *ctx)
{
	uint32_t cmd;

	if (ctx == NULL || ctx->rd32 == NULL || ctx->wr32 == NULL) {
		return MTK_SPI_ERR_INVAL;
	}
	if (!ctx->enabled) {
		ctx->stats.blocked_disabled++;
		return MTK_SPI_ERR_DISABLED;
	}

	cmd = ctx->rd32(ctx->opaque, MTK_SPI_CMD_REG);
	cmd &= ~(MTK_SPI_CMD_ACT | MTK_SPI_CMD_RESUME | MTK_SPI_CMD_PAUSE_EN |
	    MTK_SPI_CMD_TX_DMA | MTK_SPI_CMD_RX_DMA | MTK_SPI_CMD_RST);
	ctx->wr32(ctx->opaque, MTK_SPI_CMD_REG, cmd | MTK_SPI_CMD_RST);
	ctx->wr32(ctx->opaque, MTK_SPI_CMD_REG, cmd);
	/* Clear any latched FINISH/PAUSE status by reading STATUS0 */
	(void)ctx->rd32(ctx->opaque, MTK_SPI_STATUS0_REG);
	ctx->stats.resets++;
	return MTK_SPI_OK;
}

/* Program CFG0, CFG2, CFG1, PAD_SEL, and CMD for PIO mode (DMA strictly disabled). */
MTK_PRO7_INLINE int
mtk_pro7_spi_configure(mtk_pro7_spi_ctx_t *ctx, const mtk_pro7_spi_timing_t *t)
{
	uint32_t cfg0;
	uint32_t cfg1;
	uint32_t cfg2;
	uint32_t cmd;

	if (ctx == NULL || t == NULL || ctx->rd32 == NULL || ctx->wr32 == NULL) {
		return MTK_SPI_ERR_INVAL;
	}
	if (!ctx->enabled) {
		ctx->stats.blocked_disabled++;
		return MTK_SPI_ERR_DISABLED;
	}
	if (t->setuptime == 0u || t->holdtime == 0u ||
	    t->high_time == 0u || t->low_time == 0u ||
	    t->cs_idletime == 0u || t->tckdly > 7u || t->pad_macro > 3u) {
		return MTK_SPI_ERR_INVAL;
	}

	(void)mtk_pro7_spi_reset(ctx);

	/* CFG0: CS_HOLD [15:0] and CS_SETUP [31:16] (spi.c:1300-1304) */
	cfg0 = (((uint32_t)(t->holdtime - 1u) << MTK_SPI_CFG0_CS_HOLD_SHIFT) & MTK_SPI_CFG0_CS_HOLD_MASK) |
	    (((uint32_t)(t->setuptime - 1u) << MTK_SPI_CFG0_CS_SETUP_SHIFT) & MTK_SPI_CFG0_CS_SETUP_MASK);
	ctx->wr32(ctx->opaque, MTK_SPI_CFG0_REG, cfg0);

	/* CFG2: SCK_HIGH [15:0] and SCK_LOW [31:16] (MT6757 enhance_timing, spi.c:1369-1373) */
	cfg2 = (((uint32_t)(t->high_time - 1u) << MTK_SPI_CFG2_SCK_HIGH_SHIFT) & MTK_SPI_CFG2_SCK_HIGH_MASK) |
	    (((uint32_t)(t->low_time - 1u) << MTK_SPI_CFG2_SCK_LOW_SHIFT) & MTK_SPI_CFG2_SCK_LOW_MASK);
	ctx->wr32(ctx->opaque, MTK_SPI_CFG2_REG, cfg2);

	/* CFG1 base: CS_IDLE [7:0] and GET_TICK_DLY [31:29] (spi.c:1306-1312) */
	cfg1 = (((uint32_t)(t->cs_idletime - 1u) << MTK_SPI_CFG1_CS_IDLE_SHIFT) & MTK_SPI_CFG1_CS_IDLE_MASK) |
	    (((uint32_t)t->tckdly << MTK_SPI_CFG1_TICK_DLY_SHIFT) & MTK_SPI_CFG1_TICK_DLY_MASK);
	ctx->wr32(ctx->opaque, MTK_SPI_CFG1_REG, cfg1);

	/* Pad macro select (spi.c:1366) */
	ctx->wr32(ctx->opaque, MTK_SPI_PAD_SEL_REG, (uint32_t)t->pad_macro);

	/* CMD: polled PIO mode -> TX_DMA=0, RX_DMA=0, FINISH_IE=0, PAUSE_IE=0 */
	cmd = 0u;
	if (t->cpol)           { cmd |= MTK_SPI_CMD_CPOL; }
	if (t->cpha)           { cmd |= MTK_SPI_CMD_CPHA; }
	if (t->tx_msbf)        { cmd |= MTK_SPI_CMD_TXMSBF; }
	if (t->rx_msbf)        { cmd |= MTK_SPI_CMD_RXMSBF; }
	if (t->tx_big_endian)  { cmd |= MTK_SPI_CMD_TX_ENDIAN; }
	if (t->rx_big_endian)  { cmd |= MTK_SPI_CMD_RX_ENDIAN; }
	if (t->cs_active_high) { cmd |= MTK_SPI_CMD_CS_POL; }
	if (t->sample_negedge) { cmd |= MTK_SPI_CMD_SAMPLE_SEL; }
	if (t->deassert_byte)  { cmd |= MTK_SPI_CMD_DEASSERT; }

	ctx->wr32(ctx->opaque, MTK_SPI_CMD_REG, cmd);
	ctx->base_cmd = cmd;
	ctx->base_cfg1 = cfg1;
	ctx->timing = *t;
	ctx->configured = true;
	return MTK_SPI_OK;
}

/*
 * Polled-PIO full-duplex transfer of `len` bytes (1 .. MTK_SPI_MAX_XFER_BYTES).
 *
 * Uses 32-byte FIFO chunks. When `len > 32`, enables MT6757 hardware PAUSE_EN
 * to keep CS asserted across all chunks (ACT on chunk 0, RESUME on chunks 1..N-1,
 * clearing PAUSE_EN before triggering the final chunk so CS deasserts cleanly).
 *
 * `tx` may be NULL (clocks out 0x00 dummy bytes); `rx` may be NULL (discards RX).
 * Strictly zero writes when `ctx->enabled == false`.
 */
MTK_PRO7_INLINE int
mtk_pro7_spi_xfer(mtk_pro7_spi_ctx_t *ctx, const uint8_t *tx, uint8_t *rx,
    size_t len, uint32_t max_poll_iters)
{
	size_t offset = 0u;
	bool multi_chunk;
	uint32_t poll_limit;

	if (ctx == NULL || ctx->rd32 == NULL || ctx->wr32 == NULL) {
		return MTK_SPI_ERR_INVAL;
	}
	if (!ctx->enabled) {
		ctx->stats.blocked_disabled++;
		return MTK_SPI_ERR_DISABLED;
	}
	if (len == 0u || len > MTK_SPI_MAX_XFER_BYTES) {
		return MTK_SPI_ERR_INVAL;
	}
	if (!ctx->configured) {
		int rc = mtk_pro7_spi_configure(ctx, &ctx->timing);
		if (rc != MTK_SPI_OK) {
			return rc;
		}
	}

	poll_limit = (max_poll_iters == 0u) ? MTK_SPI_DEFAULT_POLL_LIMIT : max_poll_iters;
	multi_chunk = (len > MTK_SPI_FIFO_BYTES);

	/* Clear any stale status bits prior to starting */
	(void)ctx->rd32(ctx->opaque, MTK_SPI_STATUS0_REG);

	while (offset < len) {
		size_t remain = len - offset;
		size_t chunk = (remain > MTK_SPI_FIFO_BYTES) ? MTK_SPI_FIFO_BYTES : remain;
		bool is_first = (offset == 0u);
		bool is_last = (offset + chunk == len);
		uint32_t words = (uint32_t)((chunk + 3u) / 4u);
		uint32_t cfg1;
		uint32_t cmd;
		uint32_t wait_mask;
		uint32_t spin;
		bool done = false;

		/* Program packet length = chunk - 1, packet loop = 0 (1 packet) */
		cfg1 = (ctx->base_cfg1 & ~(MTK_SPI_CFG1_PKT_LEN_MASK | MTK_SPI_CFG1_PKT_LOOP_MASK)) |
		    (((uint32_t)(chunk - 1u) << MTK_SPI_CFG1_PKT_LEN_SHIFT) & MTK_SPI_CFG1_PKT_LEN_MASK);
		ctx->wr32(ctx->opaque, MTK_SPI_CFG1_REG, cfg1);

		/* Pack TX FIFO in little-endian 32-bit words (mtkspi.h & spi.c:947-958) */
		for (uint32_t w = 0u; w < words; w++) {
			uint32_t v = 0u;
			for (uint32_t b = 0u; b < 4u; b++) {
				size_t idx = (size_t)w * 4u + b;
				uint8_t byte_val = (tx != NULL && idx < chunk) ? tx[offset + idx] : 0x00u;
				v |= ((uint32_t)byte_val << (8u * b));
			}
			ctx->wr32(ctx->opaque, MTK_SPI_TX_DATA_REG, v);
		}

		/*
		 * Build CMD for this chunk (DMA bits always 0!):
		 *   - Single-chunk: PAUSE_EN=0, trigger ACT, wait FINISH.
		 *   - Multi-chunk first: PAUSE_EN=1, trigger ACT, wait PAUSE.
		 *   - Multi-chunk middle: PAUSE_EN=1, trigger RESUME, wait PAUSE.
		 *   - Multi-chunk last: PAUSE_EN=0, trigger RESUME, wait FINISH.
		 */
		cmd = ctx->base_cmd & ~(MTK_SPI_CMD_ACT | MTK_SPI_CMD_RESUME |
		    MTK_SPI_CMD_PAUSE_EN | MTK_SPI_CMD_TX_DMA | MTK_SPI_CMD_RX_DMA);
		if (multi_chunk && !is_last) {
			cmd |= MTK_SPI_CMD_PAUSE_EN;
			wait_mask = MTK_SPI_STATUS0_PAUSE;
		} else {
			wait_mask = MTK_SPI_STATUS0_FINISH;
		}
		if (is_first) {
			cmd |= MTK_SPI_CMD_ACT;
		} else {
			cmd |= MTK_SPI_CMD_RESUME;
		}
		ctx->wr32(ctx->opaque, MTK_SPI_CMD_REG, cmd);

		/* Bounded poll on SPI_STATUS0_REG */
		for (spin = 0u; spin < poll_limit; spin++) {
			uint32_t st0 = ctx->rd32(ctx->opaque, MTK_SPI_STATUS0_REG);
			if ((st0 & wait_mask) != 0u) {
				done = true;
				break;
			}
		}

		if (!done) {
			/* Timeout: reset SPI block so CS/PAUSE state is never left wedged */
			ctx->stats.xfer_timeouts++;
			(void)mtk_pro7_spi_reset(ctx);
			(void)mtk_pro7_spi_configure(ctx, &ctx->timing);
			return MTK_SPI_ERR_TIMEOUT;
		}

		/* Drain RX FIFO (always read `words` to keep FIFO pointer balanced) */
		for (uint32_t w = 0u; w < words; w++) {
			uint32_t v = ctx->rd32(ctx->opaque, MTK_SPI_RX_DATA_REG);
			if (rx != NULL) {
				for (uint32_t b = 0u; b < 4u; b++) {
					size_t idx = (size_t)w * 4u + b;
					if (idx < chunk) {
						rx[offset + idx] = (uint8_t)((v >> (8u * b)) & 0xffu);
					}
				}
			}
		}

		/* Clear RESUME/ACT after final chunk (spi.c:992-993) */
		if (is_last) {
			ctx->wr32(ctx->opaque, MTK_SPI_CMD_REG, ctx->base_cmd);
		}

		ctx->stats.xfer_chunks++;
		offset += chunk;
	}

	ctx->stats.xfer_ok++;
	ctx->stats.xfer_bytes += (uint64_t)len;
	return MTK_SPI_OK;
}

/* ============================================================================
 * 4. Goodix REE SPI Wire Protocol & Bus-Garbage-Safe Sensor Probe
 *    (drivers/input/fingerprint/goodix/gf_spi_tee.c:650, 1304-1565)
 * ============================================================================ */

#define GF_PRO7_SPI_CMD_WRITE_ADDR      0xF0u
#define GF_PRO7_SPI_CMD_READ_DATA       0xF1u
#define GF_PRO7_REG_VENDOR_ID           0x0000u /* Stock PRO 7 log: vendorID = 0x0a */
#define GF_PRO7_REG_CHIP_VERSION_9P     0x4220u /* 4-byte chip version (gf_check_9p_chip) */
#define GF_PRO7_REG_STATUS              0x8140u /* Status register ((val & 0xF0) == 0xC0) */
#define GF_PRO7_MAX_REG_RW_BYTES        64u

MTK_PRO7_INLINE bool
mtk_pro7_buf_is_bus_garbage(const uint8_t *buf, size_t len)
{
	bool all_zero = true;
	bool all_ff = true;

	if (buf == NULL || len == 0u) {
		return true;
	}
	for (size_t i = 0u; i < len; i++) {
		if (buf[i] != 0x00u) {
			all_zero = false;
		}
		if (buf[i] != 0xffu) {
			all_ff = false;
		}
		if (!all_zero && !all_ff) {
			return false;
		}
	}
	return true;
}

/*
 * Two-phase Goodix register read (gf_spi_tee.c:1334-1363):
 *   Phase 1: TX { 0xF0, addr_hi, addr_lo } (3 bytes)
 *   Phase 2: TX { 0xF1, 0x00 * len }, RX { dummy, data[0..len-1] } (len + 1 bytes)
 */
MTK_PRO7_INLINE int
gf_pro7_spi_read_reg(mtk_pro7_spi_ctx_t *spi, uint16_t addr, uint8_t *out, size_t len)
{
	uint8_t addr_tx[3];
	uint8_t rd_tx[GF_PRO7_MAX_REG_RW_BYTES + 1u];
	uint8_t rd_rx[GF_PRO7_MAX_REG_RW_BYTES + 1u];
	int rc;

	if (spi == NULL || out == NULL || len == 0u || len > GF_PRO7_MAX_REG_RW_BYTES) {
		return MTK_SPI_ERR_INVAL;
	}
	if (!spi->enabled) {
		spi->stats.blocked_disabled++;
		return MTK_SPI_ERR_DISABLED;
	}

	addr_tx[0] = GF_PRO7_SPI_CMD_WRITE_ADDR;
	addr_tx[1] = (uint8_t)((addr >> 8) & 0xffu);
	addr_tx[2] = (uint8_t)(addr & 0xffu);
	rc = mtk_pro7_spi_xfer(spi, addr_tx, NULL, 3u, 0u);
	if (rc != MTK_SPI_OK) {
		return rc;
	}

	rd_tx[0] = GF_PRO7_SPI_CMD_READ_DATA;
	for (size_t i = 0u; i < len; i++) {
		rd_tx[1u + i] = 0x00u;
	}
	rc = mtk_pro7_spi_xfer(spi, rd_tx, rd_rx, len + 1u, 0u);
	if (rc != MTK_SPI_OK) {
		return rc;
	}

	for (size_t i = 0u; i < len; i++) {
		out[i] = rd_rx[1u + i];
	}
	return MTK_SPI_OK;
}

/* Single-phase Goodix register write: TX { 0xF0, addr_hi, addr_lo, data[0..len-1] }. */
MTK_PRO7_INLINE int
gf_pro7_spi_write_reg(mtk_pro7_spi_ctx_t *spi, uint16_t addr, const uint8_t *data, size_t len)
{
	uint8_t tx[GF_PRO7_MAX_REG_RW_BYTES + 3u];

	if (spi == NULL || data == NULL || len == 0u || len > GF_PRO7_MAX_REG_RW_BYTES) {
		return MTK_SPI_ERR_INVAL;
	}
	if (!spi->enabled) {
		spi->stats.blocked_disabled++;
		return MTK_SPI_ERR_DISABLED;
	}

	tx[0] = GF_PRO7_SPI_CMD_WRITE_ADDR;
	tx[1] = (uint8_t)((addr >> 8) & 0xffu);
	tx[2] = (uint8_t)(addr & 0xffu);
	for (size_t i = 0u; i < len; i++) {
		tx[3u + i] = data[i];
	}
	return mtk_pro7_spi_xfer(spi, tx, NULL, len + 3u, 0u);
}

typedef struct gf_pro7_probe_info {
	uint8_t vendor_id;
	uint8_t chip_ver[4];
	bool    vendor_valid;
	bool    chip_ver_valid;
} gf_pro7_probe_info_t;

/*
 * Probe Goodix mTouch sensor over SPI0.
 * Rejects floating/unpowered bus (all-0x00 or all-0xFF) with MTK_SPI_ERR_BUS_GARBAGE.
 */
MTK_PRO7_INLINE int
gf_pro7_probe_sensor(mtk_pro7_spi_ctx_t *spi, gf_pro7_probe_info_t *info)
{
	uint8_t vid = 0u;
	uint8_t ver[4] = { 0u, 0u, 0u, 0u };
	int rc;

	if (spi == NULL || info == NULL) {
		return MTK_SPI_ERR_INVAL;
	}
	info->vendor_id = 0u;
	info->chip_ver[0] = 0u;
	info->chip_ver[1] = 0u;
	info->chip_ver[2] = 0u;
	info->chip_ver[3] = 0u;
	info->vendor_valid = false;
	info->chip_ver_valid = false;

	if (!spi->enabled) {
		spi->stats.blocked_disabled++;
		return MTK_SPI_ERR_DISABLED;
	}

	rc = gf_pro7_spi_read_reg(spi, GF_PRO7_REG_VENDOR_ID, &vid, 1u);
	if (rc != MTK_SPI_OK) {
		return rc;
	}
	info->vendor_id = vid;
	info->vendor_valid = (vid != 0x00u && vid != 0xffu);

	rc = gf_pro7_spi_read_reg(spi, GF_PRO7_REG_CHIP_VERSION_9P, ver, 4u);
	if (rc != MTK_SPI_OK) {
		return rc;
	}
	for (size_t i = 0u; i < 4u; i++) {
		info->chip_ver[i] = ver[i];
	}
	info->chip_ver_valid = !mtk_pro7_buf_is_bus_garbage(ver, 4u);

	if (!info->vendor_valid && !info->chip_ver_valid) {
		return MTK_SPI_ERR_BUS_GARBAGE;
	}
	return MTK_SPI_OK;
}

/* ============================================================================
 * 5. Meizu PRO 7 mBack Capacitive + Physical Gesture Engine (meizu_mback_fsm_t)
 *
 * Combines:
 *   - Physical PMIC HOMEKEY dome switch (MT6355 / kpd KEY_HOME, always TEE-free)
 *   - Goodix capacitive finger-down / IRQ (GPIO10 / EINT10, gated by meizu_mback_cap=1)
 *
 * Emits 5 native iOS gestures:
 *   1. Light capacitive tap            -> BACK_SWIPE (or HOME_CLICK if tap_as_home=1)
 *   2. Double light capacitive tap     -> REACHABILITY
 *   3. Single physical click           -> HOME_CLICK (HAKIOS_BUTTON_HOME = 4)
 *   4. Double physical click           -> APP_SWITCHER (double HAKIOS_BUTTON_HOME)
 *   5. Long physical press (>= 600 ms) -> LONG_PRESS_SIRI (or LONG_PRESS_LOCK)
 *
 * Anti-phantom-air guarantees (F45-01 WAIT_LIFT invariant):
 *   - Capacitive IRQ starts in WAIT_LIFT (must see stable LOW before arming).
 *   - Rising edge requires `edge_high_needed` consecutive HIGH samples (glitch filter).
 *   - Stuck-HIGH line (floating pin, pocket, drifted FDT) enters STUCK_HIGH and emits
 *     ZERO gestures until clean LOW recovery + full WAIT_LIFT settle.
 *   - Physical HOMEKEY held at boot is ignored until first seen released.
 *   - Physical click during capacitive contact suppresses any Back/Reachability tap!
 * ============================================================================ */

#define MEIZU_MBACK_DEFAULT_LONG_PRESS_MS       600u
#define MEIZU_MBACK_DEFAULT_MAX_TAP_MS          450u
#define MEIZU_MBACK_DEFAULT_DBL_TAP_WIN_MS      280u
#define MEIZU_MBACK_DEFAULT_DBL_CLICK_WIN_MS    280u
#define MEIZU_MBACK_DEFAULT_STUCK_HOLD_MS       4000u
#define MEIZU_MBACK_DEFAULT_DEBOUNCE_SAMPLES    2u
#define MEIZU_MBACK_DEFAULT_STUCK_BOOT_SAMPLES  10u

/* Stock Goodix HAL nav event IDs (gf_spi_tee.h:146-172) */
#define MEIZU_GF_NAV_FINGER_UP                  1u
#define MEIZU_GF_NAV_FINGER_DOWN                2u
#define MEIZU_GF_NAV_CLICK                      7u
#define MEIZU_GF_KEY_ID_BACK                    1u

typedef enum meizu_mback_event {
	MEIZU_MBACK_EVT_NONE            = 0,
	MEIZU_MBACK_EVT_BACK_SWIPE      = 1, /* Light capacitive tap -> iOS left-edge swipe Back */
	MEIZU_MBACK_EVT_HOME_CLICK      = 2, /* Physical mBack click -> HAKIOS_BUTTON_HOME (4) */
	MEIZU_MBACK_EVT_REACHABILITY    = 3, /* Double light capacitive tap -> iOS Reachability */
	MEIZU_MBACK_EVT_APP_SWITCHER    = 4, /* Double physical click -> iOS App Switcher */
	MEIZU_MBACK_EVT_LONG_PRESS_SIRI = 5, /* Physical hold >= 600 ms -> Siri (long Home hold) */
	MEIZU_MBACK_EVT_LONG_PRESS_LOCK = 6  /* Physical hold >= 600 ms -> Lock (HAKIOS_BUTTON_LOCK) */
} meizu_mback_event_t;

typedef enum meizu_mback_cap_state {
	MBACK_CAP_WAIT_LIFT  = 0, /* Mandatory stable LOW before arming (F45-01 invariant) */
	MBACK_CAP_ARMED      = 1, /* Clean idle LOW; waiting for capacitive finger-down */
	MBACK_CAP_DEBOUNCING = 2, /* Rising edge seen; confirming sustained HIGH */
	MBACK_CAP_TOUCHING   = 3, /* Confirmed capacitive finger-down; tracking duration */
	MBACK_CAP_STUCK_HIGH = 4  /* Floating/pocket/drifted HIGH fault; 0 gestures until LOW */
} meizu_mback_cap_state_t;

typedef struct meizu_mback_policy {
	bool     cap_enabled;        /* Gated by meizu_mback_cap=0|1 */
	bool     phys_enabled;       /* Gated by meizu_mback_phys=0|1 */
	bool     tap_as_home;        /* false = Back swipe, true = Home click */
	bool     long_as_lock;       /* false = Siri, true = Lock button */
	uint32_t long_press_ms;      /* Default 600 ms */
	uint32_t max_tap_ms;         /* Max capacitive hold for light tap (default 450 ms) */
	uint32_t dbl_tap_window_ms;  /* Max gap between 2 light taps (default 280 ms) */
	uint32_t dbl_click_window_ms;/* Max gap between 2 physical clicks (default 280 ms) */
	uint32_t stuck_hold_ms;      /* Continuous capacitive hold -> STUCK_HIGH fault (4000 ms) */
	uint8_t  lift_low_needed;    /* Consecutive LOW samples for WAIT_LIFT (default 2) */
	uint8_t  edge_high_needed;   /* Consecutive HIGH samples for rising edge (default 2) */
	uint8_t  phys_debounce;      /* Consecutive samples for physical dome edge (default 2) */
	uint8_t  max_boot_high;      /* Consecutive HIGH in WAIT_LIFT -> STUCK_HIGH (default 10) */
} meizu_mback_policy_t;

typedef struct meizu_mback_stats {
	uint64_t back_swipes;
	uint64_t home_clicks;
	uint64_t reachability;
	uint64_t app_switcher;
	uint64_t long_press_siri;
	uint64_t long_press_lock;
	uint64_t cap_glitch_rejects;
	uint64_t cap_stuck_faults;
	uint64_t cap_suppressed_by_phys;
} meizu_mback_stats_t;

typedef struct meizu_mback_fsm {
	meizu_mback_policy_t    policy;
	meizu_mback_stats_t     stats;

	/* Capacitive Goodix finger-down state (F45-01 WAIT_LIFT state machine) */
	meizu_mback_cap_state_t cap_state;
	uint8_t                 cap_low_streak;
	uint8_t                 cap_high_streak;
	uint8_t                 cap_wait_high_streak;
	uint64_t                cap_down_ms;
	bool                    cap_suppressed;      /* Physical click occurred during this touch */
	bool                    pending_light_tap;
	uint64_t                pending_tap_up_ms;

	/* Physical PMIC HOMEKEY state */
	bool                    phys_seen_released;  /* Ignore stuck-at-boot key until released */
	bool                    phys_down;
	uint8_t                 phys_high_streak;
	uint8_t                 phys_low_streak;
	uint64_t                phys_down_ms;
	bool                    phys_long_fired;
	bool                    pending_phys_click;
	uint64_t                pending_click_up_ms;
} meizu_mback_fsm_t;

MTK_PRO7_INLINE void
meizu_mback_policy_default(meizu_mback_policy_t *p)
{
	if (p == NULL) {
		return;
	}
	p->cap_enabled = false;
	p->phys_enabled = false;
	p->tap_as_home = false;
	p->long_as_lock = false;
	p->long_press_ms = MEIZU_MBACK_DEFAULT_LONG_PRESS_MS;
	p->max_tap_ms = MEIZU_MBACK_DEFAULT_MAX_TAP_MS;
	p->dbl_tap_window_ms = MEIZU_MBACK_DEFAULT_DBL_TAP_WIN_MS;
	p->dbl_click_window_ms = MEIZU_MBACK_DEFAULT_DBL_CLICK_WIN_MS;
	p->stuck_hold_ms = MEIZU_MBACK_DEFAULT_STUCK_HOLD_MS;
	p->lift_low_needed = MEIZU_MBACK_DEFAULT_DEBOUNCE_SAMPLES;
	p->edge_high_needed = MEIZU_MBACK_DEFAULT_DEBOUNCE_SAMPLES;
	p->phys_debounce = MEIZU_MBACK_DEFAULT_DEBOUNCE_SAMPLES;
	p->max_boot_high = MEIZU_MBACK_DEFAULT_STUCK_BOOT_SAMPLES;
}

MTK_PRO7_INLINE void
meizu_mback_fsm_init(meizu_mback_fsm_t *fsm, const meizu_mback_policy_t *policy)
{
	if (fsm == NULL) {
		return;
	}
	if (policy != NULL) {
		fsm->policy = *policy;
	} else {
		meizu_mback_policy_default(&fsm->policy);
	}
	if (fsm->policy.lift_low_needed == 0u) {
		fsm->policy.lift_low_needed = MEIZU_MBACK_DEFAULT_DEBOUNCE_SAMPLES;
	}
	if (fsm->policy.edge_high_needed == 0u) {
		fsm->policy.edge_high_needed = MEIZU_MBACK_DEFAULT_DEBOUNCE_SAMPLES;
	}
	if (fsm->policy.phys_debounce == 0u) {
		fsm->policy.phys_debounce = MEIZU_MBACK_DEFAULT_DEBOUNCE_SAMPLES;
	}
	if (fsm->policy.max_boot_high == 0u) {
		fsm->policy.max_boot_high = MEIZU_MBACK_DEFAULT_STUCK_BOOT_SAMPLES;
	}
	if (fsm->policy.long_press_ms == 0u) {
		fsm->policy.long_press_ms = MEIZU_MBACK_DEFAULT_LONG_PRESS_MS;
	}

	fsm->stats.back_swipes = 0u;
	fsm->stats.home_clicks = 0u;
	fsm->stats.reachability = 0u;
	fsm->stats.app_switcher = 0u;
	fsm->stats.long_press_siri = 0u;
	fsm->stats.long_press_lock = 0u;
	fsm->stats.cap_glitch_rejects = 0u;
	fsm->stats.cap_stuck_faults = 0u;
	fsm->stats.cap_suppressed_by_phys = 0u;

	/* Always boot in WAIT_LIFT so floating/boot-HIGH IRQ can never false-fire */
	fsm->cap_state = MBACK_CAP_WAIT_LIFT;
	fsm->cap_low_streak = 0u;
	fsm->cap_high_streak = 0u;
	fsm->cap_wait_high_streak = 0u;
	fsm->cap_down_ms = 0u;
	fsm->cap_suppressed = false;
	fsm->pending_light_tap = false;
	fsm->pending_tap_up_ms = 0u;

	fsm->phys_seen_released = false;
	fsm->phys_down = false;
	fsm->phys_high_streak = 0u;
	fsm->phys_low_streak = 0u;
	fsm->phys_down_ms = 0u;
	fsm->phys_long_fired = false;
	fsm->pending_phys_click = false;
	fsm->pending_click_up_ms = 0u;
}

MTK_PRO7_INLINE void
meizu_mback_record_event(meizu_mback_fsm_t *fsm, meizu_mback_event_t evt)
{
	switch (evt) {
	case MEIZU_MBACK_EVT_BACK_SWIPE:      fsm->stats.back_swipes++; break;
	case MEIZU_MBACK_EVT_HOME_CLICK:      fsm->stats.home_clicks++; break;
	case MEIZU_MBACK_EVT_REACHABILITY:    fsm->stats.reachability++; break;
	case MEIZU_MBACK_EVT_APP_SWITCHER:    fsm->stats.app_switcher++; break;
	case MEIZU_MBACK_EVT_LONG_PRESS_SIRI: fsm->stats.long_press_siri++; break;
	case MEIZU_MBACK_EVT_LONG_PRESS_LOCK: fsm->stats.long_press_lock++; break;
	case MEIZU_MBACK_EVT_NONE:
	default:
		break;
	}
}

/*
 * Advance the mBack FSM by one polling tick at timestamp `now_ms`.
 *   - `phys_level`: 0 = released, non-zero = physical PMIC HOMEKEY dome pressed
 *   - `cap_level`:  0 = idle/air, non-zero = Goodix capacitive finger-present / IRQ HIGH
 *
 * Returns the iOS gesture event emitted on this tick (or MEIZU_MBACK_EVT_NONE).
 */
MTK_PRO7_INLINE meizu_mback_event_t
meizu_mback_fsm_tick(meizu_mback_fsm_t *fsm, uint64_t now_ms, int phys_level, int cap_level)
{
	meizu_mback_event_t out = MEIZU_MBACK_EVT_NONE;
	bool phys_raw;
	bool cap_raw;

	if (fsm == NULL) {
		return MEIZU_MBACK_EVT_NONE;
	}

	phys_raw = fsm->policy.phys_enabled && (phys_level != 0);
	cap_raw = fsm->policy.cap_enabled && (cap_level != 0);

	/* --------------------------------------------------------------------
	 * Phase A: Physical PMIC HOMEKEY Dome Switch (always highest priority)
	 * -------------------------------------------------------------------- */
	if (fsm->policy.phys_enabled) {
		if (!fsm->phys_seen_released) {
			if (!phys_raw) {
				if (fsm->phys_low_streak < 255u) {
					fsm->phys_low_streak++;
				}
				if (fsm->phys_low_streak >= fsm->policy.phys_debounce) {
					fsm->phys_seen_released = true;
					fsm->phys_low_streak = 0u;
				}
			} else {
				fsm->phys_low_streak = 0u;
			}
		} else if (!fsm->phys_down) {
			if (phys_raw) {
				fsm->phys_low_streak = 0u;
				if (fsm->phys_high_streak < 255u) {
					fsm->phys_high_streak++;
				}
				if (fsm->phys_high_streak >= fsm->policy.phys_debounce) {
					/* Confirmed physical dome press */
					fsm->phys_down = true;
					fsm->phys_down_ms = now_ms;
					fsm->phys_long_fired = false;
					fsm->phys_high_streak = 0u;

					/*
					 * Anti-collision rule: a firm physical click ALWAYS
					 * cancels any in-flight or pending capacitive light tap!
					 */
					if (fsm->cap_state == MBACK_CAP_TOUCHING ||
					    fsm->cap_state == MBACK_CAP_DEBOUNCING ||
					    fsm->pending_light_tap) {
						fsm->cap_suppressed = true;
						fsm->pending_light_tap = false;
						fsm->stats.cap_suppressed_by_phys++;
					}
				}
			} else {
				fsm->phys_high_streak = 0u;
			}
		} else {
			/* Physical dome is currently held down */
			if (phys_raw) {
				fsm->phys_low_streak = 0u;
				if (!fsm->phys_long_fired &&
				    now_ms >= fsm->phys_down_ms &&
				    (now_ms - fsm->phys_down_ms) >= fsm->policy.long_press_ms) {
					fsm->phys_long_fired = true;
					fsm->pending_phys_click = false;
					fsm->cap_suppressed = true;
					fsm->pending_light_tap = false;
					out = fsm->policy.long_as_lock ?
					    MEIZU_MBACK_EVT_LONG_PRESS_LOCK :
					    MEIZU_MBACK_EVT_LONG_PRESS_SIRI;
				}
			} else {
				if (fsm->phys_low_streak < 255u) {
					fsm->phys_low_streak++;
				}
				if (fsm->phys_low_streak >= fsm->policy.phys_debounce) {
					/* Confirmed physical release */
					fsm->phys_down = false;
					fsm->phys_low_streak = 0u;
					if (!fsm->phys_long_fired) {
						if (fsm->pending_phys_click &&
						    now_ms >= fsm->pending_click_up_ms &&
						    (now_ms - fsm->pending_click_up_ms) <= fsm->policy.dbl_click_window_ms) {
							/* Second physical click inside window -> App Switcher */
							fsm->pending_phys_click = false;
							out = MEIZU_MBACK_EVT_APP_SWITCHER;
						} else {
							fsm->pending_phys_click = true;
							fsm->pending_click_up_ms = now_ms;
						}
					}
					/* Require capacitive lift after physical click release */
					if (fsm->cap_state == MBACK_CAP_TOUCHING ||
					    fsm->cap_state == MBACK_CAP_DEBOUNCING) {
						fsm->cap_suppressed = true;
					}
				}
			}
		}

		/* Expire pending single physical click once double-click window elapses */
		if (out == MEIZU_MBACK_EVT_NONE &&
		    fsm->pending_phys_click && !fsm->phys_down &&
		    now_ms >= fsm->pending_click_up_ms &&
		    (now_ms - fsm->pending_click_up_ms) > fsm->policy.dbl_click_window_ms) {
			fsm->pending_phys_click = false;
			out = MEIZU_MBACK_EVT_HOME_CLICK;
		}
	}

	/* --------------------------------------------------------------------
	 * Phase B: Goodix Capacitive Finger-Present / IRQ (F45-01 WAIT_LIFT SM)
	 * -------------------------------------------------------------------- */
	if (fsm->policy.cap_enabled) {
		switch (fsm->cap_state) {
		case MBACK_CAP_WAIT_LIFT:
			if (!cap_raw) {
				fsm->cap_wait_high_streak = 0u;
				if (fsm->cap_low_streak < 255u) {
					fsm->cap_low_streak++;
				}
				if (fsm->cap_low_streak >= fsm->policy.lift_low_needed) {
					fsm->cap_state = MBACK_CAP_ARMED;
					fsm->cap_high_streak = 0u;
					fsm->cap_suppressed = false;
				}
			} else {
				fsm->cap_low_streak = 0u;
				if (fsm->cap_wait_high_streak < 255u) {
					fsm->cap_wait_high_streak++;
				}
				if (fsm->cap_wait_high_streak >= fsm->policy.max_boot_high) {
					fsm->cap_state = MBACK_CAP_STUCK_HIGH;
					fsm->pending_light_tap = false;
					fsm->stats.cap_stuck_faults++;
				}
			}
			break;

		case MBACK_CAP_STUCK_HIGH:
			if (!cap_raw) {
				/* Recovered to LOW -> require full WAIT_LIFT settle */
				fsm->cap_state = MBACK_CAP_WAIT_LIFT;
				fsm->cap_low_streak = 1u;
				fsm->cap_wait_high_streak = 0u;
				fsm->cap_high_streak = 0u;
				if (fsm->cap_low_streak >= fsm->policy.lift_low_needed) {
					fsm->cap_state = MBACK_CAP_ARMED;
					fsm->cap_suppressed = false;
				}
			}
			break;

		case MBACK_CAP_ARMED:
			if (cap_raw) {
				fsm->cap_high_streak = 1u;
				if (fsm->cap_high_streak >= fsm->policy.edge_high_needed) {
					fsm->cap_state = MBACK_CAP_TOUCHING;
					fsm->cap_down_ms = now_ms;
					fsm->cap_low_streak = 0u;
					fsm->cap_suppressed = fsm->phys_down;
				} else {
					fsm->cap_state = MBACK_CAP_DEBOUNCING;
				}
			} else {
				fsm->cap_high_streak = 0u;
			}
			break;

		case MBACK_CAP_DEBOUNCING:
			if (!cap_raw) {
				/* EMI/air glitch dropped before debounce completed */
				fsm->cap_state = MBACK_CAP_ARMED;
				fsm->cap_high_streak = 0u;
				fsm->stats.cap_glitch_rejects++;
			} else {
				if (fsm->cap_high_streak < 255u) {
					fsm->cap_high_streak++;
				}
				if (fsm->cap_high_streak >= fsm->policy.edge_high_needed) {
					fsm->cap_state = MBACK_CAP_TOUCHING;
					fsm->cap_down_ms = now_ms;
					fsm->cap_low_streak = 0u;
					fsm->cap_suppressed = fsm->phys_down;
				}
			}
			break;

		case MBACK_CAP_TOUCHING:
			if (fsm->phys_down) {
				fsm->cap_suppressed = true;
				fsm->pending_light_tap = false;
			}
			if (cap_raw) {
				fsm->cap_low_streak = 0u;
				if (fsm->policy.stuck_hold_ms > 0u &&
				    now_ms >= fsm->cap_down_ms &&
				    (now_ms - fsm->cap_down_ms) >= fsm->policy.stuck_hold_ms) {
					/* Pocket / stuck sensor fault -> latch STUCK_HIGH */
					fsm->cap_state = MBACK_CAP_STUCK_HIGH;
					fsm->pending_light_tap = false;
					fsm->cap_suppressed = true;
					fsm->stats.cap_stuck_faults++;
				}
			} else {
				if (fsm->cap_low_streak < 255u) {
					fsm->cap_low_streak++;
				}
				if (fsm->cap_low_streak >= fsm->policy.lift_low_needed) {
					/* Confirmed clean finger lift -> evaluate light tap */
					uint64_t dur_ms = (now_ms >= fsm->cap_down_ms) ?
					    (now_ms - fsm->cap_down_ms) : 0u;
					bool suppressed = fsm->cap_suppressed ||
					    fsm->phys_down || fsm->pending_phys_click;

					/* Return to ARMED directly since lift_low_needed LOWs were just observed */
					fsm->cap_state = MBACK_CAP_ARMED;
					fsm->cap_high_streak = 0u;
					fsm->cap_suppressed = false;

					if (!suppressed && dur_ms <= fsm->policy.max_tap_ms) {
						if (fsm->pending_light_tap &&
						    now_ms >= fsm->pending_tap_up_ms &&
						    (now_ms - fsm->pending_tap_up_ms) <= fsm->policy.dbl_tap_window_ms) {
							fsm->pending_light_tap = false;
							if (out == MEIZU_MBACK_EVT_NONE) {
								out = MEIZU_MBACK_EVT_REACHABILITY;
							}
						} else {
							fsm->pending_light_tap = true;
							fsm->pending_tap_up_ms = now_ms;
						}
					} else {
						fsm->pending_light_tap = false;
					}
				}
			}
			break;
		}

		/* Expire pending single light tap once double-tap window elapses */
		if (out == MEIZU_MBACK_EVT_NONE &&
		    fsm->pending_light_tap &&
		    fsm->cap_state == MBACK_CAP_ARMED &&
		    !fsm->phys_down && !fsm->pending_phys_click &&
		    now_ms >= fsm->pending_tap_up_ms &&
		    (now_ms - fsm->pending_tap_up_ms) > fsm->policy.dbl_tap_window_ms) {
			fsm->pending_light_tap = false;
			out = fsm->policy.tap_as_home ?
			    MEIZU_MBACK_EVT_HOME_CLICK :
			    MEIZU_MBACK_EVT_BACK_SWIPE;
		}
	}

	if (out != MEIZU_MBACK_EVT_NONE) {
		meizu_mback_record_event(fsm, out);
	}
	return out;
}

/*
 * Inject an explicit Goodix nav/key event (e.g. GF_KEY_ID_BACK / GF_NAV_CLICK)
 * when a Goodix HAL or SPI status register reports a tap directly.
 * Strictly gated by `cap_enabled`, `cap_state != STUCK_HIGH`, and `!phys_down`.
 */
MTK_PRO7_INLINE meizu_mback_event_t
meizu_mback_fsm_inject_gf_tap(meizu_mback_fsm_t *fsm, uint64_t now_ms, uint32_t gf_key_id)
{
	meizu_mback_event_t out = MEIZU_MBACK_EVT_NONE;

	if (fsm == NULL || !fsm->policy.cap_enabled) {
		return MEIZU_MBACK_EVT_NONE;
	}
	if (fsm->cap_state == MBACK_CAP_STUCK_HIGH || fsm->phys_down || fsm->pending_phys_click) {
		fsm->stats.cap_suppressed_by_phys++;
		return MEIZU_MBACK_EVT_NONE;
	}
	if (gf_key_id != MEIZU_GF_KEY_ID_BACK && gf_key_id != MEIZU_GF_NAV_CLICK) {
		return MEIZU_MBACK_EVT_NONE;
	}

	if (fsm->pending_light_tap &&
	    now_ms >= fsm->pending_tap_up_ms &&
	    (now_ms - fsm->pending_tap_up_ms) <= fsm->policy.dbl_tap_window_ms) {
		fsm->pending_light_tap = false;
		out = MEIZU_MBACK_EVT_REACHABILITY;
	} else {
		fsm->pending_light_tap = true;
		fsm->pending_tap_up_ms = now_ms;
	}

	if (out != MEIZU_MBACK_EVT_NONE) {
		meizu_mback_record_event(fsm, out);
	}
	return out;
}

#ifdef __cplusplus
}
#endif

#endif /* _MTK_PRO7_SPI_MBACK_LOGIC_H_ */

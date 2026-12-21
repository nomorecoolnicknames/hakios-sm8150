/*
 * mtk_pro7_spi.c -- XNU-8796 bsd/dev/ polled-PIO SPI0 master driver for
 *   Meizu PRO 7 (MT6757CD) SPI0 @ 0x1100A000.
 *
 * Strictly opt-in via boot-arg `meizu_spi=1` (default 0 -> ZERO MMIO/GPIO writes).
 * Optional clock/pin bring-up behind `meizu_spi_clks=1` (default 0; LK/preloader
 * leaves SPI0 pins/clocks configured on stock boot).
 *
 * Verified against:
 *   - pro7s-stock-boot-dtb.dts: spi@1100a000 (L2786-2807), infracfg_ao@10001000 (L757-764)
 *   - pro7s-kernel-lts44: drivers/spi/mediatek/mt6757/{mtk_spi_hal.h, spi.c}
 *   - pro7s-kernel-lts44: drivers/clk/mediatek/clk-mt6757.c (L574-575, L838-842, L909-910)
 *   - pro7s-kernel-lts44: drivers/pinctrl/mediatek/{pinctrl-mt6757.c, pinctrl-mtk-mt6757.h}
 *
 * Target: ARMv8.0 Cortex-A53 (`-DKERNEL -mcpu=cortex-a53`, 0 PAN, 0 LSE).
 *
 * SPDX-License-Identifier: MIT
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_spi_mback_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static LCK_GRP_DECLARE(pro7_spi_lck_grp, "meizu-pro7-spi0");
static LCK_MTX_DECLARE(pro7_spi_lock, &pro7_spi_lck_grp);

static volatile uint32_t *g_spi0_mmio = NULL;
static volatile uint32_t *g_topckgen_mmio = NULL;
static volatile uint32_t *g_infracfg_mmio = NULL;
static volatile uint32_t *g_gpio_mmio = NULL;

static mtk_pro7_spi_ctx_t g_spi0_ctx;
static bool g_spi0_initialized = false;
static uint32_t g_spi0_boot_arg = 0u;
static uint32_t g_spi0_clks_arg = 0u;

static inline uint32_t
pro7_mmio_rd32(volatile uint32_t *base, uint32_t offset)
{
	uint32_t val;

	val = base[offset >> 2];
	__asm__ volatile("dsb ld" ::: "memory");
	return val;
}

static inline void
pro7_mmio_wr32(volatile uint32_t *base, uint32_t offset, uint32_t val)
{
	__asm__ volatile("dsb st" ::: "memory");
	base[offset >> 2] = val;
	__asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t
spi0_ops_rd32(void *opaque, uint32_t offset)
{
	volatile uint32_t *base = (volatile uint32_t *)opaque;

	if (base == NULL || offset >= MTK_PRO7_SPI0_MMIO_SIZE) {
		return 0u;
	}
	return pro7_mmio_rd32(base, offset);
}

static void
spi0_ops_wr32(void *opaque, uint32_t offset, uint32_t val)
{
	volatile uint32_t *base = (volatile uint32_t *)opaque;

	if (base == NULL || offset >= MTK_PRO7_SPI0_MMIO_SIZE) {
		return;
	}
	pro7_mmio_wr32(base, offset, val);
}

/*
 * Optional MT6757 SPI0 clock ungate + pinmux helper.
 * ONLY invoked when BOTH `meizu_spi=1` AND `meizu_spi_clks=1` are passed.
 *   - TOPCKGEN 0x10000000: CLK_CFG_2_CLR (0x68) clears SPI_SEL [17:16] & PDN [23]
 *     (selects safe 26 MHz clk26m parent 0), then pulses CLK_CFG_UPDATE (0x04) bit 10.
 *   - INFRACFG_AO 0x10001000: MODULE_SW_CG_1_CLR (0x8c) bit 1 ungates INFRACFG_AO_SPI0_CG.
 *   - GPIO 0x10005000: GPIO95..98 -> mode 1 (SPI0_MI/CSB/MO/CLK).
 */
static void
mtk_pro7_spi0_enable_clks_and_pins(void)
{
	uint32_t pins[4] = {
		MTK_PRO7_SPI0_PIN_MI,
		MTK_PRO7_SPI0_PIN_CS,
		MTK_PRO7_SPI0_PIN_MO,
		MTK_PRO7_SPI0_PIN_CLK
	};

	if (g_topckgen_mmio != NULL) {
		pro7_mmio_wr32(g_topckgen_mmio, MTK_PRO7_CLK_CFG_2_CLR,
		    MTK_PRO7_SPI_SEL_MASK | MTK_PRO7_SPI_SEL_PDN_BIT);
		pro7_mmio_wr32(g_topckgen_mmio, MTK_PRO7_CLK_CFG_UPDATE,
		    MTK_PRO7_CLK_CFG_UPDATE_SPI_BIT);
	}
	if (g_infracfg_mmio != NULL) {
		pro7_mmio_wr32(g_infracfg_mmio, MTK_PRO7_INFRA_SW_CG1_CLR,
		    MTK_PRO7_INFRA_SPI0_CG_BIT);
	}
	if (g_gpio_mmio != NULL) {
		for (size_t i = 0u; i < 4u; i++) {
			uint32_t pin = pins[i];
			uint32_t reg_ofs = MTK_PRO7_GPIO_MODE_BASE +
			    ((pin / 8u) * MTK_PRO7_GPIO_REG_STRIDE);
			uint32_t shift = (pin % 8u) * 4u;
			uint32_t mode = pro7_mmio_rd32(g_gpio_mmio, reg_ofs);

			mode = (mode & ~(0xfu << shift)) |
			    ((MTK_PRO7_SPI0_PIN_FUNC & 0xfu) << shift);
			pro7_mmio_wr32(g_gpio_mmio, reg_ofs, mode);
		}
	}
}

/* Kernel API consumed by mtk_pro7_mback_goodix.c */
bool mtk_pro7_spi0_is_enabled(void);
int  mtk_pro7_spi0_configure(const mtk_pro7_spi_timing_t *timing);
int  mtk_pro7_spi0_xfer(const uint8_t *tx, uint8_t *rx, size_t len);
int  mtk_pro7_spi0_probe_goodix(gf_pro7_probe_info_t *info);
void mtk_pro7_spi0_init(void);

bool
mtk_pro7_spi0_is_enabled(void)
{
	bool enabled;

	lck_mtx_lock(&pro7_spi_lock);
	enabled = g_spi0_initialized && g_spi0_ctx.enabled && (g_spi0_mmio != NULL);
	lck_mtx_unlock(&pro7_spi_lock);
	return enabled;
}

int
mtk_pro7_spi0_configure(const mtk_pro7_spi_timing_t *timing)
{
	int rc;

	lck_mtx_lock(&pro7_spi_lock);
	if (!g_spi0_initialized || !g_spi0_ctx.enabled) {
		lck_mtx_unlock(&pro7_spi_lock);
		return MTK_SPI_ERR_DISABLED;
	}
	rc = mtk_pro7_spi_configure(&g_spi0_ctx, timing);
	lck_mtx_unlock(&pro7_spi_lock);
	return rc;
}

int
mtk_pro7_spi0_xfer(const uint8_t *tx, uint8_t *rx, size_t len)
{
	int rc;

	lck_mtx_lock(&pro7_spi_lock);
	if (!g_spi0_initialized || !g_spi0_ctx.enabled) {
		lck_mtx_unlock(&pro7_spi_lock);
		return MTK_SPI_ERR_DISABLED;
	}
	rc = mtk_pro7_spi_xfer(&g_spi0_ctx, tx, rx, len, MTK_SPI_DEFAULT_POLL_LIMIT);
	lck_mtx_unlock(&pro7_spi_lock);
	return rc;
}

int
mtk_pro7_spi0_probe_goodix(gf_pro7_probe_info_t *info)
{
	int rc;

	lck_mtx_lock(&pro7_spi_lock);
	if (!g_spi0_initialized || !g_spi0_ctx.enabled) {
		lck_mtx_unlock(&pro7_spi_lock);
		return MTK_SPI_ERR_DISABLED;
	}
	rc = gf_pro7_probe_sensor(&g_spi0_ctx, info);
	lck_mtx_unlock(&pro7_spi_lock);
	return rc;
}

void
mtk_pro7_spi0_init(void)
{
	mtk_pro7_spi_timing_t goodix_timing;
	int rc;

	lck_mtx_lock(&pro7_spi_lock);
	if (g_spi0_initialized) {
		lck_mtx_unlock(&pro7_spi_lock);
		return;
	}

	g_spi0_boot_arg = 0u;
	g_spi0_clks_arg = 0u;
	(void)PE_parse_boot_argn("meizu_spi", &g_spi0_boot_arg, sizeof(g_spi0_boot_arg));
	(void)PE_parse_boot_argn("meizu_spi_clks", &g_spi0_clks_arg, sizeof(g_spi0_clks_arg));

	if (g_spi0_boot_arg == 0u) {
		mtk_pro7_spi_init(&g_spi0_ctx, false, NULL, NULL, NULL);
		g_spi0_initialized = true;
		lck_mtx_unlock(&pro7_spi_lock);
		printf("mtk_pro7_spi0: disabled (meizu_spi=0; zero MMIO/GPIO writes)\n");
		return;
	}

	g_spi0_mmio = (volatile uint32_t *)(uintptr_t)ml_io_map(
	    (vm_offset_t)MTK_PRO7_SPI0_BASE, (vm_size_t)MTK_PRO7_SPI0_MMIO_SIZE);
	if (g_spi0_mmio == NULL) {
		mtk_pro7_spi_init(&g_spi0_ctx, false, NULL, NULL, NULL);
		g_spi0_initialized = true;
		lck_mtx_unlock(&pro7_spi_lock);
		printf("mtk_pro7_spi0: ml_io_map(0x1100a000) failed\n");
		return;
	}

	if (g_spi0_clks_arg != 0u) {
		g_topckgen_mmio = (volatile uint32_t *)(uintptr_t)ml_io_map(
		    (vm_offset_t)MTK_PRO7_TOPCKGEN_BASE, 0x1000u);
		g_infracfg_mmio = (volatile uint32_t *)(uintptr_t)ml_io_map(
		    (vm_offset_t)MTK_PRO7_INFRACFG_AO_BASE, 0x1000u);
		g_gpio_mmio = (volatile uint32_t *)(uintptr_t)ml_io_map(
		    (vm_offset_t)MTK_PRO7_GPIO_BASE, 0x1000u);
		mtk_pro7_spi0_enable_clks_and_pins();
	}

	mtk_pro7_spi_init(&g_spi0_ctx, true, spi0_ops_rd32, spi0_ops_wr32,
	    (void *)(uintptr_t)g_spi0_mmio);
	mtk_pro7_spi_default_goodix_timing(&goodix_timing);
	if (g_spi0_clks_arg != 0u) {
		/* clk26m (26 MHz): high_time=13, low_time=13 -> 1.0 MHz safe probe */
		goodix_timing.high_time = 13u;
		goodix_timing.low_time = 13u;
	}

	rc = mtk_pro7_spi_configure(&g_spi0_ctx, &goodix_timing);
	g_spi0_initialized = true;
	lck_mtx_unlock(&pro7_spi_lock);

	printf("mtk_pro7_spi0: PIO master ready @ 0x1100a000 (clks=%u rc=%d)\n",
	    g_spi0_clks_arg, rc);
}

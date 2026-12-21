/*
 * mtk_meizu_fb.c
 *
 * XNU-8796 Primary Display Hardware Driver for Meizu PRO 7 (MT6757CD) & Meizu MX6 (MT6797).
 * Target path in XNU tree: bsd/dev/mtk_meizu_fb.c
 *
 * Integrates with MiniIOMobileFramebuffer.cpp (upstream HakiOS MTK branch) to provide:
 *   1. OVL0 per-pixel alpha clear (L0_CON.AEN=0, ALPHA=0xFF) so XNU BGRX8888 never blanks
 *   2. Double-buffered OVL_L0_ADDR (0xF40) scanout flipping with 32-px stride (4352 B) validation
 *   3. DISP_MUTEX shadow commit (MT6757 split MOD0/MOD1 @ 0x14025000 vs MT6797 @ 0x1401f000)
 *   4. Command-Mode DSI0 RAMWR (0x002c3909) + TE sync + DSI_START 0->1 flush (critical for PRO 7 AMOLED!)
 *   5. RDMA0 60 Hz FRAME_END VSYNC IRQ handler (W0C ~status acknowledge)
 *   6. Backlight control: PRO 7 Samsung AMOLED MIPI DCS 0x51 (+ HBM 0x53 & LUT 0x57), MX6 DISP_PWM @ 0x1100f000
 *
 * SAFETY: All hardware register writes are strictly gated behind opt-in boot-args:
 *   meizu_fb=0        (default OFF; 1 = PRO 7 MT6757 CMD mode, 2 = MX6 MT6797 VDO mode)
 *   meizu_fb_flip=0   (default OFF; 1 = enable double-buffered OVL_L0_ADDR flip)
 *   meizu_backlight=0 (default OFF; 1 = enable DCS 0x51 / DISP_PWM backlight writes)
 *   meizu_fb_te=1     (TE sync on DSI0 Command Mode when meizu_fb=1)
 *   meizu_fb_alpha=1  (clear OVL0 L0_CON.AEN when meizu_fb != 0)
 */

#include "mtk_meizu_display_logic.h"

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/vm_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void        IODelay(unsigned int microseconds);
#endif /* KERNEL && !MZ04_XNU_SHIM */

/* ============================================================================
 * Driver State & Boot-Arg Controls
 * ============================================================================ */

typedef struct {
	uint32_t               boot_meizu_fb;        /* 0=off, 1=PRO7(MT6757), 2=MX6(MT6797) */
	uint32_t               boot_meizu_fb_flip;   /* 0=off, 1=on */
	uint32_t               boot_meizu_backlight; /* 0=off, 1=on */
	uint32_t               boot_meizu_fb_te;     /* 1=TE sync enabled in CMD mode */
	uint32_t               boot_meizu_fb_alpha;  /* 1=clear OVL0 AEN bit on init */

	bool                   initialized;
	mtk_soc_disp_profile_t soc;
	mtk_disp_mmio_ops_t    mmio;
	mtk_rdma_vsync_state_t vsync;

	uint32_t               width;
	uint32_t               height;
	uint32_t               row_bytes;
	uint32_t               fb_pa[2];
	uint32_t               front_idx;
	bool                   flip_ready;
	uint64_t               present_count;
	uint8_t                last_backlight;

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
	volatile uint32_t     *va_ovl0;
	volatile uint32_t     *va_rdma0;
	volatile uint32_t     *va_dsi0;
	volatile uint32_t     *va_mutex;
	volatile uint32_t     *va_pwm;
#endif
} mtk_meizu_fb_ctx_t;

static mtk_meizu_fb_ctx_t g_fb_ctx = {
	.boot_meizu_fb        = 0U,
	.boot_meizu_fb_flip   = 0U,
	.boot_meizu_backlight = 0U,
	.boot_meizu_fb_te     = 1U,
	.boot_meizu_fb_alpha  = 1U,
	.initialized          = false,
};

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
static volatile uint32_t *
mtk_fb_phys_to_va(mtk_meizu_fb_ctx_t *ctx, uint64_t phys)
{
	uint64_t page = phys & ~0xFFFULL;
	uint32_t off  = (uint32_t)(phys & 0xFFFULL);
	volatile uint32_t *base = NULL;

	if (page == ctx->soc.ovl0_base)          base = ctx->va_ovl0;
	else if (page == ctx->soc.rdma0_base)    base = ctx->va_rdma0;
	else if (page == ctx->soc.dsi0_base)     base = ctx->va_dsi0;
	else if (page == ctx->soc.mutex_base)    base = ctx->va_mutex;
	else if (page == ctx->soc.disp_pwm_base) base = ctx->va_pwm;

	if (base == NULL) {
		return NULL;
	}
	return base + (off / 4U);
}

static uint32_t
mtk_fb_xnu_read32(void *c, uint64_t phys)
{
	volatile uint32_t *va = mtk_fb_phys_to_va((mtk_meizu_fb_ctx_t *)c, phys);
	return va != NULL ? *va : 0U;
}

static void
mtk_fb_xnu_write32(void *c, uint64_t phys, uint32_t val)
{
	volatile uint32_t *va = mtk_fb_phys_to_va((mtk_meizu_fb_ctx_t *)c, phys);
	if (va != NULL) {
		*va = val;
	}
}

static void
mtk_fb_xnu_udelay(void *c, uint32_t us)
{
	(void)c;
	IODelay(us);
}

static void
mtk_fb_xnu_dsb(void *c)
{
	(void)c;
	__asm__ volatile("dsb sy" ::: "memory");
}

static uint64_t
mtk_fb_now_ns(void)
{
	uint64_t abstime = mach_absolute_time();
	uint64_t ns = 0ULL;
	absolutetime_to_nanoseconds(abstime, &ns);
	return ns;
}
#else
static uint64_t
mtk_fb_now_ns(void)
{
	return (g_fb_ctx.vsync.vsync_count + 1ULL) * 16666667ULL; /* 60 Hz synthetic timestamp */
}
#endif

/* ============================================================================
 * Public Configuration / Testing Hooks
 * ============================================================================ */

void
mtk_meizu_fb_reset_for_test(uint32_t meizu_fb,
                            uint32_t meizu_fb_flip,
                            uint32_t meizu_backlight,
                            uint32_t meizu_fb_te,
                            const mtk_disp_mmio_ops_t *mmio_override)
{
	uint8_t *p = (uint8_t *)&g_fb_ctx;
	size_t i;
	for (i = 0U; i < sizeof(g_fb_ctx); i++) {
		p[i] = 0U;
	}
	g_fb_ctx.boot_meizu_fb        = meizu_fb;
	g_fb_ctx.boot_meizu_fb_flip   = meizu_fb_flip;
	g_fb_ctx.boot_meizu_backlight = meizu_backlight;
	g_fb_ctx.boot_meizu_fb_te     = meizu_fb_te;
	g_fb_ctx.boot_meizu_fb_alpha  = 1U;
	if (mmio_override != NULL) {
		g_fb_ctx.mmio = *mmio_override;
	}
}

/* ============================================================================
 * MiniIOMobileFramebuffer.cpp Integration API
 * ============================================================================ */

/* Initialize Meizu primary display hardware driver.
 * Returns:
 *   0  if cleanly initialized (or cleanly disabled when meizu_fb=0)
 *  <0  on mapping or parameter error
 */
int
mtk_meizu_fb_init(uint64_t fb_phys,
                  uint32_t width,
                  uint32_t height,
                  uint32_t row_bytes,
                  uint64_t vram_size)
{
	uint32_t expected_stride;
	uint64_t frame_bytes;

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
	(void)PE_parse_boot_argn("meizu_fb", &g_fb_ctx.boot_meizu_fb, sizeof(g_fb_ctx.boot_meizu_fb));
	(void)PE_parse_boot_argn("meizu_fb_flip", &g_fb_ctx.boot_meizu_fb_flip, sizeof(g_fb_ctx.boot_meizu_fb_flip));
	(void)PE_parse_boot_argn("meizu_backlight", &g_fb_ctx.boot_meizu_backlight, sizeof(g_fb_ctx.boot_meizu_backlight));
	(void)PE_parse_boot_argn("meizu_fb_te", &g_fb_ctx.boot_meizu_fb_te, sizeof(g_fb_ctx.boot_meizu_fb_te));
	(void)PE_parse_boot_argn("meizu_fb_alpha", &g_fb_ctx.boot_meizu_fb_alpha, sizeof(g_fb_ctx.boot_meizu_fb_alpha));
#endif

	/* STRICT SAFETY GATE: Zero MMIO touches unless meizu_fb=1 or meizu_fb=2 */
	if (g_fb_ctx.boot_meizu_fb != 1U && g_fb_ctx.boot_meizu_fb != 2U) {
		g_fb_ctx.initialized = false;
		return 0;
	}

	if (width == 0U || height == 0U || row_bytes == 0U || fb_phys == 0ULL) {
		return -22; /* EINVAL */
	}

	g_fb_ctx.soc = mtk_disp_get_soc_profile(
		g_fb_ctx.boot_meizu_fb == 2U ? MTK_SOC_MT6797_MX6 : MTK_SOC_MT6757_PRO7);

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
	g_fb_ctx.va_ovl0  = (volatile uint32_t *)ml_io_map((vm_offset_t)g_fb_ctx.soc.ovl0_base, 0x1000U);
	g_fb_ctx.va_rdma0 = (volatile uint32_t *)ml_io_map((vm_offset_t)g_fb_ctx.soc.rdma0_base, 0x1000U);
	g_fb_ctx.va_dsi0  = (volatile uint32_t *)ml_io_map((vm_offset_t)g_fb_ctx.soc.dsi0_base, 0x1000U);
	g_fb_ctx.va_mutex = (volatile uint32_t *)ml_io_map((vm_offset_t)g_fb_ctx.soc.mutex_base, 0x1000U);
	g_fb_ctx.va_pwm   = (volatile uint32_t *)ml_io_map((vm_offset_t)g_fb_ctx.soc.disp_pwm_base, 0x1000U);
	if (g_fb_ctx.va_ovl0 == NULL || g_fb_ctx.va_rdma0 == NULL ||
	    g_fb_ctx.va_dsi0 == NULL || g_fb_ctx.va_mutex == NULL) {
		return -12; /* ENOMEM */
	}
	g_fb_ctx.mmio.ctx     = &g_fb_ctx;
	g_fb_ctx.mmio.read32  = mtk_fb_xnu_read32;
	g_fb_ctx.mmio.write32 = mtk_fb_xnu_write32;
	g_fb_ctx.mmio.udelay  = mtk_fb_xnu_udelay;
	g_fb_ctx.mmio.dsb     = mtk_fb_xnu_dsb;
#else
	if (g_fb_ctx.mmio.read32 == NULL || g_fb_ctx.mmio.write32 == NULL) {
		return -19; /* ENODEV */
	}
#endif

	g_fb_ctx.width     = width;
	g_fb_ctx.height    = height;
	expected_stride    = mtk_disp_stride_align32(width, 4U);
	g_fb_ctx.row_bytes = (row_bytes >= expected_stride) ? row_bytes : expected_stride;

	/* Fix LK per-pixel alpha hazard on OVL0 L0_CON so BGRX8888 renders opaquely */
	if (g_fb_ctx.boot_meizu_fb_alpha != 0U) {
		(void)mtk_ovl_clear_layer_alpha(&g_fb_ctx.mmio, g_fb_ctx.soc.ovl0_base, 0U);
	}

	/* Set up double-buffered OVL_L0_ADDR flipping if opted in and VRAM fits 2 frames */
	frame_bytes = ((uint64_t)g_fb_ctx.row_bytes * (uint64_t)height + 0xFFFULL) & ~0xFFFULL;
	g_fb_ctx.fb_pa[0]   = (uint32_t)fb_phys;
	g_fb_ctx.fb_pa[1]   = (uint32_t)(fb_phys + frame_bytes);
	g_fb_ctx.front_idx  = 0U;
	g_fb_ctx.flip_ready = (g_fb_ctx.boot_meizu_fb_flip != 0U)
	                   && (vram_size >= 2ULL * frame_bytes);

	/* Configure MUTEX0 module membership for primary path */
	if (g_fb_ctx.soc.mutex_v2_split_mod) {
		/* PRO 7 MT6757 Command Mode: OVL0 + RDMA0 + DSI0, single SOF, DSI0 EOF */
		mtk_mutex_configure(&g_fb_ctx.mmio, &g_fb_ctx.soc, 0U,
		                    MT6757_MUTEX_MOD0_OVL0 | MT6757_MUTEX_MOD0_RDMA0,
		                    MT6757_MUTEX_MOD1_DSI0,
		                    MTK_MUTEX_SOF_SINGLE,
		                    MTK_MUTEX_SOF_DSI0);
	} else {
		/* MX6 MT6797 Video Mode: OVL0 + RDMA0, DSI0 SOF/EOF */
		mtk_mutex_configure(&g_fb_ctx.mmio, &g_fb_ctx.soc, 0U,
		                    MT6797_MUTEX_MOD_OVL0 | MT6797_MUTEX_MOD_RDMA0,
		                    0U,
		                    MTK_MUTEX_SOF_DSI0,
		                    MTK_MUTEX_SOF_DSI0);
	}

	/* Arm RDMA0 60 Hz VSYNC interrupts (FRAME_END + underflow monitoring) */
	mtk_rdma_enable_vsync_irq(&g_fb_ctx.mmio, g_fb_ctx.soc.rdma0_base, true);

	g_fb_ctx.initialized = true;
	return 0;
}

/* Called by MiniIOMobileFramebuffer::present() after pixels are written into back buffer.
 * - On MX6 (Video Mode): flips OVL0_L0_ADDR (if flip_ready) + commits MUTEX0.
 * - On PRO 7 (Command Mode): flips OVL0_L0_ADDR (if flip_ready) + flushes DSI0 via
 *   RAMWR (0x002c3909/29) + MUTEX0 commit + DSI_START 0->1 with TE sync!
 */
int
mtk_meizu_fb_present(uint32_t next_phys_addr)
{
	uint32_t target_pa;

	if (!g_fb_ctx.initialized || g_fb_ctx.boot_meizu_fb == 0U) {
		return 0;
	}

	if (g_fb_ctx.flip_ready) {
		if (next_phys_addr != 0U) {
			target_pa = next_phys_addr;
		} else {
			g_fb_ctx.front_idx ^= 1U;
			target_pa = g_fb_ctx.fb_pa[g_fb_ctx.front_idx];
		}
		mtk_ovl_flip_layer0_addr(&g_fb_ctx.mmio, g_fb_ctx.soc.ovl0_base, target_pa);
	}

	if (g_fb_ctx.soc.primary_dsi_mode == MTK_DSI_MODE_CMD) {
		if (!mtk_dsi_cmd_mode_flush(&g_fb_ctx.mmio,
		                            &g_fb_ctx.soc,
		                            0U,
		                            g_fb_ctx.soc.dsi0_base,
		                            g_fb_ctx.boot_meizu_fb_te != 0U)) {
			return -110; /* ETIMEDOUT */
		}
	} else {
		mtk_mutex_commit_and_enable(&g_fb_ctx.mmio, &g_fb_ctx.soc, 0U);
	}

	g_fb_ctx.present_count++;
	return 0;
}

/* RDMA0 IRQ handler (PRO 7 SPI 0xC0 / MX6 SPI 0xD9). Returns 1 if VSYNC occurred. */
int
mtk_meizu_fb_vsync_irq(void)
{
	if (!g_fb_ctx.initialized || g_fb_ctx.boot_meizu_fb == 0U) {
		return 0;
	}
	return mtk_rdma_handle_irq(&g_fb_ctx.mmio,
	                           g_fb_ctx.soc.rdma0_base,
	                           mtk_fb_now_ns(),
	                           &g_fb_ctx.vsync) ? 1 : 0;
}

/* Primary display backlight control (strictly gated behind meizu_fb!=0 && meizu_backlight=1). */
int
mtk_meizu_fb_set_backlight(uint8_t level_0_255)
{
	if (!g_fb_ctx.initialized || g_fb_ctx.boot_meizu_fb == 0U || g_fb_ctx.boot_meizu_backlight == 0U) {
		return 0;
	}
	if (!mtk_primary_set_backlight(&g_fb_ctx.mmio, &g_fb_ctx.soc, level_0_255)) {
		return -5; /* EIO */
	}
	g_fb_ctx.last_backlight = level_0_255;
	return 0;
}

/* PRO 7 Samsung d53g High Brightness Mode (DCS 0x53) & Color LUT (DCS 0x57). */
int
mtk_meizu_fb_set_hbm(int enable)
{
	if (!g_fb_ctx.initialized || g_fb_ctx.boot_meizu_fb != 1U || g_fb_ctx.boot_meizu_backlight == 0U) {
		return 0;
	}
	return mtk_pro7_d53g_set_hbm(&g_fb_ctx.mmio, g_fb_ctx.soc.dsi0_base, enable != 0) ? 0 : -5;
}

int
mtk_meizu_fb_set_lut(uint8_t lut_mode)
{
	if (!g_fb_ctx.initialized || g_fb_ctx.boot_meizu_fb != 1U || g_fb_ctx.boot_meizu_backlight == 0U) {
		return 0;
	}
	return mtk_pro7_d53g_set_lut(&g_fb_ctx.mmio, g_fb_ctx.soc.dsi0_base, lut_mode) ? 0 : -5;
}

/* Read-only telemetry for MiniIOMobileFramebuffer & tests */
void
mtk_meizu_fb_get_stats(mtk_rdma_vsync_state_t *vsync_out,
                       uint64_t *present_out,
                       uint32_t *front_pa_out)
{
	if (vsync_out != NULL) {
		*vsync_out = g_fb_ctx.vsync;
	}
	if (present_out != NULL) {
		*present_out = g_fb_ctx.present_count;
	}
	if (front_pa_out != NULL) {
		*front_pa_out = g_fb_ctx.fb_pa[g_fb_ctx.front_idx];
	}
}

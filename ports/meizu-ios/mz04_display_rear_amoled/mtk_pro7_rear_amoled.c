/*
 * mtk_pro7_rear_amoled.c
 *
 * WORLD-FIRST XNU-8796 Driver for the Meizu PRO 7 Rear 1.91" AMOLED Sub-Display!
 * Target path in XNU tree: bsd/dev/mtk_pro7_rear_amoled.c
 *
 * Hardware verified from pro7s-stock-boot-dtb.dts & pro7s-kernel-lts44:
 *   Panel:    RM67162 240x536 AMOLED (rm67162_hvga_vdo_m1791), 20x42 mm, 320 dpi
 *   Pipeline: OVL1 (0x1400c000) -> RDMA1 (0x14010000) -> DSI1 (0x14023000) via MUTEX1 (0x14025000)
 *   Mode:     MIPI DSI Command Mode (2-lane, 200 MHz PLL), DCS 0x51 brightness [10..255]
 *
 * Character Device: /dev/meizu-rear-fb (mode 0666)
 *   - write(): raw 257,280 B (RGB565) or 514,560 B (BGRA8888) full frame -> immediate present
 *   - ioctl():
 *       MEIZU_REAR_IOC_INFO           - query panel geometry, power, brightness, shift, bases
 *       MEIZU_REAR_IOC_BLIT_RGB565    - blit/rotate RGB565 region & present via DSI1
 *       MEIZU_REAR_IOC_BLIT_BGRA8888  - convert/blit/rotate BGRA8888 region & present via DSI1
 *       MEIZU_REAR_IOC_SET_BRIGHTNESS - MIPI DCS 0x51 brightness (clamped 10..255, or 0)
 *       MEIZU_REAR_IOC_SET_POWER      - 0=OFF (0x28+0x10), 1=ON (init/wake), 2=IDLE_DIM
 *       MEIZU_REAR_IOC_DRAW_STANDBY   - render iOS StandBy clock/battery/pill/selfie + pixel-shift
 *
 * STRICT SAFETY GATE:
 *   meizu_rear_amoled=0 (DEFAULT): ZERO hardware MMIO writes, ZERO PMIC/GPIO writes!
 *   meizu_rear_amoled=1: enables OVL1/RDMA1/MUTEX1/DSI1 MMIO present & DCS commands
 *   meizu_rear_init=0   (DEFAULT): preserves LK panel initialization; set =1 to push 19-entry RM67162 init table
 */

#include "mtk_meizu_display_logic.h"

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/vm_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/uio.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void        IODelay(unsigned int microseconds);
extern addr64_t    kvtophys(vm_offset_t addr);
#else
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef EIO
#define EIO    5
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
#ifndef ENOMEM
#define ENOMEM 12
#endif
#ifndef EFAULT
#define EFAULT 14
#endif
#endif /* KERNEL && !MZ04_XNU_SHIM */

/* ============================================================================
 * Driver State & Double-Buffered Contiguous Framebuffers (2 x 240x536 RGB565)
 * ============================================================================ */

/* Static 4 KiB-aligned ping-pong framebuffers (2 x 257,280 B = 514,560 B total).
 * Zero runtime heap allocations in fast present path!
 */
static uint16_t g_rear_fb_buf[2][MEIZU_REAR_PIXELS] __attribute__((aligned(4096)));

typedef struct {
	uint32_t               boot_rear_enable; /* meizu_rear_amoled=1 required for any HW write */
	uint32_t               boot_rear_init;   /* meizu_rear_init=1 pushes 19-entry RM67162 init */
	uint32_t               boot_rear_te;     /* meizu_rear_te=0 default (dsi_te_1 disabled in DTB!) */

	bool                   initialized;
	mtk_soc_disp_profile_t soc;
	mtk_disp_mmio_ops_t    mmio;
	mtk_rear_burnin_pm_t   pm;

	uint32_t               front_idx;
	uint32_t               fb_pa[2];
	uint32_t               frame_count;
	uint32_t               fmt;
	int32_t                last_shift_x;
	int32_t                last_shift_y;
	uint32_t               last_apl;

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
	volatile uint32_t     *va_ovl1;
	volatile uint32_t     *va_rdma1;
	volatile uint32_t     *va_dsi1;
	volatile uint32_t     *va_mutex;
	lck_mtx_t             *lock;
	int                    major;
	void                  *devfs_node;
#endif
} mtk_rear_dev_t;

static mtk_rear_dev_t g_rear = {
	.boot_rear_enable = 0U,
	.boot_rear_init   = 0U,
	.boot_rear_te     = 0U,
	.initialized      = false,
};

/* Clean D-cache lines for DMA visibility by OVL1 SMI port */
static void
mtk_rear_dcache_clean(const void *buf, size_t len)
{
#if defined(__aarch64__) && defined(KERNEL)
	uintptr_t p   = (uintptr_t)buf & ~(uintptr_t)63U;
	uintptr_t end = (uintptr_t)buf + len;
	while (p < end) {
		__asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
		p += 64U;
	}
	__asm__ volatile("dsb sy" ::: "memory");
#else
	(void)buf;
	(void)len;
#endif
}

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
static volatile uint32_t *
mtk_rear_phys_to_va(mtk_rear_dev_t *d, uint64_t phys)
{
	uint64_t page = phys & ~0xFFFULL;
	uint32_t off  = (uint32_t)(phys & 0xFFFULL);
	volatile uint32_t *base = NULL;

	if (page == d->soc.ovl1_base)       base = d->va_ovl1;
	else if (page == d->soc.rdma1_base) base = d->va_rdma1;
	else if (page == d->soc.dsi1_base)  base = d->va_dsi1;
	else if (page == d->soc.mutex_base) base = d->va_mutex;

	return base != NULL ? (base + (off / 4U)) : NULL;
}

static uint32_t
mtk_rear_xnu_read32(void *c, uint64_t phys)
{
	volatile uint32_t *va = mtk_rear_phys_to_va((mtk_rear_dev_t *)c, phys);
	return va != NULL ? *va : 0U;
}

static void
mtk_rear_xnu_write32(void *c, uint64_t phys, uint32_t val)
{
	volatile uint32_t *va = mtk_rear_phys_to_va((mtk_rear_dev_t *)c, phys);
	if (va != NULL) {
		*va = val;
	}
}

static void
mtk_rear_xnu_udelay(void *c, uint32_t us)
{
	(void)c;
	IODelay(us);
}

static void
mtk_rear_xnu_dsb(void *c)
{
	(void)c;
	__asm__ volatile("dsb sy" ::: "memory");
}
#endif

/* ============================================================================
 * Core Operations (Shared by XNU cdevsw & Host Test Harness)
 * ============================================================================ */

void
mtk_pro7_rear_reset_for_test(uint32_t rear_enable,
                             uint32_t rear_init,
                             uint32_t rear_te,
                             uint32_t fake_pa0,
                             uint32_t fake_pa1,
                             const mtk_disp_mmio_ops_t *mmio_override)
{
	uint8_t *p = (uint8_t *)&g_rear;
	size_t i;
	for (i = 0U; i < sizeof(g_rear); i++) {
		p[i] = 0U;
	}
	g_rear.boot_rear_enable = rear_enable;
	g_rear.boot_rear_init   = rear_init;
	g_rear.boot_rear_te     = rear_te;
	g_rear.fb_pa[0]         = fake_pa0 != 0U ? fake_pa0 : 0x7A000000U;
	g_rear.fb_pa[1]         = fake_pa1 != 0U ? fake_pa1 : 0x7A080000U;
	if (mmio_override != NULL) {
		g_rear.mmio = *mmio_override;
	}
}

static int
mtk_rear_present_buffer(uint32_t buf_idx)
{
	mtk_rear_canvas_t canvas;
	uint32_t          apl;

	canvas.fb_rgb565 = g_rear_fb_buf[buf_idx & 1U];
	canvas.width     = MEIZU_REAR_WIDTH;
	canvas.height    = MEIZU_REAR_HEIGHT;
	apl              = mtk_rear_compute_apl(&canvas);
	g_rear.last_apl  = apl;

	mtk_rear_dcache_clean(g_rear_fb_buf[buf_idx & 1U], MEIZU_REAR_RGB565_BYTES);

	/* STRICT SAFETY GATE: Only touch OVL1/MUTEX1/DSI1 if meizu_rear_amoled=1 */
	if (g_rear.boot_rear_enable != 0U) {
		if (!mtk_rm67162_present_frame(&g_rear.mmio,
		                               &g_rear.soc,
		                               g_rear.fb_pa[buf_idx & 1U],
		                               true,
		                               g_rear.boot_rear_te != 0U)) {
			return EIO;
		}
	}

	g_rear.front_idx = buf_idx & 1U;
	g_rear.frame_count++;
	return 0;
}

int
mtk_pro7_rear_init(void)
{
#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
	(void)PE_parse_boot_argn("meizu_rear_amoled", &g_rear.boot_rear_enable, sizeof(g_rear.boot_rear_enable));
	(void)PE_parse_boot_argn("meizu_rear_init", &g_rear.boot_rear_init, sizeof(g_rear.boot_rear_init));
	(void)PE_parse_boot_argn("meizu_rear_te", &g_rear.boot_rear_te, sizeof(g_rear.boot_rear_te));
#endif

	g_rear.soc = mtk_disp_get_soc_profile(MTK_SOC_MT6757_PRO7);
	g_rear.fmt = MEIZU_REAR_FMT_RGB565;
	mtk_rear_burnin_pm_init(&g_rear.pm, 128U);

	/* Clear both ping-pong buffers to true AMOLED black */
	{
		mtk_rear_canvas_t c0 = { g_rear_fb_buf[0], MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
		mtk_rear_canvas_t c1 = { g_rear_fb_buf[1], MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
		mtk_rear_clear(&c0, 0U);
		mtk_rear_clear(&c1, 0U);
	}

	/* STRICT SAFETY GATE: If meizu_rear_amoled=0, do NOT map or touch any HW register! */
	if (g_rear.boot_rear_enable == 0U) {
		g_rear.initialized = true;
		return 0;
	}

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
	g_rear.va_ovl1  = (volatile uint32_t *)ml_io_map((vm_offset_t)g_rear.soc.ovl1_base, 0x1000U);
	g_rear.va_rdma1 = (volatile uint32_t *)ml_io_map((vm_offset_t)g_rear.soc.rdma1_base, 0x1000U);
	g_rear.va_dsi1  = (volatile uint32_t *)ml_io_map((vm_offset_t)g_rear.soc.dsi1_base, 0x1000U);
	g_rear.va_mutex = (volatile uint32_t *)ml_io_map((vm_offset_t)g_rear.soc.mutex_base, 0x1000U);
	if (g_rear.va_ovl1 == NULL || g_rear.va_rdma1 == NULL ||
	    g_rear.va_dsi1 == NULL || g_rear.va_mutex == NULL) {
		return ENOMEM;
	}
	g_rear.fb_pa[0]     = (uint32_t)kvtophys((vm_offset_t)&g_rear_fb_buf[0][0]);
	g_rear.fb_pa[1]     = (uint32_t)kvtophys((vm_offset_t)&g_rear_fb_buf[1][0]);
	g_rear.mmio.ctx     = &g_rear;
	g_rear.mmio.read32  = mtk_rear_xnu_read32;
	g_rear.mmio.write32 = mtk_rear_xnu_write32;
	g_rear.mmio.udelay  = mtk_rear_xnu_udelay;
	g_rear.mmio.dsb     = mtk_rear_xnu_dsb;
#else
	if (g_rear.mmio.read32 == NULL || g_rear.mmio.write32 == NULL) {
		return ENODEV;
	}
#endif

	if (g_rear.boot_rear_init != 0U) {
		if (!mtk_rm67162_init(&g_rear.mmio, g_rear.soc.dsi1_base)) {
			return EIO;
		}
	}

	g_rear.initialized = true;
	return 0;
}

/* Core ioctl dispatcher (invoked by XNU cdevsw ioctl and host tests) */
int
mtk_pro7_rear_handle_ioctl(uint32_t cmd, void *data, const void *host_pixel_buf)
{
	uint32_t back_idx = g_rear.front_idx ^ 1U;
	mtk_rear_canvas_t canvas;

	if (!g_rear.initialized || data == NULL) {
		return EINVAL;
	}

	canvas.fb_rgb565 = g_rear_fb_buf[back_idx];
	canvas.width     = MEIZU_REAR_WIDTH;
	canvas.height    = MEIZU_REAR_HEIGHT;

	switch (cmd) {
	case MEIZU_REAR_IOC_INFO: {
		meizu_rear_info_t *info = (meizu_rear_info_t *)data;
		info->width        = MEIZU_REAR_WIDTH;
		info->height       = MEIZU_REAR_HEIGHT;
		info->dpi          = MEIZU_REAR_DPI;
		info->fmt          = g_rear.fmt;
		info->brightness   = g_rear.pm.effective_bl;
		info->power_state  = (uint32_t)g_rear.pm.power_state;
		info->frame_count  = g_rear.frame_count;
		info->shift_x      = g_rear.last_shift_x;
		info->shift_y      = g_rear.last_shift_y;
		info->avg_luma_255 = g_rear.last_apl;
		info->ovl1_base    = g_rear.soc.ovl1_base;
		info->rdma1_base   = g_rear.soc.rdma1_base;
		info->dsi1_base    = g_rear.soc.dsi1_base;
		info->hw_enabled   = g_rear.boot_rear_enable != 0U ? 1U : 0U;
		info->reserved     = 0U;
		return 0;
	}

	case MEIZU_REAR_IOC_BLIT_RGB565: {
		const meizu_rear_blit_req_t *req = (const meizu_rear_blit_req_t *)data;
		const uint16_t *src = (const uint16_t *)host_pixel_buf;
		uint32_t stride_px;
		if (src == NULL || req->width == 0U || req->height == 0U ||
		    req->width > MEIZU_REAR_WIDTH || req->height > MEIZU_REAR_HEIGHT) {
			return EINVAL;
		}
		stride_px = (req->stride_bytes >= (uint32_t)req->width * 2U)
		          ? (req->stride_bytes / 2U) : (uint32_t)req->width;
		/* Copy previous front buffer for partial updates, then blit region */
		if (req->dst_x != 0U || req->dst_y != 0U ||
		    req->width != MEIZU_REAR_WIDTH || req->height != MEIZU_REAR_HEIGHT) {
			uint32_t i;
			for (i = 0U; i < MEIZU_REAR_PIXELS; i++) {
				g_rear_fb_buf[back_idx][i] = g_rear_fb_buf[g_rear.front_idx][i];
			}
		}
		mtk_rear_blit_rgb565(&canvas, src, req->width, req->height, stride_px,
		                     (int32_t)req->dst_x, (int32_t)req->dst_y,
		                     (meizu_rear_rot_t)req->rotation);
		g_rear.fmt = MEIZU_REAR_FMT_RGB565;
		return mtk_rear_present_buffer(back_idx);
	}

	case MEIZU_REAR_IOC_BLIT_BGRA8888: {
		const meizu_rear_blit_req_t *req = (const meizu_rear_blit_req_t *)data;
		const uint32_t *src = (const uint32_t *)host_pixel_buf;
		uint32_t stride_px;
		if (src == NULL || req->width == 0U || req->height == 0U ||
		    req->width > MEIZU_REAR_WIDTH || req->height > MEIZU_REAR_HEIGHT) {
			return EINVAL;
		}
		stride_px = (req->stride_bytes >= (uint32_t)req->width * 4U)
		          ? (req->stride_bytes / 4U) : (uint32_t)req->width;
		mtk_rear_blit_bgra8888(&canvas, src, req->width, req->height, stride_px,
		                       (int32_t)req->dst_x, (int32_t)req->dst_y,
		                       (meizu_rear_rot_t)req->rotation);
		g_rear.fmt = MEIZU_REAR_FMT_BGRA8888;
		return mtk_rear_present_buffer(back_idx);
	}

	case MEIZU_REAR_IOC_SET_BRIGHTNESS: {
		uint32_t level = *(const uint32_t *)data;
		uint8_t  applied = mtk_rm67162_clamp_brightness(level);
		g_rear.pm.active_bl    = applied;
		g_rear.pm.effective_bl = applied;
		if (g_rear.boot_rear_enable != 0U) {
			if (!mtk_rm67162_set_brightness(&g_rear.mmio, g_rear.soc.dsi1_base, level, &applied)) {
				return EIO;
			}
			g_rear.pm.effective_bl = applied;
		}
		return 0;
	}

	case MEIZU_REAR_IOC_SET_POWER: {
		uint32_t pwr = *(const uint32_t *)data;
		if (pwr > MEIZU_REAR_POWER_IDLE_DIM) {
			return EINVAL;
		}
		g_rear.pm.power_state = (meizu_rear_power_t)pwr;
		if (pwr == MEIZU_REAR_POWER_OFF) {
			g_rear.pm.effective_bl = 0U;
			if (g_rear.boot_rear_enable != 0U) {
				if (!mtk_rm67162_suspend(&g_rear.mmio, g_rear.soc.dsi1_base)) {
					return EIO;
				}
			}
		} else if (pwr == MEIZU_REAR_POWER_IDLE_DIM) {
			g_rear.pm.effective_bl = g_rear.pm.dim_bl;
			if (g_rear.boot_rear_enable != 0U) {
				if (!mtk_rm67162_set_brightness(&g_rear.mmio, g_rear.soc.dsi1_base,
				                                g_rear.pm.dim_bl, NULL)) {
					return EIO;
				}
			}
		} else {
			g_rear.pm.effective_bl = g_rear.pm.active_bl;
			if (g_rear.boot_rear_enable != 0U) {
				if (g_rear.boot_rear_init != 0U) {
					if (!mtk_rm67162_init(&g_rear.mmio, g_rear.soc.dsi1_base)) {
						return EIO;
					}
				}
				if (!mtk_rm67162_set_brightness(&g_rear.mmio, g_rear.soc.dsi1_base,
				                                g_rear.pm.active_bl, NULL)) {
					return EIO;
				}
			}
		}
		return 0;
	}

	case MEIZU_REAR_IOC_DRAW_STANDBY: {
		const meizu_rear_standby_req_t *req = (const meizu_rear_standby_req_t *)data;
		mtk_rear_compute_pixel_shift(req->tick / 10U, &g_rear.last_shift_x, &g_rear.last_shift_y);
		mtk_rear_render_standby(&canvas, req, NULL, NULL, 0U, 0U);
		return mtk_rear_present_buffer(back_idx);
	}

	default:
		return EINVAL;
	}
}

/* Direct framebuffer inspection helper for host unit tests */
const uint16_t *
mtk_pro7_rear_get_front_fb(void)
{
	return g_rear_fb_buf[g_rear.front_idx & 1U];
}

/* ============================================================================
 * XNU-8796 Character Device Interface (/dev/meizu-rear-fb, mode 0666)
 * ============================================================================ */

#if defined(KERNEL) && !defined(MZ04_XNU_SHIM)
static int
rear_cdev_open(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev; (void)flags; (void)devtype; (void)p;
	return g_rear.initialized ? 0 : ENODEV;
}

static int
rear_cdev_close(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev; (void)flags; (void)devtype; (void)p;
	return 0;
}

static int
rear_cdev_write(dev_t dev, struct uio *uio, int ioflag)
{
	user_ssize_t resid = uio_resid(uio);
	uint32_t     back_idx;
	int          err;
	(void)dev; (void)ioflag;

	if (!g_rear.initialized) {
		return ENODEV;
	}
	if (resid != (user_ssize_t)MEIZU_REAR_RGB565_BYTES &&
	    resid != (user_ssize_t)MEIZU_REAR_BGRA_BYTES) {
		return EINVAL;
	}

	lck_mtx_lock(g_rear.lock);
	back_idx = g_rear.front_idx ^ 1U;

	if (resid == (user_ssize_t)MEIZU_REAR_RGB565_BYTES) {
		err = uiomove((caddr_t)g_rear_fb_buf[back_idx], (int)MEIZU_REAR_RGB565_BYTES, uio);
		if (err == 0) {
			g_rear.fmt = MEIZU_REAR_FMT_RGB565;
			err = mtk_rear_present_buffer(back_idx);
		}
	} else {
		/* Stream BGRA8888 line-by-line (240 px = 960 B stack buffer) -> RGB565 */
		uint32_t line_buf[MEIZU_REAR_WIDTH];
		uint32_t y;
		err = 0;
		for (y = 0U; y < MEIZU_REAR_HEIGHT && err == 0; y++) {
			err = uiomove((caddr_t)line_buf, (int)(MEIZU_REAR_WIDTH * 4U), uio);
			if (err == 0) {
				uint32_t x;
				uint16_t *dst = &g_rear_fb_buf[back_idx][y * MEIZU_REAR_WIDTH];
				for (x = 0U; x < MEIZU_REAR_WIDTH; x++) {
					dst[x] = mtk_bgra8888_to_rgb565(line_buf[x]);
				}
			}
		}
		if (err == 0) {
			g_rear.fmt = MEIZU_REAR_FMT_BGRA8888;
			err = mtk_rear_present_buffer(back_idx);
		}
	}
	lck_mtx_unlock(g_rear.lock);
	return err;
}

static int
rear_cdev_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag, struct proc *p)
{
	int err;
	(void)dev; (void)fflag; (void)p;

	lck_mtx_lock(g_rear.lock);
	if (cmd == MEIZU_REAR_IOC_BLIT_RGB565 || cmd == MEIZU_REAR_IOC_BLIT_BGRA8888) {
		/* Copy user pixels via copyin() into bounce buffer before blitting */
		const meizu_rear_blit_req_t *req = (const meizu_rear_blit_req_t *)data;
		uint32_t bpp = (cmd == MEIZU_REAR_IOC_BLIT_RGB565) ? 2U : 4U;
		size_t   bytes;
		static uint32_t bounce[MEIZU_REAR_PIXELS]; /* static: zero heap alloc */
		if (req->width == 0U || req->height == 0U ||
		    req->width > MEIZU_REAR_WIDTH || req->height > MEIZU_REAR_HEIGHT) {
			lck_mtx_unlock(g_rear.lock);
			return EINVAL;
		}
		bytes = (size_t)req->width * (size_t)req->height * bpp;
		if (copyin((user_addr_t)req->user_ptr, bounce, bytes) != 0) {
			lck_mtx_unlock(g_rear.lock);
			return EFAULT;
		}
		err = mtk_pro7_rear_handle_ioctl((uint32_t)cmd, data, bounce);
	} else {
		err = mtk_pro7_rear_handle_ioctl((uint32_t)cmd, data, NULL);
	}
	lck_mtx_unlock(g_rear.lock);
	return err;
}

static const struct cdevsw g_rear_cdevsw = {
	.d_open     = rear_cdev_open,
	.d_close    = rear_cdev_close,
	.d_read     = eno_rdwrt,
	.d_write    = rear_cdev_write,
	.d_ioctl    = rear_cdev_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_ttys     = NULL,
	.d_select   = eno_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

void
mtk_pro7_rear_amoled_attach(void)
{
	if (mtk_pro7_rear_init() != 0) {
		return;
	}
	g_rear.lock  = lck_mtx_alloc_init(lck_grp_alloc_init("meizu_rear", LCK_GRP_ATTR_NULL), LCK_ATTR_NULL);
	g_rear.major = cdevsw_add(-1, &g_rear_cdevsw);
	if (g_rear.major >= 0) {
		g_rear.devfs_node = devfs_make_node(makedev(g_rear.major, 0),
		                                    DEVFS_CHAR, UID_ROOT, GID_WHEEL,
		                                    0666, "meizu-rear-fb");
	}
}
#endif /* KERNEL && !MZ04_XNU_SHIM */

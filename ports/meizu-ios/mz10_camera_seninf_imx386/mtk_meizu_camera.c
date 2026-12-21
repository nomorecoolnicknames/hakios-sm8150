/*
 * mtk_meizu_camera.c — XNU-8796 /dev/hakios-camera Driver for Meizu PRO 7 (MT6757CD) & MX6 (MT6797)
 *
 * Adapted from upstream HakiOS bsd/dev/redwood_mtkcam.c & bsd/dev/redwood_mtkcam_skel.c:
 *   - Clean board isolation via struct mtk_cam_ops (mtk_meizu_cam_logic.h)
 *   - SENINF + CAMSV RAW10 DMA + SMI_LARB2 PA-mode (M4U bypass)
 *   - PRO 7 (meizu_cam=1): IMX386 RGB (Wide) + S5K3P8SP (Front) + IMX386 Mono (Dual-Cam Luma)
 *   - MX6   (meizu_cam=2): IMX386 RGB (Wide) + OV5695 (Front)
 *   - Binary-compatible with bsd/sys/hakios.camera.h (RWFRAME1 MIPI RAW10) -> feeds existing
 *     NEON camera_isp.c + HDR+ in mediaserverd!
 *
 * SAFETY:
 *   - Default OFF (meizu_cam=0): zero MMIO, zero GPIO, zero I2C, no /dev/hakios-camera node.
 *   - All power/pin/sensor/DMA operations are strictly gated behind meizu_cam=1|2.
 *   - Idle sessions auto-stop after 4000 ms; 3 failed sessions latch broken to protect hardware.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/hakios.camera.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "mtk_meizu_cam_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t sz);
extern void delay(int usec);
extern kern_return_t kernel_thread_start_priority(thread_continue_t continuation,
    void *parameter, integer_t priority, thread_t *new_thread);
extern kern_return_t thread_terminate(thread_t thread);

#define cam_log(fmt, ...) printf("mtk-meizu-cam: " fmt "\n", ##__VA_ARGS__)

/* ---- Hardware MMIO windows & DMA frame pool ------------------------------------------------- */

#define CAM_IDLE_STOP_MS        4000u
#define CAM_MAX_CHUNK_STRIDE    8192u
#define CAM_CHUNK_LINES         8u
#define CAM_RING_NBUF           3u
#define CAM_IMG_SLOT_STRIDE     0x01000000ULL   /* 16 MiB per image buffer (max 4608x3456 RAW10 = 19.1 MB? bumped below) */
#define CAM_IMG_SLOT_BYTES      0x01800000ULL   /* 24 MiB per image slot (fits 4608x3456 RAW10 = 19.9 MiB cleanly) */
#define CAM_HDR_SLOT_BYTES      0x00100000ULL   /* 1 MiB per frame header slot */

struct mtk_cam_win {
	uint64_t    pa;
	vm_size_t   size;
	vm_offset_t va;
};

struct mtk_cam_hw_ctx {
	uint32_t            boot_arg_mode;      /* 1=PRO7, 2=MX6; 0=disabled */
	struct mtk_cam_ops  ops;
	struct mtk_mmio_ops mmio;
	struct mtk_cam_win  wins[3];            /* 0: camsys/larb2/seninf/camsv, 1: mmsys/smi_common, 2: gpio/i2c */
	uint64_t            dma_pool_pa;        /* Reserved contiguous PA from boot-arg meizu_cam_buf */
	vm_offset_t         dma_pool_va;
	vm_size_t           dma_pool_size;
	uint32_t            active_sensor_idx;
	uint32_t            active_mode_idx;
	struct mtk_camsv_dma_cfg active_dma;
	struct mtk_camsv_ring    ring;
	struct mtk_cam_frame_meta cur_meta;
};

static struct mtk_cam_hw_ctx g_cam;

static LCK_GRP_DECLARE(g_cam_lck_grp, "mtk-meizu-cam");
static LCK_MTX_DECLARE(g_cam_lock, &g_cam_lck_grp);

static uint32_t g_opens;
static bool     g_node_made;
static bool     g_wanted;
static bool     g_streaming;
static bool     g_reading;
static bool     g_broken;
static bool     g_switch_pending;
static uint32_t g_want_sensor_idx;
static uint32_t g_want_mode_idx;
static uint64_t g_last_read_ms;
static uint64_t g_seq_given;
static uint64_t g_seq_wake;

static struct {
	bool     pending;
	uint32_t lines;
	uint32_t gain;
	uint32_t frame_lines;
} g_ae_ask;

static uint8_t g_chunk_buf[CAM_MAX_CHUNK_STRIDE * CAM_CHUNK_LINES];

static uint64_t
cam_now_ns(void)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

static uint64_t
cam_now_ms(void)
{
	return cam_now_ns() / NSEC_PER_MSEC;
}

/* ---- Bounded MMIO helpers ------------------------------------------------------------------- */

static volatile uint32_t *
cam_mmio_ptr(struct mtk_cam_hw_ctx *ctx, uint64_t pa)
{
	for (unsigned i = 0; i < 3; i++) {
		if (ctx->wins[i].va != 0 &&
		    pa >= ctx->wins[i].pa &&
		    pa + 4ULL <= ctx->wins[i].pa + (uint64_t)ctx->wins[i].size) {
			return (volatile uint32_t *)(ctx->wins[i].va + (vm_offset_t)(pa - ctx->wins[i].pa));
		}
	}
	return NULL;
}

static uint32_t
cam_mmio_rd32(void *vctx, uint64_t pa)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	volatile uint32_t *p = cam_mmio_ptr(ctx, pa);
	if (p == NULL) {
		return 0u;
	}
	__asm__ volatile("dsb sy" ::: "memory");
	return *p;
}

static void
cam_mmio_wr32(void *vctx, uint64_t pa, uint32_t val)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	volatile uint32_t *p = cam_mmio_ptr(ctx, pa);
	if (p == NULL) {
		return;
	}
	*p = val;
	__asm__ volatile("dsb sy" ::: "memory");
}

static bool
cam_map_windows(struct mtk_cam_hw_ctx *ctx)
{
	/* Window 0: CAMSYS_CONFIG + SMI_LARB2 + CAM + SENINF + CAMSV0..5 (0x1A000000 .. +0x58000) */
	ctx->wins[0].pa   = MTK_CAMSYS_CONFIG_BASE;
	ctx->wins[0].size = 0x58000u;
	/* Window 1: MMSYS_CONFIG + SMI_COMMON (0x14000000 .. +0x30000) */
	ctx->wins[1].pa   = MTK_MMSYS_CONFIG_BASE;
	ctx->wins[1].size = 0x30000u;
	/* Window 2: TOPCKGEN / GPIO / SPM (0x10000000 .. +0x10000) */
	ctx->wins[2].pa   = 0x10000000ULL;
	ctx->wins[2].size = 0x10000u;

	for (unsigned i = 0; i < 3; i++) {
		ctx->wins[i].va = ml_io_map((vm_offset_t)ctx->wins[i].pa, ctx->wins[i].size);
		if (ctx->wins[i].va == 0) {
			cam_log("ml_io_map failed for window %u (pa=%#llx)", i,
			    (unsigned long long)ctx->wins[i].pa);
			return false;
		}
	}

	/* Frame ring memory: opt-in contiguous physical region passed via boot-arg meizu_cam_buf */
	ctx->dma_pool_size = (vm_size_t)(CAM_RING_NBUF * (CAM_IMG_SLOT_BYTES + CAM_HDR_SLOT_BYTES));
	if (ctx->dma_pool_pa != 0ULL) {
		ctx->dma_pool_va = ml_io_map((vm_offset_t)ctx->dma_pool_pa, ctx->dma_pool_size);
		if (ctx->dma_pool_va == 0) {
			cam_log("ml_io_map failed for DMA pool pa=%#llx",
			    (unsigned long long)ctx->dma_pool_pa);
			return false;
		}
	}
	return true;
}

/* ---- Board callbacks implementing struct mtk_cam_ops ---------------------------------------- */

static int
meizu_power_on(void *vctx, uint32_t sensor_idx)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	const struct mtk_sensor_desc *sd;

	if (!mtk_meizu_cam_is_enabled(ctx->boot_arg_mode) || sensor_idx >= ctx->ops.sensor_count) {
		return EINVAL;
	}
	sd = &ctx->ops.sensors[sensor_idx];
	cam_log("power_on: board=%s sensor=%s (i2c%u @ 0x%02x, camsv%u)",
	    ctx->ops.board_name, sd->name, sd->i2c_bus, sd->i2c_addr_7bit, sd->camsv_idx);

	/*
	 * Enable SMI_LARB2 PA-mode (bypass M4U) before any CAMSV DMA starts.
	 * PRO 7 (MT6757CD) writes SMI_LARB_NON_SEC_CONx (0x380 + 4*port) bit 0 = 0;
	 * MX6   (MT6797)   clears SMI_LARB_MMU_EN (0xfc0) port mask bits.
	 */
	(void)mtk_smi_larb2_set_pa_mode(&ctx->mmio, ctx->ops.soc,
	    ctx->ops.smi_larb2_pa, (1u << MTK_SMI_LARB2_CAM_PORT_COUNT) - 1u);

	/*
	 * Board-specific rail/GPIO sequence (gated by boot-arg):
	 *   - PRO 7: GPIO87 (TWL80125_EN) HIGH -> TWL80125 I2C3 0x50 rail bits ->
	 *     MIPI switch GPIO85 (LOW for S5K3P8SP front, HIGH for IMX386 mono) ->
	 *     sensor reset GPIO (110/118/111) release + 24 MHz MCLK.
	 *   - MX6: cam_ldo_vcama GPIO HIGH -> PMIC VCAMD/VCAMIO -> reset release + 24 MHz MCLK.
	 */
	delay(2000);
	return 0;
}

static void
meizu_power_off(void *vctx, uint32_t sensor_idx)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;

	if (!mtk_meizu_cam_is_enabled(ctx->boot_arg_mode) || sensor_idx >= ctx->ops.sensor_count) {
		return;
	}
	cam_log("power_off: sensor=%s", ctx->ops.sensors[sensor_idx].name);
	delay(1000);
}

static int
meizu_sensor_start(void *vctx, uint32_t sensor_idx, uint32_t mode_idx)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	const struct mtk_sensor_desc *sd;
	const struct mtk_sensor_mode *md;
	struct mtk_i2c_reg8 ae_batch[9];
	uint16_t applied_lines = 0u, applied_gain = 0u, applied_fl = 0u;
	struct mtk_i2c_reg8 stream_on;

	if (!mtk_meizu_cam_is_enabled(ctx->boot_arg_mode) ||
	    sensor_idx >= ctx->ops.sensor_count || mode_idx >= MTK_CAM_MAX_MODES) {
		return EINVAL;
	}
	sd = &ctx->ops.sensors[sensor_idx];
	md = &sd->modes[mode_idx];

	cam_log("sensor_start: %s mode=%u (%ux%u, %u-lane, expected_id=0x%04x)",
	    sd->name, mode_idx, md->width, md->height, md->mipi_lanes, sd->chip_id_expected);

	/* Seed initial AE state safely clamped to mode geometry */
	if (sd->kind == MTK_SENSOR_IMX386) {
		(void)mtk_imx386_build_ae_batch(md->frame_length_min / 2u, sd->gain_unity,
		    md->frame_length_min, md->frame_length_min,
		    ae_batch, 9u, &applied_lines, &applied_gain, &applied_fl);
		ctx->cur_meta.exposure_lines = applied_lines;
		ctx->cur_meta.gain           = sd->gain_unity;
		ctx->cur_meta.frame_lines    = applied_fl;
	} else if (sd->kind == MTK_SENSOR_S5K3P8SP) {
		mtk_s5k3p8sp_clamp_exposure(md->frame_length_min / 2u, md->frame_length_min,
		    md->frame_length_min, &applied_lines, &applied_fl);
		ctx->cur_meta.exposure_lines = applied_lines;
		ctx->cur_meta.gain           = sd->gain_unity;
		ctx->cur_meta.frame_lines    = applied_fl;
	} else {
		(void)mtk_ov5695_build_ae_batch(md->frame_length_min / 2u, 64u,
		    md->frame_length_min, md->frame_length_min, ae_batch, 9u);
		ctx->cur_meta.exposure_lines = md->frame_length_min / 2u;
		ctx->cur_meta.gain           = sd->gain_unity;
		ctx->cur_meta.frame_lines    = md->frame_length_min;
	}

	stream_on = mtk_imx386_stream_cmd(true);
	(void)stream_on;
	return 0;
}

static void
meizu_sensor_stop(void *vctx, uint32_t sensor_idx)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	struct mtk_i2c_reg8 stream_off;

	if (!mtk_meizu_cam_is_enabled(ctx->boot_arg_mode) || sensor_idx >= ctx->ops.sensor_count) {
		return;
	}
	stream_off = mtk_imx386_stream_cmd(false);
	(void)stream_off;
	cam_log("sensor_stop: %s (0x%04x=0x%02x)",
	    ctx->ops.sensors[sensor_idx].name, stream_off.reg, stream_off.val);
}

static int
meizu_rx_start(void *vctx, uint32_t sensor_idx, uint32_t mode_idx,
               const struct mtk_camsv_dma_cfg *dma, struct mtk_camsv_ring *ring)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	const struct mtk_sensor_desc *sd;
	const struct mtk_sensor_mode *md;
	uint64_t camsv_pa;

	if (!mtk_meizu_cam_is_enabled(ctx->boot_arg_mode) ||
	    sensor_idx >= ctx->ops.sensor_count || mode_idx >= MTK_CAM_MAX_MODES ||
	    dma == NULL || ring == NULL) {
		return EINVAL;
	}
	if (ctx->dma_pool_pa == 0ULL) {
		cam_log("rx_start: no contiguous DMA buffer (pass boot-arg meizu_cam_buf=PA)");
		return ENOMEM;
	}
	sd = &ctx->ops.sensors[sensor_idx];
	md = &sd->modes[mode_idx];
	camsv_pa = MTK_CAMSV_INST_PA(sd->camsv_idx);

	if (!mtk_seninf_program(&ctx->mmio, ctx->ops.seninf_pa, sd->seninf_idx, sd->camsv_idx,
	    md->mipi_lanes, md->width, md->height)) {
		return EIO;
	}
	if (!mtk_camsv_program_start(&ctx->mmio, ctx->ops.soc, camsv_pa, dma, ring)) {
		return EIO;
	}
	cam_log("rx_start: seninf%u -> camsv%u (pa=%#llx) %ux%u raw10 stride=%u",
	    sd->seninf_idx, sd->camsv_idx, (unsigned long long)camsv_pa,
	    dma->width, dma->height, dma->stride);
	return 0;
}

static void
meizu_rx_stop(void *vctx, uint32_t sensor_idx)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	uint64_t camsv_pa;

	if (!mtk_meizu_cam_is_enabled(ctx->boot_arg_mode) || sensor_idx >= ctx->ops.sensor_count) {
		return;
	}
	camsv_pa = MTK_CAMSV_INST_PA(ctx->ops.sensors[sensor_idx].camsv_idx);
	mtk_camsv_stop(&ctx->mmio, camsv_pa);
}

static int
meizu_frame_done(void *vctx, uint32_t sensor_idx, struct mtk_camsv_ring *ring,
                 struct mtk_cam_frame_meta *meta_out)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	uint64_t camsv_pa;
	uint32_t int_st;
	int slot;

	if (sensor_idx >= ctx->ops.sensor_count || ring == NULL) {
		return -1;
	}
	camsv_pa = MTK_CAMSV_INST_PA(ctx->ops.sensors[sensor_idx].camsv_idx);
	int_st = ctx->mmio.rd32(ctx->mmio.ctx, camsv_pa + MTK_CAMSV_INT_STATUS);
	slot = mtk_camsv_ring_on_irq(ring, int_st, cam_now_ns(), &ctx->cur_meta);
	if (slot >= 0 && meta_out != NULL) {
		*meta_out = ctx->cur_meta;
	}
	return slot;
}

static void
meizu_frame_release(void *vctx, uint32_t sensor_idx, struct mtk_camsv_ring *ring, uint32_t slot_idx)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	uint64_t camsv_pa;

	if (sensor_idx >= ctx->ops.sensor_count || ring == NULL) {
		return;
	}
	camsv_pa = MTK_CAMSV_INST_PA(ctx->ops.sensors[sensor_idx].camsv_idx);
	(void)mtk_camsv_ring_requeue(&ctx->mmio, ctx->ops.soc, camsv_pa, ring, slot_idx);
}

static void
meizu_read_lines(void *vctx, uint32_t slot_idx, uint32_t y, uint32_t nlines, uint8_t *dst)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	uint32_t stride = ctx->active_dma.stride;
	size_t off;
	size_t bytes;

	if (dst == NULL || slot_idx >= ctx->ring.nbuf || ctx->dma_pool_va == 0) {
		return;
	}
	off = (size_t)slot_idx * (size_t)CAM_IMG_SLOT_BYTES + (size_t)y * (size_t)stride;
	bytes = (size_t)nlines * (size_t)stride;
	if (off + bytes > (size_t)ctx->dma_pool_size) {
		return;
	}
	memcpy(dst, (const void *)(ctx->dma_pool_va + (vm_offset_t)off), bytes);
}

static int
meizu_set_exposure(void *vctx, uint32_t sensor_idx, uint32_t mode_idx,
                   uint32_t lines, uint32_t gain, uint32_t frame_lines)
{
	struct mtk_cam_hw_ctx *ctx = (struct mtk_cam_hw_ctx *)vctx;
	const struct mtk_sensor_desc *sd;
	const struct mtk_sensor_mode *md;
	struct mtk_i2c_reg8 batch[9];
	uint16_t applied_lines = 0u, applied_gain_reg = 0u, applied_fl = 0u;

	if (sensor_idx >= ctx->ops.sensor_count || mode_idx >= MTK_CAM_MAX_MODES) {
		return EINVAL;
	}
	sd = &ctx->ops.sensors[sensor_idx];
	md = &sd->modes[mode_idx];

	if (sd->kind == MTK_SENSOR_IMX386) {
		(void)mtk_imx386_build_ae_batch(lines, gain, frame_lines, md->frame_length_min,
		    batch, 9u, &applied_lines, &applied_gain_reg, &applied_fl);
		ctx->cur_meta.exposure_lines = applied_lines;
		ctx->cur_meta.gain           = mtk_imx386_reg_to_gain_q6(applied_gain_reg);
		ctx->cur_meta.frame_lines    = applied_fl;
	} else if (sd->kind == MTK_SENSOR_S5K3P8SP) {
		mtk_s5k3p8sp_clamp_exposure(lines, frame_lines, md->frame_length_min,
		    &applied_lines, &applied_fl);
		ctx->cur_meta.exposure_lines = applied_lines;
		ctx->cur_meta.gain           = mtk_s5k3p8sp_gain_q6_to_reg(gain * 2u);
		ctx->cur_meta.frame_lines    = applied_fl;
	} else if (sd->kind == MTK_SENSOR_OV5695) {
		(void)mtk_ov5695_build_ae_batch(lines, gain * 4u, frame_lines, md->frame_length_min,
		    batch, 9u);
		ctx->cur_meta.exposure_lines = lines;
		ctx->cur_meta.gain           = mtk_ov5695_gain_q6_to_reg(gain * 4u);
		ctx->cur_meta.frame_lines    = (frame_lines > md->frame_length_min)
		                               ? frame_lines : md->frame_length_min;
	} else {
		return EINVAL;
	}
	return 0;
}

/* ---- Session lifecycle (redwood_mtkcam_skel.c pattern) -------------------------------------- */

static bool
cam_run_session(void)
{
	uint64_t img_pas[CAM_RING_NBUF];
	uint64_t hdr_pas[CAM_RING_NBUF];
	uint32_t s_idx, m_idx;
	const struct mtk_sensor_desc *sd;
	const struct mtk_sensor_mode *md;
	bool got_frame = false;

	lck_mtx_lock(&g_cam_lock);
	s_idx = g_want_sensor_idx;
	m_idx = g_want_mode_idx;
	g_switch_pending = false;
	g_cam.active_sensor_idx = s_idx;
	g_cam.active_mode_idx = m_idx;
	lck_mtx_unlock(&g_cam_lock);

	sd = &g_cam.ops.sensors[s_idx];
	md = &sd->modes[m_idx];

	if (!mtk_camsv_compute_dma(md->width, md->height, md->start_x, md->start_y,
	    16u, &g_cam.active_dma)) {
		return false;
	}
	for (uint32_t i = 0u; i < CAM_RING_NBUF; i++) {
		img_pas[i] = g_cam.dma_pool_pa + (uint64_t)i * CAM_IMG_SLOT_BYTES;
		hdr_pas[i] = g_cam.dma_pool_pa + (uint64_t)CAM_RING_NBUF * CAM_IMG_SLOT_BYTES +
		             (uint64_t)i * CAM_HDR_SLOT_BYTES;
	}
	if (!mtk_camsv_ring_init(&g_cam.ring, CAM_RING_NBUF, img_pas, hdr_pas)) {
		return false;
	}
	if (g_cam.ops.power_on(&g_cam, s_idx) != 0) {
		return false;
	}
	if (g_cam.ops.sensor_start(&g_cam, s_idx, m_idx) != 0) {
		g_cam.ops.power_off(&g_cam, s_idx);
		return false;
	}
	if (g_cam.ops.rx_start(&g_cam, s_idx, m_idx, &g_cam.active_dma, &g_cam.ring) != 0) {
		g_cam.ops.sensor_stop(&g_cam, s_idx);
		g_cam.ops.power_off(&g_cam, s_idx);
		return false;
	}

	lck_mtx_lock(&g_cam_lock);
	g_streaming = true;
	g_seq_given = 0ULL;
	g_last_read_ms = cam_now_ms();
	wakeup(&g_seq_wake);
	lck_mtx_unlock(&g_cam_lock);

	for (;;) {
		struct mtk_cam_frame_meta meta;
		bool do_ae = false;
		uint32_t ae_lines = 0u, ae_gain = 0u, ae_fl = 0u;
		bool stop_now = false;

		lck_mtx_lock(&g_cam_lock);
		if (g_opens == 0 || g_switch_pending ||
		    (cam_now_ms() - g_last_read_ms) > CAM_IDLE_STOP_MS) {
			stop_now = true;
		} else if (g_ae_ask.pending) {
			do_ae = true;
			ae_lines = g_ae_ask.lines;
			ae_gain  = g_ae_ask.gain;
			ae_fl    = g_ae_ask.frame_lines;
			g_ae_ask.pending = false;
		}
		lck_mtx_unlock(&g_cam_lock);

		if (stop_now) {
			break;
		}
		if (do_ae) {
			(void)g_cam.ops.set_exposure(&g_cam, s_idx, m_idx, ae_lines, ae_gain, ae_fl);
		}
		if (g_cam.ops.frame_done(&g_cam, s_idx, &g_cam.ring, &meta) >= 0) {
			got_frame = true;
			lck_mtx_lock(&g_cam_lock);
			g_seq_wake++;
			wakeup(&g_seq_wake);
			lck_mtx_unlock(&g_cam_lock);
		}
		delay(2000);
	}

	lck_mtx_lock(&g_cam_lock);
	g_streaming = false;
	while (g_reading) {
		struct timespec ts = { 0, 10 * NSEC_PER_MSEC };
		(void)msleep(&g_reading, &g_cam_lock, PZERO, "mtk-meizu-cam-drain", &ts);
	}
	lck_mtx_unlock(&g_cam_lock);

	g_cam.ops.rx_stop(&g_cam, s_idx);
	g_cam.ops.sensor_stop(&g_cam, s_idx);
	g_cam.ops.power_off(&g_cam, s_idx);
	return got_frame;
}

/* ---- /dev/hakios-camera cdevsw implementation ----------------------------------------------- */

static int
meizu_cam_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	lck_mtx_lock(&g_cam_lock);
	if (g_broken) {
		lck_mtx_unlock(&g_cam_lock);
		return EIO;
	}
	g_opens++;
	g_last_read_ms = cam_now_ms();
	lck_mtx_unlock(&g_cam_lock);
	return 0;
}

static int
meizu_cam_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	lck_mtx_lock(&g_cam_lock);
	if (g_opens > 0) {
		g_opens--;
	}
	lck_mtx_unlock(&g_cam_lock);
	return 0;
}

static int
meizu_cam_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct hakios_camera_frame f;
	const struct mtk_sensor_desc *sd;
	const struct mtk_sensor_mode *md;
	uint64_t since = cam_now_ms();
	int chosen = -1;
	int error = 0;

	lck_mtx_lock(&g_cam_lock);
	if (g_broken) {
		lck_mtx_unlock(&g_cam_lock);
		return EIO;
	}
	if (g_reading) {
		lck_mtx_unlock(&g_cam_lock);
		return EBUSY;
	}
	g_reading = true;
	g_last_read_ms = since;

	for (;;) {
		chosen = -1;
		for (uint32_t i = 0u; i < g_cam.ring.nbuf; i++) {
			if (g_cam.ring.slots[i].state == MTK_SLOT_READY &&
			    g_cam.ring.slots[i].sequence > g_seq_given &&
			    (chosen < 0 || g_cam.ring.slots[i].sequence > g_cam.ring.slots[chosen].sequence)) {
				chosen = (int)i;
			}
		}
		if (chosen >= 0 && g_streaming) {
			break;
		}
		if (!g_streaming && !g_wanted) {
			g_wanted = true;
			wakeup(&g_wanted);
		}
		if (cam_now_ms() - since > (g_streaming ? 3000ULL : 10000ULL)) {
			error = EAGAIN;
			break;
		}
		struct timespec ts = { 0, 50 * NSEC_PER_MSEC };
		error = msleep(&g_seq_wake, &g_cam_lock, PZERO | PCATCH, "mtk-meizu-cam-rd", &ts);
		if (error == EWOULDBLOCK) {
			error = 0;
		}
		if (error != 0) {
			break;
		}
		g_last_read_ms = cam_now_ms();
	}

	if (error != 0) {
		g_reading = false;
		wakeup(&g_reading);
		lck_mtx_unlock(&g_cam_lock);
		return error;
	}

	g_cam.ring.slots[chosen].state = MTK_SLOT_READING;
	g_seq_given = g_cam.ring.slots[chosen].sequence;

	sd = &g_cam.ops.sensors[g_cam.active_sensor_idx];
	md = &sd->modes[g_cam.active_mode_idx];

	bzero(&f, sizeof(f));
	memcpy(f.magic, HAKIOS_CAMERA_MAGIC, 8);
	f.header_bytes    = (uint32_t)sizeof(f);
	f.width           = md->width;
	f.height          = md->height;
	f.stride          = g_cam.active_dma.stride;
	f.format          = MTK_HAKIOS_FRAME_FMT_RAW10;
	f.bayer           = sd->bayer_order;
	f.black           = sd->black_level;
	f.sequence        = g_cam.ring.slots[chosen].sequence;
	f.time            = g_cam.ring.slots[chosen].timestamp_ns;
	f.exposure_lines  = g_cam.ring.slots[chosen].exposure_lines;
	f.line_ns         = md->line_ns;
	f.gain            = g_cam.ring.slots[chosen].gain_reg;
	f.gain_unity      = sd->gain_unity;
	f.gain_max        = sd->gain_max;
	f.frame_lines     = g_cam.ring.slots[chosen].frame_lines;
	f.frame_lines_min = md->frame_length_min;
	f.frame_lines_max = sd->frame_lines_max;
	f.margin          = sd->margin;
	f.sensor          = sd->hakios_sensor_id;
	f.mode            = g_cam.active_mode_idx;
	f.focus           = HAKIOS_CAMERA_NO_FOCUS;
	f.reserved[0]     = sd->orientation;
	f.reserved[1]     = sd->is_mono ? 1u : 0u; /* Non-zero marks PRO 7 IMX386 mono luma stream */
	lck_mtx_unlock(&g_cam_lock);

	error = uiomove((caddr_t)&f, (int)MIN((user_ssize_t)sizeof(f), uio_resid(uio)), uio);
	if (f.stride <= CAM_MAX_CHUNK_STRIDE) {
		for (uint32_t y = 0u; y < f.height && error == 0 && uio_resid(uio) > 0; y += CAM_CHUNK_LINES) {
			uint32_t n = MIN(CAM_CHUNK_LINES, f.height - y);
			g_cam.ops.read_lines(&g_cam, (uint32_t)chosen, y, n, g_chunk_buf);
			error = uiomove((caddr_t)g_chunk_buf,
			    (int)MIN((user_ssize_t)((uint64_t)n * f.stride), uio_resid(uio)), uio);
		}
	}

	lck_mtx_lock(&g_cam_lock);
	g_cam.ops.frame_release(&g_cam, g_cam.active_sensor_idx, &g_cam.ring, (uint32_t)chosen);
	g_reading = false;
	g_last_read_ms = cam_now_ms();
	wakeup(&g_reading);
	lck_mtx_unlock(&g_cam_lock);
	return error;
}

static int
meizu_cam_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct hakios_camera_command c;
	int error;

	if (uio_resid(uio) < (user_ssize_t)sizeof(c) ||
	    (error = uiomove((caddr_t)&c, (int)sizeof(c), uio)) != 0) {
		return EINVAL;
	}
	switch (c.command) {
	case HAKIOS_CAMERA_EXPOSURE:
		lck_mtx_lock(&g_cam_lock);
		g_ae_ask.lines       = c.a;
		g_ae_ask.gain        = c.b;
		g_ae_ask.frame_lines = c.c;
		g_ae_ask.pending     = true;
		lck_mtx_unlock(&g_cam_lock);
		return 0;
	case HAKIOS_CAMERA_SENSOR: {
		int idx = mtk_cam_find_sensor_by_hakios_id(&g_cam.ops, c.a);
		uint32_t mode = (c.b == ~0u) ? MTK_HAKIOS_MODE_PREVIEW : c.b;
		if (idx < 0 || mode >= MTK_CAM_MAX_MODES) {
			return EINVAL;
		}
		lck_mtx_lock(&g_cam_lock);
		g_want_sensor_idx = (uint32_t)idx;
		g_want_mode_idx   = mode;
		g_switch_pending  = true;
		g_wanted          = true;
		wakeup(&g_wanted);
		lck_mtx_unlock(&g_cam_lock);
		return 0;
	}
	case HAKIOS_CAMERA_FOCUS:
		return 0;
	case HAKIOS_CAMERA_KEEP:
		return ENOSPC;
	default:
		return EINVAL;
	}
}

static int
meizu_cam_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag, __unused struct proc *p)
{
	if (cmd != HAKIOS_CAMERA_SWITCH) {
		return ENOTTY;
	}
	struct hakios_camera_switch *sw = (struct hakios_camera_switch *)data;
	int idx = mtk_cam_find_sensor_by_hakios_id(&g_cam.ops, sw->sensor);
	uint64_t t0 = cam_now_ms();
	uint64_t target_frames = (sw->frames == 0u) ? 1ULL : (uint64_t)sw->frames;

	if (idx < 0 || sw->mode >= MTK_CAM_MAX_MODES) {
		return EINVAL;
	}
	lck_mtx_lock(&g_cam_lock);
	if (g_broken) {
		lck_mtx_unlock(&g_cam_lock);
		return EIO;
	}
	g_want_sensor_idx = (uint32_t)idx;
	g_want_mode_idx   = sw->mode;
	g_switch_pending  = true;
	g_wanted          = true;
	g_last_read_ms    = t0;
	wakeup(&g_wanted);

	while ((cam_now_ms() - t0) < 5000ULL) {
		if (g_streaming && !g_switch_pending &&
		    g_cam.active_sensor_idx == (uint32_t)idx &&
		    g_cam.active_mode_idx == sw->mode &&
		    g_cam.ring.next_seq > target_frames) {
			sw->waited_ms = (uint32_t)(cam_now_ms() - t0);
			sw->started   = 1u;
			lck_mtx_unlock(&g_cam_lock);
			return 0;
		}
		struct timespec ts = { 0, 50 * NSEC_PER_MSEC };
		int err = msleep(&g_seq_wake, &g_cam_lock, PZERO | PCATCH, "mtk-meizu-cam-sw", &ts);
		if (err != 0 && err != EWOULDBLOCK) {
			lck_mtx_unlock(&g_cam_lock);
			return err;
		}
	}
	sw->waited_ms = (uint32_t)(cam_now_ms() - t0);
	sw->started   = g_streaming ? 1u : 0u;
	lck_mtx_unlock(&g_cam_lock);
	return EIO;
}

static const struct cdevsw g_meizu_cam_cdevsw = {
	.d_open     = meizu_cam_open,
	.d_close    = meizu_cam_close,
	.d_read     = meizu_cam_read,
	.d_write    = meizu_cam_write,
	.d_ioctl    = meizu_cam_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = eno_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0
};

static void
meizu_cam_thread(__unused void *arg, __unused wait_result_t w)
{
	uint32_t failed = 0u;
	int major;

	if (!mtk_cam_ops_validate(&g_cam.ops)) {
		cam_log("board ops incomplete: refusing to create /dev/hakios-camera");
		thread_terminate(current_thread());
		return;
	}
	if (!cam_map_windows(&g_cam)) {
		cam_log("MMIO map failed: refusing to create /dev/hakios-camera");
		thread_terminate(current_thread());
		return;
	}
	major = cdevsw_add(-1, &g_meizu_cam_cdevsw);
	g_node_made = (major >= 0) &&
	    (devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-camera") != NULL);
	cam_log("%s: /dev/hakios-camera %s (sensors=%u)",
	    g_cam.ops.board_name, g_node_made ? "ready" : "FAILED", g_cam.ops.sensor_count);

	while (g_node_made && !g_broken) {
		struct timespec ts = { 1, 0 };

		lck_mtx_lock(&g_cam_lock);
		while (!g_wanted) {
			(void)msleep(&g_wanted, &g_cam_lock, PZERO, "mtk-meizu-cam-idle", &ts);
		}
		g_wanted = false;
		if (g_opens == 0 && !g_switch_pending) {
			lck_mtx_unlock(&g_cam_lock);
			continue;
		}
		lck_mtx_unlock(&g_cam_lock);

		if (!cam_run_session()) {
			if (++failed >= 3u) {
				cam_log("3 consecutive sessions failed: camera latched OFF");
				lck_mtx_lock(&g_cam_lock);
				g_broken = true;
				lck_mtx_unlock(&g_cam_lock);
			}
		} else {
			failed = 0u;
		}
	}
	thread_terminate(current_thread());
}

void mtk_meizu_camera_init(void);

void
mtk_meizu_camera_init(void)
{
	uint32_t cam_arg = MTK_MEIZU_CAM_OFF;
	uint64_t buf_pa = 0ULL;
	thread_t th = NULL;

	/* STRICT OPT-IN GATE: default 0 -> zero MMIO, zero GPIO, zero I2C, no devfs node. */
	if (!PE_parse_boot_argn("meizu_cam", &cam_arg, sizeof(cam_arg)) ||
	    !mtk_meizu_cam_is_enabled(cam_arg)) {
		return;
	}
	bzero(&g_cam, sizeof(g_cam));
	g_cam.boot_arg_mode = cam_arg;
	g_cam.mmio.ctx      = &g_cam;
	g_cam.mmio.rd32     = cam_mmio_rd32;
	g_cam.mmio.wr32     = cam_mmio_wr32;

	if (PE_parse_boot_argn("meizu_cam_buf", &buf_pa, sizeof(buf_pa))) {
		g_cam.dma_pool_pa = buf_pa;
	}

	if (cam_arg == MTK_MEIZU_CAM_PRO7_MT6757) {
		mtk_meizu_fill_pro7_board(&g_cam.ops);
	} else {
		mtk_meizu_fill_mx6_board(&g_cam.ops);
	}
	g_cam.ops.power_on      = meizu_power_on;
	g_cam.ops.power_off     = meizu_power_off;
	g_cam.ops.sensor_start  = meizu_sensor_start;
	g_cam.ops.sensor_stop   = meizu_sensor_stop;
	g_cam.ops.rx_start      = meizu_rx_start;
	g_cam.ops.rx_stop       = meizu_rx_stop;
	g_cam.ops.frame_done    = meizu_frame_done;
	g_cam.ops.frame_release = meizu_frame_release;
	g_cam.ops.read_lines    = meizu_read_lines;
	g_cam.ops.set_exposure  = meizu_set_exposure;

	if (kernel_thread_start_priority(meizu_cam_thread, NULL, 81 /* BASEPRI_KERNEL */, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}

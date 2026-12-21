/*
 * mtk_meizu_afe.c
 *
 * XNU-8796 kernel module (bsd/dev/) for MediaTek MT6757CD (Meizu PRO 7) and
 * MT6797 (Meizu MX6) zero-ADSP-firmware Audio Front End (MTK_AFE @ 0x11220000).
 *
 * Plugs directly into the existing HakiOS HakiosAudio CoreAudio HAL:
 *   - Playback: registers as the /dev/hakios-audio sink via hakios_audio_set_sink()
 *     and tracks CoreAudio volume via hakios_audio_volume() (bsd/sys/hakios.audio.h).
 *   - Capture:  exposes /dev/hakios-mic (48 kHz S16_LE mono, non-blocking read,
 *     RING_KEEP/RING_MOST pacing matching bsd/dev/hakios.mic.c) backed by AFE VUL DMA.
 *
 * Boot-args (ALL default to 0 -> ZERO hardware writes):
 *   meizu_audio=0|1|2    (0=off, 1=HP+Mic safe mode, 2=Full incl. clamped SmartPA)
 *   meizu_hifi_dac=0|1   (0=off, 1=enable PRO 7 CS43130 Hi-Fi DAC on I2C2 0x30)
 *   meizu_audio_soc=0|1  (0=MT6757CD PRO 7, 1=MT6797 MX6)
 *   meizu_audio_24bit=0|1 (0=16-bit S16_LE DMA, 1=24-bit S24_LE Hi-Fi DMA)
 */

#include "mtk_meizu_audio_logic.h"

#if defined(MTK_MEIZU_XNU_STANDALONE_BUILD)
#include <stddef.h>
#include <stdint.h>
typedef uintptr_t       vm_offset_t;
typedef size_t          vm_size_t;
typedef int             dev_t;
typedef void           *thread_call_t;
typedef void           *thread_call_param_t;
typedef uint64_t        user_ssize_t;
typedef char           *caddr_t;
struct proc;
struct uio;
struct cdevsw {
	int (*d_open)(dev_t, int, int, struct proc *);
	int (*d_close)(dev_t, int, int, struct proc *);
	int (*d_read)(dev_t, struct uio *, int);
	int (*d_write)(dev_t, struct uio *, int);
	int (*d_ioctl)(dev_t, unsigned long, caddr_t, int, struct proc *);
	int (*d_stop)(void);
	int (*d_reset)(void);
	int (*d_select)(void);
	int (*d_mmap)(void);
	int (*d_strategy)(void);
	int d_type;
};
typedef uint32_t (*hakios_audio_sink_t)(const int16_t *frames, uint32_t count);
#define __unused        __attribute__((unused))
#define DEVFS_CHAR      0
#define UID_ROOT        0
#define GID_WHEEL       0
#define Z_WAITOK        0x0001u
#define Z_ZERO          0x0100u
#define NSEC_PER_MSEC   1000000ULL
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t    kvtophys(vm_offset_t va);
extern void       *kalloc_data(size_t size, unsigned int flags);
extern int         PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);
extern void        delay(int usec);
extern int         printf(const char *fmt, ...);
extern void        hakios_audio_set_sink(const char *name, hakios_audio_sink_t sink);
extern bool        hakios_audio_volume(uint32_t *below, bool *muted, uint32_t *generation);
extern bool        hakios_audio_recording_mic(void);
extern void        hakios_audio_record_fed(const int16_t *frames, uint32_t count);
extern thread_call_t thread_call_allocate(void (*func)(thread_call_param_t, thread_call_param_t),
					  thread_call_param_t param0);
extern void        clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *result);
extern void        thread_call_enter_delayed(thread_call_t call, uint64_t deadline);
extern int         cdevsw_add(int index, const struct cdevsw *csw);
extern dev_t       makedev(int major, int minor);
extern void       *devfs_make_node(dev_t dev, int type, int uid, int gid, int perms,
				   const char *fmt, ...);
extern user_ssize_t uio_resid(struct uio *uio);
extern int         uiomove(const char *cp, int n, struct uio *uio);
extern int         eno_rdwrt(dev_t, struct uio *, int);
extern int         eno_ioctl(dev_t, unsigned long, caddr_t, int, struct proc *);
extern int         eno_stop(void);
extern int         eno_reset(void);
extern int         eno_select(void);
extern int         eno_mmap(void);
extern int         eno_strat(void);
#else
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/hakios.audio.h>
#include <sys/systm.h>
#include <sys/uio.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t    kvtophys(vm_offset_t va);
#endif

/* Cross-module hooks provided by mtk_cs43130_dac.c */
extern int  mtk_meizu_codecs_init(mtk_afe_soc_t soc, const mtk_audio_boot_cfg_t *boot,
				  mtk_pcm_format_t fmt, const mtk_reg16_io_ops_t *pwrap_ops);
extern void mtk_meizu_codecs_apply_volume(uint32_t below_eighths, bool muted);
extern bool mtk_meizu_cs43130_hp_present(void);
extern void mtk_meizu_codecs_quiesce(void);

/* =========================================================================
 * Driver State & Ring Buffers
 * ========================================================================= */

#define MTK_DL1_SW_RING_FRAMES          16384u  /* 341 ms @ 48 kHz */
#define MTK_DL1_DMA_FRAMES              4096u   /* 85.3 ms HW DMA ring */
#define MTK_DL1_PERIOD_FRAMES           480u    /* 10 ms @ 48 kHz */
#define MTK_VUL_DMA_FRAMES              4096u   /* 85.3 ms capture DMA ring */
#define MTK_VUL_PERIOD_FRAMES           480u    /* 10 ms @ 48 kHz */
#define MTK_MIC_SW_RING_FRAMES          16384u  /* 341 ms @ 48 kHz (matches hakios.mic.c) */
#define MTK_PUMP_INTERVAL_MS            10u

static vm_offset_t          g_afe_va;
static mtk_afe_ctrl_t       g_afe;
static mtk_pcm_ring_t       g_dl1_ring;
static mtk_mic_ring_t       g_mic_ring;
static uint8_t             *g_dl1_dma_va;
static uint8_t             *g_vul_dma_va;
static uint32_t             g_dl1_dma_write_frame;
static uint32_t             g_vul_dma_read_frame;
static uint32_t             g_last_vol_gen;
static volatile uint32_t    g_mic_open_count;
static volatile bool        g_afe_stopping;
static thread_call_t        g_pump_call;

/* =========================================================================
 * AArch64 MMIO Accessors for MTK_AFE (0x11220000)
 * ========================================================================= */

static uint32_t
afe_mmio_read32(void *ctx, uint32_t off)
{
	volatile uint32_t *reg;
	uint32_t val;
	(void)ctx;
	if (g_afe_va == 0u || off >= MTK_AFE_MMIO_SIZE) {
		return 0u;
	}
	reg = (volatile uint32_t *)(g_afe_va + off);
	val = *reg;
#if defined(__aarch64__)
	__asm__ volatile("dsb ld" ::: "memory");
#endif
	return val;
}

static void
afe_mmio_write32(void *ctx, uint32_t off, uint32_t val)
{
	volatile uint32_t *reg;
	(void)ctx;
	if (g_afe_va == 0u || off >= MTK_AFE_MMIO_SIZE ||
	    !mtk_audio_afe_writes_allowed(&g_afe.boot)) {
		return;
	}
	reg = (volatile uint32_t *)(g_afe_va + off);
#if defined(__aarch64__)
	__asm__ volatile("dsb st" ::: "memory");
#endif
	*reg = val;
#if defined(__aarch64__)
	__asm__ volatile("dsb st" ::: "memory");
#endif
}

static void
afe_mmio_udelay(void *ctx, uint32_t us)
{
	(void)ctx;
	if (us > 0u) {
		delay((int)us);
	}
}

static void
afe_clean_dcache(const void *addr, size_t len)
{
#if defined(__aarch64__)
	uintptr_t p = (uintptr_t)addr & ~(uintptr_t)63u;
	uintptr_t end = (uintptr_t)addr + len;
	while (p < end) {
		__asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
		p += 64u;
	}
	__asm__ volatile("dsb sy" ::: "memory");
#else
	(void)addr;
	(void)len;
#endif
}

static void
afe_inval_dcache(const void *addr, size_t len)
{
#if defined(__aarch64__)
	uintptr_t p = (uintptr_t)addr & ~(uintptr_t)63u;
	uintptr_t end = (uintptr_t)addr + len;
	while (p < end) {
		__asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
		p += 64u;
	}
	__asm__ volatile("dsb sy" ::: "memory");
#else
	(void)addr;
	(void)len;
#endif
}

/* =========================================================================
 * /dev/hakios-audio Sink Callback (non-blocking, called by mediaserverd RT thread)
 * ========================================================================= */

static uint32_t
mtk_afe_audio_sink(const int16_t *frames, uint32_t count)
{
	return mtk_pcm_ring_write_s16(&g_dl1_ring, frames, count);
}

/* =========================================================================
 * Periodic DMA Feeder & Capture Harvester (10 ms thread_call + AFE IRQ hook)
 * ========================================================================= */

static void
mtk_afe_service_dl1_dma(void)
{
	uint32_t hw_off_bytes, hw_frame, pending;

	if (!g_afe.dl1_running || g_dl1_dma_va == NULL) {
		return;
	}
	hw_off_bytes = mtk_afe_dl1_hw_offset(&g_afe);
	hw_frame = hw_off_bytes / g_dl1_ring.frame_bytes;
	pending = (g_dl1_dma_write_frame + MTK_DL1_DMA_FRAMES - hw_frame) % MTK_DL1_DMA_FRAMES;

	/* Maintain ~2 periods (20 ms) of lead ahead of AFE_DL1_CUR */
	if (pending < (MTK_DL1_PERIOD_FRAMES * 2u)) {
		uint32_t feed = (MTK_DL1_PERIOD_FRAMES * 2u) - pending;
		(void)mtk_pcm_ring_drain_to_dma(&g_dl1_ring, g_dl1_dma_va, MTK_DL1_DMA_FRAMES,
						g_dl1_dma_write_frame, feed);
		afe_clean_dcache(g_dl1_dma_va, (size_t)MTK_DL1_DMA_FRAMES * g_dl1_ring.frame_bytes);
		g_dl1_dma_write_frame = (g_dl1_dma_write_frame + feed) % MTK_DL1_DMA_FRAMES;
	}
}

static void
mtk_afe_service_vul_dma(void)
{
	uint32_t hw_off_bytes, hw_frame, avail;

	if (!g_afe.vul_running || g_vul_dma_va == NULL) {
		return;
	}
	hw_off_bytes = mtk_afe_vul_hw_offset(&g_afe);
	hw_frame = hw_off_bytes / MTK_HAKIOS_MIC_FRAME_S16;
	avail = (hw_frame + MTK_VUL_DMA_FRAMES - g_vul_dma_read_frame) % MTK_VUL_DMA_FRAMES;
	if (avail == 0u) {
		return;
	}
	afe_inval_dcache(g_vul_dma_va, (size_t)MTK_VUL_DMA_FRAMES * MTK_HAKIOS_MIC_FRAME_S16);

	while (avail > 0u) {
		uint32_t chunk = MTK_VUL_DMA_FRAMES - g_vul_dma_read_frame;
		const int16_t *src;
		if (chunk > avail) {
			chunk = avail;
		}
		src = (const int16_t *)(const void *)(g_vul_dma_va +
						      (size_t)g_vul_dma_read_frame * MTK_HAKIOS_MIC_FRAME_S16);
		mtk_mic_ring_push_mono(&g_mic_ring, src, chunk);

		/* Optional HakiOS rec_sound_mic=1 diagnostic mirror */
		if (hakios_audio_recording_mic()) {
			int16_t stereo[256 * 2];
			uint32_t off = 0u;
			while (off < chunk) {
				uint32_t n = (chunk - off > 256u) ? 256u : (chunk - off);
				uint32_t i;
				for (i = 0u; i < n; i++) {
					stereo[i * 2u] = src[off + i];
					stereo[i * 2u + 1u] = src[off + i];
				}
				hakios_audio_record_fed(stereo, n);
				off += n;
			}
		}

		g_vul_dma_read_frame = (g_vul_dma_read_frame + chunk) % MTK_VUL_DMA_FRAMES;
		avail -= chunk;
	}
}

static void
mtk_afe_pump(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	uint32_t below = 0u, gen = 0u;
	bool muted = false;
	uint64_t deadline = 0u;

	if (g_afe_stopping) {
		return;
	}

	/* Poll CoreAudio volume changes from /dev/hakios-audio ioctl(HAKIOS_AUDIO_SET_VOLUME) */
	if (hakios_audio_volume(&below, &muted, &gen) && gen != g_last_vol_gen) {
		g_last_vol_gen = gen;
		g_dl1_ring.muted = muted;
		mtk_meizu_codecs_apply_volume(below, muted);
	}

	/* Start/stop AFE VUL capture on demand when mediaserverd opens /dev/hakios-mic */
	if (g_mic_open_count > 0u && !g_afe.vul_running) {
		g_vul_dma_read_frame = 0u;
		(void)mtk_afe_start_vul(&g_afe);
	} else if (g_mic_open_count == 0u && g_afe.vul_running) {
		mtk_afe_stop_vul(&g_afe);
	}

	mtk_afe_service_dl1_dma();
	mtk_afe_service_vul_dma();

	clock_interval_to_deadline(MTK_PUMP_INTERVAL_MS, NSEC_PER_MSEC, &deadline);
	thread_call_enter_delayed(g_pump_call, deadline);
}

/* =========================================================================
 * /dev/hakios-mic Character Device (Exact ABI Match with bsd/dev/hakios.mic.c)
 * ========================================================================= */

static int
mtk_mic_dev_open(__unused dev_t dev, __unused int flags, __unused int type,
		 __unused struct proc *p)
{
	g_mic_ring.primed = false;
	g_mic_ring.read_frames = __atomic_load_n(&g_mic_ring.written_frames, __ATOMIC_ACQUIRE);
	__atomic_add_fetch(&g_mic_open_count, 1u, __ATOMIC_SEQ_CST);
	return 0;
}

static int
mtk_mic_dev_close(__unused dev_t dev, __unused int flags, __unused int type,
		  __unused struct proc *p)
{
	if (g_mic_open_count > 0u) {
		__atomic_sub_fetch(&g_mic_open_count, 1u, __ATOMIC_SEQ_CST);
	}
	return 0;
}

static int
mtk_mic_dev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t tmp[512];
	int err = 0;

	while (uio_resid(uio) >= (user_ssize_t)MTK_HAKIOS_MIC_FRAME_S16 && err == 0) {
		uint32_t want = (uint32_t)(uio_resid(uio) / (user_ssize_t)MTK_HAKIOS_MIC_FRAME_S16);
		uint32_t got;
		if (want > 512u) {
			want = 512u;
		}
		got = mtk_mic_ring_read_nonblock(&g_mic_ring, tmp, want);
		if (got == 0u) {
			break; /* Non-blocking: CoreAudio HAL pads silence until primed */
		}
		err = uiomove((const char *)tmp, (int)(got * MTK_HAKIOS_MIC_FRAME_S16), uio);
	}
	return err;
}

static const struct cdevsw mtk_mic_cdevsw = {
	.d_open     = mtk_mic_dev_open,
	.d_close    = mtk_mic_dev_close,
	.d_read     = mtk_mic_dev_read,
	.d_write    = eno_rdwrt,
	.d_ioctl    = eno_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = eno_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0
};

/* =========================================================================
 * Public XNU Kernel Lifecycle Hooks
 * ========================================================================= */

void mtk_meizu_afe_init(void);
void mtk_meizu_afe_irq(void);
void mtk_meizu_afe_quiesce(void);

void
mtk_meizu_afe_init(void)
{
	mtk_audio_boot_cfg_t boot = mtk_audio_boot_cfg_default();
	uint32_t soc_arg = 0u, fmt24_arg = 0u;
	mtk_afe_soc_t soc;
	mtk_pcm_format_t fmt;
	mtk_afe_output_route_t route;
	mtk_afe_io_ops_t io;
	uint8_t *sw_ring_mem;
	int16_t *mic_ring_mem;
	uint32_t dl1_frame_bytes;
	uint64_t dl1_phys, vul_phys, deadline = 0u;
	int major;

	(void)PE_parse_boot_argn("meizu_audio", &boot.meizu_audio, sizeof(boot.meizu_audio));
	(void)PE_parse_boot_argn("meizu_hifi_dac", &boot.meizu_hifi_dac, sizeof(boot.meizu_hifi_dac));
	(void)PE_parse_boot_argn("meizu_audio_soc", &soc_arg, sizeof(soc_arg));
	(void)PE_parse_boot_argn("meizu_audio_24bit", &fmt24_arg, sizeof(fmt24_arg));

	if (!mtk_audio_afe_writes_allowed(&boot)) {
		printf("mtk-audio: disabled (meizu_audio=%u, zero hardware writes)\n",
		       boot.meizu_audio);
		return;
	}

	soc = (soc_arg == 1u) ? MTK_AFE_SOC_MT6797 : MTK_AFE_SOC_MT6757;
	fmt = (fmt24_arg == 1u) ? MTK_PCM_FMT_S24_LE : MTK_PCM_FMT_S16_LE;
	dl1_frame_bytes = (fmt == MTK_PCM_FMT_S24_LE) ? MTK_HAKIOS_AUDIO_FRAME_S24
						      : MTK_HAKIOS_AUDIO_FRAME_S16;

	/* Choose safest active route matching boot-args */
	if (soc == MTK_AFE_SOC_MT6757 && mtk_audio_hifi_dac_writes_allowed(&boot)) {
		route = MTK_AFE_ROUTE_PRO7_CS43130;
	} else if (mtk_audio_smartpa_writes_allowed(&boot)) {
		route = MTK_AFE_ROUTE_SMARTPA_I2S3;
	} else {
		route = MTK_AFE_ROUTE_MX6_MT6351;
	}

	g_afe_va = ml_io_map((vm_offset_t)MTK_AFE_PHYS_BASE, MTK_AFE_MMIO_SIZE);
	if (g_afe_va == 0u) {
		printf("mtk-audio: ml_io_map(0x%x) failed\n", MTK_AFE_PHYS_BASE);
		return;
	}

	sw_ring_mem = (uint8_t *)kalloc_data((size_t)MTK_DL1_SW_RING_FRAMES * dl1_frame_bytes,
					     Z_WAITOK | Z_ZERO);
	g_dl1_dma_va = (uint8_t *)kalloc_data((size_t)MTK_DL1_DMA_FRAMES * dl1_frame_bytes,
					      Z_WAITOK | Z_ZERO);
	g_vul_dma_va = (uint8_t *)kalloc_data((size_t)MTK_VUL_DMA_FRAMES * MTK_HAKIOS_MIC_FRAME_S16,
					      Z_WAITOK | Z_ZERO);
	mic_ring_mem = (int16_t *)kalloc_data((size_t)MTK_MIC_SW_RING_FRAMES * sizeof(int16_t),
					      Z_WAITOK | Z_ZERO);
	if (sw_ring_mem == NULL || g_dl1_dma_va == NULL || g_vul_dma_va == NULL ||
	    mic_ring_mem == NULL) {
		printf("mtk-audio: DMA/ring allocation failed\n");
		return;
	}

	(void)mtk_pcm_ring_init(&g_dl1_ring, sw_ring_mem, MTK_DL1_SW_RING_FRAMES, fmt,
				(route == MTK_AFE_ROUTE_SMARTPA_I2S3)
				    ? MTK_SAFE_SPK_PEAK_LIMIT_S16
				    : ((fmt == MTK_PCM_FMT_S24_LE) ? MTK_SAFE_PEAK_LIMIT_S24
								   : MTK_SAFE_HP_PEAK_LIMIT_S16));
	(void)mtk_mic_ring_init(&g_mic_ring, mic_ring_mem, MTK_MIC_SW_RING_FRAMES);

	io.read32 = afe_mmio_read32;
	io.write32 = afe_mmio_write32;
	io.udelay = afe_mmio_udelay;
	io.ctx = NULL;

	if (!mtk_afe_init(&g_afe, soc, &io, &boot)) {
		printf("mtk-audio: AFE init failed\n");
		return;
	}

	dl1_phys = kvtophys((vm_offset_t)g_dl1_dma_va);
	vul_phys = kvtophys((vm_offset_t)g_vul_dma_va);

	if (!mtk_afe_configure_dl1(&g_afe, dl1_phys, MTK_DL1_DMA_FRAMES * dl1_frame_bytes,
				   MTK_DL1_PERIOD_FRAMES, MTK_HAKIOS_AUDIO_RATE, fmt, route)) {
		printf("mtk-audio: DL1 config failed (route=%d)\n", (int)route);
		return;
	}
	(void)mtk_afe_configure_vul(&g_afe, vul_phys,
				    MTK_VUL_DMA_FRAMES * MTK_HAKIOS_MIC_FRAME_S16,
				    MTK_VUL_PERIOD_FRAMES, MTK_HAKIOS_MIC_RATE, true);

	/* Bring up external codecs (CS43130 / TFA98xx / MT6351) before unmuting */
	(void)mtk_meizu_codecs_init(soc, &boot, fmt, NULL);

	/* Start DL1 DMA and wire directly into /dev/hakios-audio */
	if (mtk_afe_start_dl1(&g_afe)) {
		hakios_audio_set_sink("mtk-afe", mtk_afe_audio_sink);
	}

	/* Expose /dev/hakios-mic for CoreAudio HAL input */
	major = cdevsw_add(-1, &mtk_mic_cdevsw);
	if (major >= 0) {
		(void)devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
				      0666, "hakios-mic");
	}

	g_pump_call = thread_call_allocate(mtk_afe_pump, NULL);
	if (g_pump_call != NULL) {
		clock_interval_to_deadline(MTK_PUMP_INTERVAL_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(g_pump_call, deadline);
	}

	printf("mtk-audio: %s ready (meizu_audio=%u hifi=%u route=%d spi=%u)\n",
	       g_afe.regs->soc_name, boot.meizu_audio, boot.meizu_hifi_dac,
	       (int)route, g_afe.regs->gic_spi);
}

void
mtk_meizu_afe_irq(void)
{
	uint32_t status = mtk_afe_handle_irq(&g_afe, &g_dl1_ring, &g_mic_ring);
	if ((status & MTK_AFE_IRQ1_STATUS) != 0u) {
		mtk_afe_service_dl1_dma();
	}
	if ((status & MTK_AFE_IRQ2_STATUS) != 0u) {
		mtk_afe_service_vul_dma();
	}
}

void
mtk_meizu_afe_quiesce(void)
{
	g_afe_stopping = true;
	mtk_meizu_codecs_quiesce();
	mtk_afe_quiesce(&g_afe);
}

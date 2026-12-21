/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_audio_hal_bridge.c
 *
 * XNU-8796 bsd/dev/ kernel module bridging HakiOS CoreAudio HAL
 * (/dev/hakios-audio & /dev/hakios-mic) directly to MediaTek MT6757CD
 * MTK_AFE (0x11220000) + Cirrus Logic CS43130 Hi-Fi DAC (I2C2 0x30) +
 * NXP TFA98xx SmartPA (I2C2 0x34) + 3.5 mm Jack Auto-Routing (GPIO11/ACCDET)
 * on Meizu PRO 7 Standard (pro7s / M1792L).
 *
 * Hardware & Safety Architecture:
 *   1. Strictly gated on boot-arg `meizu_audio=1|2` (default 0 -> ZERO MMIO,
 *      ZERO ml_io_map, ZERO I2C, ZERO GPIO writes!).
 *   2. P7-10 bring-up order enforced BEFORE touching 0x11220000 or I2C2:
 *        - SCPSYS/SPM SYS_AUDIO MTCMOS (0x10006314) power-on + SRAM ACK
 *        - INFRACFG_AO SW_CG_1[25] (AUDIO) + SW_CG_2[4,23,24] (26M + I2C2)
 *        - GPIO11 kept in mode 0 input (CS43130_IRQ EINT11 — NEVER I2S1_MCK!)
 *   3. Lock-free SPSC PCM ring (44.1 / 48 / 96 kHz, 16-bit & 24-bit stereo ->
 *      32-bit packed AFE DL1 DMA) with underrun zero-fill (zero buzz/pop) and
 *      soft 8 ms anti-pop fade-in/fade-out ramp on start/stop/route switches.
 *   4. Perceptual logarithmic CS43130 volume curve (0..100 -> -96..0 dB,
 *      0xC0..0x00 half-dB steps, mute at 0), <= -6 dB initial headphone
 *      load-impedance safety cap until user turns volume up, and hard
 *      <= -18 dB + -6 dBFS peak clamp on TFA98xx (only when meizu_audio=2).
 *   5. Automatic routing FSM:
 *        - PRO7_AUDIO_ROUTE_HEADPHONES_HIFI (CS43130 via AFE O28/O29 -> I2S1_DAC_2)
 *        - PRO7_AUDIO_ROUTE_SPEAKER (TFA98xx via AFE O00/O01 -> I2S3, meizu_audio=2)
 *        - PRO7_AUDIO_ROUTE_EARPIECE_CALL (ADDA DL O03/O04 + F37 mic-share pause)
 *   6. Sysctls under shared `kern.meizu` node (`SYSCTL_DECL(_kern_meizu);`):
 *        - `kern.meizu.audio_route` (RW route status / manual override / call test)
 *        - `kern.meizu.audio_vol`   (RW 0..100 UI volume / dB / CS43130 reg / caps)
 *
 * Target: ARMv8.0 Cortex-A53 (`-mcpu=cortex-a53 -mno-outline-atomics`, 0 PAN, 0 LSE).
 * Uses `delay()` exclusively (never `clock_delay_usec`).
 */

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
#include <sys/errno.h>
#include <sys/hakios.audio.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "mtk_pro7_audio_hal_bridge_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t    kvtophys(vm_offset_t va);

/* Weak cross-module hooks to MZ08 (mtk_meizu_afe.c + mtk_cs43130_dac.c) */
extern void mtk_meizu_codecs_apply_volume(uint32_t below_eighths, bool muted) __attribute__((weak));
extern bool mtk_meizu_cs43130_hp_present(void) __attribute__((weak));
extern void mtk_meizu_codecs_quiesce(void) __attribute__((weak));
extern void mtk_meizu_afe_quiesce(void) __attribute__((weak));

/* =========================================================================
 * Shared `kern.meizu` Sysctl Tree Declaration (owned by mtk_pro7_registry.c)
 * ========================================================================= */

SYSCTL_DECL(_kern_meizu);

/* =========================================================================
 * MTK_AFE Register Offsets (MT6757CD @ 0x11220000, verified against MZ08)
 * ========================================================================= */

#define AFE_AUDIO_TOP_CON0          0x0000u
#define AFE_AUDIO_TOP_CON1          0x0004u
#define AFE_DAC_CON0                0x0010u
#define AFE_DAC_CON1                0x0014u
#define AFE_CONN0                   0x0020u
#define AFE_CONN1                   0x0024u
#define AFE_CONN3                   0x002Cu
#define AFE_CONN4                   0x0030u
#define AFE_I2S_CON1                0x0034u
#define AFE_DL1_BASE                0x0040u
#define AFE_DL1_CUR                 0x0044u
#define AFE_DL1_END                 0x0048u
#define AFE_I2S_CON3                0x004Cu
#define AFE_CONN_24BIT              0x006Cu
#define AFE_VUL_BASE                0x0080u
#define AFE_VUL_END                 0x0088u
#define AFE_VUL_CUR                 0x008Cu
#define AFE_MEMIF_MSB               0x00CCu
#define AFE_ADDA_DL_SRC2_CON0       0x0108u
#define AFE_ADDA_DL_SRC2_CON1       0x010Cu
#define AFE_ADDA_UL_SRC_CON0        0x0114u
#define AFE_ADDA_TOP_CON0           0x0120u
#define AFE_ADDA_UL_DL_CON0         0x0124u
#define AFE_IRQ_MCU_CON             0x03A0u
#define AFE_IRQ_MCU_STATUS          0x03A4u
#define AFE_IRQ_MCU_CLR             0x03A8u
#define AFE_IRQ_MCU_CNT1            0x03ACu
#define AFE_IRQ_MCU_CNT2            0x03B0u
#define AFE_IRQ_MCU_EN              0x03B4u
#define AFE_MEMIF_PBUF_SIZE         0x03D8u
#define AFE_CONN9                   0x0440u
#define AFE_CONN10                  0x0444u
#define AFE_CONN28                  0x04BCu
#define AFE_CONN29                  0x04C0u

#define AFE_TOP0_CLK_ON_MASK        0x06004044u
#define AFE_TOP0_CLK_ON_VAL         0x00004000u
#define AFE_TOP0_PDN_ADC            (1u << 24)
#define AFE_TOP1_I2S1_CG            (1u << 5)
#define AFE_TOP1_I2S3_CG            (1u << 7)
#define AFE_DAC0_AFE_ON             (1u << 0)
#define AFE_DAC0_DL1_ON             (1u << 1)
#define AFE_DAC0_VUL_ON             (1u << 3)
#define AFE_DAC1_VUL_MONO           (1u << 27)
#define AFE_I2S_EN                  (1u << 0)
#define AFE_I2S_WLEN_32BIT          (1u << 1)
#define AFE_I2S_FMT_I2S             (1u << 3)
#define AFE_I2S_LOW_JITTER          (1u << 12)
#define AFE_I2S1_SRC_O03_O04        (1u << 16)
#define AFE_IRQ1_BIT                (1u << 0)
#define AFE_IRQ2_BIT                (1u << 1)
#define AFE_IRQ1_MISS_CLR           (1u << 8)
#define AFE_IRQ2_MISS_CLR           (1u << 9)
#define AFE_IRQ_ALL_CLR             0xFFFFu

/* Ring / DMA Geometry */
#define BRIDGE_SW_RING_FRAMES       16384u  /* power-of-two: 341 ms @ 48 kHz */
#define BRIDGE_DL1_DMA_FRAMES       4096u   /* 85.3 ms HW DMA ring */
#define BRIDGE_DL1_PERIOD_FRAMES    480u    /* 10 ms @ 48 kHz */
#define BRIDGE_VUL_DMA_FRAMES       4096u   /* 85.3 ms capture DMA ring */
#define BRIDGE_VUL_PERIOD_FRAMES    480u    /* 10 ms @ 48 kHz */
#define BRIDGE_MIC_SW_FRAMES        16384u  /* power-of-two matching hakios.mic.c */
#define BRIDGE_PUMP_INTERVAL_MS     10u

/* =========================================================================
 * Bridge Global State
 * ========================================================================= */

static LCK_GRP_DECLARE(pro7_audio_lck_grp, "meizu-pro7-audio-bridge");
static LCK_MTX_DECLARE(pro7_audio_lock, &pro7_audio_lck_grp);

typedef struct pro7_audio_bridge_state {
	pro7_audio_boot_policy_t policy;
	pro7_audio_pwr_state_t   pwr;
	pro7_pcm_spsc_ring_t     dl1_ring;
	pro7_ul1_mic_ring_t      mic_ring;
	pro7_audio_vol_ctrl_t    vol;
	pro7_audio_router_t      router;

	vm_offset_t              spm_va;
	vm_offset_t              infra_va;
	vm_offset_t              gpio_va;
	vm_offset_t              afe_va;

	int32_t                 *dl1_dma_va;    /* 32-bit packed stereo DMA ring */
	int16_t                 *vul_dma_va;    /* 16-bit mono/stereo capture DMA ring */
	uint64_t                 dl1_dma_phys;
	uint64_t                 vul_dma_phys;
	uint32_t                 dl1_dma_write_frame;
	uint32_t                 vul_dma_read_frame;

	uint32_t                 last_hal_vol_gen;
	uint32_t                 mic_open_count;
	bool                     vul_stereo_mode;
	bool                     dl1_running;
	bool                     vul_running;
	bool                     in_call_latched;
	bool                     initialized;
	volatile bool            stopping;
	thread_call_t            pump_call;
} pro7_audio_bridge_state_t;

static pro7_audio_bridge_state_t g_bridge;

/* =========================================================================
 * Strict Boot-Arg Gated MMIO Helpers (0 MMIO when meizu_audio == 0)
 * ========================================================================= */

static inline uint32_t
mmio_rd32(vm_offset_t base, uint32_t off)
{
	volatile uint32_t *reg;
	uint32_t val;

	if (base == 0u || off >= PRO7_MMIO_PAGE_SIZE ||
	    !pro7_audio_hw_allowed(&g_bridge.policy)) {
		return 0u;
	}
	reg = (volatile uint32_t *)(base + off);
	val = *reg;
#if defined(__aarch64__)
	__asm__ volatile("dsb ld" ::: "memory");
#endif
	return val;
}

static inline void
mmio_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
	volatile uint32_t *reg;

	if (base == 0u || off >= PRO7_MMIO_PAGE_SIZE ||
	    !pro7_audio_hw_allowed(&g_bridge.policy)) {
		return;
	}
	reg = (volatile uint32_t *)(base + off);
#if defined(__aarch64__)
	__asm__ volatile("dsb st" ::: "memory");
#endif
	*reg = val;
#if defined(__aarch64__)
	__asm__ volatile("dsb st" ::: "memory");
#endif
}

static inline void
afe_update32(uint32_t off, uint32_t mask, uint32_t val)
{
	uint32_t cur;

	if (!pro7_audio_hw_allowed(&g_bridge.policy) || g_bridge.afe_va == 0u) {
		return;
	}
	cur = mmio_rd32(g_bridge.afe_va, off);
	cur = (cur & ~mask) | (val & mask);
	mmio_wr32(g_bridge.afe_va, off, cur);
}

static uint32_t bridge_spm_rd32(void *ctx __unused, uint32_t off)   { return mmio_rd32(g_bridge.spm_va, off); }
static void     bridge_spm_wr32(void *ctx __unused, uint32_t off, uint32_t v)   { mmio_wr32(g_bridge.spm_va, off, v); }
static uint32_t bridge_infra_rd32(void *ctx __unused, uint32_t off) { return mmio_rd32(g_bridge.infra_va, off); }
static void     bridge_infra_wr32(void *ctx __unused, uint32_t off, uint32_t v) { mmio_wr32(g_bridge.infra_va, off, v); }
static uint32_t bridge_gpio_rd32(void *ctx __unused, uint32_t off)  { return mmio_rd32(g_bridge.gpio_va, off); }
static void     bridge_gpio_wr32(void *ctx __unused, uint32_t off, uint32_t v)  { mmio_wr32(g_bridge.gpio_va, off, v); }

static void
bridge_udelay(void *ctx __unused, uint32_t us)
{
	if (us > 0u) {
		delay((int)us); /* Always use XNU delay(), never clock_delay_usec */
	}
}

static void
bridge_clean_dcache(const void *addr, size_t len)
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
bridge_inval_dcache(const void *addr, size_t len)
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

static bool
bridge_gpio_read_pin(uint32_t pin)
{
	uint32_t v;

	if (g_bridge.gpio_va == 0u || pin >= PRO7_GPIO_MAX ||
	    !pro7_audio_hw_allowed(&g_bridge.policy)) {
		return false;
	}
	v = mmio_rd32(g_bridge.gpio_va, pro7_gpio_din_reg_off(pin));
	return ((v >> (pin % 32u)) & 1u) != 0u;
}

/* =========================================================================
 * MTK_AFE Crossbar, DL1 (32-bit packed) & VUL (UL1) Hardware Programming
 * ========================================================================= */

static void
bridge_afe_apply_route_hw(pro7_audio_route_t route)
{
	uint32_t rate_code = pro7_audio_afe_rate_code(g_bridge.policy.sample_rate_hz);
	uint32_t i2s_val;

	if (!pro7_audio_hw_allowed(&g_bridge.policy) || g_bridge.afe_va == 0u ||
	    rate_code == 0xFFFFFFFFu) {
		return;
	}

	/* Disable active DAIs before switching crossbar to guarantee zero pop */
	afe_update32(AFE_I2S_CON1, AFE_I2S_EN, 0u);
	afe_update32(AFE_I2S_CON3, AFE_I2S_EN, 0u);
	afe_update32(AFE_ADDA_DL_SRC2_CON0, 1u, 0u);

	i2s_val = AFE_I2S_LOW_JITTER | (rate_code << 8) | AFE_I2S_FMT_I2S | AFE_I2S_WLEN_32BIT;

	if (route == PRO7_AUDIO_ROUTE_HEADPHONES_HIFI &&
	    pro7_audio_hifi_allowed(&g_bridge.policy)) {
		/* DL1 (I05/I06) -> O28/O29 -> I2S1_DAC_2 (bit16=0) -> CS43130 */
		afe_update32(AFE_CONN28, PRO7_BIT(5), PRO7_BIT(5));
		afe_update32(AFE_CONN29, PRO7_BIT(6), PRO7_BIT(6));
		afe_update32(AFE_CONN_24BIT, PRO7_BIT(28) | PRO7_BIT(29),
			     PRO7_BIT(28) | PRO7_BIT(29));
		afe_update32(AFE_AUDIO_TOP_CON1, AFE_TOP1_I2S1_CG, 0u);
		mmio_wr32(g_bridge.afe_va, AFE_I2S_CON1, i2s_val | AFE_I2S_EN);
	} else if (route == PRO7_AUDIO_ROUTE_SPEAKER &&
		   pro7_audio_speaker_allowed(&g_bridge.policy)) {
		/* DL1 (I05/I06) -> O00/O01 -> I2S3 -> TFA98xx SmartPA (meizu_audio=2 only) */
		afe_update32(AFE_CONN0, PRO7_BIT(5), PRO7_BIT(5));
		afe_update32(AFE_CONN1, PRO7_BIT(6), PRO7_BIT(6));
		afe_update32(AFE_AUDIO_TOP_CON1, AFE_TOP1_I2S3_CG, 0u);
		mmio_wr32(g_bridge.afe_va, AFE_I2S_CON3, i2s_val | AFE_I2S_EN);
	} else if (route == PRO7_AUDIO_ROUTE_EARPIECE_CALL) {
		/* DL1 (I05/I06) -> O03/O04 -> ADDA DL SRC2 + I2S1_DAC (bit16=1) */
		afe_update32(AFE_CONN3, PRO7_BIT(5), PRO7_BIT(5));
		afe_update32(AFE_CONN4, PRO7_BIT(6), PRO7_BIT(6));
		mmio_wr32(g_bridge.afe_va, AFE_ADDA_DL_SRC2_CON0, (8u << 28) | 1u);
		mmio_wr32(g_bridge.afe_va, AFE_ADDA_DL_SRC2_CON1, 0xFFFF0000u);
		afe_update32(AFE_ADDA_UL_DL_CON0, 1u, 1u);
		mmio_wr32(g_bridge.afe_va, AFE_I2S_CON1,
			  i2s_val | AFE_I2S1_SRC_O03_O04 | AFE_I2S_EN);
	}
}

static bool
bridge_afe_start_dl1(void)
{
	uint32_t rate_code = pro7_audio_afe_rate_code(g_bridge.policy.sample_rate_hz);
	uint32_t dma_bytes = BRIDGE_DL1_DMA_FRAMES * PRO7_HAL_AFE32_FRAME_BYTES;

	if (!pro7_audio_hw_allowed(&g_bridge.policy) || g_bridge.afe_va == 0u ||
	    g_bridge.dl1_dma_phys == 0u || rate_code == 0xFFFFFFFFu) {
		return false;
	}

	/* Un-gate AFE internal clocks and clear stale IRQs */
	afe_update32(AFE_AUDIO_TOP_CON0, AFE_TOP0_CLK_ON_MASK, AFE_TOP0_CLK_ON_VAL);
	mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_CLR, AFE_IRQ_ALL_CLR);

	/* Program DL1 DMA ring BASE/END & MSB bit 0 for >= 4 GB PA */
	mmio_wr32(g_bridge.afe_va, AFE_DL1_BASE, (uint32_t)(g_bridge.dl1_dma_phys & 0xFFFFFFFFu));
	mmio_wr32(g_bridge.afe_va, AFE_DL1_END,
		  (uint32_t)((g_bridge.dl1_dma_phys + (uint64_t)dma_bytes - 1u) & 0xFFFFFFFFu));
	afe_update32(AFE_MEMIF_MSB, 1u << 0, (uint32_t)((g_bridge.dl1_dma_phys >> 32) & 1u));

	/* DL1 sample rate + stereo + MT6757 24-bit-in-32-bit fetch format (PBUF_SIZE[17:16]=3) */
	afe_update32(AFE_DAC_CON1, 0xFu | PRO7_BIT(21), rate_code);
	afe_update32(AFE_MEMIF_PBUF_SIZE, 0x3u | (0x3u << 16), 0x3u | (0x3u << 16));

	/* Program IRQ1 period counter & rate */
	mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_CNT1, BRIDGE_DL1_PERIOD_FRAMES);
	afe_update32(AFE_IRQ_MCU_CON, 0xFu << 4, rate_code << 4);

	/* Wire active route crossbar & DAI */
	bridge_afe_apply_route_hw(g_bridge.router.active_route);

	/* Enable AFE global + DL1 MEMIF + IRQ1 */
	afe_update32(AFE_DAC_CON0, AFE_DAC0_AFE_ON | AFE_DAC0_DL1_ON,
		     AFE_DAC0_AFE_ON | AFE_DAC0_DL1_ON);
	afe_update32(AFE_IRQ_MCU_EN, AFE_IRQ1_BIT, AFE_IRQ1_BIT);
	afe_update32(AFE_IRQ_MCU_CON, AFE_IRQ1_BIT, AFE_IRQ1_BIT);
	g_bridge.dl1_running = true;
	return true;
}

static void
bridge_afe_start_vul(void)
{
	uint32_t rate_code = pro7_audio_afe_rate_code(PRO7_HAL_RATE_48K);
	uint32_t frame_bytes = g_bridge.vul_stereo_mode ? PRO7_HAL_S16_FRAME_BYTES
							: PRO7_HAL_MIC_MONO_FRAME_BYTES;
	uint32_t dma_bytes = BRIDGE_VUL_DMA_FRAMES * frame_bytes;

	if (!pro7_audio_hw_allowed(&g_bridge.policy) || g_bridge.afe_va == 0u ||
	    g_bridge.vul_dma_phys == 0u || g_bridge.vul_running) {
		return;
	}

	afe_update32(AFE_AUDIO_TOP_CON0, AFE_TOP0_PDN_ADC, 0u);
	mmio_wr32(g_bridge.afe_va, AFE_VUL_BASE, (uint32_t)(g_bridge.vul_dma_phys & 0xFFFFFFFFu));
	mmio_wr32(g_bridge.afe_va, AFE_VUL_END,
		  (uint32_t)((g_bridge.vul_dma_phys + (uint64_t)dma_bytes - 1u) & 0xFFFFFFFFu));
	afe_update32(AFE_DAC_CON1, (0xFu << 16) | AFE_DAC1_VUL_MONO,
		     (rate_code << 16) | (g_bridge.vul_stereo_mode ? 0u : AFE_DAC1_VUL_MONO));
	afe_update32(AFE_CONN9, PRO7_BIT(3), PRO7_BIT(3));
	afe_update32(AFE_CONN10, PRO7_BIT(4), PRO7_BIT(4));
	afe_update32(AFE_ADDA_TOP_CON0, 1u, 0u);
	afe_update32(AFE_ADDA_UL_SRC_CON0, 0x001E0000u | 1u, (3u << 19) | (3u << 17) | 1u);
	afe_update32(AFE_ADDA_UL_DL_CON0, 1u, 1u);

	mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_CNT2, BRIDGE_VUL_PERIOD_FRAMES);
	afe_update32(AFE_IRQ_MCU_CON, 0xFu << 8, rate_code << 8);
	afe_update32(AFE_DAC_CON0, AFE_DAC0_AFE_ON | AFE_DAC0_VUL_ON,
		     AFE_DAC0_AFE_ON | AFE_DAC0_VUL_ON);
	afe_update32(AFE_IRQ_MCU_EN, AFE_IRQ2_BIT, AFE_IRQ2_BIT);
	afe_update32(AFE_IRQ_MCU_CON, AFE_IRQ2_BIT, AFE_IRQ2_BIT);
	g_bridge.vul_dma_read_frame = 0u;
	g_bridge.vul_running = true;
}

static void
bridge_afe_stop_vul(void)
{
	if (!pro7_audio_hw_allowed(&g_bridge.policy) || g_bridge.afe_va == 0u ||
	    !g_bridge.vul_running) {
		return;
	}
	afe_update32(AFE_IRQ_MCU_CON, AFE_IRQ2_BIT, 0u);
	afe_update32(AFE_IRQ_MCU_EN, AFE_IRQ2_BIT, 0u);
	mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_CLR, AFE_IRQ2_BIT | AFE_IRQ2_MISS_CLR);
	afe_update32(AFE_DAC_CON0, AFE_DAC0_VUL_ON, 0u);
	afe_update32(AFE_ADDA_UL_SRC_CON0, 1u, 0u);
	g_bridge.vul_running = false;
}

static void
bridge_apply_codec_volume_step(void)
{
	uint8_t atten = PRO7_CS43130_VOL_MUTE;
	bool hw_mute = true;
	uint32_t below_eighths;

	if (!pro7_audio_hw_allowed(&g_bridge.policy)) {
		return;
	}

	/* Step CS43130 attenuation smoothly by <= 2 half-dB steps (1.0 dB) per 10 ms tick */
	if (pro7_vol_step_cs43130(&g_bridge.vol, 2u, &atten, &hw_mute)) {
		if (g_bridge.router.active_route == PRO7_AUDIO_ROUTE_SPEAKER) {
			below_eighths = g_bridge.vol.tfa98xx_below_eighths;
		} else {
			below_eighths = hw_mute ? 0xFFFFFFFFu : ((uint32_t)atten * 4u);
		}
		if (mtk_meizu_codecs_apply_volume != NULL) {
			mtk_meizu_codecs_apply_volume(below_eighths, hw_mute);
		}
	}
}

/* =========================================================================
 * CoreAudio /dev/hakios-audio Sink Callback (Lock-Free, Non-Blocking)
 * ========================================================================= */

static uint32_t
bridge_hakios_audio_sink(const int16_t *frames, uint32_t count)
{
	if (!g_bridge.initialized || g_bridge.stopping) {
		return 0u;
	}
	return pro7_pcm_spsc_write_s16(&g_bridge.dl1_ring, frames, count);
}

/* =========================================================================
 * DMA Service Routines (DL1 Playback & VUL Capture)
 * ========================================================================= */

static void
bridge_service_dl1_dma(void)
{
	uint32_t cur, base, dma_bytes, hw_frame, pending;
	int32_t peak_limit;
	bool muted_or_off;

	if (!g_bridge.dl1_running || g_bridge.dl1_dma_va == NULL) {
		return;
	}
	dma_bytes = BRIDGE_DL1_DMA_FRAMES * PRO7_HAL_AFE32_FRAME_BYTES;
	cur = mmio_rd32(g_bridge.afe_va, AFE_DL1_CUR);
	base = (uint32_t)(g_bridge.dl1_dma_phys & 0xFFFFFFFFu);
	hw_frame = (cur >= base && (cur - base) < dma_bytes)
		       ? ((cur - base) / PRO7_HAL_AFE32_FRAME_BYTES)
		       : 0u;

	pending = (g_bridge.dl1_dma_write_frame + BRIDGE_DL1_DMA_FRAMES - hw_frame) %
		  BRIDGE_DL1_DMA_FRAMES;
	if (pending < (BRIDGE_DL1_PERIOD_FRAMES * 2u)) {
		uint32_t feed = (BRIDGE_DL1_PERIOD_FRAMES * 2u) - pending;
		peak_limit = pro7_router_peak_limit_afe32(g_bridge.router.active_route);
		muted_or_off = g_bridge.vol.muted ||
			       (g_bridge.router.active_route == PRO7_AUDIO_ROUTE_OFF);

		(void)pro7_pcm_spsc_drain_to_afe32(&g_bridge.dl1_ring,
						   g_bridge.dl1_dma_va,
						   BRIDGE_DL1_DMA_FRAMES,
						   g_bridge.dl1_dma_write_frame,
						   feed, peak_limit, muted_or_off);
		bridge_clean_dcache(g_bridge.dl1_dma_va, dma_bytes);
		g_bridge.dl1_dma_write_frame =
		    (g_bridge.dl1_dma_write_frame + feed) % BRIDGE_DL1_DMA_FRAMES;
	}
}

static void
bridge_service_vul_dma(void)
{
	uint32_t frame_bytes, dma_bytes, cur, base, hw_frame, avail;

	if (!g_bridge.vul_running || g_bridge.vul_dma_va == NULL ||
	    g_bridge.router.mic_paused_for_call) {
		return;
	}
	frame_bytes = g_bridge.vul_stereo_mode ? PRO7_HAL_S16_FRAME_BYTES
					       : PRO7_HAL_MIC_MONO_FRAME_BYTES;
	dma_bytes = BRIDGE_VUL_DMA_FRAMES * frame_bytes;
	cur = mmio_rd32(g_bridge.afe_va, AFE_VUL_CUR);
	base = (uint32_t)(g_bridge.vul_dma_phys & 0xFFFFFFFFu);
	hw_frame = (cur >= base && (cur - base) < dma_bytes)
		       ? ((cur - base) / frame_bytes)
		       : 0u;
	avail = (hw_frame + BRIDGE_VUL_DMA_FRAMES - g_bridge.vul_dma_read_frame) %
		BRIDGE_VUL_DMA_FRAMES;
	if (avail == 0u) {
		return;
	}

	bridge_inval_dcache(g_bridge.vul_dma_va, dma_bytes);
	while (avail > 0u) {
		uint32_t chunk = BRIDGE_VUL_DMA_FRAMES - g_bridge.vul_dma_read_frame;
		if (chunk > avail) {
			chunk = avail;
		}
		if (g_bridge.vul_stereo_mode) {
			const int16_t *src = g_bridge.vul_dma_va +
					     (size_t)g_bridge.vul_dma_read_frame * 2u;
			pro7_ul1_mic_push_stereo(&g_bridge.mic_ring, src, chunk, false);
		} else {
			const int16_t *src = g_bridge.vul_dma_va + g_bridge.vul_dma_read_frame;
			pro7_ul1_mic_push_mono(&g_bridge.mic_ring, src, chunk);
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
		}
		g_bridge.vul_dma_read_frame =
		    (g_bridge.vul_dma_read_frame + chunk) % BRIDGE_VUL_DMA_FRAMES;
		avail -= chunk;
	}
}

/* =========================================================================
 * Periodic 10 ms Pump: CoreAudio Volume + Jack/Call Auto-Routing + DMA Feed
 * ========================================================================= */

static void
bridge_pump_tick(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	uint32_t below = 0u, gen = 0u;
	bool muted = false;
	bool accdet_inserted, gpio11_irq_low, cs43130_plug;
	bool route_changed;
	uint64_t deadline = 0u;

	if (g_bridge.stopping) {
		return;
	}

	lck_mtx_lock(&pro7_audio_lock);

	/* 1. Sync CoreAudio HAL /dev/hakios-audio volume changes */
	if (hakios_audio_volume(&below, &muted, &gen) && gen != g_bridge.last_hal_vol_gen) {
		uint32_t ui_v = pro7_hakios_below_to_ui_vol(below, muted);
		g_bridge.last_hal_vol_gen = gen;
		pro7_vol_set_ui(&g_bridge.vol, ui_v, muted, true);
	}

	/* 2. Sample 3.5 mm jack detect (ACCDET GPIO0 active-low + GPIO11 CS43130_IRQ + CS43130) */
	accdet_inserted = !bridge_gpio_read_pin(PRO7_PIN_ACCDET_EINT0);
	gpio11_irq_low = !bridge_gpio_read_pin(PRO7_PIN_CS43130_IRQ);
	cs43130_plug = (mtk_meizu_cs43130_hp_present != NULL) ? mtk_meizu_cs43130_hp_present() : false;

	route_changed = pro7_router_update(&g_bridge.router,
					   accdet_inserted,
					   gpio11_irq_low,
					   cs43130_plug,
					   g_bridge.in_call_latched,
					   PRO7_HP_LOAD_UNKNOWN,
					   &g_bridge.vol,
					   &g_bridge.mic_ring,
					   &g_bridge.dl1_ring);
	if (route_changed) {
		bridge_afe_apply_route_hw(g_bridge.router.active_route);
		printf("mtk-pro7-audio: route -> %s (jack=%d call=%d f37_mic_pause=%d)\n",
		       pro7_audio_route_name(g_bridge.router.active_route),
		       g_bridge.router.jack_debounced ? 1 : 0,
		       g_bridge.router.in_voice_call ? 1 : 0,
		       g_bridge.router.mic_paused_for_call ? 1 : 0);
	}

	/* 3. Smooth per-step CS43130 / clamped TFA98xx volume ramp */
	bridge_apply_codec_volume_step();

	/* 4. Start/stop UL1 VUL capture honoring F37 voice-call mic-share pause */
	if (g_bridge.mic_open_count > 0u && !g_bridge.router.mic_paused_for_call) {
		if (!g_bridge.vul_running) {
			bridge_afe_start_vul();
		}
	} else if (g_bridge.vul_running) {
		bridge_afe_stop_vul();
	}

	/* 5. Service DL1 & VUL DMA rings */
	bridge_service_dl1_dma();
	bridge_service_vul_dma();

	lck_mtx_unlock(&pro7_audio_lock);

	clock_interval_to_deadline(BRIDGE_PUMP_INTERVAL_MS, NSEC_PER_MSEC, &deadline);
	thread_call_enter_delayed(g_bridge.pump_call, deadline);
}

/* =========================================================================
 * /dev/hakios-mic Character Device (Exact ABI Match + F37 Mic-Share Pause)
 * ========================================================================= */

static int
bridge_mic_open(__unused dev_t dev, __unused int flags, __unused int type,
		__unused struct proc *p)
{
	lck_mtx_lock(&pro7_audio_lock);
	g_bridge.mic_ring.primed = false;
	g_bridge.mic_ring.read_frames =
	    __atomic_load_n(&g_bridge.mic_ring.written_frames, __ATOMIC_ACQUIRE);
	g_bridge.mic_open_count++;
	lck_mtx_unlock(&pro7_audio_lock);
	return 0;
}

static int
bridge_mic_close(__unused dev_t dev, __unused int flags, __unused int type,
		 __unused struct proc *p)
{
	lck_mtx_lock(&pro7_audio_lock);
	if (g_bridge.mic_open_count > 0u) {
		g_bridge.mic_open_count--;
	}
	lck_mtx_unlock(&pro7_audio_lock);
	return 0;
}

static int
bridge_mic_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t tmp[512];
	int err = 0;

	while (uio_resid(uio) >= (user_ssize_t)PRO7_HAL_MIC_MONO_FRAME_BYTES && err == 0) {
		uint32_t want = (uint32_t)(uio_resid(uio) / (user_ssize_t)PRO7_HAL_MIC_MONO_FRAME_BYTES);
		uint32_t got;
		if (want > 512u) {
			want = 512u;
		}
		got = pro7_ul1_mic_read_nonblock(&g_bridge.mic_ring, tmp, want);
		if (got == 0u) {
			break; /* Non-blocking: HAL pads silence while unprimed or F37 paused */
		}
		err = uiomove((caddr_t)tmp, (int)(got * PRO7_HAL_MIC_MONO_FRAME_BYTES), uio);
	}
	return err;
}

static const struct cdevsw bridge_mic_cdevsw = {
	.d_open     = bridge_mic_open,
	.d_close    = bridge_mic_close,
	.d_read     = bridge_mic_read,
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
 * Sysctls: `kern.meizu.audio_route` & `kern.meizu.audio_vol`
 * ========================================================================= */

static int
sysctl_kern_meizu_audio_route SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[256];
	int err;

	lck_mtx_lock(&pro7_audio_lock);
	snprintf(buf, sizeof(buf),
		 "route=%s mode=%u rate=%u jack=%u call=%u f37_mic_pause=%u "
		 "sys_audio=%u cg1_aud=%u gpio11_ok=%u switches=%llu underruns=%llu",
		 pro7_audio_route_name(g_bridge.router.active_route),
		 g_bridge.policy.meizu_audio,
		 g_bridge.policy.sample_rate_hz,
		 g_bridge.router.jack_debounced ? 1u : 0u,
		 g_bridge.router.in_voice_call ? 1u : 0u,
		 g_bridge.router.mic_paused_for_call ? 1u : 0u,
		 g_bridge.pwr.sys_audio_on ? 1u : 0u,
		 g_bridge.pwr.infra_cg1_audio_ungated ? 1u : 0u,
		 g_bridge.pwr.gpio11_verified_eint11 ? 1u : 0u,
		 (unsigned long long)g_bridge.router.route_switches,
		 (unsigned long long)g_bridge.dl1_ring.underrun_frames);
	lck_mtx_unlock(&pro7_audio_lock);

	err = SYSCTL_OUT(req, buf, strlen(buf) + 1u);
	if (err != 0 || req->newptr == USER_ADDR_NULL) {
		return err;
	}

	memset(buf, 0, sizeof(buf));
	if (req->newlen >= sizeof(buf)) {
		return EINVAL;
	}
	err = SYSCTL_IN(req, buf, req->newlen);
	if (err != 0) {
		return err;
	}

	lck_mtx_lock(&pro7_audio_lock);
	if (!pro7_audio_hw_allowed(&g_bridge.policy)) {
		lck_mtx_unlock(&pro7_audio_lock);
		return EPERM;
	}
	if (strncmp(buf, "auto", 4) == 0) {
		(void)pro7_router_set_override(&g_bridge.router, PRO7_ROUTE_OVERRIDE_AUTO,
					       &g_bridge.dl1_ring);
	} else if (strncmp(buf, "headphones", 10) == 0) {
		(void)pro7_router_set_override(&g_bridge.router, PRO7_ROUTE_OVERRIDE_HEADPHONES,
					       &g_bridge.dl1_ring);
	} else if (strncmp(buf, "speaker", 7) == 0) {
		if (!pro7_router_set_override(&g_bridge.router, PRO7_ROUTE_OVERRIDE_SPEAKER,
					      &g_bridge.dl1_ring)) {
			lck_mtx_unlock(&pro7_audio_lock);
			return EPERM;
		}
	} else if (strncmp(buf, "earpiece", 8) == 0) {
		(void)pro7_router_set_override(&g_bridge.router, PRO7_ROUTE_OVERRIDE_EARPIECE_CALL,
					       &g_bridge.dl1_ring);
	} else if (strncmp(buf, "call=1", 6) == 0) {
		g_bridge.in_call_latched = true;
	} else if (strncmp(buf, "call=0", 6) == 0) {
		g_bridge.in_call_latched = false;
	} else {
		lck_mtx_unlock(&pro7_audio_lock);
		return EINVAL;
	}
	bridge_afe_apply_route_hw(g_bridge.router.active_route);
	lck_mtx_unlock(&pro7_audio_lock);
	return 0;
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, audio_route,
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_kern_meizu_audio_route, "A",
    "Meizu PRO 7 audio route FSM telemetry and override (auto|headphones|speaker|earpiece|call=0|1)");

static int
sysctl_kern_meizu_audio_vol SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[224];
	int32_t db10;
	int err;

	lck_mtx_lock(&pro7_audio_lock);
	db10 = pro7_cs43130_atten_to_db_tenths(g_bridge.vol.cs43130_target_atten);
	snprintf(buf, sizeof(buf),
		 "ui=%u muted=%u cs43130_reg=0x%02x cs43130_cur=0x%02x db=%d.%d "
		 "hp_cap_6db=%u tfa_below_8ths=%u",
		 g_bridge.vol.ui_vol,
		 g_bridge.vol.muted ? 1u : 0u,
		 g_bridge.vol.cs43130_target_atten,
		 g_bridge.vol.cs43130_cur_atten,
		 db10 / 10, (db10 < 0) ? ((-db10) % 10) : (db10 % 10),
		 g_bridge.vol.hp_safety_cap_active ? 1u : 0u,
		 g_bridge.vol.tfa98xx_below_eighths);
	lck_mtx_unlock(&pro7_audio_lock);

	err = SYSCTL_OUT(req, buf, strlen(buf) + 1u);
	if (err != 0 || req->newptr == USER_ADDR_NULL) {
		return err;
	}

	memset(buf, 0, sizeof(buf));
	if (req->newlen >= sizeof(buf)) {
		return EINVAL;
	}
	err = SYSCTL_IN(req, buf, req->newlen);
	if (err != 0) {
		return err;
	}

	lck_mtx_lock(&pro7_audio_lock);
	if (!pro7_audio_hw_allowed(&g_bridge.policy)) {
		lck_mtx_unlock(&pro7_audio_lock);
		return EPERM;
	}
	if (strncmp(buf, "mute", 4) == 0) {
		pro7_vol_set_ui(&g_bridge.vol, 0u, true, true);
	} else {
		uint32_t v = 0u;
		size_t i = 0u;
		bool any_digit = false;
		while (i < sizeof(buf) && buf[i] >= '0' && buf[i] <= '9') {
			any_digit = true;
			v = v * 10u + (uint32_t)(buf[i] - '0');
			if (v > PRO7_CS43130_UI_VOL_MAX) {
				v = PRO7_CS43130_UI_VOL_MAX;
			}
			i++;
		}
		if (!any_digit) {
			lck_mtx_unlock(&pro7_audio_lock);
			return EINVAL;
		}
		pro7_vol_set_ui(&g_bridge.vol, v, (v == 0u), true);
	}
	bridge_apply_codec_volume_step();
	lck_mtx_unlock(&pro7_audio_lock);
	return 0;
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, audio_vol,
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_kern_meizu_audio_vol, "A",
    "Meizu PRO 7 perceptual logarithmic volume (0..100 or mute) with CS43130/TFA98xx caps");

/* =========================================================================
 * Public XNU Lifecycle & Voice-Call Hooks
 * ========================================================================= */

void mtk_pro7_audio_hal_bridge_init(void);
void mtk_pro7_audio_hal_bridge_irq(void);
void mtk_pro7_audio_hal_bridge_set_call_active(bool active);
void mtk_pro7_audio_hal_bridge_quiesce(void);

void
mtk_pro7_audio_hal_bridge_set_call_active(bool active)
{
	lck_mtx_lock(&pro7_audio_lock);
	g_bridge.in_call_latched = active;
	if (g_bridge.initialized) {
		bool changed = pro7_router_update(&g_bridge.router,
						  g_bridge.router.accdet_low_present,
						  g_bridge.router.gpio11_irq_pending,
						  g_bridge.router.jack_raw_present,
						  active,
						  g_bridge.vol.hp_load_class,
						  &g_bridge.vol,
						  &g_bridge.mic_ring,
						  &g_bridge.dl1_ring);
		if (changed) {
			bridge_afe_apply_route_hw(g_bridge.router.active_route);
		}
		if (g_bridge.router.mic_paused_for_call && g_bridge.vul_running) {
			bridge_afe_stop_vul();
		}
	}
	lck_mtx_unlock(&pro7_audio_lock);
}

void
mtk_pro7_audio_hal_bridge_init(void)
{
	pro7_audio_boot_policy_t pol = pro7_audio_boot_policy_default();
	pro7_audio_hw_ops_t hw_ops;
	uint32_t rate_arg = PRO7_HAL_RATE_48K;
	uint32_t f37_arg = 1u;
	uint32_t hifi_arg = 1u;
	int32_t *sw_ring_mem;
	int16_t *mic_ring_mem;
	uint64_t deadline = 0u;
	int major;

	(void)PE_parse_boot_argn("meizu_audio", &pol.meizu_audio, sizeof(pol.meizu_audio));
	if (!pro7_audio_hw_allowed(&pol)) {
		/* Strict 0-MMIO invariant: do NOT map or touch ANY hardware register */
		g_bridge.policy = pol;
		pro7_vol_init(&g_bridge.vol);
		pro7_router_init(&g_bridge.router, &pol);
		printf("mtk-pro7-audio: disabled (meizu_audio=%u, 0 MMIO)\n", pol.meizu_audio);
		return;
	}

	(void)PE_parse_boot_argn("meizu_hifi_dac", &hifi_arg, sizeof(hifi_arg));
	(void)PE_parse_boot_argn("meizu_audio_rate", &rate_arg, sizeof(rate_arg));
	(void)PE_parse_boot_argn("meizu_call_mic_share", &f37_arg, sizeof(f37_arg));

	pol.meizu_hifi_dac = (hifi_arg != 0u) ? 1u : 0u;
	pol.sample_rate_hz = pro7_audio_rate_valid(rate_arg) ? rate_arg : PRO7_HAL_RATE_48K;
	pol.use_24bit_dma = true;
	pol.call_mic_share_f37 = (f37_arg != 0u);

	lck_mtx_lock(&pro7_audio_lock);
	g_bridge.policy = pol;
	pro7_vol_init(&g_bridge.vol);
	pro7_router_init(&g_bridge.router, &pol);

	/* Map SCPSYS/SPM, INFRACFG_AO, GPIO, and MTK_AFE */
	g_bridge.spm_va   = ml_io_map((vm_offset_t)PRO7_SCPSYS_SPM_PA, PRO7_MMIO_PAGE_SIZE);
	g_bridge.infra_va = ml_io_map((vm_offset_t)PRO7_INFRACFG_AO_PA, PRO7_MMIO_PAGE_SIZE);
	g_bridge.gpio_va  = ml_io_map((vm_offset_t)PRO7_GPIO_PA, PRO7_MMIO_PAGE_SIZE);
	g_bridge.afe_va   = ml_io_map((vm_offset_t)PRO7_AFE_PA, PRO7_MMIO_PAGE_SIZE);
	if (g_bridge.spm_va == 0u || g_bridge.infra_va == 0u ||
	    g_bridge.gpio_va == 0u || g_bridge.afe_va == 0u) {
		lck_mtx_unlock(&pro7_audio_lock);
		printf("mtk-pro7-audio: ml_io_map failed\n");
		return;
	}

	/* P7-10 Mandatory Power/Clock/GPIO11 sequence BEFORE touching AFE or I2C2! */
	hw_ops.spm_rd32   = bridge_spm_rd32;
	hw_ops.spm_wr32   = bridge_spm_wr32;
	hw_ops.infra_rd32 = bridge_infra_rd32;
	hw_ops.infra_wr32 = bridge_infra_wr32;
	hw_ops.gpio_rd32  = bridge_gpio_rd32;
	hw_ops.gpio_wr32  = bridge_gpio_wr32;
	hw_ops.udelay     = bridge_udelay;
	hw_ops.ctx        = NULL;

	if (!pro7_audio_power_clocks_enable(&g_bridge.policy, &hw_ops, &g_bridge.pwr, 2000u)) {
		lck_mtx_unlock(&pro7_audio_lock);
		printf("mtk-pro7-audio: SYS_AUDIO/INFRA_SW_CG_1[25] bring-up failed\n");
		return;
	}

	/* Allocate lock-free SPSC software rings and DMA buffers */
	sw_ring_mem = (int32_t *)kalloc_data((size_t)BRIDGE_SW_RING_FRAMES * PRO7_HAL_AFE32_FRAME_BYTES,
					     Z_WAITOK | Z_ZERO);
	g_bridge.dl1_dma_va = (int32_t *)kalloc_data((size_t)BRIDGE_DL1_DMA_FRAMES * PRO7_HAL_AFE32_FRAME_BYTES,
						     Z_WAITOK | Z_ZERO);
	g_bridge.vul_dma_va = (int16_t *)kalloc_data((size_t)BRIDGE_VUL_DMA_FRAMES * PRO7_HAL_S16_FRAME_BYTES,
						     Z_WAITOK | Z_ZERO);
	mic_ring_mem = (int16_t *)kalloc_data((size_t)BRIDGE_MIC_SW_FRAMES * sizeof(int16_t),
					      Z_WAITOK | Z_ZERO);
	if (sw_ring_mem == NULL || g_bridge.dl1_dma_va == NULL ||
	    g_bridge.vul_dma_va == NULL || mic_ring_mem == NULL) {
		lck_mtx_unlock(&pro7_audio_lock);
		printf("mtk-pro7-audio: ring/DMA kalloc_data failed\n");
		return;
	}

	(void)pro7_pcm_spsc_init(&g_bridge.dl1_ring, sw_ring_mem,
				 BRIDGE_SW_RING_FRAMES, pol.sample_rate_hz);
	(void)pro7_ul1_mic_init(&g_bridge.mic_ring, mic_ring_mem, BRIDGE_MIC_SW_FRAMES);

	g_bridge.dl1_dma_phys = kvtophys((vm_offset_t)g_bridge.dl1_dma_va);
	g_bridge.vul_dma_phys = kvtophys((vm_offset_t)g_bridge.vul_dma_va);

	/* Evaluate initial route and start AFE DL1 DMA */
	g_bridge.router.active_route = pro7_router_compute_target(&g_bridge.router);
	if (bridge_afe_start_dl1()) {
		hakios_audio_set_sink("mtk-pro7-audio-bridge", bridge_hakios_audio_sink);
	}

	/* Expose /dev/hakios-mic with F37 call mic-share pause */
	major = cdevsw_add(-1, &bridge_mic_cdevsw);
	if (major >= 0) {
		(void)devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
				      0666, "hakios-mic");
	}

	g_bridge.initialized = true;
	g_bridge.pump_call = thread_call_allocate(bridge_pump_tick, NULL);
	if (g_bridge.pump_call != NULL) {
		clock_interval_to_deadline(BRIDGE_PUMP_INTERVAL_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(g_bridge.pump_call, deadline);
	}
	lck_mtx_unlock(&pro7_audio_lock);

	printf("mtk-pro7-audio: ready (mode=%u hifi=%u rate=%u route=%s sys_audio=%u cg1=%u gpio11=%u)\n",
	       pol.meizu_audio, pol.meizu_hifi_dac, pol.sample_rate_hz,
	       pro7_audio_route_name(g_bridge.router.active_route),
	       g_bridge.pwr.sys_audio_on ? 1u : 0u,
	       g_bridge.pwr.infra_cg1_audio_ungated ? 1u : 0u,
	       g_bridge.pwr.gpio11_verified_eint11 ? 1u : 0u);
}

void
mtk_pro7_audio_hal_bridge_irq(void)
{
	uint32_t status, clr = 0u;

	if (!g_bridge.initialized || g_bridge.stopping ||
	    !pro7_audio_hw_allowed(&g_bridge.policy) || g_bridge.afe_va == 0u) {
		return;
	}
	status = mmio_rd32(g_bridge.afe_va, AFE_IRQ_MCU_STATUS);
	if (status == 0u) {
		return;
	}
	if ((status & AFE_IRQ1_BIT) != 0u) {
		clr |= AFE_IRQ1_BIT | AFE_IRQ1_MISS_CLR;
		bridge_service_dl1_dma();
	}
	if ((status & AFE_IRQ2_BIT) != 0u) {
		clr |= AFE_IRQ2_BIT | AFE_IRQ2_MISS_CLR;
		bridge_service_vul_dma();
	}
	if (clr == 0u) {
		clr = status & 0x7Fu;
	}
	mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_CLR, clr);
}

/* Panic/warm-return safe quiesce (no sleeps, 0 MMIO when meizu_audio=0) */
void
mtk_pro7_audio_hal_bridge_quiesce(void)
{
	g_bridge.stopping = true;
	if (!pro7_audio_hw_allowed(&g_bridge.policy)) {
		return;
	}
	if (mtk_meizu_codecs_quiesce != NULL) {
		mtk_meizu_codecs_quiesce();
	}
	if (g_bridge.afe_va != 0u) {
		mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_CON, 0u);
		mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_EN, 0u);
		mmio_wr32(g_bridge.afe_va, AFE_IRQ_MCU_CLR, AFE_IRQ_ALL_CLR);
		mmio_wr32(g_bridge.afe_va, AFE_DAC_CON0, 0u);
		afe_update32(AFE_I2S_CON1, AFE_I2S_EN, 0u);
		afe_update32(AFE_I2S_CON3, AFE_I2S_EN, 0u);
	}
	if (mtk_meizu_afe_quiesce != NULL) {
		mtk_meizu_afe_quiesce();
	}
	g_bridge.dl1_running = false;
	g_bridge.vul_running = false;
	g_bridge.router.active_route = PRO7_AUDIO_ROUTE_OFF;
}

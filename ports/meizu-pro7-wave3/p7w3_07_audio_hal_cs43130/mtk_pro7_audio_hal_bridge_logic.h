/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_audio_hal_bridge_logic.h
 *
 * Pure freestanding C11 core logic for the Meizu PRO 7 (MT6757CD / Helio P25)
 * HakiosAudio CoreAudio HAL <-> MTK_AFE (0x11220000) + Cirrus Logic CS43130
 * Hi-Fi DAC (I2C2 0x30) + NXP TFA98xx SmartPA (I2C2 0x34) + 3.5 mm Jack
 * Auto-Routing Bridge.
 *
 * Compiles cleanly under both:
 *   - XNU-8796 kernel (-DKERNEL, ARMv8.0 Cortex-A53 freestanding, 0 PAN, 0 LSE, 0 FP)
 *   - Host C11 test harness (-std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined)
 *
 * Verified hardware truth (PRO 7 Standard / pro7s / M1792L, MT6757CD):
 *   - P7-10 Power & Clocks:
 *       * SCPSYS/SPM @ 0x10006000: SPM_AUDIO_PWR_CON @ +0x0314 (0x10006314),
 *         PWR_STATUS/2ND @ +0x0180/+0x0184 BIT(24), SRAM_PDN=0xF<<8, ACK=0xF<<12.
 *       * INFRACFG_AO @ 0x10001000: SW_CG_1_CLR (+0x008C) BIT(25) AUDIO_CG,
 *         SW_CG_2_CLR (+0x00A8) BIT(4) AUDIO_26M_BCLK | BIT(23) I2C2_ARB | BIT(24) I2C2_IMM.
 *   - P7-10 GPIO Pinmux Safety:
 *       * GPIO11 is CS43130_IRQ (EINT11, mode 0 input, falling edge) — NEVER mode 3 (I2S1_MCK)!
 *         Stock PRO 7 CS43130 clocks from its own 26 MHz XTAL + internal PLL.
 *       * GPIO0 is ACCDET jack detect (EINT0, mode 0 input, active-low level).
 *       * GPIO14 = CS43130_RST, GPIO16 = CS43130 VA/VCP 1.8V EN, GPIO18..20 = I2S1 (mode 6).
 *       * GPIO51 = TFA98xx_RST, GPIO12 = TFA98xx_IRQ, GPIO24/26 = I2S2_DI/I2S3_BCK (mode 6).
 *   - HakiOS CoreAudio HAL ABI (bsd/sys/hakios.audio.h, bsd/dev/hakios.audio.c, bsd/dev/hakios.mic.c):
 *       * /dev/hakios-audio: write() 48 kHz S16_LE stereo (4 B/frame), ioctl(HAKIOS_AUDIO_SET_VOLUME)
 *         with struct hakios_audio_volume { uint32_t below (1/8 dB); uint32_t muted; }.
 *       * /dev/hakios-mic: non-blocking read() 48 kHz S16_LE mono (2 B/frame), RING_KEEP=1920 (40 ms),
 *         RING_MOST=4800 (100 ms), F37 mic-share pause during active voice calls.
 *
 * SAFETY CONTRACT:
 *   - meizu_audio=0 (default): ZERO MMIO, ZERO I2C, ZERO GPIO writes anywhere.
 *   - meizu_audio=1: AFE + CS43130 Hi-Fi HP + Earpiece + Mic only; TFA98xx strictly blocked.
 *   - meizu_audio=2: Enables TFA98xx loudspeaker hard-clamped <= -18.0 dB & <= -6 dBFS digital peak.
 *   - CS43130 headphone load-impedance cap holds output <= -6.0 dB (0x0C) on plug-in until user
 *     explicitly turns volume up.
 */

#ifndef _MTK_PRO7_AUDIO_HAL_BRIDGE_LOGIC_H_
#define _MTK_PRO7_AUDIO_HAL_BRIDGE_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PRO7_BIT
#define PRO7_BIT(n)                     (1u << (n))
#endif

/* =========================================================================
 * 1. Verified MT6757CD (Meizu PRO 7) Physical Bases, Clocks, Power & Pins
 * ========================================================================= */

#define PRO7_INFRACFG_AO_PA             0x10001000u
#define PRO7_GPIO_PA                    0x10005000u
#define PRO7_SCPSYS_SPM_PA              0x10006000u
#define PRO7_I2C2_PA                    0x11015000u
#define PRO7_AFE_PA                     0x11220000u
#define PRO7_MMIO_PAGE_SIZE             0x00001000u

/* SCPSYS / SPM MTCMOS SYS_AUDIO (0x10006000 + 0x0314 = 0x10006314) [P7-10] */
#define PRO7_SPM_POWERON_CONFIG_EN      0x0000u
#define PRO7_SPM_PWR_ENABLE_KEY         ((0x0B16u << 16) | 1u)
#define PRO7_SPM_PWR_STATUS             0x0180u
#define PRO7_SPM_PWR_STATUS_2ND         0x0184u
#define PRO7_SPM_AUDIO_PWR_CON          0x0314u
#define PRO7_SPM_STA_AUDIO              PRO7_BIT(24)
#define PRO7_SPM_PWR_RST_B              PRO7_BIT(0)
#define PRO7_SPM_PWR_ISO                PRO7_BIT(1)
#define PRO7_SPM_PWR_ON                 PRO7_BIT(2)
#define PRO7_SPM_PWR_ON_2ND             PRO7_BIT(3)
#define PRO7_SPM_PWR_CLK_DIS            PRO7_BIT(4)
#define PRO7_SPM_AUDIO_SRAM_PDN         (0xFu << 8)
#define PRO7_SPM_AUDIO_SRAM_PDN_ACK     (0xFu << 12)

/* INFRACFG_AO Clock Gates (0x10001000): 0 = UNGATED (ON), 1 = GATED (OFF) [P7-10] */
#define PRO7_INFRA_SW_CG_1_SET          0x0088u
#define PRO7_INFRA_SW_CG_1_CLR          0x008Cu
#define PRO7_INFRA_SW_CG_1_STA          0x0094u
#define PRO7_INFRA_SW_CG_2_SET          0x00A4u
#define PRO7_INFRA_SW_CG_2_CLR          0x00A8u
#define PRO7_INFRA_SW_CG_2_STA          0x00ACu
#define PRO7_INFRA_CG1_AUDIO_BIT        25u
#define PRO7_INFRA_CG2_AUDIO_26M_BIT    4u
#define PRO7_INFRA_CG2_I2C2_ARB_BIT     23u
#define PRO7_INFRA_CG2_I2C2_IMM_BIT     24u
#define PRO7_INFRA_CG1_AUDIO_MASK       PRO7_BIT(PRO7_INFRA_CG1_AUDIO_BIT)
#define PRO7_INFRA_CG2_AUDIO_I2C2_MASK  (PRO7_BIT(PRO7_INFRA_CG2_AUDIO_26M_BIT) | \
                                         PRO7_BIT(PRO7_INFRA_CG2_I2C2_ARB_BIT)  | \
                                         PRO7_BIT(PRO7_INFRA_CG2_I2C2_IMM_BIT))

/* MT6757 GPIO Controller (0x10005000): 32 pins/bank for DIR/DOUT/DIN, 8 pins/bank for MODE */
#define PRO7_GPIO_MAX                   194u
#define PRO7_GPIO_DIR_BASE              0x0000u
#define PRO7_GPIO_DOUT_BASE             0x0100u
#define PRO7_GPIO_DIN_BASE              0x0200u
#define PRO7_GPIO_MODE_BASE             0x0300u
#define PRO7_GPIO_REG_STRIDE            0x0010u
#define PRO7_GPIO_OFF_VAL               0x0000u
#define PRO7_GPIO_OFF_SET               0x0004u
#define PRO7_GPIO_OFF_RST               0x0008u

/* Verified PRO 7 Audio & Jack Pins [P7-10 & pro7s-stock-boot-dtb.dts] */
#define PRO7_PIN_ACCDET_EINT0           0u      /* Mode 0 input: 3.5 mm jack detect (active-low) */
#define PRO7_PIN_CS43130_IRQ            11u     /* Mode 0 input: CS43130_IRQ (EINT11) — NEVER mode 3! */
#define PRO7_PIN_TFA98XX_IRQ            12u     /* Mode 0 input: TFA98xx_IRQ (EINT12) */
#define PRO7_PIN_CS43130_RST            14u     /* Mode 0 output: CS43130 active-high reset */
#define PRO7_PIN_CS43130_VA_VCP_EN      16u     /* Mode 0 output: CS43130 VA/VCP 1.8V rail enable */
#define PRO7_PIN_I2S1_BCK               18u     /* Mode 6: I2S1_BCK -> CS43130 */
#define PRO7_PIN_I2S1_LRCK              19u     /* Mode 6: I2S1_LRCK -> CS43130 */
#define PRO7_PIN_I2S1_DO                20u     /* Mode 6: I2S1_DO -> CS43130 */
#define PRO7_PIN_I2S2_DI                24u     /* Mode 6: I2S2_DI */
#define PRO7_PIN_I2S3_BCK               26u     /* Mode 6: I2S3_BCK -> TFA98xx */
#define PRO7_PIN_TFA98XX_RST            51u     /* Mode 0 output: TFA98xx active-high reset */
#define PRO7_PIN_MODE_GPIO              0u
#define PRO7_PIN_MODE_I2S1_MCK_FORBIDDEN 3u     /* Forbidden on GPIO11! */
#define PRO7_PIN_MODE_I2S               6u

/* =========================================================================
 * 2. HakiOS Audio HAL ABI & Hardware Safety Constants
 * ========================================================================= */

#define PRO7_HAL_RATE_44K1              44100u
#define PRO7_HAL_RATE_48K               48000u
#define PRO7_HAL_RATE_96K               96000u
#define PRO7_HAL_STEREO_CH              2u
#define PRO7_HAL_S16_FRAME_BYTES        4u      /* 2 ch * 2 B (exact /dev/hakios-audio) */
#define PRO7_HAL_AFE32_FRAME_BYTES      8u      /* 2 ch * 4 B (packed 32-bit AFE DL1 DMA) */
#define PRO7_HAL_MIC_MONO_FRAME_BYTES   2u      /* 1 ch * 2 B (exact /dev/hakios-mic) */

/* Exact /dev/hakios-mic priming/skip constants matching bsd/dev/hakios.mic.c:1463-1465 */
#define PRO7_MIC_RING_KEEP_FRAMES       1920u   /* 40 ms @ 48 kHz */
#define PRO7_MIC_RING_MOST_FRAMES       4800u   /* 100 ms @ 48 kHz */

/* CS43130 Volume Register Space (0.5 dB/step: 0x00 = 0.0 dB, 0xC0 = -96.0 dB, 0xFF = mute) */
#define PRO7_CS43130_VOL_0DB            0x00u
#define PRO7_CS43130_VOL_HP_CAP_6DB     0x0Cu   /* -6.0 dB initial headphone impedance protection cap */
#define PRO7_CS43130_VOL_MIN_ACTIVE     0xC0u   /* -96.0 dB (UI volume = 1) */
#define PRO7_CS43130_VOL_MUTE           0xFFu   /* -127.5 dB + PCM mute bits (UI volume = 0) */
#define PRO7_CS43130_UI_VOL_MAX         100u
#define PRO7_CS43130_UI_VOL_DEFAULT     50u     /* -14.5 dB safe startup default */

/* TFA98xx SmartPA Hard Safety Ceilings (strictly gated on meizu_audio=2) */
#define PRO7_TFA98XX_MIN_BELOW_EIGHTHS  144u    /* 18.0 dB * 8 = 144 eighths-of-a-dB hard floor */
#define PRO7_TFA98XX_MIN_ATTEN_HALF_DB  36u     /* 0x24 = -18.0 dB in 0.5 dB steps */
#define PRO7_TFA98XX_PEAK_LIMIT_S16     16384   /* -6.0 dBFS digital peak ceiling */
#define PRO7_TFA98XX_PEAK_LIMIT_AFE32   0x00400000 /* -6.0 dBFS in 24-bit-in-32-bit slot */
#define PRO7_HIFI_PEAK_LIMIT_AFE32      0x007FFFFF /* Full signed 24-bit Hi-Fi range */
#define PRO7_EARPIECE_PEAK_LIMIT_AFE32  0x00500000 /* -4.1 dBFS earpiece voice ceiling */

/* 8 ms soft anti-pop fade ramp constants (Q15 fixed point: 32768 = 1.0) */
#define PRO7_RAMP_MS                    8u
#define PRO7_RAMP_UNITY_Q15             32768u

/* Default 3.5 mm jack debounce count (3 polls * 10 ms = 30 ms) */
#define PRO7_JACK_DEBOUNCE_COUNT        3u

/* Boot-arg opt-in modes */
typedef enum pro7_audio_mode {
	PRO7_AUDIO_MODE_OFF      = 0,   /* meizu_audio=0: ZERO MMIO/I2C/GPIO writes */
	PRO7_AUDIO_MODE_SAFE_HP  = 1,   /* meizu_audio=1: AFE + CS43130 HP + Earpiece + Mic only */
	PRO7_AUDIO_MODE_FULL     = 2    /* meizu_audio=2: + TFA98xx SmartPA hard-clamped <= -18 dB */
} pro7_audio_mode_t;

/* Automatic Audio Routing FSM states */
typedef enum pro7_audio_route {
	PRO7_AUDIO_ROUTE_OFF             = 0,
	PRO7_AUDIO_ROUTE_HEADPHONES_HIFI = 1,   /* CS43130 Hi-Fi DAC via AFE O28/O29 -> I2S1_DAC_2 */
	PRO7_AUDIO_ROUTE_SPEAKER         = 2,   /* TFA98xx SmartPA via AFE O00/O01 -> I2S3 (<= -18 dB) */
	PRO7_AUDIO_ROUTE_EARPIECE_CALL   = 3    /* Handset earpiece via AFE O03/O04 + F37 mic pause */
} pro7_audio_route_t;

/* Headphone load-impedance class (measured via CS43130 / jack sense) */
typedef enum pro7_hp_load_class {
	PRO7_HP_LOAD_UNKNOWN = 0,       /* Default conservative cap: <= -6.0 dB until user turns up */
	PRO7_HP_LOAD_LOW_Z   = 1,       /* < 32 Ohm (sensitive IEMs): <= -6.0 dB initial cap */
	PRO7_HP_LOAD_STD_Z   = 2,       /* 32..150 Ohm (standard headphones): <= -6.0 dB initial cap */
	PRO7_HP_LOAD_HIGH_Z  = 3        /* > 150 Ohm (studio/audiophile cans): <= -6.0 dB initial cap, full 0 dB unlocked */
} pro7_hp_load_class_t;

typedef struct pro7_audio_boot_policy {
	uint32_t meizu_audio;           /* 0=off, 1=HP+earpiece+mic, 2=+TFA98xx clamped */
	uint32_t meizu_hifi_dac;        /* 0=block CS43130, 1=allow CS43130 (default 1 when audio>=1) */
	uint32_t sample_rate_hz;        /* 44100, 48000 (default), or 96000 */
	bool     use_24bit_dma;         /* true: 32-bit packed 24-bit AFE DL1 DMA */
	bool     call_mic_share_f37;    /* true (default): pause /dev/hakios-mic during voice calls */
} pro7_audio_boot_policy_t;

static inline pro7_audio_boot_policy_t
pro7_audio_boot_policy_default(void)
{
	pro7_audio_boot_policy_t p;
	p.meizu_audio = (uint32_t)PRO7_AUDIO_MODE_OFF;
	p.meizu_hifi_dac = 0u;
	p.sample_rate_hz = PRO7_HAL_RATE_48K;
	p.use_24bit_dma = true;
	p.call_mic_share_f37 = true;
	return p;
}

static inline bool
pro7_audio_hw_allowed(const pro7_audio_boot_policy_t *p)
{
	return (p != NULL) &&
	       (p->meizu_audio >= (uint32_t)PRO7_AUDIO_MODE_SAFE_HP) &&
	       (p->meizu_audio <= (uint32_t)PRO7_AUDIO_MODE_FULL);
}

static inline bool
pro7_audio_hifi_allowed(const pro7_audio_boot_policy_t *p)
{
	return pro7_audio_hw_allowed(p) && (p->meizu_hifi_dac == 1u);
}

static inline bool
pro7_audio_speaker_allowed(const pro7_audio_boot_policy_t *p)
{
	return (p != NULL) && (p->meizu_audio == (uint32_t)PRO7_AUDIO_MODE_FULL);
}

static inline bool
pro7_audio_rate_valid(uint32_t rate_hz)
{
	return (rate_hz == PRO7_HAL_RATE_44K1) ||
	       (rate_hz == PRO7_HAL_RATE_48K)  ||
	       (rate_hz == PRO7_HAL_RATE_96K);
}

/* Exact MTK_AFE rate code for 44.1 / 48 / 96 kHz */
static inline uint32_t
pro7_audio_afe_rate_code(uint32_t rate_hz)
{
	switch (rate_hz) {
	case PRO7_HAL_RATE_44K1: return 9u;
	case PRO7_HAL_RATE_48K:  return 10u;
	case PRO7_HAL_RATE_96K:  return 12u;
	default:                 return 0xFFFFFFFFu;
	}
}

/* Exact CS43130 SP_SRATE (0x01000B) code & internal MCLK family */
static inline uint8_t
pro7_audio_cs43130_srate_code(uint32_t rate_hz, uint32_t *mclk_int_hz_out)
{
	switch (rate_hz) {
	case PRO7_HAL_RATE_44K1:
		if (mclk_int_hz_out != NULL) {
			*mclk_int_hz_out = 22579200u;
		}
		return 0x01u; /* CS43130_ASP_SPRATE_44K1 */
	case PRO7_HAL_RATE_48K:
		if (mclk_int_hz_out != NULL) {
			*mclk_int_hz_out = 24576000u;
		}
		return 0x02u; /* CS43130_ASP_SPRATE_48K */
	case PRO7_HAL_RATE_96K:
		if (mclk_int_hz_out != NULL) {
			*mclk_int_hz_out = 24576000u;
		}
		return 0x04u; /* CS43130_ASP_SPRATE_96K */
	default:
		if (mclk_int_hz_out != NULL) {
			*mclk_int_hz_out = 0u;
		}
		return 0xFFu;
	}
}

/* Exact 8 ms fade-in / fade-out frame count (rounded up to nearest frame):
 *   44.1 kHz -> 353 frames, 48 kHz -> 384 frames, 96 kHz -> 768 frames. */
static inline uint32_t
pro7_audio_ramp_frames_8ms(uint32_t rate_hz)
{
	if (!pro7_audio_rate_valid(rate_hz)) {
		rate_hz = PRO7_HAL_RATE_48K;
	}
	return (uint32_t)(((uint64_t)rate_hz * (uint64_t)PRO7_RAMP_MS + 999u) / 1000u);
}

static inline const char *
pro7_audio_route_name(pro7_audio_route_t route)
{
	switch (route) {
	case PRO7_AUDIO_ROUTE_HEADPHONES_HIFI: return "headphones_hifi";
	case PRO7_AUDIO_ROUTE_SPEAKER:         return "speaker";
	case PRO7_AUDIO_ROUTE_EARPIECE_CALL:   return "earpiece_call";
	case PRO7_AUDIO_ROUTE_OFF:
	default:                               return "off";
	}
}

/* =========================================================================
 * 3. P7-10 Power Domain (SYS_AUDIO 0x10006314) + INFRA_SW_CG_1[25] + GPIO11 Guard
 * ========================================================================= */

typedef struct pro7_audio_hw_ops {
	uint32_t (*spm_rd32)(void *ctx, uint32_t off);
	void     (*spm_wr32)(void *ctx, uint32_t off, uint32_t val);
	uint32_t (*infra_rd32)(void *ctx, uint32_t off);
	void     (*infra_wr32)(void *ctx, uint32_t off, uint32_t val);
	uint32_t (*gpio_rd32)(void *ctx, uint32_t off);
	void     (*gpio_wr32)(void *ctx, uint32_t off, uint32_t val);
	void     (*udelay)(void *ctx, uint32_t us);
	void      *ctx;
} pro7_audio_hw_ops_t;

typedef struct pro7_audio_pwr_state {
	bool sys_audio_on;
	bool infra_cg1_audio_ungated;
	bool infra_cg2_i2c2_ungated;
	bool gpio11_verified_eint11;
	uint32_t gpio11_rejected_mck_attempts;
} pro7_audio_pwr_state_t;

static inline uint32_t
pro7_gpio_mode_reg_off(uint32_t pin)
{
	return PRO7_GPIO_MODE_BASE + (pin / 8u) * PRO7_GPIO_REG_STRIDE;
}

static inline uint32_t
pro7_gpio_din_reg_off(uint32_t pin)
{
	return PRO7_GPIO_DIN_BASE + (pin / 32u) * PRO7_GPIO_REG_STRIDE;
}

static inline uint32_t
pro7_gpio_dir_reg_off(uint32_t pin)
{
	return PRO7_GPIO_DIR_BASE + (pin / 32u) * PRO7_GPIO_REG_STRIDE;
}

/* Guarded pinmux helper: REFUSES to set GPIO11 to mode 3 (I2S1_MCK) on PRO 7! */
static inline bool
pro7_audio_gpio_set_mode_safe(const pro7_audio_boot_policy_t *policy,
			      const pro7_audio_hw_ops_t *ops,
			      pro7_audio_pwr_state_t *st,
			      uint32_t pin, uint32_t mode)
{
	uint32_t off, shift, cur;

	if (!pro7_audio_hw_allowed(policy) || ops == NULL ||
	    ops->gpio_rd32 == NULL || ops->gpio_wr32 == NULL ||
	    pin >= PRO7_GPIO_MAX || mode > 7u) {
		return false;
	}
	if (pin == PRO7_PIN_CS43130_IRQ && mode == PRO7_PIN_MODE_I2S1_MCK_FORBIDDEN) {
		if (st != NULL) {
			st->gpio11_rejected_mck_attempts++;
		}
		return false;
	}
	off = pro7_gpio_mode_reg_off(pin) + PRO7_GPIO_OFF_VAL;
	shift = (pin % 8u) * 4u;
	cur = ops->gpio_rd32(ops->ctx, off);
	cur = (cur & ~(0xFu << shift)) | ((mode & 0x7u) << shift);
	ops->gpio_wr32(ops->ctx, off, cur);
	return true;
}

/*
 * P7-10 Mandatory Audio Bring-Up Sequence (BEFORE any 0x11220000 AFE or I2C2 MMIO!):
 *   1. Unlock SCPSYS/SPM and power up SYS_AUDIO (0x10006314) + SRAM ACK.
 *   2. Ungate INFRA_SW_CG_1[25] (AUDIO_CG) and INFRA_SW_CG_2[4,23,24] (26M + I2C2).
 *   3. Enforce GPIO11 = mode 0 input (CS43130_IRQ EINT11, NEVER I2S1_MCK!) and
 *      GPIO0 = mode 0 input (ACCDET EINT0).
 * Strictly executes ZERO MMIO writes when policy->meizu_audio == 0.
 */
static inline bool
pro7_audio_power_clocks_enable(const pro7_audio_boot_policy_t *policy,
			       const pro7_audio_hw_ops_t *ops,
			       pro7_audio_pwr_state_t *st,
			       uint32_t max_polls)
{
	uint32_t v, i;

	if (st != NULL) {
		memset(st, 0, sizeof(*st));
	}
	if (!pro7_audio_hw_allowed(policy) || ops == NULL ||
	    ops->spm_rd32 == NULL || ops->spm_wr32 == NULL ||
	    ops->infra_rd32 == NULL || ops->infra_wr32 == NULL) {
		return false;
	}
	if (max_polls == 0u) {
		max_polls = 1000u;
	}

	/* 1. Power up SCPSYS SYS_AUDIO MTCMOS (0x10006314) */
	ops->spm_wr32(ops->ctx, PRO7_SPM_POWERON_CONFIG_EN, PRO7_SPM_PWR_ENABLE_KEY);

	v = ops->spm_rd32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON) | PRO7_SPM_PWR_ON;
	ops->spm_wr32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON, v);
	for (i = 0u; i < max_polls; i++) {
		if ((ops->spm_rd32(ops->ctx, PRO7_SPM_PWR_STATUS) & PRO7_SPM_STA_AUDIO) != 0u) {
			break;
		}
		if (ops->udelay != NULL) {
			ops->udelay(ops->ctx, 1u);
		}
	}
	if ((ops->spm_rd32(ops->ctx, PRO7_SPM_PWR_STATUS) & PRO7_SPM_STA_AUDIO) == 0u) {
		return false;
	}

	v = ops->spm_rd32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON) | PRO7_SPM_PWR_ON_2ND;
	ops->spm_wr32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON, v);
	for (i = 0u; i < max_polls; i++) {
		if ((ops->spm_rd32(ops->ctx, PRO7_SPM_PWR_STATUS_2ND) & PRO7_SPM_STA_AUDIO) != 0u) {
			break;
		}
		if (ops->udelay != NULL) {
			ops->udelay(ops->ctx, 1u);
		}
	}
	if ((ops->spm_rd32(ops->ctx, PRO7_SPM_PWR_STATUS_2ND) & PRO7_SPM_STA_AUDIO) == 0u) {
		return false;
	}

	/* Release CLK_DIS -> ISO -> RST_B -> SRAM_PDN (exact MT6757 MTCMOS order) */
	v = ops->spm_rd32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON) & ~PRO7_SPM_PWR_CLK_DIS;
	ops->spm_wr32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON, v);
	v &= ~PRO7_SPM_PWR_ISO;
	ops->spm_wr32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON, v);
	v |= PRO7_SPM_PWR_RST_B;
	ops->spm_wr32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON, v);
	v &= ~PRO7_SPM_AUDIO_SRAM_PDN;
	ops->spm_wr32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON, v);

	for (i = 0u; i < max_polls; i++) {
		if ((ops->spm_rd32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON) &
		     PRO7_SPM_AUDIO_SRAM_PDN_ACK) == 0u) {
			break;
		}
		if (ops->udelay != NULL) {
			ops->udelay(ops->ctx, 1u);
		}
	}
	if ((ops->spm_rd32(ops->ctx, PRO7_SPM_AUDIO_PWR_CON) & PRO7_SPM_AUDIO_SRAM_PDN_ACK) != 0u) {
		return false;
	}
	if (st != NULL) {
		st->sys_audio_on = true;
	}

	/* 2. Ungate INFRACFG_AO SW_CG_1[25] (AUDIO) and SW_CG_2[4,23,24] (26M + I2C2) */
	ops->infra_wr32(ops->ctx, PRO7_INFRA_SW_CG_1_CLR, PRO7_INFRA_CG1_AUDIO_MASK);
	for (i = 0u; i < max_polls; i++) {
		if ((ops->infra_rd32(ops->ctx, PRO7_INFRA_SW_CG_1_STA) &
		     PRO7_INFRA_CG1_AUDIO_MASK) == 0u) {
			break;
		}
		if (ops->udelay != NULL) {
			ops->udelay(ops->ctx, 1u);
		}
	}
	if ((ops->infra_rd32(ops->ctx, PRO7_INFRA_SW_CG_1_STA) & PRO7_INFRA_CG1_AUDIO_MASK) != 0u) {
		return false;
	}
	if (st != NULL) {
		st->infra_cg1_audio_ungated = true;
	}

	ops->infra_wr32(ops->ctx, PRO7_INFRA_SW_CG_2_CLR, PRO7_INFRA_CG2_AUDIO_I2C2_MASK);
	for (i = 0u; i < max_polls; i++) {
		if ((ops->infra_rd32(ops->ctx, PRO7_INFRA_SW_CG_2_STA) &
		     PRO7_INFRA_CG2_AUDIO_I2C2_MASK) == 0u) {
			break;
		}
		if (ops->udelay != NULL) {
			ops->udelay(ops->ctx, 1u);
		}
	}
	if ((ops->infra_rd32(ops->ctx, PRO7_INFRA_SW_CG_2_STA) &
	     PRO7_INFRA_CG2_AUDIO_I2C2_MASK) != 0u) {
		return false;
	}
	if (st != NULL) {
		st->infra_cg2_i2c2_ungated = true;
	}

	/* 3. Enforce GPIO11 = mode 0 input (CS43130_IRQ EINT11, NEVER mode 3 I2S1_MCK!) */
	if (ops->gpio_rd32 != NULL && ops->gpio_wr32 != NULL) {
		(void)pro7_audio_gpio_set_mode_safe(policy, ops, st,
						    PRO7_PIN_CS43130_IRQ, PRO7_PIN_MODE_GPIO);
		ops->gpio_wr32(ops->ctx, pro7_gpio_dir_reg_off(PRO7_PIN_CS43130_IRQ) + PRO7_GPIO_OFF_RST,
			       PRO7_BIT(PRO7_PIN_CS43130_IRQ % 32u));
		(void)pro7_audio_gpio_set_mode_safe(policy, ops, st,
						    PRO7_PIN_ACCDET_EINT0, PRO7_PIN_MODE_GPIO);
		ops->gpio_wr32(ops->ctx, pro7_gpio_dir_reg_off(PRO7_PIN_ACCDET_EINT0) + PRO7_GPIO_OFF_RST,
			       PRO7_BIT(PRO7_PIN_ACCDET_EINT0 % 32u));
		/* Configure I2S1 BCK/LRCK/DO (GPIO18/19/20) to mode 6 for CS43130 */
		(void)pro7_audio_gpio_set_mode_safe(policy, ops, st,
						    PRO7_PIN_I2S1_BCK, PRO7_PIN_MODE_I2S);
		(void)pro7_audio_gpio_set_mode_safe(policy, ops, st,
						    PRO7_PIN_I2S1_LRCK, PRO7_PIN_MODE_I2S);
		(void)pro7_audio_gpio_set_mode_safe(policy, ops, st,
						    PRO7_PIN_I2S1_DO, PRO7_PIN_MODE_I2S);
		if (st != NULL) {
			uint32_t m = ops->gpio_rd32(ops->ctx, pro7_gpio_mode_reg_off(PRO7_PIN_CS43130_IRQ));
			uint32_t shift = (PRO7_PIN_CS43130_IRQ % 8u) * 4u;
			st->gpio11_verified_eint11 = (((m >> shift) & 0x7u) == PRO7_PIN_MODE_GPIO);
		}
	}

	return true;
}

/* =========================================================================
 * 4. Soft 8 ms Anti-Pop Fade-In / Fade-Out Ramp (Pure Integer Q15, Zero FP)
 * ========================================================================= */

typedef enum pro7_ramp_state {
	PRO7_RAMP_SILENT   = 0,
	PRO7_RAMP_FADE_IN  = 1,
	PRO7_RAMP_STEADY   = 2,
	PRO7_RAMP_FADE_OUT = 3
} pro7_ramp_state_t;

typedef struct pro7_audio_ramp {
	pro7_ramp_state_t state;
	uint32_t          total_frames;     /* 353 @ 44.1k, 384 @ 48k, 768 @ 96k */
	uint32_t          pos_frames;       /* 0 .. total_frames */
	uint64_t          fade_in_count;
	uint64_t          fade_out_count;
} pro7_audio_ramp_t;

static inline void
pro7_ramp_init(pro7_audio_ramp_t *r, uint32_t rate_hz)
{
	if (r == NULL) {
		return;
	}
	memset(r, 0, sizeof(*r));
	r->state = PRO7_RAMP_SILENT;
	r->total_frames = pro7_audio_ramp_frames_8ms(rate_hz);
	r->pos_frames = 0u;
}

static inline void
pro7_ramp_set_rate(pro7_audio_ramp_t *r, uint32_t rate_hz)
{
	uint32_t new_total;
	if (r == NULL) {
		return;
	}
	new_total = pro7_audio_ramp_frames_8ms(rate_hz);
	if (r->total_frames > 0u && new_total > 0u) {
		r->pos_frames = (uint32_t)(((uint64_t)r->pos_frames * (uint64_t)new_total) /
					   (uint64_t)r->total_frames);
		if (r->pos_frames > new_total) {
			r->pos_frames = new_total;
		}
	} else {
		r->pos_frames = 0u;
	}
	r->total_frames = new_total;
}

static inline void
pro7_ramp_trigger_start(pro7_audio_ramp_t *r)
{
	if (r == NULL) {
		return;
	}
	if (r->state == PRO7_RAMP_STEADY) {
		return;
	}
	if (r->state != PRO7_RAMP_FADE_IN) {
		r->fade_in_count++;
	}
	r->state = PRO7_RAMP_FADE_IN;
}

static inline void
pro7_ramp_trigger_stop(pro7_audio_ramp_t *r)
{
	if (r == NULL) {
		return;
	}
	if (r->state == PRO7_RAMP_SILENT) {
		return;
	}
	if (r->state != PRO7_RAMP_FADE_OUT) {
		r->fade_out_count++;
	}
	if (r->pos_frames == 0u) {
		r->state = PRO7_RAMP_SILENT;
	} else {
		r->state = PRO7_RAMP_FADE_OUT;
	}
}

/* Advance ramp by 1 frame and return Q15 gain in [0, 32768]. */
static inline uint32_t
pro7_ramp_next_gain_q15(pro7_audio_ramp_t *r)
{
	uint32_t gain;

	if (r == NULL || r->total_frames == 0u) {
		return PRO7_RAMP_UNITY_Q15;
	}

	switch (r->state) {
	case PRO7_RAMP_SILENT:
		r->pos_frames = 0u;
		return 0u;

	case PRO7_RAMP_FADE_IN:
		gain = (uint32_t)(((uint64_t)r->pos_frames * (uint64_t)PRO7_RAMP_UNITY_Q15) /
				  (uint64_t)r->total_frames);
		if (r->pos_frames < r->total_frames) {
			r->pos_frames++;
		}
		if (r->pos_frames >= r->total_frames) {
			r->pos_frames = r->total_frames;
			r->state = PRO7_RAMP_STEADY;
		}
		return gain;

	case PRO7_RAMP_STEADY:
		r->pos_frames = r->total_frames;
		return PRO7_RAMP_UNITY_Q15;

	case PRO7_RAMP_FADE_OUT:
		if (r->pos_frames > 0u) {
			r->pos_frames--;
		}
		gain = (uint32_t)(((uint64_t)r->pos_frames * (uint64_t)PRO7_RAMP_UNITY_Q15) /
				  (uint64_t)r->total_frames);
		if (r->pos_frames == 0u) {
			r->state = PRO7_RAMP_SILENT;
		}
		return gain;

	default:
		r->state = PRO7_RAMP_SILENT;
		r->pos_frames = 0u;
		return 0u;
	}
}

static inline int32_t
pro7_ramp_apply_i32(int32_t sample, uint32_t gain_q15)
{
	if (gain_q15 == 0u) {
		return 0;
	}
	if (gain_q15 >= PRO7_RAMP_UNITY_Q15) {
		return sample;
	}
	return (int32_t)(((int64_t)sample * (int64_t)gain_q15) / (int64_t)PRO7_RAMP_UNITY_Q15);
}

/* =========================================================================
 * 5. PCM Format Conversion (16-bit & 24-bit Stereo -> 32-bit Packed AFE DL1)
 *    and Lock-Free SPSC Playback Ring + UL1 Mono/Stereo Mic Capture Ring
 * ========================================================================= */

static inline int32_t
pro7_pcm_clamp_i32(int32_t sample, int32_t limit, uint64_t *limited_cnt)
{
	if (limit <= 0) {
		return sample;
	}
	if (sample > limit) {
		if (limited_cnt != NULL) {
			(*limited_cnt)++;
		}
		return limit;
	}
	if (sample < -limit) {
		if (limited_cnt != NULL) {
			(*limited_cnt)++;
		}
		return -limit;
	}
	return sample;
}

/* S16_LE -> 24-bit signed value packed in 32-bit AFE DL1 DMA slot (multiply by 256, zero UB) */
static inline int32_t
pro7_pcm_s16_to_afe32(int16_t s)
{
	return (int32_t)s * 256;
}

/* S24_LE (24-bit signed in 32-bit container) -> clamped 24-bit in 32-bit AFE DL1 DMA slot */
static inline int32_t
pro7_pcm_s24_to_afe32(int32_t s24)
{
	if (s24 > 8388607) {
		return 8388607;
	}
	if (s24 < -8388608) {
		return -8388608;
	}
	return s24;
}

/* S24_3LE (3-byte packed little-endian signed 24-bit) -> 32-bit AFE DL1 DMA slot */
static inline int32_t
pro7_pcm_s24_3le_to_afe32(const uint8_t b[3])
{
	uint32_t u = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16);
	if ((u & 0x00800000u) != 0u) {
		u |= 0xFF000000u;
	}
	return (int32_t)u;
}

/* Convert 32-bit packed AFE frame back to saturated S16_LE (for 16-bit DMA mode or diag mirror) */
static inline int16_t
pro7_pcm_afe32_to_s16(int32_t s32)
{
	int32_t v = s32 / 256;
	if (v > 32767) {
		return 32767;
	}
	if (v < -32768) {
		return -32768;
	}
	return (int16_t)v;
}

typedef struct pro7_pcm_spsc_ring {
	int32_t          *frames_afe32;     /* capacity_frames * 2 int32_t (L, R packed 32-bit) */
	uint32_t          capacity_frames;  /* power of two (e.g. 16384) */
	uint32_t          mask;             /* capacity_frames - 1 */
	uint32_t          sample_rate_hz;   /* 44100, 48000, or 96000 */
	uint64_t          written_frames;   /* producer monotonic counter */
	uint64_t          read_frames;      /* consumer monotonic counter */
	uint64_t          dropped_frames;   /* overflow drops (non-blocking CoreAudio RT thread) */
	uint64_t          underrun_frames;  /* zero-filled frames on underrun (zero buzz/pop) */
	uint64_t          limited_samples;  /* samples clamped by route peak limiter */
	pro7_audio_ramp_t ramp;             /* soft 8 ms fade-in / fade-out engine */
	bool              stream_active;    /* true once producer feeds non-empty audio */
} pro7_pcm_spsc_ring_t;

static inline bool
pro7_is_power_of_two(uint32_t n)
{
	return (n >= 64u) && ((n & (n - 1u)) == 0u);
}

static inline bool
pro7_pcm_spsc_init(pro7_pcm_spsc_ring_t *r, int32_t *backing_stereo_i32,
		   uint32_t capacity_frames, uint32_t sample_rate_hz)
{
	if (r == NULL || backing_stereo_i32 == NULL ||
	    !pro7_is_power_of_two(capacity_frames) || !pro7_audio_rate_valid(sample_rate_hz)) {
		return false;
	}
	memset(r, 0, sizeof(*r));
	r->frames_afe32 = backing_stereo_i32;
	r->capacity_frames = capacity_frames;
	r->mask = capacity_frames - 1u;
	r->sample_rate_hz = sample_rate_hz;
	pro7_ramp_init(&r->ramp, sample_rate_hz);
	memset(backing_stereo_i32, 0, (size_t)capacity_frames * 2u * sizeof(int32_t));
	return true;
}

static inline uint32_t
pro7_pcm_spsc_avail(const pro7_pcm_spsc_ring_t *r)
{
	uint64_t w, rd;
	if (r == NULL) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_ACQUIRE);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
	return (w >= rd) ? (uint32_t)(w - rd) : 0u;
}

static inline uint32_t
pro7_pcm_spsc_free(const pro7_pcm_spsc_ring_t *r)
{
	uint32_t used;
	if (r == NULL) {
		return 0u;
	}
	used = pro7_pcm_spsc_avail(r);
	return (used >= r->capacity_frames) ? 0u : (r->capacity_frames - used);
}

/* Lock-free SPSC producer: 16-bit LE stereo (/dev/hakios-audio) -> 32-bit packed AFE frames */
static inline uint32_t
pro7_pcm_spsc_write_s16(pro7_pcm_spsc_ring_t *r, const int16_t *stereo_s16, uint32_t frames)
{
	uint64_t w, rd;
	uint32_t used, space, to_write, i;

	if (r == NULL || stereo_s16 == NULL || frames == 0u || r->frames_afe32 == NULL) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_RELAXED);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
	used = (w >= rd) ? (uint32_t)(w - rd) : 0u;
	space = (used >= r->capacity_frames) ? 0u : (r->capacity_frames - used);
	to_write = (frames <= space) ? frames : space;

	if (frames > to_write) {
		r->dropped_frames += (uint64_t)(frames - to_write);
	}
	for (i = 0u; i < to_write; i++) {
		uint32_t idx = (uint32_t)((w + i) & (uint64_t)r->mask);
		r->frames_afe32[(size_t)idx * 2u + 0u] = pro7_pcm_s16_to_afe32(stereo_s16[(size_t)i * 2u + 0u]);
		r->frames_afe32[(size_t)idx * 2u + 1u] = pro7_pcm_s16_to_afe32(stereo_s16[(size_t)i * 2u + 1u]);
	}
	__atomic_store_n(&r->written_frames, w + to_write, __ATOMIC_RELEASE);
	return to_write;
}

/* Lock-free SPSC producer: 24-bit-in-32-bit stereo Hi-Fi -> 32-bit packed AFE frames */
static inline uint32_t
pro7_pcm_spsc_write_s24(pro7_pcm_spsc_ring_t *r, const int32_t *stereo_s24, uint32_t frames)
{
	uint64_t w, rd;
	uint32_t used, space, to_write, i;

	if (r == NULL || stereo_s24 == NULL || frames == 0u || r->frames_afe32 == NULL) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_RELAXED);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
	used = (w >= rd) ? (uint32_t)(w - rd) : 0u;
	space = (used >= r->capacity_frames) ? 0u : (r->capacity_frames - used);
	to_write = (frames <= space) ? frames : space;

	if (frames > to_write) {
		r->dropped_frames += (uint64_t)(frames - to_write);
	}
	for (i = 0u; i < to_write; i++) {
		uint32_t idx = (uint32_t)((w + i) & (uint64_t)r->mask);
		r->frames_afe32[(size_t)idx * 2u + 0u] = pro7_pcm_s24_to_afe32(stereo_s24[(size_t)i * 2u + 0u]);
		r->frames_afe32[(size_t)idx * 2u + 1u] = pro7_pcm_s24_to_afe32(stereo_s24[(size_t)i * 2u + 1u]);
	}
	__atomic_store_n(&r->written_frames, w + to_write, __ATOMIC_RELEASE);
	return to_write;
}

/* Lock-free SPSC producer: 24-bit 3-byte packed stereo (S24_3LE) -> 32-bit packed AFE frames */
static inline uint32_t
pro7_pcm_spsc_write_s24_3le(pro7_pcm_spsc_ring_t *r, const uint8_t *bytes, uint32_t frames)
{
	uint64_t w, rd;
	uint32_t used, space, to_write, i;

	if (r == NULL || bytes == NULL || frames == 0u || r->frames_afe32 == NULL) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_RELAXED);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
	used = (w >= rd) ? (uint32_t)(w - rd) : 0u;
	space = (used >= r->capacity_frames) ? 0u : (r->capacity_frames - used);
	to_write = (frames <= space) ? frames : space;

	if (frames > to_write) {
		r->dropped_frames += (uint64_t)(frames - to_write);
	}
	for (i = 0u; i < to_write; i++) {
		uint32_t idx = (uint32_t)((w + i) & (uint64_t)r->mask);
		const uint8_t *p = bytes + (size_t)i * 6u;
		r->frames_afe32[(size_t)idx * 2u + 0u] = pro7_pcm_s24_3le_to_afe32(p);
		r->frames_afe32[(size_t)idx * 2u + 1u] = pro7_pcm_s24_3le_to_afe32(p + 3u);
	}
	__atomic_store_n(&r->written_frames, w + to_write, __ATOMIC_RELEASE);
	return to_write;
}

/*
 * Lock-free SPSC consumer: drains `count` frames into 32-bit packed AFE DL1 DMA ring
 * (`dma_dst`, capacity `dma_cap_frames` starting at `dma_write_frame`).
 *   - Applies soft 8 ms fade-in on start and soft 8 ms fade-out on stop/mute.
 *   - Enforces route digital peak ceiling (`peak_limit`).
 *   - On underrun, fills remaining frames with EXACT 0 silence (zero buzz/pop)
 *     and re-arms fade-in so recovery is click-free.
 * Returns number of live audio frames drained (not counting zero-fill underrun frames).
 */
static inline uint32_t
pro7_pcm_spsc_drain_to_afe32(pro7_pcm_spsc_ring_t *r, int32_t *dma_dst,
			     uint32_t dma_cap_frames, uint32_t dma_write_frame,
			     uint32_t count, int32_t peak_limit, bool muted_or_stopping)
{
	uint64_t w, rd;
	uint32_t avail, take, i;

	if (r == NULL || dma_dst == NULL || dma_cap_frames == 0u || count == 0u) {
		return 0u;
	}

	w = __atomic_load_n(&r->written_frames, __ATOMIC_ACQUIRE);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_RELAXED);
	avail = (w >= rd) ? (uint32_t)(w - rd) : 0u;
	take = (avail >= count) ? count : avail;

	if (muted_or_stopping) {
		pro7_ramp_trigger_stop(&r->ramp);
	} else if (take > 0u) {
		if (!r->stream_active || r->ramp.state == PRO7_RAMP_SILENT ||
		    r->ramp.state == PRO7_RAMP_FADE_OUT) {
			r->stream_active = true;
			pro7_ramp_trigger_start(&r->ramp);
		}
	}

	for (i = 0u; i < take; i++) {
		uint32_t src_idx = (uint32_t)((rd + i) & (uint64_t)r->mask);
		uint32_t dst_idx = (dma_write_frame + i) % dma_cap_frames;
		uint32_t gain = pro7_ramp_next_gain_q15(&r->ramp);
		int32_t l = pro7_ramp_apply_i32(r->frames_afe32[(size_t)src_idx * 2u + 0u], gain);
		int32_t ri = pro7_ramp_apply_i32(r->frames_afe32[(size_t)src_idx * 2u + 1u], gain);

		dma_dst[(size_t)dst_idx * 2u + 0u] = pro7_pcm_clamp_i32(l, peak_limit, &r->limited_samples);
		dma_dst[(size_t)dst_idx * 2u + 1u] = pro7_pcm_clamp_i32(ri, peak_limit, &r->limited_samples);
	}
	__atomic_store_n(&r->read_frames, rd + take, __ATOMIC_RELEASE);

	/* Underrun zero-fill: strictly zero out missing frames (no stale DMA replay!) */
	if (take < count) {
		uint32_t sil = count - take;
		for (i = take; i < count; i++) {
			uint32_t dst_idx = (dma_write_frame + i) % dma_cap_frames;
			dma_dst[(size_t)dst_idx * 2u + 0u] = 0;
			dma_dst[(size_t)dst_idx * 2u + 1u] = 0;
		}
		r->underrun_frames += (uint64_t)sil;
		/* Reset ramp to silent so next audio arrival softly fades in over 8 ms */
		r->stream_active = false;
		r->ramp.state = PRO7_RAMP_SILENT;
		r->ramp.pos_frames = 0u;
	}

	return take;
}

/* Optional 16-bit AFE DL1 DMA drain (down-converts packed 32-bit frames to S16_LE) */
static inline uint32_t
pro7_pcm_spsc_drain_to_afe16(pro7_pcm_spsc_ring_t *r, int16_t *dma_dst,
			     uint32_t dma_cap_frames, uint32_t dma_write_frame,
			     uint32_t count, int32_t peak_limit_afe32, bool muted_or_stopping)
{
	uint64_t w, rd;
	uint32_t avail, take, i;

	if (r == NULL || dma_dst == NULL || dma_cap_frames == 0u || count == 0u) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_ACQUIRE);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_RELAXED);
	avail = (w >= rd) ? (uint32_t)(w - rd) : 0u;
	take = (avail >= count) ? count : avail;

	if (muted_or_stopping) {
		pro7_ramp_trigger_stop(&r->ramp);
	} else if (take > 0u) {
		if (!r->stream_active || r->ramp.state == PRO7_RAMP_SILENT ||
		    r->ramp.state == PRO7_RAMP_FADE_OUT) {
			r->stream_active = true;
			pro7_ramp_trigger_start(&r->ramp);
		}
	}

	for (i = 0u; i < take; i++) {
		uint32_t src_idx = (uint32_t)((rd + i) & (uint64_t)r->mask);
		uint32_t dst_idx = (dma_write_frame + i) % dma_cap_frames;
		uint32_t gain = pro7_ramp_next_gain_q15(&r->ramp);
		int32_t l = pro7_ramp_apply_i32(r->frames_afe32[(size_t)src_idx * 2u + 0u], gain);
		int32_t ri = pro7_ramp_apply_i32(r->frames_afe32[(size_t)src_idx * 2u + 1u], gain);

		l = pro7_pcm_clamp_i32(l, peak_limit_afe32, &r->limited_samples);
		ri = pro7_pcm_clamp_i32(ri, peak_limit_afe32, &r->limited_samples);
		dma_dst[(size_t)dst_idx * 2u + 0u] = pro7_pcm_afe32_to_s16(l);
		dma_dst[(size_t)dst_idx * 2u + 1u] = pro7_pcm_afe32_to_s16(ri);
	}
	__atomic_store_n(&r->read_frames, rd + take, __ATOMIC_RELEASE);

	if (take < count) {
		for (i = take; i < count; i++) {
			uint32_t dst_idx = (dma_write_frame + i) % dma_cap_frames;
			dma_dst[(size_t)dst_idx * 2u + 0u] = 0;
			dma_dst[(size_t)dst_idx * 2u + 1u] = 0;
		}
		r->underrun_frames += (uint64_t)(count - take);
		r->stream_active = false;
		r->ramp.state = PRO7_RAMP_SILENT;
		r->ramp.pos_frames = 0u;
	}
	return take;
}

/* =========================================================================
 * 6. UL1 (VUL) Mono/Stereo Mic Capture Ring with F37 Voice-Call Pause
 *    Matches /dev/hakios-mic non-blocking ABI (bsd/dev/hakios.mic.c:1463-1522)
 * ========================================================================= */

typedef struct pro7_ul1_mic_ring {
	int16_t  *samples_mono;
	uint32_t  capacity_frames;      /* power of two >= 8192 (16384 = 341 ms @ 48 kHz) */
	uint32_t  mask;
	uint32_t  keep_frames;          /* 1920 = 40 ms priming watermark */
	uint32_t  most_frames;          /* 4800 = 100 ms max lag before skip */
	uint64_t  written_frames;
	uint64_t  read_frames;
	uint64_t  skipped_frames;
	uint64_t  dry_reads;
	uint64_t  paused_reads;         /* reads served as 0 during F37 call mic-share pause */
	bool      primed;
	bool      paused_for_call;      /* F37: true while cellular/VoLTE call owns handset mic */
} pro7_ul1_mic_ring_t;

static inline bool
pro7_ul1_mic_init(pro7_ul1_mic_ring_t *m, int16_t *backing_mono, uint32_t capacity_frames)
{
	if (m == NULL || backing_mono == NULL ||
	    !pro7_is_power_of_two(capacity_frames) || capacity_frames < PRO7_MIC_RING_MOST_FRAMES) {
		return false;
	}
	memset(m, 0, sizeof(*m));
	m->samples_mono = backing_mono;
	m->capacity_frames = capacity_frames;
	m->mask = capacity_frames - 1u;
	m->keep_frames = PRO7_MIC_RING_KEEP_FRAMES;
	m->most_frames = PRO7_MIC_RING_MOST_FRAMES;
	memset(backing_mono, 0, (size_t)capacity_frames * sizeof(int16_t));
	return true;
}

static inline void
pro7_ul1_mic_set_call_pause(pro7_ul1_mic_ring_t *m, bool pause_for_call)
{
	if (m == NULL) {
		return;
	}
	if (m->paused_for_call != pause_for_call) {
		m->paused_for_call = pause_for_call;
		m->primed = false;
		m->read_frames = __atomic_load_n(&m->written_frames, __ATOMIC_ACQUIRE);
	}
}

/* Push UL1 mono S16_LE samples from AFE VUL DMA (dropped while F37 call-paused) */
static inline void
pro7_ul1_mic_push_mono(pro7_ul1_mic_ring_t *m, const int16_t *src, uint32_t count)
{
	uint64_t w;
	uint32_t i;
	if (m == NULL || src == NULL || count == 0u || m->samples_mono == NULL || m->paused_for_call) {
		return;
	}
	w = __atomic_load_n(&m->written_frames, __ATOMIC_RELAXED);
	for (i = 0u; i < count; i++) {
		m->samples_mono[(w + i) & (uint64_t)m->mask] = src[i];
	}
	__atomic_store_n(&m->written_frames, w + count, __ATOMIC_RELEASE);
}

/* Push UL1 stereo S16_LE frames from AFE VUL DMA: average_lr=false takes ch0 (main mic), true averages (L+R)/2 */
static inline void
pro7_ul1_mic_push_stereo(pro7_ul1_mic_ring_t *m, const int16_t *stereo_src,
			 uint32_t frames, bool average_lr)
{
	uint64_t w;
	uint32_t i;
	if (m == NULL || stereo_src == NULL || frames == 0u || m->samples_mono == NULL || m->paused_for_call) {
		return;
	}
	w = __atomic_load_n(&m->written_frames, __ATOMIC_RELAXED);
	for (i = 0u; i < frames; i++) {
		int16_t s;
		if (average_lr) {
			int32_t sum = (int32_t)stereo_src[(size_t)i * 2u + 0u] +
				      (int32_t)stereo_src[(size_t)i * 2u + 1u];
			s = (int16_t)(sum / 2);
		} else {
			s = stereo_src[(size_t)i * 2u + 0u];
		}
		m->samples_mono[(w + i) & (uint64_t)m->mask] = s;
	}
	__atomic_store_n(&m->written_frames, w + frames, __ATOMIC_RELEASE);
}

/* Non-blocking /dev/hakios-mic read matching hakios.mic.c + F37 call-pause semantics */
static inline uint32_t
pro7_ul1_mic_read_nonblock(pro7_ul1_mic_ring_t *m, int16_t *dst, uint32_t want_frames)
{
	uint64_t w, avail;
	uint32_t done = 0u;

	if (m == NULL || dst == NULL || want_frames == 0u || m->samples_mono == NULL) {
		return 0u;
	}
	if (m->paused_for_call) {
		m->paused_reads++;
		return 0u; /* F37: voice call owns handset mic; HAL pads silence without blocking */
	}

	w = __atomic_load_n(&m->written_frames, __ATOMIC_ACQUIRE);
	avail = (w >= m->read_frames) ? (w - m->read_frames) : 0u;

	if (avail > (uint64_t)m->most_frames) {
		m->skipped_frames += avail - (uint64_t)m->keep_frames;
		m->read_frames = w - (uint64_t)m->keep_frames;
		avail = (uint64_t)m->keep_frames;
	}
	if (!m->primed) {
		if (avail < (uint64_t)m->keep_frames) {
			return 0u;
		}
		m->primed = true;
	}
	if (avail < (uint64_t)want_frames) {
		m->dry_reads++;
		m->primed = false;
	}

	while (done < want_frames && avail > 0u) {
		uint32_t at = (uint32_t)(m->read_frames & (uint64_t)m->mask);
		uint32_t rem = want_frames - done;
		uint32_t n = (avail < (uint64_t)rem) ? (uint32_t)avail : rem;
		uint32_t contig = m->capacity_frames - at;
		if (n > contig) {
			n = contig;
		}
		memcpy(dst + done, m->samples_mono + at, (size_t)n * sizeof(int16_t));
		m->read_frames += n;
		done += n;
		avail -= n;
	}
	return done;
}

/* =========================================================================
 * 7. CS43130 Perceptual Logarithmic Volume Curve (0..100 -> -96..0 dB, 0xC0..0x00)
 *    + Headphone Load-Impedance Protection Cap (<= -6 dB until user turns up)
 *    + TFA98xx Hard -18.0 dB Clamp
 * ========================================================================= */

/*
 * Exact precomputed perceptual logarithmic curve:
 *   v = 0      -> 0xFF (mute, -127.5 dB + PCM mute bits)
 *   v = 1..100 -> round(192 * (1 - log10(v) / 2)) half-dB register steps:
 *                 v=1 -> 0xC0 (-96.0 dB), v=10 -> 0x60 (-48.0 dB),
 *                 v=50 -> 0x1D (-14.5 dB), v=75 -> 0x0C (-6.0 dB),
 *                 v=99 -> 0x01 (-0.5 dB), v=100 -> 0x00 (0.0 dB).
 */
static inline uint8_t
pro7_cs43130_ui_to_atten_raw(uint32_t ui_vol_0_100)
{
	static const uint8_t lut[101] = {
		0xFFu, 0xC0u, 0xA3u, 0x92u, 0x86u, 0x7Du, 0x75u, 0x6Fu, 0x69u, 0x64u,
		0x60u, 0x5Cu, 0x58u, 0x55u, 0x52u, 0x4Fu, 0x4Cu, 0x4Au, 0x47u, 0x45u,
		0x43u, 0x41u, 0x3Fu, 0x3Du, 0x3Bu, 0x3Au, 0x38u, 0x37u, 0x35u, 0x34u,
		0x32u, 0x31u, 0x30u, 0x2Eu, 0x2Du, 0x2Cu, 0x2Bu, 0x29u, 0x28u, 0x27u,
		0x26u, 0x25u, 0x24u, 0x23u, 0x22u, 0x21u, 0x20u, 0x1Fu, 0x1Fu, 0x1Eu,
		0x1Du, 0x1Cu, 0x1Bu, 0x1Au, 0x1Au, 0x19u, 0x18u, 0x17u, 0x17u, 0x16u,
		0x15u, 0x15u, 0x14u, 0x13u, 0x13u, 0x12u, 0x11u, 0x11u, 0x10u, 0x0Fu,
		0x0Fu, 0x0Eu, 0x0Eu, 0x0Du, 0x0Du, 0x0Cu, 0x0Bu, 0x0Bu, 0x0Au, 0x0Au,
		0x09u, 0x09u, 0x08u, 0x08u, 0x07u, 0x07u, 0x06u, 0x06u, 0x05u, 0x05u,
		0x04u, 0x04u, 0x03u, 0x03u, 0x03u, 0x02u, 0x02u, 0x01u, 0x01u, 0x01u,
		0x00u
	};
	if (ui_vol_0_100 > PRO7_CS43130_UI_VOL_MAX) {
		ui_vol_0_100 = PRO7_CS43130_UI_VOL_MAX;
	}
	return lut[ui_vol_0_100];
}

/* Attenuation code (0x00..0xFF) -> signed tenths-of-a-dB (-1275 .. 0) */
static inline int32_t
pro7_cs43130_atten_to_db_tenths(uint8_t atten)
{
	return -((int32_t)atten * 5);
}

/* Convert CoreAudio /dev/hakios-audio `below` (eighths of a dB) + `muted` -> 0..100 UI volume */
static inline uint32_t
pro7_hakios_below_to_ui_vol(uint32_t below_eighths, bool muted)
{
	uint32_t target_half_db;
	uint32_t best_v = 1u;
	uint32_t best_err = 0xFFFFFFFFu;
	uint32_t v;

	if (muted || below_eighths >= (PRO7_CS43130_VOL_MIN_ACTIVE * 4u + 4u)) {
		return 0u;
	}
	/* 4 eighths-of-a-dB = 0.5 dB = 1 CS43130 register step */
	target_half_db = (below_eighths + 2u) / 4u;
	if (target_half_db == 0u) {
		return 100u;
	}
	for (v = 1u; v <= 100u; v++) {
		uint32_t a = pro7_cs43130_ui_to_atten_raw(v);
		uint32_t err = (a > target_half_db) ? (a - target_half_db) : (target_half_db - a);
		if (err < best_err) {
			best_err = err;
			best_v = v;
		}
	}
	return best_v;
}

/* Convert 0..100 iOS UI volume -> CoreAudio eighths-of-a-dB attenuation */
static inline uint32_t
pro7_ui_vol_to_below_eighths(uint32_t ui_vol_0_100)
{
	if (ui_vol_0_100 == 0u) {
		return 0xFFFFFFFFu;
	}
	return (uint32_t)pro7_cs43130_ui_to_atten_raw(ui_vol_0_100) * 4u;
}

typedef struct pro7_audio_vol_ctrl {
	uint32_t             ui_vol;                /* 0..100 iOS UI volume */
	bool                 muted;
	pro7_hp_load_class_t hp_load_class;         /* Headphone impedance class */
	bool                 hp_safety_cap_active;  /* true on plug-in: caps HP <= -6.0 dB (0x0C) */
	bool                 hp_cap_hit_once;       /* tracks whether user hit cap before turn-up unlock */
	uint32_t             last_requested_ui_vol; /* detects explicit user turn-up gesture */
	uint8_t              cs43130_cur_atten;     /* current stepped register value (0x00..0xFF) */
	uint8_t              cs43130_target_atten;  /* target register value after cap/mute */
	bool                 cs43130_hw_muted;
	uint32_t             tfa98xx_below_eighths; /* hard-clamped >= 144 (-18.0 dB) */
	uint64_t             ramp_steps_total;
} pro7_audio_vol_ctrl_t;

static inline void
pro7_vol_init(pro7_audio_vol_ctrl_t *vc)
{
	if (vc == NULL) {
		return;
	}
	memset(vc, 0, sizeof(*vc));
	vc->ui_vol = PRO7_CS43130_UI_VOL_DEFAULT;
	vc->last_requested_ui_vol = PRO7_CS43130_UI_VOL_DEFAULT;
	vc->muted = false;
	vc->hp_load_class = PRO7_HP_LOAD_UNKNOWN;
	vc->hp_safety_cap_active = true; /* Mandatory <= -6.0 dB initial safety ceiling */
	vc->cs43130_cur_atten = PRO7_CS43130_VOL_MUTE;
	vc->cs43130_target_atten = pro7_cs43130_ui_to_atten_raw(PRO7_CS43130_UI_VOL_DEFAULT);
	vc->cs43130_hw_muted = true;
	vc->tfa98xx_below_eighths = PRO7_TFA98XX_MIN_BELOW_EIGHTHS;
}

/* Re-arm <= -6.0 dB headphone safety ceiling whenever a 3.5 mm plug is inserted */
static inline void
pro7_vol_on_hp_plug(pro7_audio_vol_ctrl_t *vc, pro7_hp_load_class_t load_class)
{
	if (vc == NULL) {
		return;
	}
	vc->hp_load_class = load_class;
	vc->hp_safety_cap_active = true;
	vc->hp_cap_hit_once = false;
	if (!vc->muted && vc->ui_vol > 0u) {
		uint8_t raw = pro7_cs43130_ui_to_atten_raw(vc->ui_vol);
		if (raw < PRO7_CS43130_VOL_HP_CAP_6DB) {
			vc->cs43130_target_atten = PRO7_CS43130_VOL_HP_CAP_6DB;
			vc->hp_cap_hit_once = true;
		} else {
			vc->cs43130_target_atten = raw;
		}
	}
}

/* Compute TFA98xx effective attenuation (ALWAYS >= 144 eighths = -18.0 dB!) */
static inline uint32_t
pro7_vol_clamp_tfa98xx_below(uint32_t below_eighths, bool muted)
{
	if (muted) {
		return 0xFFFFFFFFu;
	}
	return (below_eighths < PRO7_TFA98XX_MIN_BELOW_EIGHTHS)
		   ? PRO7_TFA98XX_MIN_BELOW_EIGHTHS
		   : below_eighths;
}

/*
 * Update target volume from iOS UI (0..100) or CoreAudio HAL.
 * Headphone load-impedance protection cap rule:
 *   - While `hp_safety_cap_active == true`, attenuation is clamped >= 0x0C (-6.0 dB).
 *   - If the user explicitly turns volume UP (`from_user_action == true` and
 *     `ui_vol > last_requested_ui_vol` while already at/above the -6 dB ceiling),
 *     the safety cap unlocks so the user can reach full 0.0 dB Hi-Fi output.
 */
static inline void
pro7_vol_set_ui(pro7_audio_vol_ctrl_t *vc, uint32_t ui_vol_0_100, bool muted,
		bool from_user_action)
{
	uint8_t raw_atten;
	uint32_t raw_below;

	if (vc == NULL) {
		return;
	}
	if (ui_vol_0_100 > PRO7_CS43130_UI_VOL_MAX) {
		ui_vol_0_100 = PRO7_CS43130_UI_VOL_MAX;
	}

	if (muted || ui_vol_0_100 == 0u) {
		vc->ui_vol = 0u;
		vc->muted = true;
		vc->last_requested_ui_vol = 0u;
		vc->cs43130_target_atten = PRO7_CS43130_VOL_MUTE;
		vc->tfa98xx_below_eighths = 0xFFFFFFFFu;
		return;
	}

	raw_atten = pro7_cs43130_ui_to_atten_raw(ui_vol_0_100);

	/* Unlock <= -6 dB headphone ceiling ONLY when user explicitly turns volume UP above cap */
	if (vc->hp_safety_cap_active && raw_atten < PRO7_CS43130_VOL_HP_CAP_6DB) {
		if (from_user_action && vc->hp_cap_hit_once &&
		    ui_vol_0_100 > vc->last_requested_ui_vol) {
			vc->hp_safety_cap_active = false;
		} else {
			vc->hp_cap_hit_once = true;
			raw_atten = PRO7_CS43130_VOL_HP_CAP_6DB;
		}
	}

	vc->ui_vol = ui_vol_0_100;
	vc->muted = false;
	vc->last_requested_ui_vol = ui_vol_0_100;
	vc->cs43130_target_atten = raw_atten;

	raw_below = pro7_ui_vol_to_below_eighths(ui_vol_0_100);
	vc->tfa98xx_below_eighths = pro7_vol_clamp_tfa98xx_below(raw_below, false);
}

/* Smooth per-step CS43130 volume ramp: advances cur_atten toward target by <= max_step (default 1 = 0.5 dB) */
static inline bool
pro7_vol_step_cs43130(pro7_audio_vol_ctrl_t *vc, uint8_t max_step,
		      uint8_t *out_atten, bool *out_hw_mute)
{
	bool changed = false;

	if (vc == NULL) {
		return false;
	}
	if (max_step == 0u) {
		max_step = 1u;
	}

	if (vc->muted || vc->cs43130_target_atten == PRO7_CS43130_VOL_MUTE) {
		if (vc->cs43130_cur_atten < PRO7_CS43130_VOL_MUTE) {
			uint32_t diff = (uint32_t)PRO7_CS43130_VOL_MUTE - (uint32_t)vc->cs43130_cur_atten;
			uint8_t step = (diff > max_step) ? max_step : (uint8_t)diff;
			vc->cs43130_cur_atten = (uint8_t)(vc->cs43130_cur_atten + step);
			vc->ramp_steps_total++;
			changed = true;
		}
		if (vc->cs43130_cur_atten == PRO7_CS43130_VOL_MUTE && !vc->cs43130_hw_muted) {
			vc->cs43130_hw_muted = true;
			changed = true;
		}
	} else {
		if (vc->cs43130_hw_muted) {
			vc->cs43130_hw_muted = false;
			changed = true;
		}
		if (vc->cs43130_cur_atten > vc->cs43130_target_atten) {
			uint32_t diff = (uint32_t)vc->cs43130_cur_atten - (uint32_t)vc->cs43130_target_atten;
			uint8_t step = (diff > max_step) ? max_step : (uint8_t)diff;
			vc->cs43130_cur_atten = (uint8_t)(vc->cs43130_cur_atten - step);
			vc->ramp_steps_total++;
			changed = true;
		} else if (vc->cs43130_cur_atten < vc->cs43130_target_atten) {
			uint32_t diff = (uint32_t)vc->cs43130_target_atten - (uint32_t)vc->cs43130_cur_atten;
			uint8_t step = (diff > max_step) ? max_step : (uint8_t)diff;
			vc->cs43130_cur_atten = (uint8_t)(vc->cs43130_cur_atten + step);
			vc->ramp_steps_total++;
			changed = true;
		}
	}

	if (out_atten != NULL) {
		*out_atten = vc->cs43130_cur_atten;
	}
	if (out_hw_mute != NULL) {
		*out_hw_mute = vc->cs43130_hw_muted;
	}
	return changed;
}

/* =========================================================================
 * 8. Automatic Audio Routing FSM (3.5 mm Jack GPIO11/ACCDET + TFA98xx + Earpiece/F37)
 * ========================================================================= */

typedef enum pro7_route_override {
	PRO7_ROUTE_OVERRIDE_AUTO          = 0,
	PRO7_ROUTE_OVERRIDE_HEADPHONES    = 1,
	PRO7_ROUTE_OVERRIDE_SPEAKER       = 2,
	PRO7_ROUTE_OVERRIDE_EARPIECE_CALL = 3
} pro7_route_override_t;

typedef struct pro7_audio_router {
	pro7_audio_boot_policy_t policy;
	pro7_audio_route_t       active_route;
	pro7_route_override_t    override_mode;
	bool                     jack_raw_present;
	bool                     jack_debounced;
	uint32_t                 jack_debounce_cnt;
	uint32_t                 jack_debounce_thresh;
	bool                     gpio11_irq_pending;
	bool                     accdet_low_present;
	bool                     in_voice_call;
	bool                     mic_paused_for_call;   /* F37 mic-share pause output */
	uint64_t                 route_switches;
	uint64_t                 jack_plug_events;
	uint64_t                 jack_unplug_events;
} pro7_audio_router_t;

static inline void
pro7_router_init(pro7_audio_router_t *rt, const pro7_audio_boot_policy_t *policy)
{
	if (rt == NULL) {
		return;
	}
	memset(rt, 0, sizeof(*rt));
	rt->policy = (policy != NULL) ? *policy : pro7_audio_boot_policy_default();
	rt->active_route = PRO7_AUDIO_ROUTE_OFF;
	rt->override_mode = PRO7_ROUTE_OVERRIDE_AUTO;
	rt->jack_debounce_thresh = PRO7_JACK_DEBOUNCE_COUNT;
}

static inline int32_t
pro7_router_peak_limit_afe32(pro7_audio_route_t route)
{
	switch (route) {
	case PRO7_AUDIO_ROUTE_SPEAKER:
		return PRO7_TFA98XX_PEAK_LIMIT_AFE32;   /* -6 dBFS hard SmartPA ceiling */
	case PRO7_AUDIO_ROUTE_EARPIECE_CALL:
		return PRO7_EARPIECE_PEAK_LIMIT_AFE32;
	case PRO7_AUDIO_ROUTE_HEADPHONES_HIFI:
		return PRO7_HIFI_PEAK_LIMIT_AFE32;
	case PRO7_AUDIO_ROUTE_OFF:
	default:
		return 0;
	}
}

/* Compute desired route from current debounced jack, call state, policy, and override */
static inline pro7_audio_route_t
pro7_router_compute_target(const pro7_audio_router_t *rt)
{
	if (rt == NULL || !pro7_audio_hw_allowed(&rt->policy)) {
		return PRO7_AUDIO_ROUTE_OFF;
	}

	/* Honor explicit sysctl override ONLY if allowed by boot-arg safety policy */
	if (rt->override_mode == PRO7_ROUTE_OVERRIDE_HEADPHONES) {
		return pro7_audio_hifi_allowed(&rt->policy)
			   ? PRO7_AUDIO_ROUTE_HEADPHONES_HIFI
			   : PRO7_AUDIO_ROUTE_EARPIECE_CALL;
	}
	if (rt->override_mode == PRO7_ROUTE_OVERRIDE_SPEAKER) {
		return pro7_audio_speaker_allowed(&rt->policy)
			   ? PRO7_AUDIO_ROUTE_SPEAKER
			   : (pro7_audio_hifi_allowed(&rt->policy)
				  ? PRO7_AUDIO_ROUTE_HEADPHONES_HIFI
				  : PRO7_AUDIO_ROUTE_EARPIECE_CALL);
	}
	if (rt->override_mode == PRO7_ROUTE_OVERRIDE_EARPIECE_CALL) {
		return PRO7_AUDIO_ROUTE_EARPIECE_CALL;
	}

	/* Automatic routing FSM */
	if (rt->in_voice_call) {
		/* During voice call: use Hi-Fi headset if 3.5 mm jack inserted, else handset earpiece */
		if (rt->jack_debounced && pro7_audio_hifi_allowed(&rt->policy)) {
			return PRO7_AUDIO_ROUTE_HEADPHONES_HIFI;
		}
		return PRO7_AUDIO_ROUTE_EARPIECE_CALL;
	}

	if (rt->jack_debounced && pro7_audio_hifi_allowed(&rt->policy)) {
		return PRO7_AUDIO_ROUTE_HEADPHONES_HIFI;
	}
	if (pro7_audio_speaker_allowed(&rt->policy)) {
		return PRO7_AUDIO_ROUTE_SPEAKER;
	}
	if (pro7_audio_hifi_allowed(&rt->policy)) {
		return PRO7_AUDIO_ROUTE_HEADPHONES_HIFI;
	}
	return PRO7_AUDIO_ROUTE_EARPIECE_CALL;
}

/*
 * Tick routing FSM with latest GPIO11 (CS43130_IRQ), ACCDET (GPIO0 active-low),
 * CS43130 HP_STATUS register bit, and voice call state.
 * Automatically updates F37 `mic_paused_for_call`, re-arms <= -6 dB HP safety cap
 * on fresh jack plug-in, and triggers 8 ms anti-pop ramp on route transitions.
 * Returns true if the active route changed.
 */
static inline bool
pro7_router_update(pro7_audio_router_t *rt,
		   bool accdet_jack_inserted,
		   bool gpio11_cs43130_irq_active,
		   bool cs43130_hp_status_plug,
		   bool in_voice_call,
		   pro7_hp_load_class_t hp_load_class,
		   pro7_audio_vol_ctrl_t *vc,
		   pro7_ul1_mic_ring_t *mic_ring,
		   pro7_pcm_spsc_ring_t *pcm_ring)
{
	bool raw_inserted;
	pro7_audio_route_t target;
	bool route_changed = false;

	if (rt == NULL) {
		return false;
	}
	if (!pro7_audio_hw_allowed(&rt->policy)) {
		rt->active_route = PRO7_AUDIO_ROUTE_OFF;
		rt->mic_paused_for_call = false;
		return false;
	}

	rt->accdet_low_present = accdet_jack_inserted;
	rt->gpio11_irq_pending = gpio11_cs43130_irq_active;
	rt->in_voice_call = in_voice_call;

	/* Jack is considered present if ACCDET detects plug OR CS43130 HP_STATUS reports plug */
	raw_inserted = accdet_jack_inserted || cs43130_hp_status_plug;
	rt->jack_raw_present = raw_inserted;

	if (raw_inserted != rt->jack_debounced) {
		rt->jack_debounce_cnt++;
		if (rt->jack_debounce_cnt >= rt->jack_debounce_thresh) {
			rt->jack_debounced = raw_inserted;
			rt->jack_debounce_cnt = 0u;
			if (rt->jack_debounced) {
				rt->jack_plug_events++;
				if (vc != NULL) {
					pro7_vol_on_hp_plug(vc, hp_load_class);
				}
			} else {
				rt->jack_unplug_events++;
			}
		}
	} else {
		rt->jack_debounce_cnt = 0u;
	}

	/* F37 mic-share pause: pause /dev/hakios-mic while voice call owns handset mic */
	rt->mic_paused_for_call = rt->in_voice_call && rt->policy.call_mic_share_f37;
	if (mic_ring != NULL) {
		pro7_ul1_mic_set_call_pause(mic_ring, rt->mic_paused_for_call);
	}

	target = pro7_router_compute_target(rt);
	if (target != rt->active_route) {
		rt->active_route = target;
		rt->route_switches++;
		route_changed = true;
		/* Pop-free route transition: reset ramp to 0 so new route fades in over 8 ms */
		if (pcm_ring != NULL) {
			pcm_ring->ramp.state = PRO7_RAMP_SILENT;
			pcm_ring->ramp.pos_frames = 0u;
			pcm_ring->stream_active = false;
		}
	}
	return route_changed;
}

static inline bool
pro7_router_set_override(pro7_audio_router_t *rt, pro7_route_override_t ov,
			 pro7_pcm_spsc_ring_t *pcm_ring)
{
	pro7_audio_route_t target;

	if (rt == NULL || !pro7_audio_hw_allowed(&rt->policy)) {
		return false;
	}
	if (ov == PRO7_ROUTE_OVERRIDE_SPEAKER && !pro7_audio_speaker_allowed(&rt->policy)) {
		return false; /* Strictly forbid TFA98xx speaker unless meizu_audio=2 */
	}
	rt->override_mode = ov;
	target = pro7_router_compute_target(rt);
	if (target != rt->active_route) {
		rt->active_route = target;
		rt->route_switches++;
		if (pcm_ring != NULL) {
			pcm_ring->ramp.state = PRO7_RAMP_SILENT;
			pcm_ring->ramp.pos_frames = 0u;
			pcm_ring->stream_active = false;
		}
	}
	return true;
}

#ifdef __cplusplus
}
#endif

#endif /* _MTK_PRO7_AUDIO_HAL_BRIDGE_LOGIC_H_ */

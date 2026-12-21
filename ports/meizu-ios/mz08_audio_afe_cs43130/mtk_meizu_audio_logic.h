/*
 * mtk_meizu_audio_logic.h
 *
 * Pure freestanding C11 audio hardware register & PCM ring-buffer logic for
 * MediaTek MT6757CD (Meizu PRO 7) and MT6797 (Meizu MX6) zero-ADSP-firmware
 * audio bring-up on HakiOS (XNU-8796 + HakiosAudio CoreAudio HAL).
 *
 * Compiles cleanly under both:
 *   - XNU kernel (-DKERNEL, AArch64 freestanding)
 *   - Host C11 test harness (-std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined)
 *
 * Hardware truth verified directly against:
 *   - pro7s-stock-boot-dtb.dts (MT6757CD: AFE @ 0x11220000 SPI 142, I2C2 @ 0x11015000,
 *     CS43130 @ 0x30, TFA98xx @ 0x34)
 *   - mx6-stock-boot-dtb.dts (MT6797: AFE @ 0x11220000 SPI 151, I2C2 @ 0x11013000,
 *     MT6351 PMIC codec via pwrap, TFA98xx/TFA9911 @ 0x34)
 *   - pro7s-kernel-lts44/sound/soc/mediatek/mt6757/{mtk-auddrv-afe.h,mt6757-sound.c,
 *     mtk-soc-afe-connection.c,mtk-auddrv-clk.c}
 *   - meizu_mx6_m95/kernel/m685/sound/soc/mediatek/mt_soc_audio_6797/{AudDrv_Afe.h,
 *     AudDrv_Ana.h,mt_soc_afe_control.c,mt_soc_afe_connection.c,mt_soc_codec_63xx.c}
 *   - Linux mainline sound/soc/codecs/cs43130.{h,c} & pro7s cs43130/tfa98xx_pro7s
 *   - HakiOS bsd/sys/hakios.audio.h, bsd/dev/hakios.audio.c, bsd/dev/hakios.mic.c
 *
 * SAFETY CONTRACT:
 *   - Zero hardware register writes occur unless explicitly opted in via boot-args:
 *       meizu_audio=0|1|2   (default 0: completely off)
 *       meizu_hifi_dac=0|1  (default 0: CS43130 I2C writes blocked)
 *   - Mandatory speaker volume attenuation floor & sample peak limiter prevent
 *     SmartPA / DAC clipping or microspeaker overdrive.
 */

#ifndef _MTK_MEIZU_AUDIO_LOGIC_H_
#define _MTK_MEIZU_AUDIO_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. HakiOS CoreAudio HAL ABI Constants (/dev/hakios-audio & /dev/hakios-mic)
 *    Must stay bit-for-bit compatible with bsd/sys/hakios.audio.h.
 * ========================================================================= */

#define MTK_HAKIOS_AUDIO_RATE           48000u
#define MTK_HAKIOS_AUDIO_CHANNELS       2u
#define MTK_HAKIOS_AUDIO_FRAME_S16      4u      /* 2 ch * 2 bytes (S16_LE) */
#define MTK_HAKIOS_AUDIO_FRAME_S24      8u      /* 2 ch * 4 bytes (S24_LE in 32-bit slot) */
#define MTK_HAKIOS_MIC_RATE             48000u
#define MTK_HAKIOS_MIC_CHANNELS         1u
#define MTK_HAKIOS_MIC_FRAME_S16        2u      /* 1 ch * 2 bytes (S16_LE mono) */

/* Eighths-of-a-dB attenuation unit matching struct hakios_audio_volume.below */
#define MTK_AUDIO_DB_EIGHTHS(db)        ((uint32_t)((db) * 8u))
#define MTK_AUDIO_VOL_SILENT_BELOW      0xFFFFFFFFu

/* Mandatory hardware safety limits (prevent speaker / DAC clipping) */
#define MTK_SAFE_SPK_MIN_BELOW_EIGHTHS  MTK_AUDIO_DB_EIGHTHS(18u) /* >= 18.0 dB below FS */
#define MTK_SAFE_HP_MIN_BELOW_EIGHTHS   MTK_AUDIO_DB_EIGHTHS(8u)  /* >=  8.0 dB below FS */
#define MTK_SAFE_SPK_PEAK_LIMIT_S16     16384                     /* -6 dBFS hard digital ceiling */
#define MTK_SAFE_HP_PEAK_LIMIT_S16      29204                     /* -1 dBFS digital headroom */
#define MTK_SAFE_PEAK_LIMIT_S24         0x00600000                /* -2.5 dBFS 24-bit headroom */

/* /dev/hakios-mic ring constants matching bsd/dev/hakios.mic.c */
#define MTK_MIC_RING_KEEP_FRAMES        1920u   /* 40 ms @ 48 kHz */
#define MTK_MIC_RING_MOST_FRAMES        4800u   /* 100 ms @ 48 kHz */

/* Boot-arg opt-in policy (default 0: zero hardware writes!) */
typedef enum mtk_audio_boot_mode {
	MTK_AUDIO_MODE_OFF      = 0,    /* meizu_audio=0: zero MMIO / I2C / PMIC writes */
	MTK_AUDIO_MODE_SAFE_HP  = 1,    /* meizu_audio=1: AFE + HP/Mic only, SmartPA strictly disabled */
	MTK_AUDIO_MODE_FULL     = 2     /* meizu_audio=2: AFE + HP/Mic + safe-clamped SmartPA */
} mtk_audio_boot_mode_t;

typedef struct mtk_audio_boot_cfg {
	uint32_t meizu_audio;           /* 0=off, 1=HP+mic safe, 2=full (incl. SmartPA) */
	uint32_t meizu_hifi_dac;        /* 0=off, 1=allow CS43130 I2C2 0x30 writes */
	uint32_t spk_min_below_eighths; /* speaker attenuation floor (>= MTK_SAFE_SPK_MIN_BELOW_EIGHTHS) */
	uint32_t hp_min_below_eighths;  /* HP attenuation floor (>= MTK_SAFE_HP_MIN_BELOW_EIGHTHS) */
} mtk_audio_boot_cfg_t;

static inline mtk_audio_boot_cfg_t
mtk_audio_boot_cfg_default(void)
{
	mtk_audio_boot_cfg_t cfg;
	cfg.meizu_audio = MTK_AUDIO_MODE_OFF;
	cfg.meizu_hifi_dac = 0u;
	cfg.spk_min_below_eighths = MTK_SAFE_SPK_MIN_BELOW_EIGHTHS;
	cfg.hp_min_below_eighths = MTK_SAFE_HP_MIN_BELOW_EIGHTHS;
	return cfg;
}

static inline bool
mtk_audio_afe_writes_allowed(const mtk_audio_boot_cfg_t *cfg)
{
	return (cfg != NULL) && (cfg->meizu_audio >= (uint32_t)MTK_AUDIO_MODE_SAFE_HP) &&
	       (cfg->meizu_audio <= (uint32_t)MTK_AUDIO_MODE_FULL);
}

static inline bool
mtk_audio_hifi_dac_writes_allowed(const mtk_audio_boot_cfg_t *cfg)
{
	return mtk_audio_afe_writes_allowed(cfg) && (cfg->meizu_hifi_dac == 1u);
}

static inline bool
mtk_audio_smartpa_writes_allowed(const mtk_audio_boot_cfg_t *cfg)
{
	return (cfg != NULL) && (cfg->meizu_audio == (uint32_t)MTK_AUDIO_MODE_FULL);
}

static inline uint32_t
mtk_audio_clamp_spk_below(const mtk_audio_boot_cfg_t *cfg, uint32_t requested_below)
{
	uint32_t floor_below = MTK_SAFE_SPK_MIN_BELOW_EIGHTHS;
	if (cfg != NULL && cfg->spk_min_below_eighths > floor_below) {
		floor_below = cfg->spk_min_below_eighths;
	}
	return (requested_below < floor_below) ? floor_below : requested_below;
}

static inline uint32_t
mtk_audio_clamp_hp_below(const mtk_audio_boot_cfg_t *cfg, uint32_t requested_below)
{
	uint32_t floor_below = MTK_SAFE_HP_MIN_BELOW_EIGHTHS;
	if (cfg != NULL && cfg->hp_min_below_eighths > floor_below) {
		floor_below = cfg->hp_min_below_eighths;
	}
	return (requested_below < floor_below) ? floor_below : requested_below;
}

/* =========================================================================
 * 2. MediaTek AFE (0x11220000) Verified Register Maps: MT6757CD & MT6797
 * ========================================================================= */

#define MTK_AFE_PHYS_BASE               0x11220000u
#define MTK_AFE_MMIO_SIZE               0x00001000u
#define MTK_AFE_SRAM_PHYS_BASE          0x11221000u
#define MTK_AFE_PRO7_SRAM_SIZE          0x0000B400u /* pro7s-stock-boot-dtb.dts:3280 */
#define MTK_AFE_REG_UNSUPPORTED         0xFFFFFFFFu

/* Stock DTB verified GIC SPI numbers (add +32 for GIC INTID) */
#define MTK_MT6757_AFE_GIC_SPI          142u        /* 0x8e, pro7s-stock-boot-dtb.dts:3249 */
#define MTK_MT6797_AFE_GIC_SPI          151u        /* 0x97, mx6-stock-boot-dtb.dts:3449 */

/* Stock DTB verified I2C2 controller physical bases (hosts CS43130 0x30 & TFA98xx 0x34) */
#define MTK_MT6757_I2C2_PHYS_BASE       0x11015000u /* pro7s-stock-boot-dtb.dts:3025 */
#define MTK_MT6797_I2C2_PHYS_BASE       0x11013000u /* mx6-stock-boot-dtb.dts:3278 */

/* Verified common register offsets (mt6757/mtk-auddrv-afe.h & mt_soc_audio_6797/AudDrv_Afe.h) */
#define MTK_AUDIO_TOP_CON0              0x0000u
#define MTK_AUDIO_TOP_CON1              0x0004u
#define MTK_AUDIO_TOP_CON3              0x000Cu
#define MTK_AFE_DAC_CON0                0x0010u
#define MTK_AFE_DAC_CON1                0x0014u
#define MTK_AFE_I2S_CON                 0x0018u
#define MTK_AFE_CONN0                   0x0020u
#define MTK_AFE_CONN1                   0x0024u
#define MTK_AFE_CONN2                   0x0028u
#define MTK_AFE_CONN3                   0x002Cu
#define MTK_AFE_CONN4                   0x0030u
#define MTK_AFE_I2S_CON1                0x0034u
#define MTK_AFE_I2S_CON2                0x0038u
#define MTK_AFE_DL1_BASE                0x0040u
#define MTK_AFE_DL1_CUR                 0x0044u
#define MTK_AFE_DL1_END                 0x0048u
#define MTK_AFE_I2S_CON3                0x004Cu
#define MTK_AFE_DL2_BASE                0x0050u
#define MTK_AFE_DL2_CUR                 0x0054u
#define MTK_AFE_DL2_END                 0x0058u
#define MTK_AFE_CONN_24BIT              0x006Cu
#define MTK_AFE_VUL_BASE                0x0080u
#define MTK_AFE_VUL_END                 0x0088u
#define MTK_AFE_VUL_CUR                 0x008Cu     /* NOTE: 0x008C on BOTH MT6757 & MT6797! */
#define MTK_AFE_MEMIF_MSB               0x00CCu
#define MTK_AFE_ADDA_DL_SRC2_CON0       0x0108u
#define MTK_AFE_ADDA_DL_SRC2_CON1       0x010Cu
#define MTK_AFE_ADDA_UL_SRC_CON0        0x0114u
#define MTK_AFE_ADDA_UL_SRC_CON1        0x0118u
#define MTK_AFE_ADDA_TOP_CON0           0x0120u
#define MTK_AFE_ADDA_UL_DL_CON0         0x0124u
#define MTK_AFE_SGEN_CON0               0x01F0u
#define MTK_AFE_IRQ_MCU_CON             0x03A0u
#define MTK_AFE_IRQ_MCU_STATUS          0x03A4u
#define MTK_AFE_IRQ_MCU_CLR             0x03A8u
#define MTK_AFE_IRQ_MCU_CNT1            0x03ACu
#define MTK_AFE_IRQ_MCU_CNT2            0x03B0u
#define MTK_AFE_IRQ_MCU_EN              0x03B4u
#define MTK_AFE_MEMIF_PBUF_SIZE         0x03D8u
#define MTK_AFE_MEMIF_HD_MODE_MT6797    0x03F8u     /* AudDrv_Afe.h:525 (MT6797 only) */
#define MTK_AFE_MEMIF_HDALIGN_MT6797    0x03FCu     /* AudDrv_Afe.h:526 (MT6797 only) */
#define MTK_AFE_CONN9                   0x0440u     /* O09 -> VUL L */
#define MTK_AFE_CONN10                  0x0444u     /* O10 -> VUL R */
#define MTK_AFE_CONN21                  0x0470u     /* O21 */
#define MTK_AFE_CONN22                  0x0474u     /* O22 */
#define MTK_AFE_CONN28                  0x04BCu     /* O28 -> I2S1_DAC_2 L (PRO 7 CS43130) */
#define MTK_AFE_CONN29                  0x04C0u     /* O29 -> I2S1_DAC_2 R (PRO 7 CS43130) */
#define MTK_AFE_CONN_24BIT_1_MT6757     0x0994u     /* mt6757/mtk-auddrv-afe.h:609 */

/* AUDIO_TOP_CON0 (0x0000): 1 = clock gated (power down), 0 = clock enabled */
#define MTK_AUD_TOP_CON0_PDN_AFE        (1u << 2)
#define MTK_AUD_TOP_CON0_PDN_I2S        (1u << 6)
#define MTK_AUD_TOP_CON0_PDN_APLL_TUNER (1u << 19)
#define MTK_AUD_TOP_CON0_PDN_APLL2_TUNER (1u << 18)
#define MTK_AUD_TOP_CON0_PDN_24M        (1u << 9)
#define MTK_AUD_TOP_CON0_PDN_22M        (1u << 8)
#define MTK_AUD_TOP_CON0_PDN_ADC        (1u << 24)
#define MTK_AUD_TOP_CON0_PDN_DAC        (1u << 25)
#define MTK_AUD_TOP_CON0_PDN_DAC_PREDIS (1u << 26)
#define MTK_AUD_TOP_CON0_PDN_TML        (1u << 27)
/* Value written by AudDrv_Clk_On(): clear bits 2,6,25,26, set bit 14 (0x06004044 mask) */
#define MTK_AUD_TOP_CON0_CLK_ON_MASK    0x06004044u
#define MTK_AUD_TOP_CON0_CLK_ON_VAL     0x00004000u

/* AUDIO_TOP_CON1 (0x0004): I2S clock gate bits (mt6757-sound.c:806-807, mt_soc_afe_control.c:4096-4097) */
#define MTK_AUD_TOP_CON1_I2S0_CG        (1u << 4)
#define MTK_AUD_TOP_CON1_I2S1_CG        (1u << 5)
#define MTK_AUD_TOP_CON1_I2S2_CG        (1u << 6)
#define MTK_AUD_TOP_CON1_I2S3_CG        (1u << 7)

/* AFE_DAC_CON0 (0x0010): verified mt6757-sound.c:180-190 & mt_soc_afe_control.c:984-986,2134 */
#define MTK_AFE_DAC_CON0_AFE_ON         (1u << 0)
#define MTK_AFE_DAC_CON0_DL1_ON         (1u << 1)
#define MTK_AFE_DAC_CON0_DL2_ON         (1u << 2)
#define MTK_AFE_DAC_CON0_VUL_ON         (1u << 3)
#define MTK_AFE_DAC_CON0_DAI_ON         (1u << 4)
#define MTK_AFE_DAC_CON0_DL3_ON         (1u << 5)
#define MTK_AFE_DAC_CON0_AWB_ON         (1u << 6)
#define MTK_AFE_DAC_CON0_MOD_DAI_ON     (1u << 7)

/* AFE_DAC_CON1 (0x0014): verified mt6757-sound.c:128-165 & mt_soc_afe_control.c:1126-1186 */
#define MTK_AFE_DAC_CON1_DL1_MODE_SHIFT 0u
#define MTK_AFE_DAC_CON1_DL2_MODE_SHIFT 4u
#define MTK_AFE_DAC_CON1_I2S_MODE_SHIFT 8u
#define MTK_AFE_DAC_CON1_AWB_MODE_SHIFT 12u
#define MTK_AFE_DAC_CON1_VUL_MODE_SHIFT 16u
#define MTK_AFE_DAC_CON1_MODE_MASK      0xFu
#define MTK_AFE_DAC_CON1_DL1_MONO       (1u << 21)  /* 0=stereo, 1=mono */
#define MTK_AFE_DAC_CON1_DL2_MONO       (1u << 22)
#define MTK_AFE_DAC_CON1_VUL_MONO       (1u << 27)  /* 0=stereo, 1=mono */
#define MTK_AFE_DAC_CON1_VUL_R_MONO     (1u << 28)

/* Sample rate codes (verified mt6757/common/mtk-soc-digital-type.h:405 & mt_soc_digital_type.h:294-308) */
#define MTK_AFE_RATE_8K                 0u
#define MTK_AFE_RATE_11K                1u
#define MTK_AFE_RATE_12K                2u
#define MTK_AFE_RATE_16K                4u
#define MTK_AFE_RATE_22K                5u
#define MTK_AFE_RATE_24K                6u
#define MTK_AFE_RATE_32K                8u
#define MTK_AFE_RATE_44K                9u
#define MTK_AFE_RATE_48K                10u         /* 0xA */
#define MTK_AFE_RATE_88K                11u
#define MTK_AFE_RATE_96K                12u
#define MTK_AFE_RATE_192K               14u

/* AFE_I2S_CON1 (0x0034) & AFE_I2S_CON3 (0x004C): verified mt6757-sound.c:798-815,1093-1113 & mt_soc_afe_control.c:1220-1235,1782-1786 */
#define MTK_AFE_I2S_CON_EN              (1u << 0)
#define MTK_AFE_I2S_CON_WLEN_16BIT      (0u << 1)
#define MTK_AFE_I2S_CON_WLEN_32BIT      (1u << 1)   /* 32-bit BCLK slot for 24-bit Hi-Fi PCM */
#define MTK_AFE_I2S_CON_FMT_I2S         (1u << 3)   /* Soc_Aud_I2S_FORMAT_I2S = 1 */
#define MTK_AFE_I2S_CON_INV_LRCK        (1u << 5)
#define MTK_AFE_I2S_CON_RATE_SHIFT      8u
#define MTK_AFE_I2S_CON_RATE_MASK       (0xFu << 8)
#define MTK_AFE_I2S_CON_LOW_JITTER      (1u << 12)  /* APLL low-jitter clock for Hi-Fi DAC / SmartPA */
#define MTK_AFE_I2S_CON1_SRC_O03_O04    (1u << 16)  /* 1 = O03/O04 (I2S1_DAC), 0 = O28/O29 (I2S1_DAC_2) */

/* Crossbar inputs (bit index in AFE_CONN<output>, verified mtk-soc-afe-connection.c & mt_soc_afe_connection.c) */
#define MTK_AFE_IN_I03_ADDA_UL_L        3u
#define MTK_AFE_IN_I04_ADDA_UL_R        4u
#define MTK_AFE_IN_I05_DL1_L            5u
#define MTK_AFE_IN_I06_DL1_R            6u
#define MTK_AFE_IN_I07_DL2_L            7u
#define MTK_AFE_IN_I08_DL2_R            8u

/* Crossbar outputs (index into mConnectionReg[]) */
#define MTK_AFE_OUT_O00_I2S3_L          0u          /* SmartPA I2S3 L */
#define MTK_AFE_OUT_O01_I2S3_R          1u          /* SmartPA I2S3 R */
#define MTK_AFE_OUT_O03_I2S1_ADDA_L     3u          /* ADDA DL / I2S1_DAC L */
#define MTK_AFE_OUT_O04_I2S1_ADDA_R     4u          /* ADDA DL / I2S1_DAC R */
#define MTK_AFE_OUT_O09_VUL_L           9u          /* VUL Mic Capture L */
#define MTK_AFE_OUT_O10_VUL_R           10u         /* VUL Mic Capture R */
#define MTK_AFE_OUT_O21_VUL2_L          21u         /* VUL_D2 Capture L */
#define MTK_AFE_OUT_O22_VUL2_R          22u         /* VUL_D2 Capture R */
#define MTK_AFE_OUT_O28_I2S1_DAC2_L     28u         /* PRO 7 CS43130 I2S1_DAC_2 L */
#define MTK_AFE_OUT_O29_I2S1_DAC2_R     29u         /* PRO 7 CS43130 I2S1_DAC_2 R */

/* AFE_IRQ_MCU_CON (0x03A0), STATUS (0x03A4), CLR (0x03A8), CNT1 (0x03AC), CNT2 (0x03B0), EN (0x03B4)
 * Verified mt6757-sound.c:203-222 & mt_soc_afe_control.c:588-615 */
#define MTK_AFE_IRQ1_ON                 (1u << 0)   /* DL1 playback period IRQ */
#define MTK_AFE_IRQ2_ON                 (1u << 1)   /* VUL capture period IRQ */
#define MTK_AFE_IRQ1_MODE_SHIFT         4u
#define MTK_AFE_IRQ2_MODE_SHIFT         8u
#define MTK_AFE_IRQ_MODE_MASK           0xFu
#define MTK_AFE_IRQ_CNT_MASK            0x3FFFFu
#define MTK_AFE_IRQ1_STATUS             (1u << 0)
#define MTK_AFE_IRQ2_STATUS             (1u << 1)
#define MTK_AFE_IRQ1_CLR                (1u << 0)
#define MTK_AFE_IRQ2_CLR                (1u << 1)
#define MTK_AFE_IRQ1_MISS_CLR           (1u << 8)
#define MTK_AFE_IRQ2_MISS_CLR           (1u << 9)
#define MTK_AFE_IRQ_ALL_CLR_MASK        0xFFFFu

/* AFE_MEMIF_PBUF_SIZE (0x03D8) fetch format / burst bits:
 *   MT6757 (mt6757-sound.c:1506-1543): DL1 fetch format in [17:16], VUL in [23:22]
 *   MT6797 (mt_soc_afe_control.c:2494-2525): HD mode in AFE_MEMIF_HD_MODE (0x03F8) DL1 [1:0], VUL [13:12]
 */
#define MTK_AFE_PBUF_DL1_256B           (3u << 0)
#define MTK_AFE_PBUF_DL1_FMT_SHIFT_6757 16u         /* 0=16-bit, 1=24-bit 3B, 3=24-bit 4B (8-bit shift) */
#define MTK_AFE_PBUF_VUL_FMT_SHIFT_6757 22u
#define MTK_AFE_HD_DL1_SHIFT_6797       0u          /* 0=16-bit, 1=24-bit */
#define MTK_AFE_HD_VUL_SHIFT_6797       12u

/* AFE_ADDA_DL_SRC2_CON0 (0x0108) & UL_SRC_CON0 (0x0114) & UL_DL_CON0 (0x0124) */
#define MTK_AFE_ADDA_DL_SRC_ON          (1u << 0)
#define MTK_AFE_ADDA_DL_VOICE_48K       (8u << 28)  /* 48 kHz ADDA DL mode */
#define MTK_AFE_ADDA_DL_GAIN_0DB        0xFFFF0000u /* AFE_ADDA_DL_SRC2_CON1 unity gain */
#define MTK_AFE_ADDA_UL_SRC_ON          (1u << 0)
#define MTK_AFE_ADDA_UL_VOICE_48K       ((3u << 19) | (3u << 17)) /* mt6757-sound.c:1367-1370 */
#define MTK_AFE_ADDA_UL_DL_ON           (1u << 0)

typedef enum mtk_afe_soc {
	MTK_AFE_SOC_MT6757 = 0,         /* Meizu PRO 7 Standard (MT6757CD / Helio P25) */
	MTK_AFE_SOC_MT6797 = 1          /* Meizu MX6 (MT6797 / Helio X20) */
} mtk_afe_soc_t;

typedef enum mtk_afe_output_route {
	MTK_AFE_ROUTE_NONE         = 0,
	MTK_AFE_ROUTE_PRO7_CS43130 = 1, /* DL1(I05/I06) -> O28/O29 -> I2S1_DAC_2 -> CS43130 (0x30) */
	MTK_AFE_ROUTE_SMARTPA_I2S3 = 2, /* DL1(I05/I06) -> O00/O01 -> I2S3 -> TFA98xx (0x34) */
	MTK_AFE_ROUTE_MX6_MT6351   = 3  /* DL1(I05/I06) -> O03/O04 -> ADDA DL -> MT6351 HP/Earpiece */
} mtk_afe_output_route_t;

typedef struct mtk_afe_reg_table {
	mtk_afe_soc_t soc;
	const char   *soc_name;
	uint32_t      phys_base;
	uint32_t      mmio_size;
	uint32_t      gic_spi;
	uint32_t      i2c2_phys_base;
	uint32_t      audio_top_con0;
	uint32_t      audio_top_con1;
	uint32_t      afe_dac_con0;
	uint32_t      afe_dac_con1;
	uint32_t      afe_i2s_con;
	uint32_t      afe_i2s_con1;
	uint32_t      afe_i2s_con2;
	uint32_t      afe_i2s_con3;
	uint32_t      afe_dl1_base;
	uint32_t      afe_dl1_cur;
	uint32_t      afe_dl1_end;
	uint32_t      afe_vul_base;
	uint32_t      afe_vul_end;
	uint32_t      afe_vul_cur;
	uint32_t      afe_conn0;
	uint32_t      afe_conn1;
	uint32_t      afe_conn2;
	uint32_t      afe_conn3;
	uint32_t      afe_conn4;
	uint32_t      afe_conn9;
	uint32_t      afe_conn10;
	uint32_t      afe_conn21;
	uint32_t      afe_conn22;
	uint32_t      afe_conn28;
	uint32_t      afe_conn29;
	uint32_t      afe_conn_24bit;
	uint32_t      afe_conn_24bit_1;     /* MT6757: 0x0994, MT6797: UNSUPPORTED */
	uint32_t      afe_memif_msb;
	uint32_t      afe_adda_dl_src2_con0;
	uint32_t      afe_adda_dl_src2_con1;
	uint32_t      afe_adda_ul_src_con0;
	uint32_t      afe_adda_ul_src_con1;
	uint32_t      afe_adda_top_con0;
	uint32_t      afe_adda_ul_dl_con0;
	uint32_t      afe_irq_mcu_con;
	uint32_t      afe_irq_mcu_status;
	uint32_t      afe_irq_mcu_clr;
	uint32_t      afe_irq_mcu_cnt1;
	uint32_t      afe_irq_mcu_cnt2;
	uint32_t      afe_irq_mcu_en;
	uint32_t      afe_memif_pbuf_size;
	uint32_t      afe_memif_hd_mode;    /* MT6797: 0x03F8, MT6757: UNSUPPORTED (uses PBUF_SIZE) */
} mtk_afe_reg_table_t;

static inline const mtk_afe_reg_table_t *
mtk_afe_get_reg_table(mtk_afe_soc_t soc)
{
	static const mtk_afe_reg_table_t tbl_mt6757 = {
		.soc                   = MTK_AFE_SOC_MT6757,
		.soc_name              = "MT6757CD (Meizu PRO 7)",
		.phys_base             = MTK_AFE_PHYS_BASE,
		.mmio_size             = MTK_AFE_MMIO_SIZE,
		.gic_spi               = MTK_MT6757_AFE_GIC_SPI,
		.i2c2_phys_base        = MTK_MT6757_I2C2_PHYS_BASE,
		.audio_top_con0        = MTK_AUDIO_TOP_CON0,
		.audio_top_con1        = MTK_AUDIO_TOP_CON1,
		.afe_dac_con0          = MTK_AFE_DAC_CON0,
		.afe_dac_con1          = MTK_AFE_DAC_CON1,
		.afe_i2s_con           = MTK_AFE_I2S_CON,
		.afe_i2s_con1          = MTK_AFE_I2S_CON1,
		.afe_i2s_con2          = MTK_AFE_I2S_CON2,
		.afe_i2s_con3          = MTK_AFE_I2S_CON3,
		.afe_dl1_base          = MTK_AFE_DL1_BASE,
		.afe_dl1_cur           = MTK_AFE_DL1_CUR,
		.afe_dl1_end           = MTK_AFE_DL1_END,
		.afe_vul_base          = MTK_AFE_VUL_BASE,
		.afe_vul_end           = MTK_AFE_VUL_END,
		.afe_vul_cur           = MTK_AFE_VUL_CUR,
		.afe_conn0             = MTK_AFE_CONN0,
		.afe_conn1             = MTK_AFE_CONN1,
		.afe_conn2             = MTK_AFE_CONN2,
		.afe_conn3             = MTK_AFE_CONN3,
		.afe_conn4             = MTK_AFE_CONN4,
		.afe_conn9             = MTK_AFE_CONN9,
		.afe_conn10            = MTK_AFE_CONN10,
		.afe_conn21            = MTK_AFE_CONN21,
		.afe_conn22            = MTK_AFE_CONN22,
		.afe_conn28            = MTK_AFE_CONN28,
		.afe_conn29            = MTK_AFE_CONN29,
		.afe_conn_24bit        = MTK_AFE_CONN_24BIT,
		.afe_conn_24bit_1      = MTK_AFE_CONN_24BIT_1_MT6757,
		.afe_memif_msb         = MTK_AFE_MEMIF_MSB,
		.afe_adda_dl_src2_con0 = MTK_AFE_ADDA_DL_SRC2_CON0,
		.afe_adda_dl_src2_con1 = MTK_AFE_ADDA_DL_SRC2_CON1,
		.afe_adda_ul_src_con0  = MTK_AFE_ADDA_UL_SRC_CON0,
		.afe_adda_ul_src_con1  = MTK_AFE_ADDA_UL_SRC_CON1,
		.afe_adda_top_con0     = MTK_AFE_ADDA_TOP_CON0,
		.afe_adda_ul_dl_con0   = MTK_AFE_ADDA_UL_DL_CON0,
		.afe_irq_mcu_con       = MTK_AFE_IRQ_MCU_CON,
		.afe_irq_mcu_status    = MTK_AFE_IRQ_MCU_STATUS,
		.afe_irq_mcu_clr       = MTK_AFE_IRQ_MCU_CLR,
		.afe_irq_mcu_cnt1      = MTK_AFE_IRQ_MCU_CNT1,
		.afe_irq_mcu_cnt2      = MTK_AFE_IRQ_MCU_CNT2,
		.afe_irq_mcu_en        = MTK_AFE_IRQ_MCU_EN,
		.afe_memif_pbuf_size   = MTK_AFE_MEMIF_PBUF_SIZE,
		.afe_memif_hd_mode     = MTK_AFE_REG_UNSUPPORTED
	};

	static const mtk_afe_reg_table_t tbl_mt6797 = {
		.soc                   = MTK_AFE_SOC_MT6797,
		.soc_name              = "MT6797 (Meizu MX6)",
		.phys_base             = MTK_AFE_PHYS_BASE,
		.mmio_size             = MTK_AFE_MMIO_SIZE,
		.gic_spi               = MTK_MT6797_AFE_GIC_SPI,
		.i2c2_phys_base        = MTK_MT6797_I2C2_PHYS_BASE,
		.audio_top_con0        = MTK_AUDIO_TOP_CON0,
		.audio_top_con1        = MTK_AUDIO_TOP_CON1,
		.afe_dac_con0          = MTK_AFE_DAC_CON0,
		.afe_dac_con1          = MTK_AFE_DAC_CON1,
		.afe_i2s_con           = MTK_AFE_I2S_CON,
		.afe_i2s_con1          = MTK_AFE_I2S_CON1,
		.afe_i2s_con2          = MTK_AFE_I2S_CON2,
		.afe_i2s_con3          = MTK_AFE_I2S_CON3,
		.afe_dl1_base          = MTK_AFE_DL1_BASE,
		.afe_dl1_cur           = MTK_AFE_DL1_CUR,
		.afe_dl1_end           = MTK_AFE_DL1_END,
		.afe_vul_base          = MTK_AFE_VUL_BASE,
		.afe_vul_end           = MTK_AFE_VUL_END,
		.afe_vul_cur           = MTK_AFE_VUL_CUR,
		.afe_conn0             = MTK_AFE_CONN0,
		.afe_conn1             = MTK_AFE_CONN1,
		.afe_conn2             = MTK_AFE_CONN2,
		.afe_conn3             = MTK_AFE_CONN3,
		.afe_conn4             = MTK_AFE_CONN4,
		.afe_conn9             = MTK_AFE_CONN9,
		.afe_conn10            = MTK_AFE_CONN10,
		.afe_conn21            = MTK_AFE_CONN21,
		.afe_conn22            = MTK_AFE_CONN22,
		.afe_conn28            = MTK_AFE_CONN28,
		.afe_conn29            = MTK_AFE_CONN29,
		.afe_conn_24bit        = MTK_AFE_CONN_24BIT,
		.afe_conn_24bit_1      = MTK_AFE_REG_UNSUPPORTED,
		.afe_memif_msb         = MTK_AFE_MEMIF_MSB,
		.afe_adda_dl_src2_con0 = MTK_AFE_ADDA_DL_SRC2_CON0,
		.afe_adda_dl_src2_con1 = MTK_AFE_ADDA_DL_SRC2_CON1,
		.afe_adda_ul_src_con0  = MTK_AFE_ADDA_UL_SRC_CON0,
		.afe_adda_ul_src_con1  = MTK_AFE_ADDA_UL_SRC_CON1,
		.afe_adda_top_con0     = MTK_AFE_ADDA_TOP_CON0,
		.afe_adda_ul_dl_con0   = MTK_AFE_ADDA_UL_DL_CON0,
		.afe_irq_mcu_con       = MTK_AFE_IRQ_MCU_CON,
		.afe_irq_mcu_status    = MTK_AFE_IRQ_MCU_STATUS,
		.afe_irq_mcu_clr       = MTK_AFE_IRQ_MCU_CLR,
		.afe_irq_mcu_cnt1      = MTK_AFE_IRQ_MCU_CNT1,
		.afe_irq_mcu_cnt2      = MTK_AFE_IRQ_MCU_CNT2,
		.afe_irq_mcu_en        = MTK_AFE_IRQ_MCU_EN,
		.afe_memif_pbuf_size   = MTK_AFE_MEMIF_PBUF_SIZE,
		.afe_memif_hd_mode     = MTK_AFE_MEMIF_HD_MODE_MT6797
	};

	return (soc == MTK_AFE_SOC_MT6797) ? &tbl_mt6797 : &tbl_mt6757;
}

static inline uint32_t
mtk_afe_sample_rate_code(uint32_t rate_hz)
{
	switch (rate_hz) {
	case 8000u:   return MTK_AFE_RATE_8K;
	case 11025u:  return MTK_AFE_RATE_11K;
	case 12000u:  return MTK_AFE_RATE_12K;
	case 16000u:  return MTK_AFE_RATE_16K;
	case 22050u:  return MTK_AFE_RATE_22K;
	case 24000u:  return MTK_AFE_RATE_24K;
	case 32000u:  return MTK_AFE_RATE_32K;
	case 44100u:  return MTK_AFE_RATE_44K;
	case 48000u:  return MTK_AFE_RATE_48K;
	case 88200u:  return MTK_AFE_RATE_88K;
	case 96000u:  return MTK_AFE_RATE_96K;
	case 192000u: return MTK_AFE_RATE_192K;
	default:      return 0xFFFFFFFFu;
	}
}

/* =========================================================================
 * 3. Safe Peak Limiter & Lock-Free 48 kHz 16-bit/24-bit Stereo PCM Ring
 * ========================================================================= */

typedef enum mtk_pcm_format {
	MTK_PCM_FMT_S16_LE = 0,         /* 16-bit stereo (4 bytes/frame): native /dev/hakios-audio */
	MTK_PCM_FMT_S24_LE = 1          /* 24-bit stereo in 32-bit container (8 bytes/frame): Hi-Fi */
} mtk_pcm_format_t;

typedef struct mtk_pcm_ring {
	uint8_t         *buf;           /* DMA-accessible ring storage */
	uint32_t         capacity_frames;
	uint32_t         frame_bytes;   /* 4 (S16_LE) or 8 (S24_LE) */
	mtk_pcm_format_t fmt;
	uint64_t         written_frames;/* monotonic producer frame count */
	uint64_t         read_frames;   /* monotonic consumer frame count */
	uint64_t         dropped_frames;/* frames dropped on ring full */
	uint64_t         underrun_frames;/* silence frames injected on underrun */
	uint64_t         limited_samples;/* samples clamped by safety limiter */
	uint64_t         irq_periods;   /* period counter incremented by AFE IRQ1 */
	int32_t          peak_limit;    /* >0: mandatory peak limiter ceiling */
	bool             muted;
} mtk_pcm_ring_t;

static inline int32_t
mtk_audio_clamp_sample(int32_t sample, int32_t limit, uint64_t *limited_counter)
{
	if (limit <= 0) {
		return sample;
	}
	if (sample > limit) {
		if (limited_counter != NULL) {
			(*limited_counter)++;
		}
		return limit;
	}
	if (sample < -limit) {
		if (limited_counter != NULL) {
			(*limited_counter)++;
		}
		return -limit;
	}
	return sample;
}

static inline bool
mtk_pcm_ring_init(mtk_pcm_ring_t *r, uint8_t *buf, uint32_t capacity_frames,
		  mtk_pcm_format_t fmt, int32_t peak_limit)
{
	uint32_t frame_bytes;
	if (r == NULL || buf == NULL || capacity_frames < 64u) {
		return false;
	}
	frame_bytes = (fmt == MTK_PCM_FMT_S24_LE) ? MTK_HAKIOS_AUDIO_FRAME_S24
						  : MTK_HAKIOS_AUDIO_FRAME_S16;
	memset(r, 0, sizeof(*r));
	r->buf = buf;
	r->capacity_frames = capacity_frames;
	r->frame_bytes = frame_bytes;
	r->fmt = fmt;
	r->peak_limit = (peak_limit > 0)
			    ? peak_limit
			    : ((fmt == MTK_PCM_FMT_S24_LE) ? MTK_SAFE_PEAK_LIMIT_S24
							   : MTK_SAFE_SPK_PEAK_LIMIT_S16);
	memset(buf, 0, (size_t)capacity_frames * (size_t)frame_bytes);
	return true;
}

static inline uint32_t
mtk_pcm_ring_avail_frames(const mtk_pcm_ring_t *r)
{
	uint64_t w, rd;
	if (r == NULL) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_ACQUIRE);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
	if (w <= rd) {
		return 0u;
	}
	return (uint32_t)(w - rd);
}

static inline uint32_t
mtk_pcm_ring_free_frames(const mtk_pcm_ring_t *r)
{
	uint32_t used;
	if (r == NULL) {
		return 0u;
	}
	used = mtk_pcm_ring_avail_frames(r);
	return (used >= r->capacity_frames) ? 0u : (r->capacity_frames - used);
}

/*
 * Write stereo S16_LE frames (exact /dev/hakios-audio format) into the lock-free
 * playback ring. Automatically up-converts S16_LE -> S24_LE (left-aligned << 8
 * into 24-bit signed value) when the ring is configured for 24-bit Hi-Fi DMA,
 * applies mandatory peak limiting so SmartPA/DAC never clips, and never blocks.
 * Returns number of frames accepted (compatible with hakios_audio_sink_t).
 */
static inline uint32_t
mtk_pcm_ring_write_s16(mtk_pcm_ring_t *r, const int16_t *frames, uint32_t count)
{
	uint64_t w, rd;
	uint32_t avail, free_cnt, to_write, i;

	if (r == NULL || frames == NULL || count == 0u || r->capacity_frames == 0u) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_RELAXED);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
	avail = (w >= rd) ? (uint32_t)(w - rd) : 0u;
	free_cnt = (avail >= r->capacity_frames) ? 0u : (r->capacity_frames - avail);
	to_write = (count <= free_cnt) ? count : free_cnt;

	if (count > to_write) {
		r->dropped_frames += (uint64_t)(count - to_write);
	}

	for (i = 0u; i < to_write; i++) {
		uint32_t idx = (uint32_t)((w + i) % (uint64_t)r->capacity_frames);
		int32_t l = r->muted ? 0 : (int32_t)frames[i * 2u];
		int32_t ri = r->muted ? 0 : (int32_t)frames[i * 2u + 1u];

		if (r->fmt == MTK_PCM_FMT_S16_LE) {
			int16_t *dst = (int16_t *)(void *)(r->buf + (size_t)idx * 4u);
			dst[0] = (int16_t)mtk_audio_clamp_sample(l, r->peak_limit, &r->limited_samples);
			dst[1] = (int16_t)mtk_audio_clamp_sample(ri, r->peak_limit, &r->limited_samples);
		} else {
			int32_t *dst = (int32_t *)(void *)(r->buf + (size_t)idx * 8u);
			int32_t l24 = l * 256;
			int32_t r24 = ri * 256;
			dst[0] = mtk_audio_clamp_sample(l24, r->peak_limit, &r->limited_samples);
			dst[1] = mtk_audio_clamp_sample(r24, r->peak_limit, &r->limited_samples);
		}
	}

	__atomic_store_n(&r->written_frames, w + to_write, __ATOMIC_RELEASE);
	return to_write;
}

/*
 * Consumer drain into DMA ring (or direct copy for testing): copies `count` frames
 * from the software ring into `dma_dst` (wrapping at `dma_cap_frames` starting at
 * `dma_write_frame`), injecting exact zero-silence on underrun so the hardware
 * never replays stale audio.
 */
static inline uint32_t
mtk_pcm_ring_drain_to_dma(mtk_pcm_ring_t *r, uint8_t *dma_dst, uint32_t dma_cap_frames,
			  uint32_t dma_write_frame, uint32_t count)
{
	uint64_t w, rd;
	uint32_t avail, take, sil, done = 0u;

	if (r == NULL || dma_dst == NULL || dma_cap_frames == 0u || count == 0u) {
		return 0u;
	}
	w = __atomic_load_n(&r->written_frames, __ATOMIC_ACQUIRE);
	rd = __atomic_load_n(&r->read_frames, __ATOMIC_RELAXED);
	avail = (w >= rd) ? (uint32_t)(w - rd) : 0u;
	take = (avail >= count) ? count : avail;
	sil = count - take;

	while (done < take) {
		uint32_t src_idx = (uint32_t)((rd + done) % (uint64_t)r->capacity_frames);
		uint32_t dst_idx = (dma_write_frame + done) % dma_cap_frames;
		uint32_t chunk = take - done;
		uint32_t src_contig = r->capacity_frames - src_idx;
		uint32_t dst_contig = dma_cap_frames - dst_idx;

		if (chunk > src_contig) {
			chunk = src_contig;
		}
		if (chunk > dst_contig) {
			chunk = dst_contig;
		}
		memcpy(dma_dst + (size_t)dst_idx * r->frame_bytes,
		       r->buf + (size_t)src_idx * r->frame_bytes,
		       (size_t)chunk * r->frame_bytes);
		done += chunk;
	}

	__atomic_store_n(&r->read_frames, rd + take, __ATOMIC_RELEASE);

	/* Fill remaining requested frames with silence on underrun */
	while (done < count) {
		uint32_t dst_idx = (dma_write_frame + done) % dma_cap_frames;
		uint32_t chunk = count - done;
		uint32_t dst_contig = dma_cap_frames - dst_idx;
		if (chunk > dst_contig) {
			chunk = dst_contig;
		}
		memset(dma_dst + (size_t)dst_idx * r->frame_bytes, 0,
		       (size_t)chunk * r->frame_bytes);
		done += chunk;
	}
	r->underrun_frames += sil;
	return take;
}

/* =========================================================================
 * 4. Lock-Free /dev/hakios-mic Capture Ring (VUL DMA -> 48 kHz S16_LE Mono)
 *    Exact priming/skip/dry semantics matching bsd/dev/hakios.mic.c:1463-1522.
 * ========================================================================= */

typedef struct mtk_mic_ring {
	int16_t  *samples;              /* 16-bit mono ring (power-of-two preferred) */
	uint32_t  capacity_frames;
	uint32_t  keep_frames;          /* priming watermark (default 1920 = 40 ms) */
	uint32_t  most_frames;          /* max lag before skip (default 4800 = 100 ms) */
	uint64_t  written_frames;
	uint64_t  read_frames;
	uint64_t  skipped_frames;
	uint64_t  dry_reads;
	uint64_t  irq_periods;
	bool      primed;
} mtk_mic_ring_t;

static inline bool
mtk_mic_ring_init(mtk_mic_ring_t *m, int16_t *samples, uint32_t capacity_frames)
{
	if (m == NULL || samples == NULL || capacity_frames < MTK_MIC_RING_MOST_FRAMES) {
		return false;
	}
	memset(m, 0, sizeof(*m));
	m->samples = samples;
	m->capacity_frames = capacity_frames;
	m->keep_frames = MTK_MIC_RING_KEEP_FRAMES;
	m->most_frames = MTK_MIC_RING_MOST_FRAMES;
	memset(samples, 0, (size_t)capacity_frames * sizeof(int16_t));
	return true;
}

static inline void
mtk_mic_ring_push_mono(mtk_mic_ring_t *m, const int16_t *src, uint32_t count)
{
	uint64_t w;
	uint32_t i;
	if (m == NULL || src == NULL || count == 0u || m->capacity_frames == 0u) {
		return;
	}
	w = __atomic_load_n(&m->written_frames, __ATOMIC_RELAXED);
	for (i = 0u; i < count; i++) {
		m->samples[(w + i) % (uint64_t)m->capacity_frames] = src[i];
	}
	__atomic_store_n(&m->written_frames, w + count, __ATOMIC_RELEASE);
}

/* Push stereo VUL DMA frames, extracting channel 0 (main mic) into mono ring */
static inline void
mtk_mic_ring_push_stereo_ch0(mtk_mic_ring_t *m, const int16_t *stereo_src, uint32_t frames)
{
	uint64_t w;
	uint32_t i;
	if (m == NULL || stereo_src == NULL || frames == 0u || m->capacity_frames == 0u) {
		return;
	}
	w = __atomic_load_n(&m->written_frames, __ATOMIC_RELAXED);
	for (i = 0u; i < frames; i++) {
		m->samples[(w + i) % (uint64_t)m->capacity_frames] = stereo_src[i * 2u];
	}
	__atomic_store_n(&m->written_frames, w + frames, __ATOMIC_RELEASE);
}

/* Non-blocking /dev/hakios-mic read semantics matching hakios.mic.c:1495-1522 */
static inline uint32_t
mtk_mic_ring_read_nonblock(mtk_mic_ring_t *m, int16_t *dst, uint32_t want_frames)
{
	uint64_t w, avail;
	uint32_t done = 0u;

	if (m == NULL || dst == NULL || want_frames == 0u || m->capacity_frames == 0u) {
		return 0u;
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
		uint32_t at = (uint32_t)(m->read_frames % (uint64_t)m->capacity_frames);
		uint32_t rem_want = want_frames - done;
		uint32_t n = (avail < (uint64_t)rem_want) ? (uint32_t)avail : rem_want;
		uint32_t contig = m->capacity_frames - at;
		if (n > contig) {
			n = contig;
		}
		memcpy(dst + done, m->samples + at, (size_t)n * sizeof(int16_t));
		m->read_frames += n;
		done += n;
		avail -= n;
	}
	return done;
}

/* =========================================================================
 * 5. MTK_AFE Controller State Machine (MMIO + DL1/UL1 DMA + IRQ1/IRQ2)
 * ========================================================================= */

typedef struct mtk_afe_io_ops {
	uint32_t (*read32)(void *ctx, uint32_t offset);
	void     (*write32)(void *ctx, uint32_t offset, uint32_t val);
	void     (*udelay)(void *ctx, uint32_t us);
	void      *ctx;
} mtk_afe_io_ops_t;

typedef struct mtk_afe_ctrl {
	const mtk_afe_reg_table_t *regs;
	mtk_afe_io_ops_t           io;
	mtk_audio_boot_cfg_t       boot;
	mtk_afe_output_route_t     route;
	mtk_pcm_format_t           dl1_fmt;
	uint32_t                   rate_hz;
	uint64_t                   dl1_dma_phys;
	uint32_t                   dl1_dma_bytes;
	uint32_t                   dl1_period_frames;
	uint64_t                   vul_dma_phys;
	uint32_t                   vul_dma_bytes;
	uint32_t                   vul_period_frames;
	uint64_t                   dl1_irq_count;
	uint64_t                   vul_irq_count;
	uint32_t                   dl1_last_hw_off;
	uint32_t                   vul_last_hw_off;
	bool                       initialized;
	bool                       dl1_running;
	bool                       vul_running;
} mtk_afe_ctrl_t;

static inline void
mtk_afe_reg_update(const mtk_afe_ctrl_t *afe, uint32_t off, uint32_t mask, uint32_t val)
{
	uint32_t cur;
	if (afe == NULL || off == MTK_AFE_REG_UNSUPPORTED ||
	    !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return;
	}
	cur = afe->io.read32(afe->io.ctx, off);
	cur = (cur & ~mask) | (val & mask);
	afe->io.write32(afe->io.ctx, off, cur);
}

static inline bool
mtk_afe_init(mtk_afe_ctrl_t *afe, mtk_afe_soc_t soc, const mtk_afe_io_ops_t *io,
	     const mtk_audio_boot_cfg_t *boot)
{
	if (afe == NULL || io == NULL || io->read32 == NULL || io->write32 == NULL || boot == NULL) {
		return false;
	}
	memset(afe, 0, sizeof(*afe));
	afe->regs = mtk_afe_get_reg_table(soc);
	afe->io = *io;
	afe->boot = *boot;
	afe->rate_hz = MTK_HAKIOS_AUDIO_RATE;

	/* Strict boot-arg gate: zero MMIO writes when meizu_audio=0 */
	if (!mtk_audio_afe_writes_allowed(&afe->boot)) {
		return false;
	}

	/* Un-gate AFE, I2S, DAC clocks in AUDIO_TOP_CON0 (AudDrv_Clk_On) */
	mtk_afe_reg_update(afe, afe->regs->audio_top_con0,
			   MTK_AUD_TOP_CON0_CLK_ON_MASK, MTK_AUD_TOP_CON0_CLK_ON_VAL);
	/* Clear any stale MCU interrupts before arming */
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_clr, MTK_AFE_IRQ_ALL_CLR_MASK);
	afe->initialized = true;
	return true;
}

static inline bool
mtk_afe_configure_dl1(mtk_afe_ctrl_t *afe, uint64_t dma_phys, uint32_t dma_bytes,
		      uint32_t period_frames, uint32_t rate_hz,
		      mtk_pcm_format_t fmt, mtk_afe_output_route_t route)
{
	uint32_t rate_code;
	uint32_t frame_bytes = (fmt == MTK_PCM_FMT_S24_LE) ? MTK_HAKIOS_AUDIO_FRAME_S24
							   : MTK_HAKIOS_AUDIO_FRAME_S16;
	uint32_t i2s_val;

	if (afe == NULL || !afe->initialized || !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return false;
	}
	/* SmartPA route strictly requires meizu_audio=2 */
	if (route == MTK_AFE_ROUTE_SMARTPA_I2S3 && !mtk_audio_smartpa_writes_allowed(&afe->boot)) {
		return false;
	}
	/* CS43130 Hi-Fi route requires meizu_hifi_dac=1 */
	if (route == MTK_AFE_ROUTE_PRO7_CS43130 && !mtk_audio_hifi_dac_writes_allowed(&afe->boot)) {
		return false;
	}
	if (dma_phys == 0u || (dma_phys & 0xFu) != 0u ||
	    dma_bytes < (period_frames * frame_bytes) || period_frames == 0u ||
	    period_frames > MTK_AFE_IRQ_CNT_MASK) {
		return false;
	}
	rate_code = mtk_afe_sample_rate_code(rate_hz);
	if (rate_code == 0xFFFFFFFFu) {
		return false;
	}

	afe->dl1_dma_phys = dma_phys;
	afe->dl1_dma_bytes = dma_bytes;
	afe->dl1_period_frames = period_frames;
	afe->rate_hz = rate_hz;
	afe->dl1_fmt = fmt;
	afe->route = route;

	/* 1. Program DL1 physical ring BASE and END (inclusive last byte = base + size - 1) */
	afe->io.write32(afe->io.ctx, afe->regs->afe_dl1_base, (uint32_t)(dma_phys & 0xFFFFFFFFu));
	afe->io.write32(afe->io.ctx, afe->regs->afe_dl1_end,
			(uint32_t)((dma_phys + (uint64_t)dma_bytes - 1u) & 0xFFFFFFFFu));
	/* Set MSB bit 0 if DMA physical address >= 4 GB (33-bit PAE addressing) */
	mtk_afe_reg_update(afe, afe->regs->afe_memif_msb, 1u << 0,
			   ((dma_phys >> 32) & 1u) << 0);

	/* 2. Program DL1 sample rate and stereo mode in AFE_DAC_CON1 */
	mtk_afe_reg_update(afe, afe->regs->afe_dac_con1,
			   (MTK_AFE_DAC_CON1_MODE_MASK << MTK_AFE_DAC_CON1_DL1_MODE_SHIFT) |
			   MTK_AFE_DAC_CON1_DL1_MONO,
			   (rate_code << MTK_AFE_DAC_CON1_DL1_MODE_SHIFT)); /* stereo = 0 */

	/* 3. Program fetch format (16-bit vs 24-bit) & prefetch burst size */
	mtk_afe_reg_update(afe, afe->regs->afe_memif_pbuf_size, 0x3u << 0, MTK_AFE_PBUF_DL1_256B);
	if (afe->regs->afe_memif_hd_mode != MTK_AFE_REG_UNSUPPORTED) {
		/* MT6797: AFE_MEMIF_HD_MODE[1:0] */
		uint32_t hd = (fmt == MTK_PCM_FMT_S24_LE) ? 1u : 0u;
		mtk_afe_reg_update(afe, afe->regs->afe_memif_hd_mode,
				   0x3u << MTK_AFE_HD_DL1_SHIFT_6797,
				   hd << MTK_AFE_HD_DL1_SHIFT_6797);
	} else {
		/* MT6757: AFE_MEMIF_PBUF_SIZE[17:16] (0=16-bit, 3=24-bit 4B container) */
		uint32_t fetch = (fmt == MTK_PCM_FMT_S24_LE) ? 3u : 0u;
		mtk_afe_reg_update(afe, afe->regs->afe_memif_pbuf_size,
				   0x3u << MTK_AFE_PBUF_DL1_FMT_SHIFT_6757,
				   fetch << MTK_AFE_PBUF_DL1_FMT_SHIFT_6757);
	}

	/* 4. Configure crossbar (AFE_CONN*) and output DAI (I2S1 / I2S3 / ADDA) */
	i2s_val = MTK_AFE_I2S_CON_LOW_JITTER |
		  (rate_code << MTK_AFE_I2S_CON_RATE_SHIFT) |
		  MTK_AFE_I2S_CON_FMT_I2S |
		  ((fmt == MTK_PCM_FMT_S24_LE) ? MTK_AFE_I2S_CON_WLEN_32BIT
					       : MTK_AFE_I2S_CON_WLEN_16BIT);

	if (route == MTK_AFE_ROUTE_PRO7_CS43130) {
		/* DL1 I05/I06 -> O28/O29 -> I2S1_DAC_2 (bit 16 = 0) -> CS43130 */
		mtk_afe_reg_update(afe, afe->regs->afe_conn28, 1u << MTK_AFE_IN_I05_DL1_L,
				   1u << MTK_AFE_IN_I05_DL1_L);
		mtk_afe_reg_update(afe, afe->regs->afe_conn29, 1u << MTK_AFE_IN_I06_DL1_R,
				   1u << MTK_AFE_IN_I06_DL1_R);
		if (fmt == MTK_PCM_FMT_S24_LE) {
			mtk_afe_reg_update(afe, afe->regs->afe_conn_24bit,
					   (1u << MTK_AFE_OUT_O28_I2S1_DAC2_L) |
					   (1u << MTK_AFE_OUT_O29_I2S1_DAC2_R),
					   (1u << MTK_AFE_OUT_O28_I2S1_DAC2_L) |
					   (1u << MTK_AFE_OUT_O29_I2S1_DAC2_R));
		}
		mtk_afe_reg_update(afe, afe->regs->audio_top_con1, MTK_AUD_TOP_CON1_I2S1_CG, 0u);
		afe->io.write32(afe->io.ctx, afe->regs->afe_i2s_con1, i2s_val);
	} else if (route == MTK_AFE_ROUTE_SMARTPA_I2S3) {
		/* DL1 I05/I06 -> O00/O01 -> I2S3 -> TFA98xx SmartPA */
		mtk_afe_reg_update(afe, afe->regs->afe_conn0, 1u << MTK_AFE_IN_I05_DL1_L,
				   1u << MTK_AFE_IN_I05_DL1_L);
		mtk_afe_reg_update(afe, afe->regs->afe_conn1, 1u << MTK_AFE_IN_I06_DL1_R,
				   1u << MTK_AFE_IN_I06_DL1_R);
		mtk_afe_reg_update(afe, afe->regs->audio_top_con1, MTK_AUD_TOP_CON1_I2S3_CG, 0u);
		afe->io.write32(afe->io.ctx, afe->regs->afe_i2s_con3, i2s_val);
	} else if (route == MTK_AFE_ROUTE_MX6_MT6351) {
		/* DL1 I05/I06 -> O03/O04 -> ADDA DL SRC2 + I2S1_DAC -> MT6351 */
		mtk_afe_reg_update(afe, afe->regs->afe_conn3, 1u << MTK_AFE_IN_I05_DL1_L,
				   1u << MTK_AFE_IN_I05_DL1_L);
		mtk_afe_reg_update(afe, afe->regs->afe_conn4, 1u << MTK_AFE_IN_I06_DL1_R,
				   1u << MTK_AFE_IN_I06_DL1_R);
		afe->io.write32(afe->io.ctx, afe->regs->afe_adda_dl_src2_con0,
				MTK_AFE_ADDA_DL_VOICE_48K);
		afe->io.write32(afe->io.ctx, afe->regs->afe_adda_dl_src2_con1,
				MTK_AFE_ADDA_DL_GAIN_0DB);
		afe->io.write32(afe->io.ctx, afe->regs->afe_i2s_con1,
				i2s_val | MTK_AFE_I2S_CON1_SRC_O03_O04);
	} else {
		return false;
	}

	/* 5. Program IRQ1 period counter and sample-rate mode */
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_cnt1,
			period_frames & MTK_AFE_IRQ_CNT_MASK);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_con,
			   MTK_AFE_IRQ_MODE_MASK << MTK_AFE_IRQ1_MODE_SHIFT,
			   rate_code << MTK_AFE_IRQ1_MODE_SHIFT);
	return true;
}

static inline bool
mtk_afe_start_dl1(mtk_afe_ctrl_t *afe)
{
	if (afe == NULL || !afe->initialized || afe->dl1_dma_phys == 0u ||
	    !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return false;
	}
	if (afe->route == MTK_AFE_ROUTE_PRO7_CS43130) {
		mtk_afe_reg_update(afe, afe->regs->afe_i2s_con1, MTK_AFE_I2S_CON_EN,
				   MTK_AFE_I2S_CON_EN);
	} else if (afe->route == MTK_AFE_ROUTE_SMARTPA_I2S3) {
		mtk_afe_reg_update(afe, afe->regs->afe_i2s_con3, MTK_AFE_I2S_CON_EN,
				   MTK_AFE_I2S_CON_EN);
	} else if (afe->route == MTK_AFE_ROUTE_MX6_MT6351) {
		mtk_afe_reg_update(afe, afe->regs->afe_adda_dl_src2_con0,
				   MTK_AFE_ADDA_DL_SRC_ON, MTK_AFE_ADDA_DL_SRC_ON);
		mtk_afe_reg_update(afe, afe->regs->afe_adda_ul_dl_con0,
				   MTK_AFE_ADDA_UL_DL_ON, MTK_AFE_ADDA_UL_DL_ON);
		mtk_afe_reg_update(afe, afe->regs->afe_i2s_con1, MTK_AFE_I2S_CON_EN,
				   MTK_AFE_I2S_CON_EN);
	}
	/* Enable AFE global + DL1 MEMIF DMA + IRQ1 */
	mtk_afe_reg_update(afe, afe->regs->afe_dac_con0,
			   MTK_AFE_DAC_CON0_AFE_ON | MTK_AFE_DAC_CON0_DL1_ON,
			   MTK_AFE_DAC_CON0_AFE_ON | MTK_AFE_DAC_CON0_DL1_ON);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_en, MTK_AFE_IRQ1_ON, MTK_AFE_IRQ1_ON);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_con, MTK_AFE_IRQ1_ON, MTK_AFE_IRQ1_ON);
	afe->dl1_running = true;
	return true;
}

static inline void
mtk_afe_stop_dl1(mtk_afe_ctrl_t *afe)
{
	if (afe == NULL || !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return;
	}
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_con, MTK_AFE_IRQ1_ON, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_en, MTK_AFE_IRQ1_ON, 0u);
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_clr,
			MTK_AFE_IRQ1_CLR | MTK_AFE_IRQ1_MISS_CLR);
	mtk_afe_reg_update(afe, afe->regs->afe_dac_con0, MTK_AFE_DAC_CON0_DL1_ON, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_i2s_con1, MTK_AFE_I2S_CON_EN, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_i2s_con3, MTK_AFE_I2S_CON_EN, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_adda_dl_src2_con0, MTK_AFE_ADDA_DL_SRC_ON, 0u);
	afe->dl1_running = false;
	if (!afe->vul_running) {
		mtk_afe_reg_update(afe, afe->regs->afe_adda_ul_dl_con0, MTK_AFE_ADDA_UL_DL_ON, 0u);
		mtk_afe_reg_update(afe, afe->regs->afe_dac_con0, MTK_AFE_DAC_CON0_AFE_ON, 0u);
	}
}

static inline bool
mtk_afe_configure_vul(mtk_afe_ctrl_t *afe, uint64_t dma_phys, uint32_t dma_bytes,
		      uint32_t period_frames, uint32_t rate_hz, bool mono)
{
	uint32_t rate_code;
	uint32_t frame_bytes = mono ? MTK_HAKIOS_MIC_FRAME_S16 : MTK_HAKIOS_AUDIO_FRAME_S16;

	if (afe == NULL || !afe->initialized || !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return false;
	}
	if (dma_phys == 0u || (dma_phys & 0xFu) != 0u ||
	    dma_bytes < (period_frames * frame_bytes) || period_frames == 0u ||
	    period_frames > MTK_AFE_IRQ_CNT_MASK) {
		return false;
	}
	rate_code = mtk_afe_sample_rate_code(rate_hz);
	if (rate_code == 0xFFFFFFFFu) {
		return false;
	}

	afe->vul_dma_phys = dma_phys;
	afe->vul_dma_bytes = dma_bytes;
	afe->vul_period_frames = period_frames;

	/* Un-gate ADC clock in AUDIO_TOP_CON0 (bit 24 = 0) */
	mtk_afe_reg_update(afe, afe->regs->audio_top_con0, MTK_AUD_TOP_CON0_PDN_ADC, 0u);

	/* Program VUL DMA ring BASE & END (inclusive) */
	afe->io.write32(afe->io.ctx, afe->regs->afe_vul_base, (uint32_t)(dma_phys & 0xFFFFFFFFu));
	afe->io.write32(afe->io.ctx, afe->regs->afe_vul_end,
			(uint32_t)((dma_phys + (uint64_t)dma_bytes - 1u) & 0xFFFFFFFFu));

	/* Program VUL sample rate & mono/stereo in AFE_DAC_CON1 */
	mtk_afe_reg_update(afe, afe->regs->afe_dac_con1,
			   (MTK_AFE_DAC_CON1_MODE_MASK << MTK_AFE_DAC_CON1_VUL_MODE_SHIFT) |
			   MTK_AFE_DAC_CON1_VUL_MONO,
			   (rate_code << MTK_AFE_DAC_CON1_VUL_MODE_SHIFT) |
			   (mono ? MTK_AFE_DAC_CON1_VUL_MONO : 0u));

	/* Route ADDA UL (I03/I04) -> VUL (O09/O10) via AFE_CONN9/CONN10 */
	mtk_afe_reg_update(afe, afe->regs->afe_conn9, 1u << MTK_AFE_IN_I03_ADDA_UL_L,
			   1u << MTK_AFE_IN_I03_ADDA_UL_L);
	mtk_afe_reg_update(afe, afe->regs->afe_conn10, 1u << MTK_AFE_IN_I04_ADDA_UL_R,
			   1u << MTK_AFE_IN_I04_ADDA_UL_R);

	/* Select internal PMIC ADC (AFE_ADDA_TOP_CON0 = 0) and 48 kHz UL SRC */
	mtk_afe_reg_update(afe, afe->regs->afe_adda_top_con0, 0x1u, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_adda_ul_src_con0, 0x001E0000u,
			   MTK_AFE_ADDA_UL_VOICE_48K);

	/* Program IRQ2 for VUL capture period */
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_cnt2,
			period_frames & MTK_AFE_IRQ_CNT_MASK);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_con,
			   MTK_AFE_IRQ_MODE_MASK << MTK_AFE_IRQ2_MODE_SHIFT,
			   rate_code << MTK_AFE_IRQ2_MODE_SHIFT);
	return true;
}

static inline bool
mtk_afe_start_vul(mtk_afe_ctrl_t *afe)
{
	if (afe == NULL || !afe->initialized || afe->vul_dma_phys == 0u ||
	    !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return false;
	}
	mtk_afe_reg_update(afe, afe->regs->afe_adda_ul_src_con0,
			   MTK_AFE_ADDA_UL_SRC_ON, MTK_AFE_ADDA_UL_SRC_ON);
	mtk_afe_reg_update(afe, afe->regs->afe_adda_ul_dl_con0,
			   MTK_AFE_ADDA_UL_DL_ON, MTK_AFE_ADDA_UL_DL_ON);
	mtk_afe_reg_update(afe, afe->regs->afe_dac_con0,
			   MTK_AFE_DAC_CON0_AFE_ON | MTK_AFE_DAC_CON0_VUL_ON,
			   MTK_AFE_DAC_CON0_AFE_ON | MTK_AFE_DAC_CON0_VUL_ON);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_en, MTK_AFE_IRQ2_ON, MTK_AFE_IRQ2_ON);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_con, MTK_AFE_IRQ2_ON, MTK_AFE_IRQ2_ON);
	afe->vul_running = true;
	return true;
}

static inline void
mtk_afe_stop_vul(mtk_afe_ctrl_t *afe)
{
	if (afe == NULL || !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return;
	}
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_con, MTK_AFE_IRQ2_ON, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_irq_mcu_en, MTK_AFE_IRQ2_ON, 0u);
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_clr,
			MTK_AFE_IRQ2_CLR | MTK_AFE_IRQ2_MISS_CLR);
	mtk_afe_reg_update(afe, afe->regs->afe_dac_con0, MTK_AFE_DAC_CON0_VUL_ON, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_adda_ul_src_con0, MTK_AFE_ADDA_UL_SRC_ON, 0u);
	afe->vul_running = false;
	if (!afe->dl1_running) {
		mtk_afe_reg_update(afe, afe->regs->afe_adda_ul_dl_con0, MTK_AFE_ADDA_UL_DL_ON, 0u);
		mtk_afe_reg_update(afe, afe->regs->afe_dac_con0, MTK_AFE_DAC_CON0_AFE_ON, 0u);
	}
}

/* Read current DL1 DMA hardware byte offset within [0, dl1_dma_bytes) */
static inline uint32_t
mtk_afe_dl1_hw_offset(const mtk_afe_ctrl_t *afe)
{
	uint32_t cur, base;
	if (afe == NULL || afe->dl1_dma_bytes == 0u) {
		return 0u;
	}
	cur = afe->io.read32(afe->io.ctx, afe->regs->afe_dl1_cur);
	base = (uint32_t)(afe->dl1_dma_phys & 0xFFFFFFFFu);
	if (cur < base || (cur - base) >= afe->dl1_dma_bytes) {
		return 0u;
	}
	return cur - base;
}

/* Read current VUL DMA hardware byte offset within [0, vul_dma_bytes) */
static inline uint32_t
mtk_afe_vul_hw_offset(const mtk_afe_ctrl_t *afe)
{
	uint32_t cur, base;
	if (afe == NULL || afe->vul_dma_bytes == 0u) {
		return 0u;
	}
	cur = afe->io.read32(afe->io.ctx, afe->regs->afe_vul_cur);
	base = (uint32_t)(afe->vul_dma_phys & 0xFFFFFFFFu);
	if (cur < base || (cur - base) >= afe->vul_dma_bytes) {
		return 0u;
	}
	return cur - base;
}

/*
 * AFE MCU Interrupt Service Routine: reads AFE_IRQ_MCU_STATUS, clears pending
 * + miss flags via AFE_IRQ_MCU_CLR, and updates period counters & HW cursors.
 * Returns raw status bitmask handled.
 */
static inline uint32_t
mtk_afe_handle_irq(mtk_afe_ctrl_t *afe, mtk_pcm_ring_t *dl1_ring, mtk_mic_ring_t *vul_ring)
{
	uint32_t status, clr = 0u;

	if (afe == NULL || !afe->initialized || !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return 0u;
	}
	status = afe->io.read32(afe->io.ctx, afe->regs->afe_irq_mcu_status);
	if (status == 0u) {
		return 0u;
	}

	if ((status & MTK_AFE_IRQ1_STATUS) != 0u) {
		clr |= MTK_AFE_IRQ1_CLR | MTK_AFE_IRQ1_MISS_CLR;
		afe->dl1_irq_count++;
		afe->dl1_last_hw_off = mtk_afe_dl1_hw_offset(afe);
		if (dl1_ring != NULL) {
			dl1_ring->irq_periods++;
		}
	}
	if ((status & MTK_AFE_IRQ2_STATUS) != 0u) {
		clr |= MTK_AFE_IRQ2_CLR | MTK_AFE_IRQ2_MISS_CLR;
		afe->vul_irq_count++;
		afe->vul_last_hw_off = mtk_afe_vul_hw_offset(afe);
		if (vul_ring != NULL) {
			vul_ring->irq_periods++;
		}
	}
	if (clr == 0u) {
		clr = status & 0x7Fu;
	}
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_clr, clr);
	return status;
}

/* Panic-safe immediate stop without sleeping */
static inline void
mtk_afe_quiesce(mtk_afe_ctrl_t *afe)
{
	if (afe == NULL || !afe->initialized || !mtk_audio_afe_writes_allowed(&afe->boot)) {
		return;
	}
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_con, 0u);
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_en, 0u);
	afe->io.write32(afe->io.ctx, afe->regs->afe_irq_mcu_clr, MTK_AFE_IRQ_ALL_CLR_MASK);
	afe->io.write32(afe->io.ctx, afe->regs->afe_dac_con0, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_i2s_con1, MTK_AFE_I2S_CON_EN, 0u);
	mtk_afe_reg_update(afe, afe->regs->afe_i2s_con3, MTK_AFE_I2S_CON_EN, 0u);
	afe->dl1_running = false;
	afe->vul_running = false;
}

/* =========================================================================
 * 6. Cirrus Logic CS43130 Hi-Fi DAC (PRO 7 I2C2 0x30, 0 Bytes Firmware!)
 *    Verified against pro7s-stock-boot-dtb.dts & Linux sound/soc/codecs/cs43130.{h,c}
 * ========================================================================= */

#define CS43130_I2C_ADDR                0x30u
#define CS43130_RESET_GPIO_PRO7         14u     /* pro7s-stock-boot-dtb.dts:3060 */
#define CS43130_EINT_PRO7               11u     /* pro7s-stock-boot-dtb.dts:3067 */
#define CS43130_XTAL_IBIAS_PRO7         0x02u   /* 15 uA, pro7s-stock-boot-dtb.dts:3053 */
#define CS43130_PCM_VOL_PRO7_DEFAULT    0x28u   /* -20.0 dB, pro7s-stock-boot-dtb.dts:3054-3055 */

#define CS43130_CHIP_ID_EXPECTED        0x43130u
#define CS43130_REG_DEVID_AB            0x010000u
#define CS43130_REG_DEVID_CD            0x010001u
#define CS43130_REG_DEVID_E             0x010002u
#define CS43130_REG_REV_ID              0x010004u
#define CS43130_REG_SYS_CLK_CTL_1       0x010006u
#define CS43130_REG_SP_SRATE            0x01000Bu
#define CS43130_REG_SP_BITSIZE          0x01000Cu
#define CS43130_REG_PAD_INT_CFG         0x01000Du
#define CS43130_REG_PWDN_CTL            0x020000u
#define CS43130_REG_CRYSTAL_SET         0x020052u
#define CS43130_REG_PLL_SET_1           0x030001u
#define CS43130_REG_PLL_SET_2           0x030002u
#define CS43130_REG_PLL_SET_3           0x030003u
#define CS43130_REG_PLL_SET_4           0x030004u
#define CS43130_REG_PLL_SET_5           0x030005u
#define CS43130_REG_PLL_SET_6           0x030008u
#define CS43130_REG_PLL_SET_7           0x03000Au
#define CS43130_REG_PLL_SET_8           0x03001Bu
#define CS43130_REG_PLL_SET_9           0x040002u
#define CS43130_REG_ASP_CLOCK_CONF      0x040018u
#define CS43130_REG_ASP_FRAME_CONF      0x040019u
#define CS43130_REG_ASP_CH_1_LOC        0x050000u
#define CS43130_REG_ASP_CH_2_LOC        0x050001u
#define CS43130_REG_ASP_CH_1_SZ_EN      0x05000Au
#define CS43130_REG_ASP_CH_2_SZ_EN      0x05000Bu
#define CS43130_REG_HP_OUT_CTL_1        0x080000u
#define CS43130_REG_PCM_FILT_OPT        0x090000u
#define CS43130_REG_PCM_VOL_B           0x090001u   /* Right channel, 0.5 dB/step */
#define CS43130_REG_PCM_VOL_A           0x090002u   /* Left channel, 0.5 dB/step */
#define CS43130_REG_PCM_PATH_CTL_1      0x090003u   /* [1:0]=MUTE A/B, [7:3]=soft ramp */
#define CS43130_REG_PCM_PATH_CTL_2      0x090004u
#define CS43130_REG_CLASS_H_CTL         0x0B0000u
#define CS43130_REG_HP_DETECT           0x0D0000u
#define CS43130_REG_HP_STATUS           0x0D0001u
#define CS43130_REG_INT_STATUS_1        0x0F0000u
#define CS43130_REG_INT_MASK_1          0x0F0010u

/* CS43130 bitfields (verified upstream linux/sound/soc/codecs/cs43130.h) */
#define CS43130_BIT_PDN_XSP             (1u << 7)
#define CS43130_BIT_PDN_ASP             (1u << 6)
#define CS43130_BIT_PDN_DSDIF           (1u << 5)
#define CS43130_BIT_PDN_HP              (1u << 4)
#define CS43130_BIT_PDN_XTAL            (1u << 3)
#define CS43130_BIT_PDN_PLL             (1u << 2)
#define CS43130_BIT_PDN_CLKOUT          (1u << 1)
#define CS43130_PWDN_ALL_SAFE           0xFEu       /* everything powered down */

#define CS43130_MCLK_SRC_EXT            0u
#define CS43130_MCLK_SRC_PLL            1u
#define CS43130_MCLK_SRC_RCO            2u
#define CS43130_MCLK_INT_24P5M          (0u << 2)
#define CS43130_MCLK_INT_22P5M          (1u << 2)

#define CS43130_ASP_SPRATE_44K1         1u
#define CS43130_ASP_SPRATE_48K          2u
#define CS43130_SP_BIT_SIZE_16          0x02u
#define CS43130_SP_BIT_SIZE_24          0x01u
#define CS43130_CH_BIT_SIZE_16          0x01u
#define CS43130_CH_BIT_SIZE_24          0x02u
#define CS43130_CH_EN_BIT               (1u << 2)

#define CS43130_ASP_SLAVE_I2S_CLK       0x0Cu       /* slave mode (bit 4=0), normal SCLK/LRCK */
#define CS43130_ASP_I2S_FRAME_CONF      0x0Au       /* 50/50 I2S, 1-SCLK delay (stock default 0x0A) */

#define CS43130_HP_OUT_IN_EN            (1u << 3)   /* 0x08 in HP_OUT_CTL_1 */
#define CS43130_HP_OUT_FS_DEFAULT       0x30u       /* stock default Output Full Scale */
#define CS43130_PCM_PATH_CTL1_SOFT_RAMP 0xA8u       /* stock default: soft-ramp + ZC enabled */
#define CS43130_PCM_MUTE_AB             0x03u
#define CS43130_VOL_FULL_MUTE           0xFFu       /* -127.5 dB */
#define CS43130_VOL_SAFE_MIN_ATTEN      0x10u       /* -8.0 dB floor (16 * 0.5 dB) */

#define CS43130_HP_DETECT_EN            (0x02u << 6)
#define CS43130_HP_STATUS_PLUG_MASK     0x01u
#define CS43130_INT1_HP_PLUG            (1u << 6)
#define CS43130_INT1_HP_UNPLUG          (1u << 5)
#define CS43130_INT1_XTAL_RDY           (1u << 4)
#define CS43130_INT1_PLL_RDY            (1u << 2)

typedef struct mtk_cs43130_io_ops {
	int  (*read_reg)(void *ctx, uint32_t reg24, uint8_t *val);
	int  (*write_reg)(void *ctx, uint32_t reg24, uint8_t val);
	void (*udelay)(void *ctx, uint32_t us);
	void (*set_reset_gpio)(void *ctx, bool active_high_release);
	void  *ctx;
} mtk_cs43130_io_ops_t;

typedef struct mtk_cs43130_ctrl {
	mtk_cs43130_io_ops_t io;
	mtk_audio_boot_cfg_t boot;
	uint32_t             dev_id;
	uint8_t              rev_id;
	uint32_t             mclk_in_hz;
	uint32_t             mclk_int_hz;
	uint8_t              cur_vol_atten; /* current 0.5 dB step attenuation (0xFF=mute) */
	uint8_t              min_vol_atten; /* safety ceiling (lower byte = louder) */
	uint32_t             ramp_steps_executed;
	bool                 pll_bypass;
	bool                 hp_inserted;
	bool                 hp_enabled;
	bool                 muted;
	bool                 initialized;
} mtk_cs43130_ctrl_t;

static inline uint8_t
mtk_cs43130_below_to_atten(const mtk_audio_boot_cfg_t *boot, uint32_t below_eighths)
{
	uint32_t safe_below = mtk_audio_clamp_hp_below(boot, below_eighths);
	uint32_t steps = safe_below / 4u; /* 4 eighths = 0.5 dB per CS43130 step */
	if (steps < CS43130_VOL_SAFE_MIN_ATTEN) {
		steps = CS43130_VOL_SAFE_MIN_ATTEN;
	}
	if (steps > CS43130_VOL_FULL_MUTE) {
		steps = CS43130_VOL_FULL_MUTE;
	}
	return (uint8_t)steps;
}

static inline int
mtk_cs43130_read_devid(mtk_cs43130_ctrl_t *dac, uint32_t *out_devid, uint8_t *out_rev)
{
	uint8_t ab = 0u, cd = 0u, e = 0u, rev = 0u;
	int rc;

	if (dac == NULL || dac->io.read_reg == NULL) {
		return -1;
	}
	rc = dac->io.read_reg(dac->io.ctx, CS43130_REG_DEVID_AB, &ab);
	if (rc != 0) {
		return rc;
	}
	rc = dac->io.read_reg(dac->io.ctx, CS43130_REG_DEVID_CD, &cd);
	if (rc != 0) {
		return rc;
	}
	rc = dac->io.read_reg(dac->io.ctx, CS43130_REG_DEVID_E, &e);
	if (rc != 0) {
		return rc;
	}
	(void)dac->io.read_reg(dac->io.ctx, CS43130_REG_REV_ID, &rev);

	/* Upstream cirrus_read_device_id() 20-bit packing: AB[7:0]<<12 | CD[7:0]<<4 | E[7:4] */
	dac->dev_id = (((uint32_t)ab << 12) | ((uint32_t)cd << 4) | ((uint32_t)e >> 4)) & 0xFFFFFu;
	dac->rev_id = rev;
	if (out_devid != NULL) {
		*out_devid = dac->dev_id;
	}
	if (out_rev != NULL) {
		*out_rev = rev;
	}
	return (dac->dev_id == CS43130_CHIP_ID_EXPECTED) ? 0 : -2;
}

/*
 * Program CS43130 PLL / MCLK tree (upstream linux/sound/soc/codecs/cs43130.c:210-285).
 * Supports:
 *   - 26.000 MHz MTK XTAL -> 24.576 MHz internal MCLK (48 kHz family) via PLL
 *   - 26.000 MHz MTK XTAL -> 22.5792 MHz internal MCLK (44.1 kHz family) via PLL
 *   - 24.576 MHz / 22.5792 MHz direct external MCLK -> PLL bypass
 */
static inline int
mtk_cs43130_configure_pll(mtk_cs43130_ctrl_t *dac, uint32_t mclk_in_hz, uint32_t mclk_int_hz)
{
	uint8_t prediv = 0u, div_int = 0u, pll_mode = 0u, divout = 0u, cal_ratio = 0u;
	uint32_t div_frac = 0u;
	uint8_t sysclk1;
	int rc;

	if (dac == NULL || !mtk_audio_hifi_dac_writes_allowed(&dac->boot)) {
		return -1;
	}
	if (mclk_int_hz != 24576000u && mclk_int_hz != 22579200u) {
		return -2;
	}
	dac->mclk_in_hz = mclk_in_hz;
	dac->mclk_int_hz = mclk_int_hz;

	/* Configure XTAL IBIAS per PRO 7 stock DTB (cirrus,xtal-ibias = 2 -> 15 uA) */
	rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_CRYSTAL_SET, CS43130_XTAL_IBIAS_PRO7);
	if (rc != 0) {
		return rc;
	}

	if (mclk_in_hz == mclk_int_hz) {
		/* Direct external MCLK: bypass PLL */
		dac->pll_bypass = true;
		rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_1, 0x00u);
		if (rc != 0) {
			return rc;
		}
		sysclk1 = (uint8_t)(CS43130_MCLK_SRC_EXT |
				    ((mclk_int_hz == 22579200u) ? CS43130_MCLK_INT_22P5M
								: CS43130_MCLK_INT_24P5M));
		return dac->io.write_reg(dac->io.ctx, CS43130_REG_SYS_CLK_CTL_1, sysclk1);
	}

	/* Verified upstream pll_ratio_table entries for 26 MHz XTAL */
	if (mclk_in_hz == 26000000u && mclk_int_hz == 24576000u) {
		prediv = 0x03u;
		div_int = 0x3Cu;
		div_frac = 0x7EA940u;
		pll_mode = 0x01u;
		divout = 0x08u;
		cal_ratio = 121u;
	} else if (mclk_in_hz == 26000000u && mclk_int_hz == 22579200u) {
		prediv = 0x03u;
		div_int = 0x45u;
		div_frac = 0x797680u;
		pll_mode = 0x01u;
		divout = 0x0Au;
		cal_ratio = 111u;
	} else {
		return -3;
	}

	dac->pll_bypass = false;
	if ((rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_2, (uint8_t)(div_frac & 0xFFu))) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_3, (uint8_t)((div_frac >> 8) & 0xFFu))) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_4, (uint8_t)((div_frac >> 16) & 0xFFu))) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_5, div_int)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_6, divout)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_7, cal_ratio)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_8, (uint8_t)(pll_mode << 1))) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_9, prediv)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PLL_SET_1, 0x01u)) != 0) {
		return rc;
	}

	sysclk1 = (uint8_t)(CS43130_MCLK_SRC_PLL |
			    ((mclk_int_hz == 22579200u) ? CS43130_MCLK_INT_22P5M
							: CS43130_MCLK_INT_24P5M));
	return dac->io.write_reg(dac->io.ctx, CS43130_REG_SYS_CLK_CTL_1, sysclk1);
}

/* Configure CS43130 ASP for 48 kHz I2S slave (16-bit or 24-bit stereo) */
static inline int
mtk_cs43130_configure_asp_48k(mtk_cs43130_ctrl_t *dac, mtk_pcm_format_t fmt)
{
	uint8_t sp_bits = (fmt == MTK_PCM_FMT_S24_LE) ? CS43130_SP_BIT_SIZE_24 : CS43130_SP_BIT_SIZE_16;
	uint8_t ch_bits = (fmt == MTK_PCM_FMT_S24_LE) ? CS43130_CH_BIT_SIZE_24 : CS43130_CH_BIT_SIZE_16;
	int rc;

	if (dac == NULL || !mtk_audio_hifi_dac_writes_allowed(&dac->boot)) {
		return -1;
	}
	if ((rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_SP_SRATE, CS43130_ASP_SPRATE_48K)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_SP_BITSIZE, sp_bits)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_ASP_CLOCK_CONF, CS43130_ASP_SLAVE_I2S_CLK)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_ASP_FRAME_CONF, CS43130_ASP_I2S_FRAME_CONF)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_ASP_CH_1_LOC, 0x00u)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_ASP_CH_2_LOC, 0x00u)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_ASP_CH_1_SZ_EN, (uint8_t)(ch_bits | CS43130_CH_EN_BIT))) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_ASP_CH_2_SZ_EN, (uint8_t)(ch_bits | CS43130_CH_EN_BIT))) != 0) {
		return rc;
	}
	return 0;
}

/*
 * Pop-free soft volume ramp + mute/unmute sequencer:
 *   - Enforces safe attenuation floor (never louder than min_vol_atten).
 *   - Steps in 2 dB (4-register-step) increments with short settle delay so
 *     transitions never produce an audible DC pop.
 */
static inline int
mtk_cs43130_set_volume_ramp(mtk_cs43130_ctrl_t *dac, uint32_t below_eighths, bool mute)
{
	uint8_t target;
	int rc;

	if (dac == NULL || !mtk_audio_hifi_dac_writes_allowed(&dac->boot)) {
		return -1;
	}

	target = mute ? CS43130_VOL_FULL_MUTE : mtk_cs43130_below_to_atten(&dac->boot, below_eighths);
	if (!mute && target < dac->min_vol_atten) {
		target = dac->min_vol_atten;
	}

	/* Ensure soft-ramp bits are enabled in PCM_PATH_CTL_1 */
	if (mute) {
		/* Ramp down smoothly to full mute before asserting digital mute bits */
		while (dac->cur_vol_atten < CS43130_VOL_FULL_MUTE) {
			uint32_t diff = (uint32_t)CS43130_VOL_FULL_MUTE - (uint32_t)dac->cur_vol_atten;
			uint8_t next = (uint8_t)((diff > 8u)
						     ? ((uint32_t)dac->cur_vol_atten + 8u)
						     : CS43130_VOL_FULL_MUTE);
			if ((rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_A, next)) != 0 ||
			    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_B, next)) != 0) {
				return rc;
			}
			dac->cur_vol_atten = next;
			dac->ramp_steps_executed++;
			if (dac->io.udelay != NULL) {
				dac->io.udelay(dac->io.ctx, 500u);
			}
		}
		rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_PATH_CTL_1,
				       (uint8_t)(CS43130_PCM_PATH_CTL1_SOFT_RAMP | CS43130_PCM_MUTE_AB));
		if (rc != 0) {
			return rc;
		}
		dac->muted = true;
		return 0;
	}

	/* Unmute: release PCM mute first while still at high attenuation, then ramp to target */
	if (dac->muted) {
		rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_PATH_CTL_1,
				       CS43130_PCM_PATH_CTL1_SOFT_RAMP);
		if (rc != 0) {
			return rc;
		}
		dac->muted = false;
	}

	while (dac->cur_vol_atten != target) {
		uint8_t next;
		if (dac->cur_vol_atten > target) {
			uint32_t diff = (uint32_t)dac->cur_vol_atten - (uint32_t)target;
			next = (uint8_t)((diff > 4u)
					     ? ((uint32_t)dac->cur_vol_atten - 4u)
					     : (uint32_t)target);
		} else {
			uint32_t diff = (uint32_t)target - (uint32_t)dac->cur_vol_atten;
			next = (uint8_t)((diff > 4u)
					     ? ((uint32_t)dac->cur_vol_atten + 4u)
					     : (uint32_t)target);
		}
		if ((rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_A, next)) != 0 ||
		    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_B, next)) != 0) {
			return rc;
		}
		dac->cur_vol_atten = next;
		dac->ramp_steps_executed++;
		if (dac->io.udelay != NULL) {
			dac->io.udelay(dac->io.ctx, 500u);
		}
	}
	return 0;
}

static inline int
mtk_cs43130_detect_hp(mtk_cs43130_ctrl_t *dac, bool *inserted_out)
{
	uint8_t hp_stat = 0u, int_stat = 0u;
	int rc;

	if (dac == NULL || dac->io.read_reg == NULL) {
		return -1;
	}
	rc = dac->io.read_reg(dac->io.ctx, CS43130_REG_HP_STATUS, &hp_stat);
	if (rc != 0) {
		return rc;
	}
	(void)dac->io.read_reg(dac->io.ctx, CS43130_REG_INT_STATUS_1, &int_stat);
	if ((int_stat & CS43130_INT1_HP_PLUG) != 0u) {
		dac->hp_inserted = true;
	} else if ((int_stat & CS43130_INT1_HP_UNPLUG) != 0u) {
		dac->hp_inserted = false;
	} else {
		dac->hp_inserted = ((hp_stat & CS43130_HP_STATUS_PLUG_MASK) != 0u);
	}
	if (inserted_out != NULL) {
		*inserted_out = dac->hp_inserted;
	}
	return 0;
}

/* Complete zero-firmware CS43130 bring-up sequence: reset -> ID verify -> mute -> PLL -> ASP -> HP detect -> HP_OUT -> soft unmute */
static inline int
mtk_cs43130_init(mtk_cs43130_ctrl_t *dac, const mtk_cs43130_io_ops_t *io,
		 const mtk_audio_boot_cfg_t *boot, uint32_t mclk_in_hz,
		 mtk_pcm_format_t fmt)
{
	uint8_t pwdn;
	int rc;

	if (dac == NULL || io == NULL || io->read_reg == NULL || io->write_reg == NULL || boot == NULL) {
		return -1;
	}
	memset(dac, 0, sizeof(*dac));
	dac->io = *io;
	dac->boot = *boot;
	dac->cur_vol_atten = CS43130_VOL_FULL_MUTE;
	dac->min_vol_atten = mtk_cs43130_below_to_atten(boot, 0u);
	dac->muted = true;

	/* Strict boot-arg gate: zero I2C writes unless meizu_audio >= 1 && meizu_hifi_dac == 1 */
	if (!mtk_audio_hifi_dac_writes_allowed(&dac->boot)) {
		return -10;
	}

	if (dac->io.set_reset_gpio != NULL) {
		dac->io.set_reset_gpio(dac->io.ctx, false);
		if (dac->io.udelay != NULL) {
			dac->io.udelay(dac->io.ctx, 2000u);
		}
		dac->io.set_reset_gpio(dac->io.ctx, true);
		if (dac->io.udelay != NULL) {
			dac->io.udelay(dac->io.ctx, 2000u);
		}
	}

	/* 1. Verify Device ID == 0x43130 before writing any control register */
	rc = mtk_cs43130_read_devid(dac, NULL, NULL);
	if (rc != 0) {
		return rc;
	}

	/* 2. Start muted at full attenuation (0xFF) with soft ramp armed */
	if ((rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_PATH_CTL_1,
				    (uint8_t)(CS43130_PCM_PATH_CTL1_SOFT_RAMP | CS43130_PCM_MUTE_AB))) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_A, CS43130_VOL_FULL_MUTE)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_B, CS43130_VOL_FULL_MUTE)) != 0) {
		return rc;
	}

	/* 3. Configure PLL / MCLK for 48 kHz family (24.576 MHz internal MCLK) */
	rc = mtk_cs43130_configure_pll(dac, mclk_in_hz, 24576000u);
	if (rc != 0) {
		return rc;
	}

	/* 4. Configure ASP for 48 kHz I2S slave */
	rc = mtk_cs43130_configure_asp_48k(dac, fmt);
	if (rc != 0) {
		return rc;
	}

	/* 5. Enable HP jack detection and unmask HP plug/unplug interrupts */
	if ((rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_HP_DETECT, CS43130_HP_DETECT_EN)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_INT_MASK_1,
				    (uint8_t)~(CS43130_INT1_HP_PLUG | CS43130_INT1_HP_UNPLUG))) != 0) {
		return rc;
	}
	(void)mtk_cs43130_detect_hp(dac, NULL);

	/* 6. Power up XTAL + (PLL if active) + ASP + HP amp; keep XSP/DSD/CLKOUT powered down */
	pwdn = (uint8_t)(CS43130_BIT_PDN_XSP | CS43130_BIT_PDN_DSDIF | CS43130_BIT_PDN_CLKOUT |
			 (dac->pll_bypass ? CS43130_BIT_PDN_PLL : 0u));
	if ((rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_PWDN_CTL, pwdn)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_CLASS_H_CTL, 0x1Eu)) != 0 ||
	    (rc = dac->io.write_reg(dac->io.ctx, CS43130_REG_HP_OUT_CTL_1,
				    (uint8_t)(CS43130_HP_OUT_FS_DEFAULT | CS43130_HP_OUT_IN_EN))) != 0) {
		return rc;
	}
	dac->hp_enabled = true;
	dac->initialized = true;

	/* 7. Pop-free ramp from full mute (-127.5 dB) to stock PRO 7 safe default (-20.0 dB = 0x28) */
	return mtk_cs43130_set_volume_ramp(dac, (uint32_t)CS43130_PCM_VOL_PRO7_DEFAULT * 4u, false);
}

static inline void
mtk_cs43130_quiesce(mtk_cs43130_ctrl_t *dac)
{
	if (dac == NULL || !mtk_audio_hifi_dac_writes_allowed(&dac->boot) || dac->io.write_reg == NULL) {
		return;
	}
	(void)dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_PATH_CTL_1,
				(uint8_t)(CS43130_PCM_PATH_CTL1_SOFT_RAMP | CS43130_PCM_MUTE_AB));
	(void)dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_A, CS43130_VOL_FULL_MUTE);
	(void)dac->io.write_reg(dac->io.ctx, CS43130_REG_PCM_VOL_B, CS43130_VOL_FULL_MUTE);
	(void)dac->io.write_reg(dac->io.ctx, CS43130_REG_HP_OUT_CTL_1, CS43130_HP_OUT_FS_DEFAULT);
	(void)dac->io.write_reg(dac->io.ctx, CS43130_REG_PWDN_CTL, CS43130_PWDN_ALL_SAFE);
	dac->cur_vol_atten = CS43130_VOL_FULL_MUTE;
	dac->hp_enabled = false;
	dac->muted = true;
}

/* =========================================================================
 * 7. NXP TFA98xx SmartPA (PRO 7 & MX6 I2C2 0x34) & MT6351 PMIC Codec (MX6)
 *    Safe power-up / clamped gain / panic-quiesce tables.
 * ========================================================================= */

#define TFA98XX_I2C_ADDR                0x34u
#define TFA98XX_PRO7_RESET_GPIO         51u     /* pro7s-stock-boot-dtb.dts:3041 */
#define TFA98XX_MX6_RESET_GPIO          255u    /* mx6-stock-boot-dtb.dts:3292 */

/* Verified against pro7s-kernel-lts44/sound/soc/codecs/tfa98xx_pro7s/tfa98xx.h:26-49 */
#define TFA98XX_REG_SYS_CTRL            0x00u
#define TFA98XX_REG_SYS_STATUS          0x01u
#define TFA98XX_REG_I2S_CTRL            0x09u
#define TFA98XX_REG_CLK_CTRL            0x0Au
#define TFA98XX_REG_PGA_GAIN            0x22u
#define TFA98XX_REG_VERSION             0x25u

#define TFA98XX_SYS_CTRL_PWDN           (1u << 0)
#define TFA98XX_SYS_CTRL_MUTE           (1u << 1)
#define TFA98XX_SYS_CTRL_I2CRST         (1u << 2)
#define TFA98XX_SAFE_PGA_MAX_GAIN_CODE  0x04u   /* conservative low-gain ceiling in no-DSP bypass mode */

typedef struct mtk_reg16_io_ops {
	int  (*read16)(void *ctx, uint32_t reg, uint16_t *val);
	int  (*write16)(void *ctx, uint32_t reg, uint16_t val);
	void (*udelay)(void *ctx, uint32_t us);
	void  *ctx;
} mtk_reg16_io_ops_t;

typedef struct mtk_tfa98xx_ctrl {
	mtk_reg16_io_ops_t   io;
	mtk_audio_boot_cfg_t boot;
	uint16_t             version;
	uint16_t             cur_pga_code;
	bool                 powered;
	bool                 muted;
} mtk_tfa98xx_ctrl_t;

static inline uint16_t
mtk_tfa98xx_below_to_pga(const mtk_audio_boot_cfg_t *boot, uint32_t below_eighths)
{
	uint32_t safe_below = mtk_audio_clamp_spk_below(boot, below_eighths);
	/* Higher below_eighths = quieter; map 18 dB (144) -> code 4, 42+ dB -> code 0 */
	uint32_t extra_db = (safe_below - MTK_SAFE_SPK_MIN_BELOW_EIGHTHS) / 8u;
	uint32_t drop = extra_db / 6u;
	if (drop >= TFA98XX_SAFE_PGA_MAX_GAIN_CODE) {
		return 0u;
	}
	return (uint16_t)(TFA98XX_SAFE_PGA_MAX_GAIN_CODE - drop);
}

static inline int
mtk_tfa98xx_init_safe(mtk_tfa98xx_ctrl_t *amp, const mtk_reg16_io_ops_t *io,
		      const mtk_audio_boot_cfg_t *boot)
{
	uint16_t ver = 0u;
	int rc;

	if (amp == NULL || io == NULL || io->read16 == NULL || io->write16 == NULL || boot == NULL) {
		return -1;
	}
	memset(amp, 0, sizeof(*amp));
	amp->io = *io;
	amp->boot = *boot;
	amp->muted = true;

	/* Strict gate: SmartPA writes ONLY when meizu_audio == 2 */
	if (!mtk_audio_smartpa_writes_allowed(&amp->boot)) {
		return -10;
	}

	rc = amp->io.read16(amp->io.ctx, TFA98XX_REG_VERSION, &ver);
	if (rc != 0 || ver == 0x0000u || ver == 0xFFFFu) {
		return -2;
	}
	amp->version = ver;
	amp->cur_pga_code = mtk_tfa98xx_below_to_pga(&amp->boot, MTK_SAFE_SPK_MIN_BELOW_EIGHTHS);

	/* Keep muted + powered down while configuring I2S 48 kHz and safe PGA gain */
	if ((rc = amp->io.write16(amp->io.ctx, TFA98XX_REG_SYS_CTRL,
				  (uint16_t)(TFA98XX_SYS_CTRL_PWDN | TFA98XX_SYS_CTRL_MUTE))) != 0 ||
	    (rc = amp->io.write16(amp->io.ctx, TFA98XX_REG_I2S_CTRL, 0x0008u)) != 0 || /* 48 kHz I2S */
	    (rc = amp->io.write16(amp->io.ctx, TFA98XX_REG_PGA_GAIN, amp->cur_pga_code)) != 0 ||
	    (rc = amp->io.write16(amp->io.ctx, TFA98XX_REG_SYS_CTRL, TFA98XX_SYS_CTRL_MUTE)) != 0) {
		return rc;
	}
	amp->powered = true;
	return 0;
}

static inline int
mtk_tfa98xx_set_volume(mtk_tfa98xx_ctrl_t *amp, uint32_t below_eighths, bool mute)
{
	uint16_t pga;
	uint16_t ctrl;
	int rc;

	if (amp == NULL || !amp->powered || !mtk_audio_smartpa_writes_allowed(&amp->boot)) {
		return -1;
	}
	pga = mute ? 0u : mtk_tfa98xx_below_to_pga(&amp->boot, below_eighths);
	rc = amp->io.write16(amp->io.ctx, TFA98XX_REG_PGA_GAIN, pga);
	if (rc != 0) {
		return rc;
	}
	ctrl = mute ? TFA98XX_SYS_CTRL_MUTE : 0u;
	rc = amp->io.write16(amp->io.ctx, TFA98XX_REG_SYS_CTRL, ctrl);
	if (rc == 0) {
		amp->cur_pga_code = pga;
		amp->muted = mute;
	}
	return rc;
}

static inline void
mtk_tfa98xx_quiesce(mtk_tfa98xx_ctrl_t *amp)
{
	if (amp == NULL || !mtk_audio_smartpa_writes_allowed(&amp->boot) || amp->io.write16 == NULL) {
		return;
	}
	(void)amp->io.write16(amp->io.ctx, TFA98XX_REG_PGA_GAIN, 0u);
	(void)amp->io.write16(amp->io.ctx, TFA98XX_REG_SYS_CTRL,
			      (uint16_t)(TFA98XX_SYS_CTRL_PWDN | TFA98XX_SYS_CTRL_MUTE));
	amp->powered = false;
	amp->muted = true;
}

/*
 * MT6351 PMIC Integrated Audio Codec (Meizu MX6 / MT6797 via PMIC Wrap)
 * Verified against meizu_mx6_m95/.../mt_soc_audio_6797/{AudDrv_Ana.h,mt_soc_codec_63xx.c}
 */
#define MT6351_REG_ZCD_CON2             0x0804u /* AudDrv_Ana.h:272 (HP L/R gain) */
#define MT6351_REG_ZCD_CON3             0x0806u /* AudDrv_Ana.h:273 (Earpiece/Voice gain) */
#define MT6351_REG_AUDDEC_ANA_CON0      0x0CF2u /* AudDrv_Ana.h:283 */
#define MT6351_REG_AUDDEC_ANA_CON1      0x0CF4u /* AudDrv_Ana.h:284 */
#define MT6351_REG_AUDDEC_ANA_CON2      0x0CF6u /* AudDrv_Ana.h:285 */
#define MT6351_REG_AUDDEC_ANA_CON9      0x0D04u /* AudDrv_Ana.h:292 */
#define MT6351_REG_AUDDEC_ANA_CON10     0x0D06u /* AudDrv_Ana.h:293 */
#define MT6351_REG_AUDENC_ANA_CON0      0x0D08u /* AudDrv_Ana.h:295 (UL ADC L) */
#define MT6351_REG_AUDENC_ANA_CON1      0x0D0Au /* AudDrv_Ana.h:296 (UL ADC R) */
#define MT6351_REG_AUDENC_ANA_CON9      0x0D1Au /* AudDrv_Ana.h:304 (MICBIAS0/1) */
#define MT6351_REG_AFE_DL_SRC2_CON0_H   0x2002u /* AudDrv_Ana.h:69 */
#define MT6351_REG_AFE_DL_SRC2_CON0_L   0x2004u /* AudDrv_Ana.h:70 */
#define MT6351_REG_AFE_UL_SRC_CON0_H    0x200Au /* AudDrv_Ana.h:73 */
#define MT6351_REG_AFE_UL_SRC_CON0_L    0x200Cu /* AudDrv_Ana.h:74 */

/* Safe gain codes for ZCD_CON2 (HP L[4:0], R[11:7]: 0x08 = 0 dB, 0x1F = mute/-40 dB) */
#define MT6351_ZCD_HP_MUTE              0x0F9Fu /* mt_soc_codec_63xx.c:812 */
#define MT6351_ZCD_HP_SAFE_DEFAULT      0x0810u /* L=0x10 (-8 dB), R=0x10 (-8 dB) */
#define MT6351_ZCD_HS_MUTE              0x001Fu /* mt_soc_codec_63xx.c:814 */
#define MT6351_ZCD_HS_SAFE_DEFAULT      0x0012u /* Earpiece safe attenuation */

typedef struct mtk_mt6351_reg_op {
	uint32_t reg;
	uint16_t val;
} mtk_mt6351_reg_op_t;

typedef struct mtk_mt6351_codec {
	mtk_reg16_io_ops_t   io;
	mtk_audio_boot_cfg_t boot;
	bool                 hp_on;
	bool                 mic_on;
} mtk_mt6351_codec_t;

/* Verified MT6351 Headphone power-up sequence (mt_soc_codec_63xx.c:800-837) with safe gain */
static inline int
mtk_mt6351_enable_hp(mtk_mt6351_codec_t *pmic)
{
	static const mtk_mt6351_reg_op_t seq[] = {
		{ MT6351_REG_AUDDEC_ANA_CON9,  0xA155u }, /* Enable AUDGLB + LDO */
		{ MT6351_REG_AUDDEC_ANA_CON10, 0x0100u }, /* Enable NVREG */
		{ MT6351_REG_AUDDEC_ANA_CON0,  0xE080u }, /* Enable audio bias */
		{ MT6351_REG_ZCD_CON2,         MT6351_ZCD_HP_MUTE }, /* Start muted */
		{ MT6351_REG_ZCD_CON3,         MT6351_ZCD_HS_MUTE },
		{ MT6351_REG_AUDDEC_ANA_CON2,  0x0001u }, /* Enable HP depop */
		{ MT6351_REG_AUDDEC_ANA_CON1,  0x2140u }, /* Short HP to ground during ramp */
		{ MT6351_REG_AUDDEC_ANA_CON0,  0xE09Fu }, /* Enable DAC + HP drivers */
		{ MT6351_REG_AUDDEC_ANA_CON1,  0x2000u }, /* Release HP depop short */
		{ MT6351_REG_ZCD_CON2,         MT6351_ZCD_HP_SAFE_DEFAULT }
	};
	size_t i;
	int rc;

	if (pmic == NULL || pmic->io.write16 == NULL || !mtk_audio_afe_writes_allowed(&pmic->boot)) {
		return -1;
	}
	for (i = 0u; i < sizeof(seq) / sizeof(seq[0]); i++) {
		rc = pmic->io.write16(pmic->io.ctx, seq[i].reg, seq[i].val);
		if (rc != 0) {
			return rc;
		}
	}
	pmic->hp_on = true;
	return 0;
}

static inline int
mtk_mt6351_enable_mic(mtk_mt6351_codec_t *pmic)
{
	static const mtk_mt6351_reg_op_t seq[] = {
		{ MT6351_REG_AUDENC_ANA_CON9,  0x0001u }, /* Enable MICBIAS0 */
		{ MT6351_REG_AUDENC_ANA_CON0,  0x0511u }, /* Enable UL PGA + ADC L (main mic) */
		{ MT6351_REG_AFE_UL_SRC_CON0_L, 0x0001u } /* Enable PMIC UL SRC */
	};
	size_t i;
	int rc;

	if (pmic == NULL || pmic->io.write16 == NULL || !mtk_audio_afe_writes_allowed(&pmic->boot)) {
		return -1;
	}
	for (i = 0u; i < sizeof(seq) / sizeof(seq[0]); i++) {
		rc = pmic->io.write16(pmic->io.ctx, seq[i].reg, seq[i].val);
		if (rc != 0) {
			return rc;
		}
	}
	pmic->mic_on = true;
	return 0;
}

static inline void
mtk_mt6351_quiesce(mtk_mt6351_codec_t *pmic)
{
	if (pmic == NULL || pmic->io.write16 == NULL || !mtk_audio_afe_writes_allowed(&pmic->boot)) {
		return;
	}
	(void)pmic->io.write16(pmic->io.ctx, MT6351_REG_ZCD_CON2, MT6351_ZCD_HP_MUTE);
	(void)pmic->io.write16(pmic->io.ctx, MT6351_REG_ZCD_CON3, MT6351_ZCD_HS_MUTE);
	(void)pmic->io.write16(pmic->io.ctx, MT6351_REG_AUDDEC_ANA_CON0, 0xE000u);
	(void)pmic->io.write16(pmic->io.ctx, MT6351_REG_AUDENC_ANA_CON0, 0x0000u);
	(void)pmic->io.write16(pmic->io.ctx, MT6351_REG_AUDENC_ANA_CON9, 0x0000u);
	pmic->hp_on = false;
	pmic->mic_on = false;
}

#ifdef __cplusplus
}
#endif

#endif /* _MTK_MEIZU_AUDIO_LOGIC_H_ */

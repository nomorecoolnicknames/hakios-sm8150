/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * test_p7w3_07_audio_bridge.c
 *
 * Host C11 ASan/UBSan verification suite (200+ assertions) for Meizu PRO 7
 * HakiosAudio CoreAudio HAL <-> MTK_AFE + CS43130 Hi-Fi DAC + TFA98xx +
 * 3.5 mm Jack Auto-Routing Bridge (`mtk_pro7_audio_hal_bridge_logic.h`).
 *
 * Build & run with GCC + Clang under ASan/UBSan:
 *   gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 \
 *       test_p7w3_07_audio_bridge.c -o test_gcc && setarch $(uname -m) -R ./test_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 \
 *       test_p7w3_07_audio_bridge.c -o test_clang && setarch $(uname -m) -R ./test_clang
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "mtk_pro7_audio_hal_bridge_logic.h"

static uint32_t g_assertions = 0u;
static uint32_t g_failures = 0u;

#define CHECK(cond)                                                              \
	do {                                                                     \
		g_assertions++;                                                  \
		if (!(cond)) {                                                   \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__,\
				#cond);                                          \
			g_failures++;                                            \
		}                                                                \
	} while (0)

/* =========================================================================
 * Mock Hardware Registers for SCPSYS/SPM, INFRACFG_AO, and GPIO
 * ========================================================================= */

typedef struct mock_pro7_hw {
	uint32_t spm[PRO7_MMIO_PAGE_SIZE / 4u];
	uint32_t infra[PRO7_MMIO_PAGE_SIZE / 4u];
	uint32_t gpio[PRO7_MMIO_PAGE_SIZE / 4u];
	uint32_t spm_writes;
	uint32_t infra_writes;
	uint32_t gpio_writes;
	uint32_t total_writes;
	uint32_t udelay_calls;
} mock_pro7_hw_t;

static void
mock_hw_reset(mock_pro7_hw_t *hw)
{
	memset(hw, 0, sizeof(*hw));
	/* Initial realistic cold-boot MT6757 state: SYS_AUDIO off, SRAM PDN=0xF, CG1[25]=1 gated, CG2[4,23,24]=1 gated */
	hw->spm[PRO7_SPM_AUDIO_PWR_CON >> 2] = PRO7_SPM_PWR_ISO | PRO7_SPM_PWR_CLK_DIS |
					       PRO7_SPM_AUDIO_SRAM_PDN | PRO7_SPM_AUDIO_SRAM_PDN_ACK;
	hw->infra[PRO7_INFRA_SW_CG_1_STA >> 2] = 0x7A6FC876u | PRO7_INFRA_CG1_AUDIO_MASK;
	hw->infra[PRO7_INFRA_SW_CG_2_STA >> 2] = 0xFFFFFEE3u | PRO7_INFRA_CG2_AUDIO_I2C2_MASK;
	/* Simulate someone leaving GPIO11 in forbidden mode 3 (I2S1_MCK) to prove P7-10 fixes it! */
	hw->gpio[(pro7_gpio_mode_reg_off(PRO7_PIN_CS43130_IRQ)) >> 2] =
	    (PRO7_PIN_MODE_I2S1_MCK_FORBIDDEN << ((PRO7_PIN_CS43130_IRQ % 8u) * 4u));
}

static uint32_t
mock_spm_rd32(void *ctx, uint32_t off)
{
	mock_pro7_hw_t *hw = (mock_pro7_hw_t *)ctx;
	return hw->spm[off >> 2];
}

static void
mock_spm_wr32(void *ctx, uint32_t off, uint32_t val)
{
	mock_pro7_hw_t *hw = (mock_pro7_hw_t *)ctx;
	hw->spm[off >> 2] = val;
	hw->spm_writes++;
	hw->total_writes++;

	if (off == PRO7_SPM_AUDIO_PWR_CON) {
		if ((val & PRO7_SPM_PWR_ON) != 0u) {
			hw->spm[PRO7_SPM_PWR_STATUS >> 2] |= PRO7_SPM_STA_AUDIO;
		}
		if ((val & PRO7_SPM_PWR_ON_2ND) != 0u) {
			hw->spm[PRO7_SPM_PWR_STATUS_2ND >> 2] |= PRO7_SPM_STA_AUDIO;
		}
		if ((val & PRO7_SPM_AUDIO_SRAM_PDN) == 0u) {
			hw->spm[PRO7_SPM_AUDIO_PWR_CON >> 2] &= ~PRO7_SPM_AUDIO_SRAM_PDN_ACK;
		}
	}
}

static uint32_t
mock_infra_rd32(void *ctx, uint32_t off)
{
	mock_pro7_hw_t *hw = (mock_pro7_hw_t *)ctx;
	return hw->infra[off >> 2];
}

static void
mock_infra_wr32(void *ctx, uint32_t off, uint32_t val)
{
	mock_pro7_hw_t *hw = (mock_pro7_hw_t *)ctx;
	hw->infra[off >> 2] = val;
	hw->infra_writes++;
	hw->total_writes++;

	if (off == PRO7_INFRA_SW_CG_1_CLR) {
		hw->infra[PRO7_INFRA_SW_CG_1_STA >> 2] &= ~val;
	} else if (off == PRO7_INFRA_SW_CG_1_SET) {
		hw->infra[PRO7_INFRA_SW_CG_1_STA >> 2] |= val;
	} else if (off == PRO7_INFRA_SW_CG_2_CLR) {
		hw->infra[PRO7_INFRA_SW_CG_2_STA >> 2] &= ~val;
	} else if (off == PRO7_INFRA_SW_CG_2_SET) {
		hw->infra[PRO7_INFRA_SW_CG_2_STA >> 2] |= val;
	}
}

static uint32_t
mock_gpio_rd32(void *ctx, uint32_t off)
{
	mock_pro7_hw_t *hw = (mock_pro7_hw_t *)ctx;
	return hw->gpio[off >> 2];
}

static void
mock_gpio_wr32(void *ctx, uint32_t off, uint32_t val)
{
	mock_pro7_hw_t *hw = (mock_pro7_hw_t *)ctx;
	hw->gpio[off >> 2] = val;
	hw->gpio_writes++;
	hw->total_writes++;
}

static void
mock_udelay(void *ctx, uint32_t us)
{
	mock_pro7_hw_t *hw = (mock_pro7_hw_t *)ctx;
	(void)us;
	hw->udelay_calls++;
}

/* =========================================================================
 * Test 1: Strict 0-MMIO Invariant when meizu_audio=0
 * ========================================================================= */
static void
test_zero_mmio_when_disabled(void)
{
	mock_pro7_hw_t hw;
	pro7_audio_hw_ops_t ops;
	pro7_audio_boot_policy_t pol = pro7_audio_boot_policy_default();
	pro7_audio_pwr_state_t pwr;
	pro7_audio_router_t rt;
	pro7_audio_vol_ctrl_t vc;

	mock_hw_reset(&hw);
	ops.spm_rd32 = mock_spm_rd32;
	ops.spm_wr32 = mock_spm_wr32;
	ops.infra_rd32 = mock_infra_rd32;
	ops.infra_wr32 = mock_infra_wr32;
	ops.gpio_rd32 = mock_gpio_rd32;
	ops.gpio_wr32 = mock_gpio_wr32;
	ops.udelay = mock_udelay;
	ops.ctx = &hw;

	CHECK(pol.meizu_audio == 0u);
	CHECK(!pro7_audio_hw_allowed(&pol));
	CHECK(!pro7_audio_hifi_allowed(&pol));
	CHECK(!pro7_audio_speaker_allowed(&pol));

	/* Power/clock enable MUST refuse and execute 0 MMIO writes */
	CHECK(!pro7_audio_power_clocks_enable(&pol, &ops, &pwr, 100u));
	CHECK(hw.total_writes == 0u);
	CHECK(hw.spm_writes == 0u);
	CHECK(hw.infra_writes == 0u);
	CHECK(hw.gpio_writes == 0u);
	CHECK(!pwr.sys_audio_on);
	CHECK(!pwr.infra_cg1_audio_ungated);

	/* Guarded GPIO pinmux MUST refuse with 0 writes when meizu_audio=0 */
	CHECK(!pro7_audio_gpio_set_mode_safe(&pol, &ops, &pwr, PRO7_PIN_I2S1_BCK, PRO7_PIN_MODE_I2S));
	CHECK(hw.total_writes == 0u);

	/* Router MUST stay OFF and reject overrides when meizu_audio=0 */
	pro7_vol_init(&vc);
	pro7_router_init(&rt, &pol);
	CHECK(pro7_router_compute_target(&rt) == PRO7_AUDIO_ROUTE_OFF);
	CHECK(!pro7_router_set_override(&rt, PRO7_ROUTE_OVERRIDE_HEADPHONES, NULL));
	CHECK(!pro7_router_set_override(&rt, PRO7_ROUTE_OVERRIDE_SPEAKER, NULL));
	CHECK(!pro7_router_update(&rt, true, true, true, true, PRO7_HP_LOAD_LOW_Z, &vc, NULL, NULL));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_OFF);
	CHECK(!rt.mic_paused_for_call);
	CHECK(hw.total_writes == 0u);
}

/* =========================================================================
 * Test 2: P7-10 Power/Clock Sequence (SYS_AUDIO 0x10006314, INFRA_SW_CG_1[25], GPIO11)
 * ========================================================================= */
static void
test_p7_10_power_clocks_and_gpio11_guard(void)
{
	mock_pro7_hw_t hw;
	pro7_audio_hw_ops_t ops;
	pro7_audio_boot_policy_t pol = pro7_audio_boot_policy_default();
	pro7_audio_pwr_state_t pwr;

	mock_hw_reset(&hw);
	pol.meizu_audio = PRO7_AUDIO_MODE_SAFE_HP;
	pol.meizu_hifi_dac = 1u;

	ops.spm_rd32 = mock_spm_rd32;
	ops.spm_wr32 = mock_spm_wr32;
	ops.infra_rd32 = mock_infra_rd32;
	ops.infra_wr32 = mock_infra_wr32;
	ops.gpio_rd32 = mock_gpio_rd32;
	ops.gpio_wr32 = mock_gpio_wr32;
	ops.udelay = mock_udelay;
	ops.ctx = &hw;

	CHECK(pro7_audio_power_clocks_enable(&pol, &ops, &pwr, 100u));
	CHECK(pwr.sys_audio_on);
	CHECK(pwr.infra_cg1_audio_ungated);
	CHECK(pwr.infra_cg2_i2c2_ungated);
	CHECK(pwr.gpio11_verified_eint11);

	/* Verify exact SPM register results */
	CHECK(hw.spm[PRO7_SPM_POWERON_CONFIG_EN >> 2] == PRO7_SPM_PWR_ENABLE_KEY);
	CHECK((hw.spm[PRO7_SPM_PWR_STATUS >> 2] & PRO7_SPM_STA_AUDIO) != 0u);
	CHECK((hw.spm[PRO7_SPM_PWR_STATUS_2ND >> 2] & PRO7_SPM_STA_AUDIO) != 0u);
	CHECK((hw.spm[PRO7_SPM_AUDIO_PWR_CON >> 2] & (PRO7_SPM_PWR_ISO | PRO7_SPM_PWR_CLK_DIS |
						      PRO7_SPM_AUDIO_SRAM_PDN |
						      PRO7_SPM_AUDIO_SRAM_PDN_ACK)) == 0u);
	CHECK((hw.spm[PRO7_SPM_AUDIO_PWR_CON >> 2] & (PRO7_SPM_PWR_ON | PRO7_SPM_PWR_ON_2ND |
						      PRO7_SPM_PWR_RST_B)) ==
	      (PRO7_SPM_PWR_ON | PRO7_SPM_PWR_ON_2ND | PRO7_SPM_PWR_RST_B));

	/* Verify INFRA_SW_CG_1[25] & INFRA_SW_CG_2[4,23,24] are ungated (0 = ON) */
	CHECK((hw.infra[PRO7_INFRA_SW_CG_1_STA >> 2] & PRO7_INFRA_CG1_AUDIO_MASK) == 0u);
	CHECK((hw.infra[PRO7_INFRA_SW_CG_2_STA >> 2] & PRO7_INFRA_CG2_AUDIO_I2C2_MASK) == 0u);

	/* Verify GPIO11 was fixed from forbidden mode 3 (I2S1_MCK) back to mode 0 (CS43130_IRQ) */
	{
		uint32_t m11 = (hw.gpio[pro7_gpio_mode_reg_off(PRO7_PIN_CS43130_IRQ) >> 2] >>
				((PRO7_PIN_CS43130_IRQ % 8u) * 4u)) & 0x7u;
		CHECK(m11 == PRO7_PIN_MODE_GPIO);
	}

	/* Attempt to hijack GPIO11 as I2S1_MCK (mode 3) MUST be rejected! */
	uint32_t before_gpio_wr = hw.gpio_writes;
	CHECK(!pro7_audio_gpio_set_mode_safe(&pol, &ops, &pwr, PRO7_PIN_CS43130_IRQ,
					     PRO7_PIN_MODE_I2S1_MCK_FORBIDDEN));
	CHECK(pwr.gpio11_rejected_mck_attempts == 1u);
	CHECK(hw.gpio_writes == before_gpio_wr);
}

/* =========================================================================
 * Test 3: Sample Rates (44.1 / 48 / 96 kHz), 16->32 & 24->32 Format Conversion
 * ========================================================================= */
static void
test_rates_and_pcm_conversion(void)
{
	uint32_t mclk = 0u;

	CHECK(pro7_audio_rate_valid(44100u));
	CHECK(pro7_audio_rate_valid(48000u));
	CHECK(pro7_audio_rate_valid(96000u));
	CHECK(!pro7_audio_rate_valid(12345u));

	CHECK(pro7_audio_afe_rate_code(44100u) == 9u);
	CHECK(pro7_audio_afe_rate_code(48000u) == 10u);
	CHECK(pro7_audio_afe_rate_code(96000u) == 12u);

	CHECK(pro7_audio_cs43130_srate_code(44100u, &mclk) == 0x01u && mclk == 22579200u);
	CHECK(pro7_audio_cs43130_srate_code(48000u, &mclk) == 0x02u && mclk == 24576000u);
	CHECK(pro7_audio_cs43130_srate_code(96000u, &mclk) == 0x04u && mclk == 24576000u);

	/* Exact 8 ms fade frame counts */
	CHECK(pro7_audio_ramp_frames_8ms(44100u) == 353u);
	CHECK(pro7_audio_ramp_frames_8ms(48000u) == 384u);
	CHECK(pro7_audio_ramp_frames_8ms(96000u) == 768u);

	/* S16 -> packed 32-bit AFE frame (signed 24-bit in 32-bit slot, zero UB) */
	CHECK(pro7_pcm_s16_to_afe32(0) == 0);
	CHECK(pro7_pcm_s16_to_afe32(1) == 256);
	CHECK(pro7_pcm_s16_to_afe32(-1) == -256);
	CHECK(pro7_pcm_s16_to_afe32(32767) == 8388352);
	CHECK(pro7_pcm_s16_to_afe32(-32768) == -8388608);

	/* S24 -> packed 32-bit AFE frame clamping */
	CHECK(pro7_pcm_s24_to_afe32(8388607) == 8388607);
	CHECK(pro7_pcm_s24_to_afe32(-8388608) == -8388608);
	CHECK(pro7_pcm_s24_to_afe32(9000000) == 8388607);
	CHECK(pro7_pcm_s24_to_afe32(-9000000) == -8388608);

	/* S24_3LE 3-byte packed little-endian unpack */
	{
		const uint8_t pos_max[3] = { 0xFFu, 0xFFu, 0x7Fu };
		const uint8_t neg_min[3] = { 0x00u, 0x00u, 0x80u };
		const uint8_t neg_one[3] = { 0xFFu, 0xFFu, 0xFFu };
		CHECK(pro7_pcm_s24_3le_to_afe32(pos_max) == 8388607);
		CHECK(pro7_pcm_s24_3le_to_afe32(neg_min) == -8388608);
		CHECK(pro7_pcm_s24_3le_to_afe32(neg_one) == -1);
	}

	/* Round-trip AFE32 -> S16 */
	CHECK(pro7_pcm_afe32_to_s16(8388352) == 32767);
	CHECK(pro7_pcm_afe32_to_s16(-8388608) == -32768);
	CHECK(pro7_pcm_afe32_to_s16(0) == 0);
}

/* =========================================================================
 * Test 4: SPSC PCM Ring Wrap, Overflow Drop, Underrun Zero-Fill, 8 ms Anti-Pop Ramp
 * ========================================================================= */
static void
test_spsc_ring_wrap_underrun_and_ramp(void)
{
	int32_t backing[1024 * 2];
	int32_t dma_buf[512 * 2];
	int16_t src_s16[600 * 2];
	int32_t src_s24[64 * 2];
	pro7_pcm_spsc_ring_t ring;
	uint32_t i, taken;

	/* Reject non-power-of-two capacity */
	CHECK(!pro7_pcm_spsc_init(&ring, backing, 1000u, 48000u));
	CHECK(pro7_pcm_spsc_init(&ring, backing, 1024u, 48000u));
	CHECK(ring.ramp.total_frames == 384u);
	CHECK(pro7_pcm_spsc_avail(&ring) == 0u);
	CHECK(pro7_pcm_spsc_free(&ring) == 1024u);

	/* Fill DMA buffer with non-zero sentinel to prove underrun zero-fills completely */
	for (i = 0u; i < 512u * 2u; i++) {
		dma_buf[i] = 0x123456;
	}

	/* Constant DC-like amplitude (+10000 L, -10000 R) to verify exact 8 ms fade-in ramp */
	for (i = 0u; i < 600u; i++) {
		src_s16[i * 2u + 0u] = 10000;
		src_s16[i * 2u + 1u] = -10000;
	}
	CHECK(pro7_pcm_spsc_write_s16(&ring, src_s16, 600u) == 600u);
	CHECK(pro7_pcm_spsc_avail(&ring) == 600u);

	/* Drain 480 frames: first 384 frames (8 ms @ 48 kHz) must ramp monotonically 0 -> full scale! */
	taken = pro7_pcm_spsc_drain_to_afe32(&ring, dma_buf, 512u, 0u, 480u,
					     PRO7_HIFI_PEAK_LIMIT_AFE32, false);
	CHECK(taken == 480u);
	CHECK(ring.underrun_frames == 0u);
	CHECK(dma_buf[0] == 0 && dma_buf[1] == 0); /* Frame 0 starts at exact 0 (zero pop!) */
	for (i = 1u; i < 384u; i++) {
		CHECK(dma_buf[i * 2u + 0u] >= dma_buf[(i - 1u) * 2u + 0u]);
		CHECK(dma_buf[i * 2u + 1u] <= dma_buf[(i - 1u) * 2u + 1u]);
	}
	/* After 384 frames, ramp reaches steady unity (10000 * 256 = 2560000) */
	CHECK(ring.ramp.state == PRO7_RAMP_STEADY);
	CHECK(dma_buf[384u * 2u + 0u] == 10000 * 256);
	CHECK(dma_buf[384u * 2u + 1u] == -10000 * 256);
	CHECK(dma_buf[479u * 2u + 0u] == 10000 * 256);

	/* Now test wrap-around + underrun zero-fill: 120 frames remain, request 200 starting at dma_idx=480 */
	taken = pro7_pcm_spsc_drain_to_afe32(&ring, dma_buf, 512u, 480u, 200u,
					     PRO7_HIFI_PEAK_LIMIT_AFE32, false);
	CHECK(taken == 120u);
	CHECK(ring.underrun_frames == 80u);
	CHECK(pro7_pcm_spsc_avail(&ring) == 0u);
	CHECK(ring.ramp.state == PRO7_RAMP_SILENT); /* Re-armed for smooth fade-in on recovery */

	/* Check wrapped DMA frames [480..511] + [0..87] have live audio, and [88..167] are exact ZERO! */
	CHECK(dma_buf[480u * 2u + 0u] == 10000 * 256);
	CHECK(dma_buf[0u * 2u + 0u] == 10000 * 256);
	CHECK(dma_buf[87u * 2u + 0u] == 10000 * 256);
	for (i = 88u; i < 168u; i++) {
		CHECK(dma_buf[i * 2u + 0u] == 0);
		CHECK(dma_buf[i * 2u + 1u] == 0);
	}

	/* Test 8 ms fade-out ramp on stop/mute */
	CHECK(pro7_pcm_spsc_write_s16(&ring, src_s16, 600u) == 600u);
	CHECK(pro7_pcm_spsc_write_s16(&ring, src_s16, 600u) == 424u); /* Overflow drops 176 frames */
	CHECK(ring.dropped_frames == 176u);

	/* First reach steady state (400 frames) */
	CHECK(pro7_pcm_spsc_drain_to_afe32(&ring, dma_buf, 512u, 0u, 400u,
					   PRO7_HIFI_PEAK_LIMIT_AFE32, false) == 400u);
	CHECK(ring.ramp.state == PRO7_RAMP_STEADY);

	/* Now trigger stop/mute and drain 420 frames: must ramp smoothly down to exact 0 over 384 frames */
	CHECK(pro7_pcm_spsc_drain_to_afe32(&ring, dma_buf, 512u, 0u, 420u,
					   PRO7_HIFI_PEAK_LIMIT_AFE32, true) == 420u);
	CHECK(ring.ramp.state == PRO7_RAMP_SILENT);
	for (i = 1u; i < 384u; i++) {
		CHECK(dma_buf[i * 2u + 0u] <= dma_buf[(i - 1u) * 2u + 0u]);
	}
	CHECK(dma_buf[383u * 2u + 0u] == 0);
	CHECK(dma_buf[419u * 2u + 0u] == 0);

	/* Test 96 kHz Hi-Fi 24-bit write & drain */
	CHECK(pro7_pcm_spsc_init(&ring, backing, 1024u, 96000u));
	CHECK(ring.ramp.total_frames == 768u);
	for (i = 0u; i < 64u; i++) {
		src_s24[i * 2u + 0u] = 0x00654321;
		src_s24[i * 2u + 1u] = -0x00654321;
	}
	CHECK(pro7_pcm_spsc_write_s24(&ring, src_s24, 64u) == 64u);
	/* Skip ramp straight to steady to verify bit-exact 24-bit passthrough */
	ring.ramp.state = PRO7_RAMP_STEADY;
	ring.ramp.pos_frames = 768u;
	ring.stream_active = true;
	CHECK(pro7_pcm_spsc_drain_to_afe32(&ring, dma_buf, 512u, 0u, 64u,
					   PRO7_HIFI_PEAK_LIMIT_AFE32, false) == 64u);
	CHECK(dma_buf[0] == 0x00654321);
	CHECK(dma_buf[1] == -0x00654321);

	/* Verify TFA98xx speaker peak limiter clamps 24-bit full scale to +/- 0x00400000 (-6 dBFS) */
	CHECK(pro7_pcm_spsc_write_s24(&ring, src_s24, 64u) == 64u);
	CHECK(pro7_pcm_spsc_drain_to_afe32(&ring, dma_buf, 512u, 0u, 64u,
					   PRO7_TFA98XX_PEAK_LIMIT_AFE32, false) == 64u);
	CHECK(dma_buf[0] == PRO7_TFA98XX_PEAK_LIMIT_AFE32);
	CHECK(dma_buf[1] == -PRO7_TFA98XX_PEAK_LIMIT_AFE32);
	CHECK(ring.limited_samples == 128u);
}

/* =========================================================================
 * Test 5: CS43130 Logarithmic Volume Curve, Smooth Ramp, HP -6 dB Cap, TFA98xx -18 dB Clamp
 * ========================================================================= */
static void
test_cs43130_volume_and_safety_caps(void)
{
	pro7_audio_vol_ctrl_t vc;
	uint32_t v;

	/* Endpoints & exact half-dB mapping */
	CHECK(pro7_cs43130_ui_to_atten_raw(0u) == PRO7_CS43130_VOL_MUTE); /* 0xFF */
	CHECK(pro7_cs43130_ui_to_atten_raw(1u) == PRO7_CS43130_VOL_MIN_ACTIVE); /* 0xC0 (-96.0 dB) */
	CHECK(pro7_cs43130_ui_to_atten_raw(10u) == 0x60u); /* -48.0 dB */
	CHECK(pro7_cs43130_ui_to_atten_raw(75u) == 0x0Cu); /* -6.0 dB */
	CHECK(pro7_cs43130_ui_to_atten_raw(100u) == 0x00u); /* 0.0 dB */
	CHECK(pro7_cs43130_atten_to_db_tenths(0xC0u) == -960);
	CHECK(pro7_cs43130_atten_to_db_tenths(0x0Cu) == -60);
	CHECK(pro7_cs43130_atten_to_db_tenths(0x00u) == 0);

	/* Strict monotonicity across all 1..100 UI volume steps */
	for (v = 2u; v <= 100u; v++) {
		uint8_t prev = pro7_cs43130_ui_to_atten_raw(v - 1u);
		uint8_t cur = pro7_cs43130_ui_to_atten_raw(v);
		CHECK(cur <= prev);
	}

	/* Headphone load-impedance protection cap (<= -6.0 dB = atten >= 0x0C until user turns up) */
	pro7_vol_init(&vc);
	CHECK(vc.hp_safety_cap_active);

	/* Requesting 90% on freshly plugged headphones MUST be clamped at -6.0 dB (0x0C)! */
	pro7_vol_on_hp_plug(&vc, PRO7_HP_LOAD_LOW_Z);
	pro7_vol_set_ui(&vc, 90u, false, true);
	CHECK(vc.hp_safety_cap_active);
	CHECK(vc.cs43130_target_atten == PRO7_CS43130_VOL_HP_CAP_6DB); /* 0x0C = -6.0 dB */

	/* Non-user (system/HAL) volume update to 100% MUST remain capped at -6.0 dB! */
	pro7_vol_set_ui(&vc, 100u, false, false);
	CHECK(vc.hp_safety_cap_active);
	CHECK(vc.cs43130_target_atten == PRO7_CS43130_VOL_HP_CAP_6DB);

	/* Explicit user turn-up above previous capped level unlocks full 0.0 dB Hi-Fi! */
	pro7_vol_set_ui(&vc, 90u, false, true);
	pro7_vol_set_ui(&vc, 95u, false, true);
	CHECK(!vc.hp_safety_cap_active);
	CHECK(vc.cs43130_target_atten == pro7_cs43130_ui_to_atten_raw(95u));
	CHECK(vc.cs43130_target_atten < PRO7_CS43130_VOL_HP_CAP_6DB);

	pro7_vol_set_ui(&vc, 100u, false, true);
	CHECK(vc.cs43130_target_atten == 0x00u); /* Full 0.0 dB unlocked */

	/* TFA98xx SmartPA MUST STILL be hard-clamped at >= 144 eighths (-18.0 dB) even at 100% UI vol! */
	CHECK(vc.tfa98xx_below_eighths == PRO7_TFA98XX_MIN_BELOW_EIGHTHS);
	CHECK(pro7_vol_clamp_tfa98xx_below(0u, false) == 144u);
	CHECK(pro7_vol_clamp_tfa98xx_below(80u, false) == 144u);
	CHECK(pro7_vol_clamp_tfa98xx_below(200u, false) == 200u);
	CHECK(pro7_vol_clamp_tfa98xx_below(0u, true) == 0xFFFFFFFFu);

	/* Re-plugging a new pair of headphones re-arms the -6.0 dB safety ceiling! */
	pro7_vol_on_hp_plug(&vc, PRO7_HP_LOAD_STD_Z);
	CHECK(vc.hp_safety_cap_active);
	CHECK(vc.cs43130_target_atten == PRO7_CS43130_VOL_HP_CAP_6DB);

	/* Smooth per-step CS43130 volume ramp: unmute from 0xFF -> 0x0C in 1-step increments */
	{
		uint8_t prev_a = vc.cs43130_cur_atten;
		uint8_t cur_a = prev_a;
		bool hw_mute = true;
		uint32_t steps = 0u;
		while (pro7_vol_step_cs43130(&vc, 1u, &cur_a, &hw_mute)) {
			CHECK(cur_a <= prev_a);
			CHECK((uint32_t)(prev_a - cur_a) <= 1u);
			prev_a = cur_a;
			steps++;
			if (steps > 300u) {
				break;
			}
		}
		CHECK(!hw_mute);
		CHECK(cur_a == PRO7_CS43130_VOL_HP_CAP_6DB);
		CHECK(steps > 200u && steps < 260u);
	}

	/* Mute at UI volume = 0 ramps cleanly to 0xFF and asserts hw_mute */
	pro7_vol_set_ui(&vc, 0u, false, true);
	CHECK(vc.muted);
	CHECK(vc.cs43130_target_atten == PRO7_CS43130_VOL_MUTE);
	{
		uint8_t cur_a = vc.cs43130_cur_atten;
		bool hw_mute = false;
		uint32_t steps = 0u;
		while (pro7_vol_step_cs43130(&vc, 4u, &cur_a, &hw_mute)) {
			steps++;
			if (steps > 100u) {
				break;
			}
		}
		CHECK(hw_mute);
		CHECK(cur_a == PRO7_CS43130_VOL_MUTE);
	}

	/* CoreAudio /dev/hakios-audio below_eighths <-> UI volume round-trip */
	CHECK(pro7_hakios_below_to_ui_vol(0u, false) == 100u);
	CHECK(pro7_hakios_below_to_ui_vol(0u, true) == 0u);
	CHECK(pro7_hakios_below_to_ui_vol(48u, false) == 75u);  /* -6.0 dB -> 75 */
	CHECK(pro7_hakios_below_to_ui_vol(384u, false) == 10u); /* -48.0 dB -> 10 */
}

/* =========================================================================
 * Test 6: Automatic Routing FSM (Jack GPIO11/ACCDET + TFA98xx + Earpiece/F37 Mic Pause)
 * ========================================================================= */
static void
test_routing_fsm_and_f37_mic_pause(void)
{
	pro7_audio_boot_policy_t pol = pro7_audio_boot_policy_default();
	pro7_audio_router_t rt;
	pro7_audio_vol_ctrl_t vc;
	pro7_ul1_mic_ring_t mic;
	pro7_pcm_spsc_ring_t pcm;
	int16_t mic_backing[8192];
	int32_t pcm_backing[256 * 2];
	int16_t mic_in[2400];
	int16_t mic_stereo[64 * 2];
	int16_t mic_out[256];
	uint32_t i;

	CHECK(pro7_ul1_mic_init(&mic, mic_backing, 8192u));
	CHECK(pro7_pcm_spsc_init(&pcm, pcm_backing, 256u, 48000u));

	/* Mode 1 (meizu_audio=1): TFA98xx speaker MUST be blocked; override to speaker rejected! */
	pol.meizu_audio = PRO7_AUDIO_MODE_SAFE_HP;
	pol.meizu_hifi_dac = 1u;
	pol.call_mic_share_f37 = true;
	pro7_vol_init(&vc);
	pro7_router_init(&rt, &pol);

	CHECK(!pro7_router_set_override(&rt, PRO7_ROUTE_OVERRIDE_SPEAKER, &pcm));
	CHECK(pro7_router_compute_target(&rt) == PRO7_AUDIO_ROUTE_HEADPHONES_HIFI);

	/* Mode 2 (meizu_audio=2): default with no jack -> TFA98xx SPEAKER (clamped <= -18 dB) */
	pol.meizu_audio = PRO7_AUDIO_MODE_FULL;
	pro7_router_init(&rt, &pol);
	CHECK(pro7_router_update(&rt, false, false, false, false, PRO7_HP_LOAD_UNKNOWN,
				 &vc, &mic, &pcm));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_SPEAKER);
	CHECK(!rt.mic_paused_for_call);
	CHECK(pro7_router_peak_limit_afe32(rt.active_route) == PRO7_TFA98XX_PEAK_LIMIT_AFE32);

	/* Unlock HP cap first to verify fresh jack insertion re-arms it */
	vc.hp_safety_cap_active = false;

	/* 3.5 mm jack inserted via ACCDET/GPIO11: requires 3 debounced ticks before switching */
	CHECK(!pro7_router_update(&rt, true, true, false, false, PRO7_HP_LOAD_LOW_Z, &vc, &mic, &pcm));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_SPEAKER); /* tick 1/3 */
	CHECK(!pro7_router_update(&rt, true, true, false, false, PRO7_HP_LOAD_LOW_Z, &vc, &mic, &pcm));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_SPEAKER); /* tick 2/3 */
	CHECK(pro7_router_update(&rt, true, true, true, false, PRO7_HP_LOAD_LOW_Z, &vc, &mic, &pcm));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_HEADPHONES_HIFI); /* tick 3/3 debounced! */
	CHECK(rt.jack_debounced);
	CHECK(rt.jack_plug_events == 1u);
	CHECK(vc.hp_safety_cap_active); /* Re-armed <= -6 dB protection on plug-in! */

	/* Unplug 3.5 mm jack (3 ticks debounce) -> returns to SPEAKER */
	(void)pro7_router_update(&rt, false, false, false, false, PRO7_HP_LOAD_UNKNOWN, &vc, &mic, &pcm);
	(void)pro7_router_update(&rt, false, false, false, false, PRO7_HP_LOAD_UNKNOWN, &vc, &mic, &pcm);
	CHECK(pro7_router_update(&rt, false, false, false, false, PRO7_HP_LOAD_UNKNOWN, &vc, &mic, &pcm));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_SPEAKER);
	CHECK(!rt.jack_debounced);
	CHECK(rt.jack_unplug_events == 1u);

	/* Prime /dev/hakios-mic UL1 ring (2400 mono frames > RING_KEEP=1920) and verify normal read */
	for (i = 0u; i < 2400u; i++) {
		mic_in[i] = (int16_t)(1000 + (int32_t)(i % 100u));
	}
	pro7_ul1_mic_push_mono(&mic, mic_in, 2400u);
	CHECK(pro7_ul1_mic_read_nonblock(&mic, mic_out, 256u) == 256u);
	CHECK(mic_out[0] == 1000);
	CHECK(mic.primed);

	/* Incoming voice call (no jack) -> PRO7_AUDIO_ROUTE_EARPIECE_CALL + F37 mic-share pause! */
	CHECK(pro7_router_update(&rt, false, false, false, true, PRO7_HP_LOAD_UNKNOWN, &vc, &mic, &pcm));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_EARPIECE_CALL);
	CHECK(rt.mic_paused_for_call);
	CHECK(mic.paused_for_call);

	/* During F37 voice call pause, /dev/hakios-mic reads return 0 immediately (non-blocking) */
	pro7_ul1_mic_push_mono(&mic, mic_in, 512u); /* Dropped while paused */
	CHECK(pro7_ul1_mic_read_nonblock(&mic, mic_out, 256u) == 0u);
	CHECK(mic.paused_reads == 1u);

	/* Voice call ends -> returns to SPEAKER and resumes /dev/hakios-mic cleanly */
	CHECK(pro7_router_update(&rt, false, false, false, false, PRO7_HP_LOAD_UNKNOWN, &vc, &mic, &pcm));
	CHECK(rt.active_route == PRO7_AUDIO_ROUTE_SPEAKER);
	CHECK(!rt.mic_paused_for_call);
	CHECK(!mic.paused_for_call);

	/* Verify UL1 stereo-to-mono capture (ch0 & average) + RING_KEEP priming after resume */
	for (i = 0u; i < 64u; i++) {
		mic_stereo[i * 2u + 0u] = 2000;
		mic_stereo[i * 2u + 1u] = 4000;
	}
	pro7_ul1_mic_push_mono(&mic, mic_in, 1900u); /* Below RING_KEEP (1920) -> 0 */
	CHECK(pro7_ul1_mic_read_nonblock(&mic, mic_out, 64u) == 0u);
	pro7_ul1_mic_push_stereo(&mic, mic_stereo, 64u, true); /* avg (2000+4000)/2 = 3000; total 1964 >= 1920 */
	CHECK(pro7_ul1_mic_read_nonblock(&mic, mic_out, 64u) == 64u);
	CHECK(mic_out[0] == 1000);
	/* Drain remaining 1836 mono frames to reach stereo-averaged frames */
	{
		uint32_t drained = 0u;
		while (drained < 1836u) {
			uint32_t want = (1836u - drained > 256u) ? 256u : (1836u - drained);
			uint32_t got = pro7_ul1_mic_read_nonblock(&mic, mic_out, want);
			CHECK(got == want);
			drained += got;
		}
	}
	CHECK(pro7_ul1_mic_read_nonblock(&mic, mic_out, 64u) == 64u);
	CHECK(mic_out[0] == 3000);
}

int
main(void)
{
	test_zero_mmio_when_disabled();
	test_p7_10_power_clocks_and_gpio11_guard();
	test_rates_and_pcm_conversion();
	test_spsc_ring_wrap_underrun_and_ramp();
	test_cs43130_volume_and_safety_caps();
	test_routing_fsm_and_f37_mic_pause();

	if (g_failures != 0u) {
		fprintf(stderr, "FAILED: %u failures out of %u assertions\n",
			g_failures, g_assertions);
		return 1;
	}
	printf("PASS: p7w3_07_audio_bridge — %u/%u assertions passed (0 failures)\n",
	       g_assertions, g_assertions);
	return 0;
}

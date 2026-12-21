/*
 * test_mz08_audio.c
 *
 * Comprehensive host C11 ASan+UBSan test suite for mtk_meizu_audio_logic.h.
 * Simulates full MTK_AFE (0x11220000), Cirrus Logic CS43130 (I2C2 0x30),
 * NXP TFA98xx (I2C2 0x34), and MT6351 PMIC codec register banks.
 *
 * Build & run with BOTH GCC and Clang:
 *   gcc   -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -g -O1 test_mz08_audio.c -o test_mz08_gcc && ./test_mz08_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -g -O1 test_mz08_audio.c -o test_mz08_clang && ./test_mz08_clang
 */

#include "mtk_meizu_audio_logic.h"

#include <stdio.h>
#include <stdlib.h>

static int g_tests_run = 0;
static int g_tests_passed = 0;
static int g_assertions = 0;

#define CHECK(cond)                                                                           \
	do {                                                                                  \
		g_assertions++;                                                               \
		if (!(cond)) {                                                                \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
			return 0;                                                             \
		}                                                                             \
	} while (0)

#define RUN_TEST(fn)                                                                          \
	do {                                                                                  \
		g_tests_run++;                                                                \
		if (fn()) {                                                                   \
			g_tests_passed++;                                                     \
			printf("[PASS] %s\n", #fn);                                           \
		} else {                                                                      \
			fprintf(stderr, "[FAIL] %s\n", #fn);                                  \
		}                                                                             \
	} while (0)

/* =========================================================================
 * Simulated Hardware Register Banks
 * ========================================================================= */

typedef struct sim_afe {
	uint32_t regs[MTK_AFE_MMIO_SIZE / 4u];
	uint32_t write_count;
	uint32_t last_irq_clr_written;
} sim_afe_t;

static uint32_t
sim_afe_read32(void *ctx, uint32_t off)
{
	sim_afe_t *s = (sim_afe_t *)ctx;
	if (off >= MTK_AFE_MMIO_SIZE || (off & 3u) != 0u) {
		return 0u;
	}
	return s->regs[off / 4u];
}

static void
sim_afe_write32(void *ctx, uint32_t off, uint32_t val)
{
	sim_afe_t *s = (sim_afe_t *)ctx;
	if (off >= MTK_AFE_MMIO_SIZE || (off & 3u) != 0u) {
		return;
	}
	s->write_count++;
	if (off == MTK_AFE_IRQ_MCU_CLR) {
		s->last_irq_clr_written = val;
		/* Simulate hardware W1C clearing AFE_IRQ_MCU_STATUS low bits */
		s->regs[MTK_AFE_IRQ_MCU_STATUS / 4u] &= ~(val & 0x7Fu);
	}
	s->regs[off / 4u] = val;
}

static void
sim_udelay(void *ctx, uint32_t us)
{
	(void)ctx;
	(void)us;
}

/* Simulated sparse CS43130 24-bit register bank */
#define SIM_CS43130_MAX_REGS 128u
typedef struct sim_cs43130 {
	uint32_t addrs[SIM_CS43130_MAX_REGS];
	uint8_t  vals[SIM_CS43130_MAX_REGS];
	uint32_t count;
	uint32_t write_count;
	uint32_t reset_toggles;
	uint8_t  vol_a_history[128];
	uint32_t vol_a_hist_len;
} sim_cs43130_t;

static void
sim_cs43130_set_raw(sim_cs43130_t *s, uint32_t reg24, uint8_t val)
{
	uint32_t i;
	for (i = 0u; i < s->count; i++) {
		if (s->addrs[i] == reg24) {
			s->vals[i] = val;
			return;
		}
	}
	if (s->count < SIM_CS43130_MAX_REGS) {
		s->addrs[s->count] = reg24;
		s->vals[s->count] = val;
		s->count++;
	}
}

static uint8_t
sim_cs43130_get_raw(const sim_cs43130_t *s, uint32_t reg24)
{
	uint32_t i;
	for (i = 0u; i < s->count; i++) {
		if (s->addrs[i] == reg24) {
			return s->vals[i];
		}
	}
	return 0u;
}

static int
sim_cs43130_read(void *ctx, uint32_t reg24, uint8_t *val)
{
	sim_cs43130_t *s = (sim_cs43130_t *)ctx;
	*val = sim_cs43130_get_raw(s, reg24);
	return 0;
}

static int
sim_cs43130_write(void *ctx, uint32_t reg24, uint8_t val)
{
	sim_cs43130_t *s = (sim_cs43130_t *)ctx;
	s->write_count++;
	sim_cs43130_set_raw(s, reg24, val);
	if (reg24 == CS43130_REG_PCM_VOL_A && s->vol_a_hist_len < 128u) {
		s->vol_a_history[s->vol_a_hist_len++] = val;
	}
	return 0;
}

static void
sim_cs43130_reset(void *ctx, bool release)
{
	sim_cs43130_t *s = (sim_cs43130_t *)ctx;
	(void)release;
	s->reset_toggles++;
}

static void
sim_cs43130_seed_valid_chip(sim_cs43130_t *s)
{
	memset(s, 0, sizeof(*s));
	/* 0x43130 packed as AB=0x43, CD=0x13, E=0x02 (upper nibble 0) */
	sim_cs43130_set_raw(s, CS43130_REG_DEVID_AB, 0x43u);
	sim_cs43130_set_raw(s, CS43130_REG_DEVID_CD, 0x13u);
	sim_cs43130_set_raw(s, CS43130_REG_DEVID_E, 0x02u);
	sim_cs43130_set_raw(s, CS43130_REG_REV_ID, 0xA0u);
	sim_cs43130_set_raw(s, CS43130_REG_HP_STATUS, 0x01u); /* HP plugged */
}

/* Simulated 16-bit register bank (TFA98xx & MT6351) */
#define SIM_REG16_MAX 128u
typedef struct sim_reg16 {
	uint32_t addrs[SIM_REG16_MAX];
	uint16_t vals[SIM_REG16_MAX];
	uint32_t count;
	uint32_t write_count;
} sim_reg16_t;

static void
sim_reg16_set_raw(sim_reg16_t *s, uint32_t reg, uint16_t val)
{
	uint32_t i;
	for (i = 0u; i < s->count; i++) {
		if (s->addrs[i] == reg) {
			s->vals[i] = val;
			return;
		}
	}
	if (s->count < SIM_REG16_MAX) {
		s->addrs[s->count] = reg;
		s->vals[s->count] = val;
		s->count++;
	}
}

static uint16_t
sim_reg16_get_raw(const sim_reg16_t *s, uint32_t reg)
{
	uint32_t i;
	for (i = 0u; i < s->count; i++) {
		if (s->addrs[i] == reg) {
			return s->vals[i];
		}
	}
	return 0u;
}

static int
sim_reg16_read(void *ctx, uint32_t reg, uint16_t *val)
{
	*val = sim_reg16_get_raw((const sim_reg16_t *)ctx, reg);
	return 0;
}

static int
sim_reg16_write(void *ctx, uint32_t reg, uint16_t val)
{
	sim_reg16_t *s = (sim_reg16_t *)ctx;
	s->write_count++;
	sim_reg16_set_raw(s, reg, val);
	return 0;
}

/* =========================================================================
 * Unit Tests
 * ========================================================================= */

static int
test_boot_arg_safety_gates(void)
{
	sim_afe_t sim_a;
	sim_cs43130_t sim_dac;
	sim_reg16_t sim_amp;
	mtk_afe_ctrl_t afe;
	mtk_cs43130_ctrl_t dac;
	mtk_tfa98xx_ctrl_t amp;
	mtk_audio_boot_cfg_t boot = mtk_audio_boot_cfg_default();
	mtk_afe_io_ops_t afe_io = { sim_afe_read32, sim_afe_write32, sim_udelay, &sim_a };
	mtk_cs43130_io_ops_t dac_io = { sim_cs43130_read, sim_cs43130_write, sim_udelay, sim_cs43130_reset, &sim_dac };
	mtk_reg16_io_ops_t amp_io = { sim_reg16_read, sim_reg16_write, sim_udelay, &sim_amp };

	memset(&sim_a, 0, sizeof(sim_a));
	sim_cs43130_seed_valid_chip(&sim_dac);
	memset(&sim_amp, 0, sizeof(sim_amp));
	sim_reg16_set_raw(&sim_amp, TFA98XX_REG_VERSION, 0x0092u);

	/* Default boot-args: meizu_audio=0, meizu_hifi_dac=0 -> ZERO writes anywhere */
	CHECK(boot.meizu_audio == 0u);
	CHECK(boot.meizu_hifi_dac == 0u);
	CHECK(!mtk_afe_init(&afe, MTK_AFE_SOC_MT6757, &afe_io, &boot));
	CHECK(mtk_cs43130_init(&dac, &dac_io, &boot, 26000000u, MTK_PCM_FMT_S16_LE) < 0);
	CHECK(mtk_tfa98xx_init_safe(&amp, &amp_io, &boot) < 0);
	CHECK(sim_a.write_count == 0u);
	CHECK(sim_dac.write_count == 0u);
	CHECK(sim_dac.reset_toggles == 0u);
	CHECK(sim_amp.write_count == 0u);

	/* meizu_audio=1, meizu_hifi_dac=0 -> AFE allowed, but CS43130 & SmartPA both blocked */
	boot.meizu_audio = MTK_AUDIO_MODE_SAFE_HP;
	CHECK(mtk_afe_init(&afe, MTK_AFE_SOC_MT6757, &afe_io, &boot));
	CHECK(sim_a.write_count > 0u);
	CHECK(!mtk_afe_configure_dl1(&afe, 0x80000000ULL, 16384u, 480u, 48000u,
				     MTK_PCM_FMT_S16_LE, MTK_AFE_ROUTE_PRO7_CS43130));
	CHECK(!mtk_afe_configure_dl1(&afe, 0x80000000ULL, 16384u, 480u, 48000u,
				     MTK_PCM_FMT_S16_LE, MTK_AFE_ROUTE_SMARTPA_I2S3));
	CHECK(mtk_cs43130_init(&dac, &dac_io, &boot, 26000000u, MTK_PCM_FMT_S16_LE) < 0);
	CHECK(mtk_tfa98xx_init_safe(&amp, &amp_io, &boot) < 0);
	CHECK(sim_dac.write_count == 0u);
	CHECK(sim_amp.write_count == 0u);

	return 1;
}

static int
test_soc_register_offset_tables(void)
{
	const mtk_afe_reg_table_t *p7 = mtk_afe_get_reg_table(MTK_AFE_SOC_MT6757);
	const mtk_afe_reg_table_t *mx6 = mtk_afe_get_reg_table(MTK_AFE_SOC_MT6797);

	/* Common verified offsets on both MT6757CD & MT6797 */
	CHECK(p7->phys_base == 0x11220000u && mx6->phys_base == 0x11220000u);
	CHECK(p7->audio_top_con0 == 0x0000u && mx6->audio_top_con0 == 0x0000u);
	CHECK(p7->afe_dac_con0 == 0x0010u && mx6->afe_dac_con0 == 0x0010u);
	CHECK(p7->afe_dac_con1 == 0x0014u && mx6->afe_dac_con1 == 0x0014u);
	CHECK(p7->afe_dl1_base == 0x0040u && mx6->afe_dl1_base == 0x0040u);
	CHECK(p7->afe_dl1_cur == 0x0044u && mx6->afe_dl1_cur == 0x0044u);
	CHECK(p7->afe_dl1_end == 0x0048u && mx6->afe_dl1_end == 0x0048u);
	CHECK(p7->afe_vul_base == 0x0080u && mx6->afe_vul_base == 0x0080u);
	CHECK(p7->afe_vul_end == 0x0088u && mx6->afe_vul_end == 0x0088u);
	CHECK(p7->afe_vul_cur == 0x008Cu && mx6->afe_vul_cur == 0x008Cu);
	CHECK(p7->afe_i2s_con1 == 0x0034u && mx6->afe_i2s_con1 == 0x0034u);
	CHECK(p7->afe_i2s_con3 == 0x004Cu && mx6->afe_i2s_con3 == 0x004Cu);
	CHECK(p7->afe_conn1 == 0x0024u && mx6->afe_conn1 == 0x0024u);
	CHECK(p7->afe_conn2 == 0x0028u && mx6->afe_conn2 == 0x0028u);
	CHECK(p7->afe_conn21 == 0x0470u && mx6->afe_conn21 == 0x0470u);
	CHECK(p7->afe_conn22 == 0x0474u && mx6->afe_conn22 == 0x0474u);
	CHECK(p7->afe_irq_mcu_con == 0x03A0u && mx6->afe_irq_mcu_con == 0x03A0u);
	CHECK(p7->afe_irq_mcu_status == 0x03A4u && mx6->afe_irq_mcu_status == 0x03A4u);
	CHECK(p7->afe_irq_mcu_clr == 0x03A8u && mx6->afe_irq_mcu_clr == 0x03A8u);
	CHECK(p7->afe_irq_mcu_cnt1 == 0x03ACu && mx6->afe_irq_mcu_cnt1 == 0x03ACu);

	/* Per-SoC verified deltas */
	CHECK(p7->gic_spi == 142u && mx6->gic_spi == 151u);
	CHECK(p7->i2c2_phys_base == 0x11015000u && mx6->i2c2_phys_base == 0x11013000u);
	CHECK(p7->afe_memif_hd_mode == MTK_AFE_REG_UNSUPPORTED);
	CHECK(mx6->afe_memif_hd_mode == 0x03F8u);
	CHECK(p7->afe_conn_24bit_1 == 0x0994u);
	CHECK(mx6->afe_conn_24bit_1 == MTK_AFE_REG_UNSUPPORTED);

	return 1;
}

static int
test_afe_pro7_48k_and_irq_handling(void)
{
	sim_afe_t sim_a;
	mtk_afe_ctrl_t afe;
	mtk_pcm_ring_t dl1_ring;
	mtk_mic_ring_t mic_ring;
	uint8_t dl1_sw[256 * 8];
	int16_t mic_sw[8192];
	mtk_audio_boot_cfg_t boot = mtk_audio_boot_cfg_default();
	mtk_afe_io_ops_t io = { sim_afe_read32, sim_afe_write32, sim_udelay, &sim_a };

	memset(&sim_a, 0, sizeof(sim_a));
	/* Seed clock-gated reset state in AUDIO_TOP_CON0 & CON1 */
	sim_a.regs[MTK_AUDIO_TOP_CON0 / 4u] = MTK_AUD_TOP_CON0_CLK_ON_MASK;
	sim_a.regs[MTK_AUDIO_TOP_CON1 / 4u] = MTK_AUD_TOP_CON1_I2S1_CG;

	boot.meizu_audio = MTK_AUDIO_MODE_SAFE_HP;
	boot.meizu_hifi_dac = 1u;

	CHECK(mtk_pcm_ring_init(&dl1_ring, dl1_sw, 256u, MTK_PCM_FMT_S24_LE, MTK_SAFE_PEAK_LIMIT_S24));
	CHECK(mtk_mic_ring_init(&mic_ring, mic_sw, 8192u));
	CHECK(mtk_afe_init(&afe, MTK_AFE_SOC_MT6757, &io, &boot));

	/* Verify AUDIO_TOP_CON0 clocks un-gated (PDN_AFE/I2S/DAC/PREDIS cleared, bit 14 set) */
	CHECK((sim_a.regs[MTK_AUDIO_TOP_CON0 / 4u] & MTK_AUD_TOP_CON0_CLK_ON_MASK) ==
	      MTK_AUD_TOP_CON0_CLK_ON_VAL);

	/* Configure 48 kHz 24-bit stereo DL1 -> PRO 7 CS43130 (O28/O29 -> I2S1_DAC_2) */
	CHECK(mtk_afe_configure_dl1(&afe, 0x180000000ULL, 4096u * 8u, 480u, 48000u,
				    MTK_PCM_FMT_S24_LE, MTK_AFE_ROUTE_PRO7_CS43130));
	CHECK(sim_a.regs[MTK_AFE_DL1_BASE / 4u] == 0x80000000u);
	CHECK(sim_a.regs[MTK_AFE_DL1_END / 4u] == (0x80000000u + 4096u * 8u - 1u));
	CHECK((sim_a.regs[MTK_AFE_MEMIF_MSB / 4u] & 1u) == 1u); /* bit 32 PAE set! */
	CHECK((sim_a.regs[MTK_AFE_DAC_CON1 / 4u] & 0xFu) == MTK_AFE_RATE_48K);
	CHECK((sim_a.regs[MTK_AFE_DAC_CON1 / 4u] & MTK_AFE_DAC_CON1_DL1_MONO) == 0u);
	/* MT6757 24-bit fetch format in AFE_MEMIF_PBUF_SIZE[17:16] == 3 */
	CHECK(((sim_a.regs[MTK_AFE_MEMIF_PBUF_SIZE / 4u] >> 16) & 0x3u) == 3u);
	/* Crossbar O28/O29 connected to DL1 I05/I06 and 24-bit enabled */
	CHECK((sim_a.regs[MTK_AFE_CONN28 / 4u] & (1u << MTK_AFE_IN_I05_DL1_L)) != 0u);
	CHECK((sim_a.regs[MTK_AFE_CONN29 / 4u] & (1u << MTK_AFE_IN_I06_DL1_R)) != 0u);
	CHECK((sim_a.regs[MTK_AFE_CONN_24BIT / 4u] & ((1u << 28) | (1u << 29))) ==
	      ((1u << 28) | (1u << 29)));
	/* I2S1 clock un-gated, 48 kHz, 32-bit slot, I2S fmt, low-jitter, source O28/O29 (bit16=0) */
	CHECK((sim_a.regs[MTK_AUDIO_TOP_CON1 / 4u] & MTK_AUD_TOP_CON1_I2S1_CG) == 0u);
	CHECK(((sim_a.regs[MTK_AFE_I2S_CON1 / 4u] >> 8) & 0xFu) == MTK_AFE_RATE_48K);
	CHECK((sim_a.regs[MTK_AFE_I2S_CON1 / 4u] & MTK_AFE_I2S_CON_WLEN_32BIT) != 0u);
	CHECK((sim_a.regs[MTK_AFE_I2S_CON1 / 4u] & MTK_AFE_I2S_CON1_SRC_O03_O04) == 0u);
	CHECK(sim_a.regs[MTK_AFE_IRQ_MCU_CNT1 / 4u] == 480u);

	/* Start DL1 and verify AFE_ON + DL1_ON + I2S1_EN + IRQ1_ON */
	CHECK(mtk_afe_start_dl1(&afe));
	CHECK((sim_a.regs[MTK_AFE_DAC_CON0 / 4u] & (MTK_AFE_DAC_CON0_AFE_ON | MTK_AFE_DAC_CON0_DL1_ON)) ==
	      (MTK_AFE_DAC_CON0_AFE_ON | MTK_AFE_DAC_CON0_DL1_ON));
	CHECK((sim_a.regs[MTK_AFE_I2S_CON1 / 4u] & MTK_AFE_I2S_CON_EN) != 0u);
	CHECK((sim_a.regs[MTK_AFE_IRQ_MCU_CON / 4u] & MTK_AFE_IRQ1_ON) != 0u);

	/* Configure & start VUL 48 kHz mono capture */
	CHECK(mtk_afe_configure_vul(&afe, 0x81000000ULL, 4096u * 2u, 480u, 48000u, true));
	CHECK(sim_a.regs[MTK_AFE_VUL_BASE / 4u] == 0x81000000u);
	CHECK(sim_a.regs[MTK_AFE_VUL_END / 4u] == (0x81000000u + 4096u * 2u - 1u));
	CHECK(((sim_a.regs[MTK_AFE_DAC_CON1 / 4u] >> 16) & 0xFu) == MTK_AFE_RATE_48K);
	CHECK((sim_a.regs[MTK_AFE_DAC_CON1 / 4u] & MTK_AFE_DAC_CON1_VUL_MONO) != 0u);
	CHECK((sim_a.regs[MTK_AFE_CONN9 / 4u] & (1u << MTK_AFE_IN_I03_ADDA_UL_L)) != 0u);
	CHECK(mtk_afe_start_vul(&afe));
	CHECK((sim_a.regs[MTK_AFE_DAC_CON0 / 4u] & MTK_AFE_DAC_CON0_VUL_ON) != 0u);

	/* Simulate IRQ1 + IRQ2 firing with HW cursors advancing */
	sim_a.regs[MTK_AFE_DL1_CUR / 4u] = 0x80000000u + 480u * 8u;
	sim_a.regs[MTK_AFE_VUL_CUR / 4u] = 0x81000000u + 480u * 2u;
	sim_a.regs[MTK_AFE_IRQ_MCU_STATUS / 4u] = MTK_AFE_IRQ1_STATUS | MTK_AFE_IRQ2_STATUS;

	CHECK(mtk_afe_handle_irq(&afe, &dl1_ring, &mic_ring) ==
	      (MTK_AFE_IRQ1_STATUS | MTK_AFE_IRQ2_STATUS));
	CHECK(sim_a.last_irq_clr_written ==
	      (MTK_AFE_IRQ1_CLR | MTK_AFE_IRQ1_MISS_CLR | MTK_AFE_IRQ2_CLR | MTK_AFE_IRQ2_MISS_CLR));
	CHECK(sim_a.regs[MTK_AFE_IRQ_MCU_STATUS / 4u] == 0u);
	CHECK(afe.dl1_irq_count == 1u && dl1_ring.irq_periods == 1u);
	CHECK(afe.vul_irq_count == 1u && mic_ring.irq_periods == 1u);
	CHECK(afe.dl1_last_hw_off == 480u * 8u);
	CHECK(afe.vul_last_hw_off == 480u * 2u);

	/* Quiesce must immediately disable DMA, I2S, and IRQs */
	mtk_afe_quiesce(&afe);
	CHECK(sim_a.regs[MTK_AFE_DAC_CON0 / 4u] == 0u);
	CHECK(sim_a.regs[MTK_AFE_IRQ_MCU_CON / 4u] == 0u);
	CHECK((sim_a.regs[MTK_AFE_I2S_CON1 / 4u] & MTK_AFE_I2S_CON_EN) == 0u);
	CHECK(!afe.dl1_running && !afe.vul_running);

	return 1;
}

static int
test_afe_mx6_mt6797_hd_mode_and_smartpa_route(void)
{
	sim_afe_t sim_a;
	mtk_afe_ctrl_t afe;
	mtk_audio_boot_cfg_t boot = mtk_audio_boot_cfg_default();
	mtk_afe_io_ops_t io = { sim_afe_read32, sim_afe_write32, sim_udelay, &sim_a };

	memset(&sim_a, 0, sizeof(sim_a));
	boot.meizu_audio = MTK_AUDIO_MODE_FULL;

	CHECK(mtk_afe_init(&afe, MTK_AFE_SOC_MT6797, &io, &boot));
	/* MX6 ADDA DL -> MT6351 (O03/O04, 24-bit via AFE_MEMIF_HD_MODE @ 0x3F8) */
	CHECK(mtk_afe_configure_dl1(&afe, 0x40000000ULL, 4096u * 8u, 480u, 48000u,
				    MTK_PCM_FMT_S24_LE, MTK_AFE_ROUTE_MX6_MT6351));
	CHECK((sim_a.regs[MTK_AFE_MEMIF_HD_MODE_MT6797 / 4u] & 0x3u) == 1u);
	CHECK((sim_a.regs[MTK_AFE_CONN3 / 4u] & (1u << MTK_AFE_IN_I05_DL1_L)) != 0u);
	CHECK((sim_a.regs[MTK_AFE_CONN4 / 4u] & (1u << MTK_AFE_IN_I06_DL1_R)) != 0u);
	CHECK((sim_a.regs[MTK_AFE_I2S_CON1 / 4u] & MTK_AFE_I2S_CON1_SRC_O03_O04) != 0u);

	/* SmartPA route -> O00/O01 -> I2S3 (allowed because meizu_audio=2) */
	CHECK(mtk_afe_configure_dl1(&afe, 0x40000000ULL, 4096u * 4u, 480u, 48000u,
				    MTK_PCM_FMT_S16_LE, MTK_AFE_ROUTE_SMARTPA_I2S3));
	CHECK((sim_a.regs[MTK_AFE_CONN0 / 4u] & (1u << MTK_AFE_IN_I05_DL1_L)) != 0u);
	CHECK((sim_a.regs[MTK_AFE_CONN1 / 4u] & (1u << MTK_AFE_IN_I06_DL1_R)) != 0u);
	CHECK(mtk_afe_start_dl1(&afe));
	CHECK((sim_a.regs[MTK_AFE_I2S_CON3 / 4u] & MTK_AFE_I2S_CON_EN) != 0u);
	mtk_afe_stop_dl1(&afe);
	CHECK((sim_a.regs[MTK_AFE_I2S_CON3 / 4u] & MTK_AFE_I2S_CON_EN) == 0u);
	CHECK(sim_a.regs[MTK_AFE_DAC_CON0 / 4u] == 0u);

	return 1;
}

static int
test_dl1_ring_wraparound_limiter_and_underrun(void)
{
	uint8_t sw_buf[128 * 4];
	uint8_t dma_buf[64 * 4];
	mtk_pcm_ring_t r;
	int16_t in_frames[100 * 2];
	uint32_t dma_w = 0u, lap, i;

	CHECK(mtk_pcm_ring_init(&r, sw_buf, 128u, MTK_PCM_FMT_S16_LE, MTK_SAFE_SPK_PEAK_LIMIT_S16));

	/* Multi-lap wraparound + peak limiter verification (including INT16_MIN = -32768!) */
	for (lap = 0u; lap < 5u; lap++) {
		for (i = 0u; i < 90u; i++) {
			if (i == 0u) {
				in_frames[i * 2u] = 32767;
				in_frames[i * 2u + 1u] = -32768;
			} else {
				in_frames[i * 2u] = (int16_t)(lap * 100u + i);
				in_frames[i * 2u + 1u] = (int16_t)-(int32_t)(lap * 100u + i);
			}
		}
		CHECK(mtk_pcm_ring_write_s16(&r, in_frames, 90u) == 90u);
		CHECK(mtk_pcm_ring_avail_frames(&r) == 90u);

		/* Drain in two chunks (50 + 40) across DMA ring wrap boundary (cap=64) */
		CHECK(mtk_pcm_ring_drain_to_dma(&r, dma_buf, 64u, dma_w, 50u) == 50u);
		{
			const int16_t *first = (const int16_t *)(const void *)(dma_buf + (size_t)dma_w * 4u);
			CHECK(first[0] == MTK_SAFE_SPK_PEAK_LIMIT_S16);
			CHECK(first[1] == -MTK_SAFE_SPK_PEAK_LIMIT_S16);
		}
		dma_w = (dma_w + 50u) % 64u;
		CHECK(mtk_pcm_ring_drain_to_dma(&r, dma_buf, 64u, dma_w, 40u) == 40u);
		dma_w = (dma_w + 40u) % 64u;
		CHECK(mtk_pcm_ring_avail_frames(&r) == 0u);
	}
	CHECK(r.limited_samples == 10u); /* 2 clipped samples per lap * 5 laps */

	/* Ring-full drop test: capacity 128, write 100 then try to write 50 -> only 28 fit, 22 dropped */
	CHECK(mtk_pcm_ring_write_s16(&r, in_frames, 100u) == 100u);
	CHECK(mtk_pcm_ring_write_s16(&r, in_frames, 50u) == 28u);
	CHECK(r.dropped_frames == 22u);

	/* Drain 128 valid + 32 extra -> verifies exact underrun silence fill */
	memset(dma_buf, 0x5Au, sizeof(dma_buf));
	CHECK(mtk_pcm_ring_drain_to_dma(&r, dma_buf, 64u, 0u, 64u) == 64u);
	CHECK(mtk_pcm_ring_drain_to_dma(&r, dma_buf, 64u, 0u, 64u) == 64u);
	memset(dma_buf, 0x5Au, sizeof(dma_buf));
	CHECK(mtk_pcm_ring_drain_to_dma(&r, dma_buf, 64u, 48u, 32u) == 0u);
	CHECK(r.underrun_frames == 32u);
	/* Frames [48..63] and [0..15] in dma_buf must all be zero silence */
	for (i = 0u; i < 32u; i++) {
		uint32_t idx = (48u + i) % 64u;
		const int16_t *s = (const int16_t *)(const void *)(dma_buf + (size_t)idx * 4u);
		CHECK(s[0] == 0 && s[1] == 0);
	}

	/* 24-bit Hi-Fi up-conversion test (S16_LE -> S24_LE << 8 with peak ceiling) */
	{
		uint8_t sw24[64 * 8];
		uint8_t dma24[64 * 8];
		mtk_pcm_ring_t r24;
		int16_t pair[2] = { 1000, -32768 };
		const int32_t *out;

		CHECK(mtk_pcm_ring_init(&r24, sw24, 64u, MTK_PCM_FMT_S24_LE, MTK_SAFE_PEAK_LIMIT_S24));
		CHECK(mtk_pcm_ring_write_s16(&r24, pair, 1u) == 1u);
		CHECK(mtk_pcm_ring_drain_to_dma(&r24, dma24, 64u, 0u, 1u) == 1u);
		out = (const int32_t *)(const void *)dma24;
		CHECK(out[0] == 1000 * 256);
		CHECK(out[1] == -MTK_SAFE_PEAK_LIMIT_S24);
	}

	return 1;
}

static int
test_mic_ring_priming_wraparound_and_skip(void)
{
	int16_t storage[8192];
	int16_t prod[1024];
	int16_t out[2048];
	mtk_mic_ring_t m;
	uint32_t i;

	CHECK(mtk_mic_ring_init(&m, storage, 8192u));

	/* Below RING_KEEP (1920): non-blocking read returns 0 and stays unprimed */
	for (i = 0u; i < 1000u; i++) {
		prod[i] = (int16_t)(i + 1u);
	}
	mtk_mic_ring_push_mono(&m, prod, 1000u);
	CHECK(mtk_mic_ring_read_nonblock(&m, out, 480u) == 0u);
	CHECK(!m.primed);

	/* Push another 1000 frames (total 2000 >= 1920): now primed and readable */
	for (i = 0u; i < 1000u; i++) {
		prod[i] = (int16_t)(1001u + i);
	}
	mtk_mic_ring_push_mono(&m, prod, 1000u);
	CHECK(mtk_mic_ring_read_nonblock(&m, out, 480u) == 480u);
	CHECK(m.primed);
	CHECK(out[0] == 1 && out[479] == 480);

	/* Push 6000 frames without reading -> exceeds RING_MOST (4800), skips oldest to RING_KEEP */
	for (i = 0u; i < 6u; i++) {
		int16_t stereo[2000];
		uint32_t j;
		for (j = 0u; j < 1000u; j++) {
			stereo[j * 2u] = (int16_t)(2001u + i * 1000u + j);
			stereo[j * 2u + 1u] = -9999;
		}
		mtk_mic_ring_push_stereo_ch0(&m, stereo, 1000u);
	}
	CHECK(mtk_mic_ring_read_nonblock(&m, out, 480u) == 480u);
	CHECK(m.skipped_frames > 0u);
	/* Verify monotonic sample continuity right at the newest (8000 - 1920 + 1 = 6081) */
	CHECK(out[0] == 6081 && out[479] == 6560);

	/* Drain past available -> dry_reads increments and unprimes */
	CHECK(mtk_mic_ring_read_nonblock(&m, out, 2000u) == 1440u);
	CHECK(m.dry_reads == 1u && !m.primed);

	return 1;
}

static int
test_cs43130_full_sequencer_and_pop_free_ramp(void)
{
	sim_cs43130_t sim_dac;
	mtk_cs43130_ctrl_t dac;
	mtk_audio_boot_cfg_t boot = mtk_audio_boot_cfg_default();
	mtk_cs43130_io_ops_t io = { sim_cs43130_read, sim_cs43130_write, sim_udelay, sim_cs43130_reset, &sim_dac };
	bool hp_in = false;
	uint32_t i;

	boot.meizu_audio = MTK_AUDIO_MODE_SAFE_HP;
	boot.meizu_hifi_dac = 1u;

	/* 1. Reject bogus Device ID before writing any control register */
	memset(&sim_dac, 0, sizeof(sim_dac));
	sim_cs43130_set_raw(&sim_dac, CS43130_REG_DEVID_AB, 0x99u);
	sim_cs43130_set_raw(&sim_dac, CS43130_REG_DEVID_CD, 0x13u);
	sim_cs43130_set_raw(&sim_dac, CS43130_REG_DEVID_E, 0x00u);
	CHECK(mtk_cs43130_init(&dac, &io, &boot, 26000000u, MTK_PCM_FMT_S16_LE) == -2);
	CHECK(dac.dev_id == 0x99130u);
	CHECK(sim_dac.write_count == 0u);

	/* 2. Valid CS43130 (0x43130) with 26 MHz XTAL -> 24.576 MHz PLL + 48 kHz I2S slave */
	sim_cs43130_seed_valid_chip(&sim_dac);
	CHECK(mtk_cs43130_init(&dac, &io, &boot, 26000000u, MTK_PCM_FMT_S24_LE) == 0);
	CHECK(dac.dev_id == 0x43130u && dac.rev_id == 0xA0u);
	CHECK(sim_dac.reset_toggles == 2u);
	CHECK(!dac.pll_bypass);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_CRYSTAL_SET) == CS43130_XTAL_IBIAS_PRO7);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_PLL_SET_5) == 0x3Cu);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_PLL_SET_7) == 121u);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_PLL_SET_1) == 0x01u);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_SYS_CLK_CTL_1) == CS43130_MCLK_SRC_PLL);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_SP_SRATE) == CS43130_ASP_SPRATE_48K);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_SP_BITSIZE) == CS43130_SP_BIT_SIZE_24);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_ASP_CLOCK_CONF) == CS43130_ASP_SLAVE_I2S_CLK);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_HP_OUT_CTL_1) ==
	      (CS43130_HP_OUT_FS_DEFAULT | CS43130_HP_OUT_IN_EN));
	CHECK(dac.hp_inserted && dac.hp_enabled && !dac.muted);
	/* Pop-free ramp from 0xFF down to 0x28 must have stepped smoothly (monotonically decreasing) */
	CHECK(dac.cur_vol_atten == CS43130_PCM_VOL_PRO7_DEFAULT);
	CHECK(dac.ramp_steps_executed >= 50u);
	CHECK(sim_dac.vol_a_hist_len > 10u);
	for (i = 1u; i < sim_dac.vol_a_hist_len; i++) {
		uint32_t prev = (uint32_t)sim_dac.vol_a_history[i - 1u];
		uint32_t curr = (uint32_t)sim_dac.vol_a_history[i];
		CHECK(curr <= prev);
		CHECK((prev - curr) <= 4u);
	}

	/* 3. Safe gain clamp: requesting 0 dB (below=0) MUST clamp to >= -8.0 dB (0x10) */
	CHECK(mtk_cs43130_set_volume_ramp(&dac, 0u, false) == 0);
	CHECK(dac.cur_vol_atten == CS43130_VOL_SAFE_MIN_ATTEN);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_PCM_VOL_A) == CS43130_VOL_SAFE_MIN_ATTEN);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_PCM_VOL_B) == CS43130_VOL_SAFE_MIN_ATTEN);

	/* 4. Pop-free mute ramps to 0xFF and sets MUTE_AB bits */
	CHECK(mtk_cs43130_set_volume_ramp(&dac, 0u, true) == 0);
	CHECK(dac.muted && dac.cur_vol_atten == CS43130_VOL_FULL_MUTE);
	CHECK((sim_cs43130_get_raw(&sim_dac, CS43130_REG_PCM_PATH_CTL_1) & CS43130_PCM_MUTE_AB) ==
	      CS43130_PCM_MUTE_AB);

	/* 5. HP unplug detection via INT_STATUS_1 */
	sim_cs43130_set_raw(&sim_dac, CS43130_REG_INT_STATUS_1, CS43130_INT1_HP_UNPLUG);
	CHECK(mtk_cs43130_detect_hp(&dac, &hp_in) == 0);
	CHECK(!hp_in && !dac.hp_inserted);

	/* 6. Direct 24.576 MHz external MCLK bypasses PLL */
	CHECK(mtk_cs43130_configure_pll(&dac, 24576000u, 24576000u) == 0);
	CHECK(dac.pll_bypass);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_PLL_SET_1) == 0x00u);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_SYS_CLK_CTL_1) == CS43130_MCLK_SRC_EXT);

	/* 7. Panic-safe quiesce powers down everything */
	mtk_cs43130_quiesce(&dac);
	CHECK(sim_cs43130_get_raw(&sim_dac, CS43130_REG_PWDN_CTL) == CS43130_PWDN_ALL_SAFE);
	CHECK(!dac.hp_enabled && dac.muted);

	return 1;
}

static int
test_tfa98xx_and_mt6351_safe_tables(void)
{
	sim_reg16_t sim_amp, sim_pmic;
	mtk_tfa98xx_ctrl_t amp;
	mtk_mt6351_codec_t pmic;
	mtk_audio_boot_cfg_t boot = mtk_audio_boot_cfg_default();
	mtk_reg16_io_ops_t amp_io = { sim_reg16_read, sim_reg16_write, sim_udelay, &sim_amp };
	mtk_reg16_io_ops_t pmic_io = { sim_reg16_read, sim_reg16_write, sim_udelay, &sim_pmic };

	memset(&sim_amp, 0, sizeof(sim_amp));
	memset(&sim_pmic, 0, sizeof(sim_pmic));
	sim_reg16_set_raw(&sim_amp, TFA98XX_REG_VERSION, 0x0092u);

	boot.meizu_audio = MTK_AUDIO_MODE_FULL;

	/* TFA98xx safe startup + clamped volume */
	CHECK(mtk_tfa98xx_init_safe(&amp, &amp_io, &boot) == 0);
	CHECK(amp.powered && amp.muted && amp.version == 0x0092u);
	CHECK(amp.cur_pga_code <= TFA98XX_SAFE_PGA_MAX_GAIN_CODE);
	/* Even requesting below=0 (max iOS volume) must clamp PGA <= safe ceiling */
	CHECK(mtk_tfa98xx_set_volume(&amp, 0u, false) == 0);
	CHECK(!amp.muted && amp.cur_pga_code == TFA98XX_SAFE_PGA_MAX_GAIN_CODE);
	CHECK(sim_reg16_get_raw(&sim_amp, TFA98XX_REG_PGA_GAIN) == TFA98XX_SAFE_PGA_MAX_GAIN_CODE);
	/* Quiet volume (below=320 -> -40 dB) lowers PGA cleanly */
	CHECK(mtk_tfa98xx_set_volume(&amp, 320u, false) == 0);
	CHECK(amp.cur_pga_code < TFA98XX_SAFE_PGA_MAX_GAIN_CODE);
	mtk_tfa98xx_quiesce(&amp);
	CHECK(sim_reg16_get_raw(&sim_amp, TFA98XX_REG_SYS_CTRL) ==
	      (TFA98XX_SYS_CTRL_PWDN | TFA98XX_SYS_CTRL_MUTE));

	/* MT6351 HP + Mic safe power-up & quiesce */
	memset(&pmic, 0, sizeof(pmic));
	pmic.io = pmic_io;
	pmic.boot = boot;
	CHECK(mtk_mt6351_enable_hp(&pmic) == 0);
	CHECK(sim_reg16_get_raw(&sim_pmic, MT6351_REG_ZCD_CON2) == MT6351_ZCD_HP_SAFE_DEFAULT);
	CHECK(sim_reg16_get_raw(&sim_pmic, MT6351_REG_AUDDEC_ANA_CON0) == 0xE09Fu);
	CHECK(mtk_mt6351_enable_mic(&pmic) == 0);
	CHECK(sim_reg16_get_raw(&sim_pmic, MT6351_REG_AUDENC_ANA_CON9) == 0x0001u);
	CHECK(pmic.hp_on && pmic.mic_on);
	mtk_mt6351_quiesce(&pmic);
	CHECK(sim_reg16_get_raw(&sim_pmic, MT6351_REG_ZCD_CON2) == MT6351_ZCD_HP_MUTE);
	CHECK(sim_reg16_get_raw(&sim_pmic, MT6351_REG_AUDENC_ANA_CON9) == 0x0000u);
	CHECK(!pmic.hp_on && !pmic.mic_on);

	return 1;
}

static int
test_hakios_audio_abi_compatibility(void)
{
	/* Mirror exact ABI of bsd/sys/hakios.audio.h */
	struct hakios_audio_volume_abi {
		uint32_t below;
		uint32_t muted;
	};
	mtk_audio_boot_cfg_t boot = mtk_audio_boot_cfg_default();
	struct hakios_audio_volume_abi v;

	CHECK(sizeof(struct hakios_audio_volume_abi) == 8u);
	CHECK(MTK_HAKIOS_AUDIO_RATE == 48000u);
	CHECK(MTK_HAKIOS_AUDIO_CHANNELS == 2u);
	CHECK(MTK_HAKIOS_AUDIO_FRAME_S16 == 4u);
	CHECK(MTK_HAKIOS_MIC_RATE == 48000u);
	CHECK(MTK_HAKIOS_MIC_CHANNELS == 1u);
	CHECK(MTK_HAKIOS_MIC_FRAME_S16 == 2u);

	/* 20.0 dB below = 160 eighths -> CS43130 0.5 dB step = 40 = 0x28 (exact PRO 7 DTB default!) */
	v.below = MTK_AUDIO_DB_EIGHTHS(20u);
	v.muted = 0u;
	CHECK(mtk_cs43130_below_to_atten(&boot, v.below) == CS43130_PCM_VOL_PRO7_DEFAULT);
	CHECK(mtk_audio_clamp_spk_below(&boot, 0u) == MTK_SAFE_SPK_MIN_BELOW_EIGHTHS);
	CHECK(mtk_audio_clamp_hp_below(&boot, 0u) == MTK_SAFE_HP_MIN_BELOW_EIGHTHS);

	return 1;
}

int
main(void)
{
	RUN_TEST(test_boot_arg_safety_gates);
	RUN_TEST(test_soc_register_offset_tables);
	RUN_TEST(test_afe_pro7_48k_and_irq_handling);
	RUN_TEST(test_afe_mx6_mt6797_hd_mode_and_smartpa_route);
	RUN_TEST(test_dl1_ring_wraparound_limiter_and_underrun);
	RUN_TEST(test_mic_ring_priming_wraparound_and_skip);
	RUN_TEST(test_cs43130_full_sequencer_and_pop_free_ramp);
	RUN_TEST(test_tfa98xx_and_mt6351_safe_tables);
	RUN_TEST(test_hakios_audio_abi_compatibility);

	printf("\nMZ08 Audio Test Summary: %d/%d tests passed (%d assertions)\n",
	       g_tests_passed, g_tests_run, g_assertions);
	return (g_tests_passed == g_tests_run) ? 0 : 1;
}

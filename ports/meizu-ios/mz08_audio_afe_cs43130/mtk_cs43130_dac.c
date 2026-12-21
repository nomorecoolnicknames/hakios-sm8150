/*
 * mtk_cs43130_dac.c
 *
 * XNU-8796 kernel module (bsd/dev/) for Meizu PRO 7 / MX6 external audio codecs:
 *   - PRO 7 Cirrus Logic CS43130 Hi-Fi DAC (I2C2 @ 0x11015000, addr 0x30, 0 bytes FW)
 *   - PRO 7 & MX6 NXP TFA98xx SmartPA (I2C2 addr 0x34, safe low-gain bypass mode)
 *   - MX6 MT6351 PMIC integrated audio codec (via PMIC Wrap pwrap 16-bit reg ops)
 *
 * Boot-arg safety gates (all default to 0 -> ZERO hardware writes):
 *   meizu_audio=0|1|2   (0=off, 1=HP+Mic safe, 2=Full incl. clamped SmartPA)
 *   meizu_hifi_dac=0|1  (0=CS43130 writes blocked, 1=enable CS43130 when meizu_audio>=1)
 */

#include "mtk_meizu_audio_logic.h"

#if defined(MTK_MEIZU_XNU_STANDALONE_BUILD)
#include <stddef.h>
#include <stdint.h>
typedef uintptr_t vm_offset_t;
typedef size_t    vm_size_t;
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void        delay(int usec);
extern int         printf(const char *fmt, ...);
#else
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
#endif

/* =========================================================================
 * Minimal MediaTek AP I2C2 Master MMIO (MT6757 @ 0x11015000 / MT6797 @ 0x11013000)
 * Standard MediaTek I2C v1 register layout (MT65xx/MT6757/MT6797).
 * ========================================================================= */

#define MTK_I2C_REG_DATA_PORT           0x00u
#define MTK_I2C_REG_SLAVE_ADDR          0x04u
#define MTK_I2C_REG_INTR_MASK           0x08u
#define MTK_I2C_REG_INTR_STAT           0x0Cu
#define MTK_I2C_REG_CONTROL             0x10u
#define MTK_I2C_REG_TRANSFER_LEN        0x14u
#define MTK_I2C_REG_TRANSAC_LEN         0x18u
#define MTK_I2C_REG_START               0x24u
#define MTK_I2C_REG_FIFO_ADDR_CLR       0x38u
#define MTK_I2C_REG_SOFTRESET           0x50u
#define MTK_I2C_REG_TRANSFER_LEN_AUX    0x6Cu

#define MTK_I2C_CTL_RS_STOP             (1u << 1)
#define MTK_I2C_CTL_ACKERR_DET_EN       (1u << 5)
#define MTK_I2C_CTL_DIR_CHANGE          (1u << 4)
#define MTK_I2C_INTR_TRANSAC_COMP       (1u << 0)
#define MTK_I2C_INTR_ACKERR             (1u << 1)
#define MTK_I2C_INTR_HS_NACKERR         (1u << 2)
#define MTK_I2C_POLL_LIMIT              2000u

static vm_offset_t        g_i2c2_va;
static mtk_cs43130_ctrl_t g_cs43130;
static mtk_tfa98xx_ctrl_t g_tfa98xx;
static mtk_mt6351_codec_t g_mt6351;
static mtk_audio_boot_cfg_t g_codec_boot;

static inline uint32_t
i2c2_read32(uint32_t off)
{
	volatile uint32_t *reg = (volatile uint32_t *)(g_i2c2_va + off);
	uint32_t v = *reg;
#if defined(__aarch64__)
	__asm__ volatile("dsb ld" ::: "memory");
#endif
	return v;
}

static inline void
i2c2_write32(uint32_t off, uint32_t val)
{
	volatile uint32_t *reg = (volatile uint32_t *)(g_i2c2_va + off);
#if defined(__aarch64__)
	__asm__ volatile("dsb st" ::: "memory");
#endif
	*reg = val;
#if defined(__aarch64__)
	__asm__ volatile("dsb st" ::: "memory");
#endif
}

static void
codec_udelay(void *ctx, uint32_t us)
{
	(void)ctx;
	if (us > 0u) {
		delay((int)us);
	}
}

/*
 * Perform an I2C write or write-then-read transaction on MediaTek I2C2.
 * Strictly blocked if meizu_audio == 0 or I2C2 is unmapped.
 */
static int
mtk_i2c2_xfer(uint8_t addr7, const uint8_t *tx, uint32_t tx_len,
	      uint8_t *rx, uint32_t rx_len)
{
	uint32_t i, stat = 0u, ctl;

	if (g_i2c2_va == 0u || !mtk_audio_afe_writes_allowed(&g_codec_boot)) {
		return -1;
	}
	if (tx == NULL || tx_len == 0u || tx_len > 8u || rx_len > 8u) {
		return -2;
	}

	i2c2_write32(MTK_I2C_REG_FIFO_ADDR_CLR, 0x01u);
	i2c2_write32(MTK_I2C_REG_INTR_STAT, 0xFFu);

	if (rx != NULL && rx_len > 0u) {
		/* Combined repeated-start write-then-read */
		ctl = MTK_I2C_CTL_ACKERR_DET_EN | MTK_I2C_CTL_RS_STOP | MTK_I2C_CTL_DIR_CHANGE;
		i2c2_write32(MTK_I2C_REG_CONTROL, ctl);
		i2c2_write32(MTK_I2C_REG_SLAVE_ADDR, (uint32_t)(addr7 << 1));
		i2c2_write32(MTK_I2C_REG_TRANSFER_LEN, tx_len);
		i2c2_write32(MTK_I2C_REG_TRANSFER_LEN_AUX, rx_len);
		i2c2_write32(MTK_I2C_REG_TRANSAC_LEN, 2u);
	} else {
		ctl = MTK_I2C_CTL_ACKERR_DET_EN;
		i2c2_write32(MTK_I2C_REG_CONTROL, ctl);
		i2c2_write32(MTK_I2C_REG_SLAVE_ADDR, (uint32_t)(addr7 << 1));
		i2c2_write32(MTK_I2C_REG_TRANSFER_LEN, tx_len);
		i2c2_write32(MTK_I2C_REG_TRANSAC_LEN, 1u);
	}

	for (i = 0u; i < tx_len; i++) {
		i2c2_write32(MTK_I2C_REG_DATA_PORT, tx[i]);
	}
	i2c2_write32(MTK_I2C_REG_START, 0x01u);

	for (i = 0u; i < MTK_I2C_POLL_LIMIT; i++) {
		stat = i2c2_read32(MTK_I2C_REG_INTR_STAT);
		if ((stat & (MTK_I2C_INTR_TRANSAC_COMP | MTK_I2C_INTR_ACKERR |
			     MTK_I2C_INTR_HS_NACKERR)) != 0u) {
			break;
		}
		delay(10);
	}
	i2c2_write32(MTK_I2C_REG_INTR_STAT, stat);

	if ((stat & MTK_I2C_INTR_TRANSAC_COMP) == 0u ||
	    (stat & (MTK_I2C_INTR_ACKERR | MTK_I2C_INTR_HS_NACKERR)) != 0u) {
		i2c2_write32(MTK_I2C_REG_SOFTRESET, 0x01u);
		return -3;
	}

	if (rx != NULL && rx_len > 0u) {
		for (i = 0u; i < rx_len; i++) {
			rx[i] = (uint8_t)(i2c2_read32(MTK_I2C_REG_DATA_PORT) & 0xFFu);
		}
	}
	return 0;
}

/* =========================================================================
 * CS43130 32-bit Big-Endian Register Address (24-bit reg + 8-bit pad) / 8-bit Val
 * ========================================================================= */

static int
cs43130_i2c_read(void *ctx, uint32_t reg24, uint8_t *val)
{
	uint8_t hdr[4];
	(void)ctx;
	if (val == NULL) {
		return -1;
	}
	hdr[0] = (uint8_t)((reg24 >> 24) & 0xFFu);
	hdr[1] = (uint8_t)((reg24 >> 16) & 0xFFu);
	hdr[2] = (uint8_t)((reg24 >> 8) & 0xFFu);
	hdr[3] = (uint8_t)(reg24 & 0xFFu);
	return mtk_i2c2_xfer(CS43130_I2C_ADDR, hdr, 4u, val, 1u);
}

static int
cs43130_i2c_write(void *ctx, uint32_t reg24, uint8_t val)
{
	uint8_t buf[5];
	(void)ctx;
	if (!mtk_audio_hifi_dac_writes_allowed(&g_codec_boot)) {
		return -10;
	}
	buf[0] = (uint8_t)((reg24 >> 24) & 0xFFu);
	buf[1] = (uint8_t)((reg24 >> 16) & 0xFFu);
	buf[2] = (uint8_t)((reg24 >> 8) & 0xFFu);
	buf[3] = (uint8_t)(reg24 & 0xFFu);
	buf[4] = val;
	return mtk_i2c2_xfer(CS43130_I2C_ADDR, buf, 5u, NULL, 0u);
}

/* TFA98xx 8-bit Register Address / 16-bit Big-Endian Value (addr 0x34) */
static int
tfa98xx_i2c_read16(void *ctx, uint32_t reg, uint16_t *val)
{
	uint8_t tx = (uint8_t)(reg & 0xFFu);
	uint8_t rx[2] = { 0u, 0u };
	int rc;
	(void)ctx;
	if (val == NULL) {
		return -1;
	}
	rc = mtk_i2c2_xfer(TFA98XX_I2C_ADDR, &tx, 1u, rx, 2u);
	if (rc == 0) {
		*val = (uint16_t)(((uint16_t)rx[0] << 8) | rx[1]);
	}
	return rc;
}

static int
tfa98xx_i2c_write16(void *ctx, uint32_t reg, uint16_t val)
{
	uint8_t buf[3];
	(void)ctx;
	if (!mtk_audio_smartpa_writes_allowed(&g_codec_boot)) {
		return -10;
	}
	buf[0] = (uint8_t)(reg & 0xFFu);
	buf[1] = (uint8_t)((val >> 8) & 0xFFu);
	buf[2] = (uint8_t)(val & 0xFFu);
	return mtk_i2c2_xfer(TFA98XX_I2C_ADDR, buf, 3u, NULL, 0u);
}

/* =========================================================================
 * Public Kernel Entry Points (called by mtk_meizu_afe.c)
 * ========================================================================= */

int mtk_meizu_codecs_init(mtk_afe_soc_t soc, const mtk_audio_boot_cfg_t *boot,
			  mtk_pcm_format_t fmt, const mtk_reg16_io_ops_t *pwrap_ops);
void mtk_meizu_codecs_apply_volume(uint32_t below_eighths, bool muted);
bool mtk_meizu_cs43130_hp_present(void);
void mtk_meizu_codecs_quiesce(void);

int
mtk_meizu_codecs_init(mtk_afe_soc_t soc, const mtk_audio_boot_cfg_t *boot,
		      mtk_pcm_format_t fmt, const mtk_reg16_io_ops_t *pwrap_ops)
{
	const mtk_afe_reg_table_t *regs = mtk_afe_get_reg_table(soc);
	int rc = 0;

	if (boot == NULL || !mtk_audio_afe_writes_allowed(boot)) {
		return 0; /* Boot-arg gated off: zero hardware access */
	}
	g_codec_boot = *boot;

	if (g_i2c2_va == 0u) {
		g_i2c2_va = ml_io_map((vm_offset_t)regs->i2c2_phys_base, 0x1000u);
		if (g_i2c2_va == 0u) {
			printf("mtk-audio: failed to map I2C2 @ 0x%x\n", regs->i2c2_phys_base);
			return -1;
		}
	}

	/* 1. PRO 7 Cirrus Logic CS43130 Hi-Fi DAC (0 bytes firmware, gated on meizu_hifi_dac=1) */
	if (soc == MTK_AFE_SOC_MT6757 && mtk_audio_hifi_dac_writes_allowed(boot)) {
		mtk_cs43130_io_ops_t dac_io;
		dac_io.read_reg = cs43130_i2c_read;
		dac_io.write_reg = cs43130_i2c_write;
		dac_io.udelay = codec_udelay;
		dac_io.set_reset_gpio = NULL; /* Bootloader leaves reset released or handled by GPIO */
		dac_io.ctx = NULL;

		rc = mtk_cs43130_init(&g_cs43130, &dac_io, boot, 26000000u, fmt);
		if (rc == 0) {
			printf("mtk-audio: CS43130 Hi-Fi DAC ready (id=0x%05x rev=0x%02x hp=%d)\n",
			       g_cs43130.dev_id, g_cs43130.rev_id, g_cs43130.hp_inserted ? 1 : 0);
		} else {
			printf("mtk-audio: CS43130 init failed (%d, devid=0x%05x)\n",
			       rc, g_cs43130.dev_id);
		}
	}

	/* 2. MX6 MT6351 PMIC Codec over pwrap (HP + Main Mic, 0 bytes firmware) */
	if (soc == MTK_AFE_SOC_MT6797 && pwrap_ops != NULL && pwrap_ops->write16 != NULL) {
		memset(&g_mt6351, 0, sizeof(g_mt6351));
		g_mt6351.io = *pwrap_ops;
		g_mt6351.boot = *boot;
		(void)mtk_mt6351_enable_hp(&g_mt6351);
		(void)mtk_mt6351_enable_mic(&g_mt6351);
		printf("mtk-audio: MT6351 PMIC codec enabled (HP + MICBIAS0)\n");
	}

	/* 3. NXP TFA98xx SmartPA (I2C2 0x34): strictly gated on meizu_audio=2 */
	if (mtk_audio_smartpa_writes_allowed(boot)) {
		mtk_reg16_io_ops_t amp_io;
		amp_io.read16 = tfa98xx_i2c_read16;
		amp_io.write16 = tfa98xx_i2c_write16;
		amp_io.udelay = codec_udelay;
		amp_io.ctx = NULL;

		if (mtk_tfa98xx_init_safe(&g_tfa98xx, &amp_io, boot) == 0) {
			printf("mtk-audio: TFA98xx SmartPA ready in safe bypass (ver=0x%04x pga=%u)\n",
			       g_tfa98xx.version, g_tfa98xx.cur_pga_code);
		} else {
			printf("mtk-audio: TFA98xx SmartPA probe skipped/failed (staying muted)\n");
		}
	}

	return rc;
}

void
mtk_meizu_codecs_apply_volume(uint32_t below_eighths, bool muted)
{
	if (g_cs43130.initialized) {
		(void)mtk_cs43130_set_volume_ramp(&g_cs43130, below_eighths, muted);
	}
	if (g_tfa98xx.powered) {
		(void)mtk_tfa98xx_set_volume(&g_tfa98xx, below_eighths, muted);
	}
}

bool
mtk_meizu_cs43130_hp_present(void)
{
	bool present = false;
	if (!g_cs43130.initialized) {
		return false;
	}
	(void)mtk_cs43130_detect_hp(&g_cs43130, &present);
	return present;
}

void
mtk_meizu_codecs_quiesce(void)
{
	mtk_tfa98xx_quiesce(&g_tfa98xx);
	mtk_cs43130_quiesce(&g_cs43130);
	mtk_mt6351_quiesce(&g_mt6351);
}

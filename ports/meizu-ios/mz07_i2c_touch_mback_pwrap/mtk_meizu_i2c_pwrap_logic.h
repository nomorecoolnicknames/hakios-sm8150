/*
 * mtk_meizu_i2c_pwrap_logic.h
 *
 * Pure freestanding C11 hardware logic for MediaTek Meizu PRO 7 Standard
 * (MT6757CD + MT6355) and Meizu MX6 (MT6797 + MT6351) on HakiOS / XNU-8796:
 *   1. MediaTek mt65xx_i2c polled-PIO master (V1 MT6757/MT6797 + V2 table)
 *   2. MediaTek PWRAP WACS2 master (READ-ONLY by default, shared lock, no
 *      uncontrolled regulator/voltage writes)
 *   3. PRO 7S Main Touch (ST FTS @ I2C4 0x49, 1080x1920, 0x85/0x86 8B FIFO)
 *   4. PRO 7S Rear Touch (FocalTech sub_fts @ I2C4 0x38, 240x536, 0xD3 wake)
 *   5. MX6 Touch (FocalTech FT8716 @ I2C4 0x38 & Synaptics DSX F12 @ 0x20)
 *   6. mBack Physical Home Button (HAKIOS_BUTTON_HOME = 4, 0 TEE!) + Power/Vol
 *      keys debounce + optional DRV2604/DRV2605 LRA haptic click (opt-in)
 *   7. BQ27532 fuel gauge + BQ25892 charger + MT6355/MT6351 PMIC AUXADC/CHRDET
 *
 * Compiles cleanly under both XNU (-DKERNEL) and host C11 (-std=c11 -Wpedantic
 * -Wall -Wextra -Werror). No libc headers required.
 */

#ifndef MTK_MEIZU_I2C_PWRAP_LOGIC_H
#define MTK_MEIZU_I2C_PWRAP_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Common Error Codes (POSIX-compatible, freestanding)
 * ========================================================================= */

#define MZ07_OK            0
#define MZ07_ERR_PERM     (-1)   /* EPERM: write blocked by safety gate */
#define MZ07_ERR_IO       (-5)   /* EIO: bus or protocol failure */
#define MZ07_ERR_NXIO     (-6)   /* ENXIO: I2C NACK / ACKERR */
#define MZ07_ERR_BUSY     (-16)  /* EBUSY: controller or FSM busy */
#define MZ07_ERR_NODEV    (-19)  /* ENODEV: unexpected chip ID */
#define MZ07_ERR_INVAL    (-22)  /* EINVAL: invalid argument or bounds */
#define MZ07_ERR_TIMEDOUT (-110) /* ETIMEDOUT: poll loop exhausted */

/* =========================================================================
 * HakiOS / Redwood Input ABI Constants
 * Matches xnu/files/bsd/sys/redwood_input.h and hakios.input.h
 * ========================================================================= */

#define MZ07_TOUCH_DOWN        1u
#define MZ07_TOUCH_MOVE        2u
#define MZ07_TOUCH_UP          3u
#define MZ07_BUTTON_DOWN       4u
#define MZ07_BUTTON_UP         5u

#define MZ07_BUTTON_LOCK       1u /* HAKIOS_BUTTON_LOCK / REDWOOD_BUTTON_LOCK */
#define MZ07_BUTTON_VOL_UP     2u /* HAKIOS_BUTTON_VOLUME_UP */
#define MZ07_BUTTON_VOL_DOWN   3u /* HAKIOS_BUTTON_VOLUME_DOWN */
#define MZ07_BUTTON_HOME       4u /* HAKIOS_BUTTON_HOME (mBack physical click) */

#define MZ07_COORD_MAX         65535u
#define MZ07_MAX_FINGERS       10u

/* Platform IDs */
typedef enum {
	MZ07_PLATFORM_NONE  = 0,
	MZ07_PLATFORM_PRO7S = 1, /* Meizu PRO 7 Standard: MT6757CD + MT6355 */
	MZ07_PLATFORM_MX6   = 2  /* Meizu MX6: MT6797 + MT6351 */
} mz07_platform_t;

/* =========================================================================
 * Verified Physical Base Addresses (from stock DTBs)
 * ========================================================================= */

/* Shared SoC peripheral bases (identical on MT6757CD and MT6797) */
#define MZ07_PWRAP_PHYS          0x1000D000ULL
#define MZ07_PWRAP_SIZE          0x1000u
#define MZ07_KPD_PHYS            0x10010000ULL
#define MZ07_KPD_SIZE            0x1000u

/* PRO 7S (MT6757CD) verified I2C controller bases from pro7s-stock-boot-dtb.dts */
#define MZ07_PRO7S_I2C0_PHYS     0x11007000ULL /* id=0, 400kHz: DRV2604 @ 0x5A */
#define MZ07_PRO7S_I2C3_PHYS     0x11011000ULL /* id=3 (DT node i2c@1100f000, reg=0x11011000!): BQ27532 @ 0x55 */
#define MZ07_PRO7S_I2C4_PHYS     0x11017000ULL /* id=4, 400kHz: ST FTS @ 0x49, Rear sub_fts @ 0x38 */
#define MZ07_PRO7S_I2C5_PHYS     0x1100F000ULL /* id=5 (DT node i2c@11011000, reg=0x1100f000!) */

/* MX6 (MT6797) verified I2C controller bases from mx6-stock-boot-dtb.dts */
#define MZ07_MX6_I2C0_PHYS       0x11007000ULL /* id=0, 100kHz: BQ25892 @ 0x6B, BQ27532 @ 0x55 */
#define MZ07_MX6_I2C4_PHYS       0x11011000ULL /* id=4, 400kHz: FT8716 @ 0x38 / Synaptics @ 0x20 */
#define MZ07_MX6_I2C5_PHYS       0x1101C000ULL /* id=5, 400kHz: DRV2605 @ 0x5A, BQ25892 sub @ 0x6B */

#define MZ07_I2C_MMIO_SIZE       0x1000u

/* 7-bit I2C slave addresses (verified from stock DTBs and lab-host drivers) */
#define MZ07_I2C_ADDR_ST_FTS     0x49u /* PRO 7S main touch (ST FingerTipS, chip 0x3980) */
#define MZ07_I2C_ADDR_SUB_FTS    0x38u /* PRO 7S rear touch (FocalTech sub_fts, 240x536) */
#define MZ07_I2C_ADDR_FT8716     0x38u /* MX6 FocalTech FT8716 TDDI */
#define MZ07_I2C_ADDR_SYNAPTICS  0x20u /* MX6 Synaptics DSX RMI4 (cap_touch@20) */
#define MZ07_I2C_ADDR_BQ27532    0x55u /* TI BQ27532 fuel gauge (PRO 7S I2C3, MX6 I2C0) */
#define MZ07_I2C_ADDR_BQ25892    0x6Bu /* TI BQ25892 charger (MX6 I2C0 main & I2C5 sub) */
#define MZ07_I2C_ADDR_DRV260X    0x5Au /* TI DRV2604 (PRO 7S I2C0) / DRV2605 (MX6 I2C5) */

/* =========================================================================
 * SECTION 1: MediaTek mt65xx_i2c Polled-PIO Master
 *
 * Verified against:
 *   pro7s-kernel-lts44/drivers/i2c/busses/i2c-mtk.h:144-169
 *   pro7s-kernel-lts44/drivers/i2c/busses/i2c-mt65xx.c:108-133
 *   meizu_mx6_m95/kernel/m685/drivers/i2c/busses/i2c-mtk.h:140-164
 *
 * Both MT6757CD (PRO 7S) and MT6797 (MX6) use MTK I2C V1 register offsets.
 * A V2 table (MT8183/MT6765+) is also included for architectural contrast.
 * ========================================================================= */

#define MZ07_I2C_HS_NACKERR          (1u << 2)
#define MZ07_I2C_ACKERR              (1u << 1)
#define MZ07_I2C_TRANSAC_COMP        (1u << 0)
#define MZ07_I2C_INTR_ALL            (MZ07_I2C_HS_NACKERR | MZ07_I2C_ACKERR | MZ07_I2C_TRANSAC_COMP)

#define MZ07_I2C_TRANSAC_START       (1u << 0)
#define MZ07_I2C_SOFT_RST            0x0001u
#define MZ07_I2C_FIFO_ADDR_CLR       0x0001u
#define MZ07_I2C_IO_OPEN_DRAIN       0x0003u
#define MZ07_I2C_IO_PUSH_PULL        0x0000u
#define MZ07_I2C_DELAY_LEN_DEF       0x0002u
#define MZ07_I2C_ST_START_CON        0x8001u
#define MZ07_I2C_FS_START_CON        0x1800u
#define MZ07_I2C_MT6757_EXT_CONF     0x0201u /* mt6757_compat.ext_time_config (i2c-mtk.c:1295) */
#define MZ07_I2C_DCM_DISABLE         0x0000u

/* CONTROL register bits (i2c-mtk.h:75-83) */
#define MZ07_I2C_CTRL_RS             (1u << 1) /* repeated start instead of STOP */
#define MZ07_I2C_CTRL_DMA_EN         (1u << 2)
#define MZ07_I2C_CTRL_CLK_EXT_EN     (1u << 3)
#define MZ07_I2C_CTRL_DIR_CHANGE     (1u << 4) /* write-then-read direction change */
#define MZ07_I2C_CTRL_ACKERR_DET_EN  (1u << 5)
#define MZ07_I2C_CTRL_LEN_CHANGE     (1u << 6)

#define MZ07_I2C_PIO_FIFO_DEPTH      8u /* MT6757/MT6797 hardware PIO FIFO size in bytes */

typedef struct {
	uint16_t data_port;
	uint16_t slave_addr;
	uint16_t intr_mask;
	uint16_t intr_stat;
	uint16_t control;
	uint16_t transfer_len;
	uint16_t transac_len;
	uint16_t delay_len;
	uint16_t timing;
	uint16_t start;
	uint16_t ext_conf;
	uint16_t fifo_stat;
	uint16_t fifo_thresh;
	uint16_t fifo_addr_clr;
	uint16_t io_config;
	uint16_t hs;
	uint16_t softreset;
	uint16_t dcm_en;
	uint16_t debugstat;
	uint16_t transfer_len_aux;
	uint16_t clock_div; /* 0xFFFF if absent on variant */
} mz07_i2c_regs_t;

/* V1 layout: verified identical on MT6757CD (PRO 7S) and MT6797 (MX6) */
static const mz07_i2c_regs_t MZ07_I2C_REGS_V1_MT6757 = {
	.data_port        = 0x00u,
	.slave_addr       = 0x04u,
	.intr_mask        = 0x08u,
	.intr_stat        = 0x0Cu,
	.control          = 0x10u,
	.transfer_len     = 0x14u,
	.transac_len      = 0x18u,
	.delay_len        = 0x1Cu,
	.timing           = 0x20u,
	.start            = 0x24u,
	.ext_conf         = 0x28u,
	.fifo_stat        = 0x30u,
	.fifo_thresh      = 0x34u,
	.fifo_addr_clr    = 0x38u,
	.io_config        = 0x40u,
	.hs               = 0x48u,
	.softreset        = 0x50u,
	.dcm_en           = 0x54u,
	.debugstat        = 0x64u,
	.transfer_len_aux = 0x6Cu,
	.clock_div        = 0x70u,
};

static const mz07_i2c_regs_t MZ07_I2C_REGS_V1_MT6797 = {
	.data_port        = 0x00u,
	.slave_addr       = 0x04u,
	.intr_mask        = 0x08u,
	.intr_stat        = 0x0Cu,
	.control          = 0x10u,
	.transfer_len     = 0x14u,
	.transac_len      = 0x18u,
	.delay_len        = 0x1Cu,
	.timing           = 0x20u,
	.start            = 0x24u,
	.ext_conf         = 0x28u,
	.fifo_stat        = 0x30u,
	.fifo_thresh      = 0x34u,
	.fifo_addr_clr    = 0x38u,
	.io_config        = 0x40u,
	.hs               = 0x48u,
	.softreset        = 0x50u,
	.dcm_en           = 0x54u,
	.debugstat        = 0x64u,
	.transfer_len_aux = 0x6Cu,
	.clock_div        = 0xFFFFu, /* absent in mt6797 i2c-mtk.h:140-164 */
};

/* V2 layout (MT8183/MT6765/MT6768 newer IP, NOT used on MT6757/MT6797) */
static const mz07_i2c_regs_t MZ07_I2C_REGS_V2_NEWER = {
	.data_port        = 0x00u,
	.slave_addr       = 0x04u,
	.intr_mask        = 0x08u,
	.intr_stat        = 0x0Cu,
	.control          = 0x10u,
	.transfer_len     = 0x14u,
	.transac_len      = 0x18u,
	.delay_len        = 0x1Cu,
	.timing           = 0x20u,
	.start            = 0x24u,
	.ext_conf         = 0x28u,
	.fifo_stat        = 0xF4u, /* moved in V2 */
	.fifo_thresh      = 0xF8u, /* moved in V2 */
	.fifo_addr_clr    = 0x38u,
	.io_config        = 0x40u,
	.hs               = 0x48u,
	.softreset        = 0x50u,
	.dcm_en           = 0x54u,
	.debugstat        = 0xE0u, /* moved in V2 */
	.transfer_len_aux = 0x6Cu,
	.clock_div        = 0x70u,
};

typedef uint16_t (*mz07_mmio_rd16_fn)(void *ctx, uint32_t offset);
typedef void (*mz07_mmio_wr16_fn)(void *ctx, uint32_t offset, uint16_t val);
typedef void (*mz07_udelay_fn)(void *ctx, uint32_t us);

typedef struct {
	const mz07_i2c_regs_t *regs;
	void *ctx;
	mz07_mmio_rd16_fn rd16;
	mz07_mmio_wr16_fn wr16;
	mz07_udelay_fn udelay; /* optional, may be NULL */
	uint32_t speed_hz;     /* 100000 or 400000 */
	uint16_t timing_reg;   /* preserved or precomputed (e.g. 0x0013) */
	uint16_t ext_conf_fs;  /* 0x0201 on MT6757, 0x1800 on MT6797 */
	bool use_push_pull;
	uint32_t poll_limit;   /* max poll iterations (e.g. 50000) */
} mz07_i2c_bus_t;

static inline void
mz07_i2c_reset(const mz07_i2c_bus_t *bus)
{
	if (!bus || !bus->regs || !bus->wr16) {
		return;
	}
	bus->wr16(bus->ctx, bus->regs->intr_mask, 0u);
	bus->wr16(bus->ctx, bus->regs->intr_stat, (uint16_t)MZ07_I2C_INTR_ALL);
	bus->wr16(bus->ctx, bus->regs->softreset, MZ07_I2C_SOFT_RST);
	bus->wr16(bus->ctx, bus->regs->fifo_addr_clr, MZ07_I2C_FIFO_ADDR_CLR);
	bus->wr16(bus->ctx, bus->regs->io_config,
	    bus->use_push_pull ? MZ07_I2C_IO_PUSH_PULL : MZ07_I2C_IO_OPEN_DRAIN);
	bus->wr16(bus->ctx, bus->regs->dcm_en, MZ07_I2C_DCM_DISABLE);
}

static inline int
mz07_i2c_poll_complete(const mz07_i2c_bus_t *bus, uint16_t *out_stat)
{
	uint32_t limit = bus->poll_limit ? bus->poll_limit : 50000u;
	uint16_t stat = 0u;

	for (uint32_t i = 0; i < limit; i++) {
		stat = bus->rd16(bus->ctx, bus->regs->intr_stat);
		if ((stat & MZ07_I2C_INTR_ALL) != 0u) {
			/* W1C interrupt status */
			bus->wr16(bus->ctx, bus->regs->intr_stat, (uint16_t)(stat & MZ07_I2C_INTR_ALL));
			if (out_stat) {
				*out_stat = stat;
			}
			if ((stat & (MZ07_I2C_ACKERR | MZ07_I2C_HS_NACKERR)) != 0u) {
				mz07_i2c_reset(bus);
				return MZ07_ERR_NXIO;
			}
			if ((stat & MZ07_I2C_TRANSAC_COMP) != 0u) {
				return MZ07_OK;
			}
		}
		if (bus->udelay) {
			bus->udelay(bus->ctx, 2u);
		}
	}
	if (out_stat) {
		*out_stat = stat;
	}
	mz07_i2c_reset(bus);
	return MZ07_ERR_TIMEDOUT;
}

static inline void
mz07_i2c_prepare_common(const mz07_i2c_bus_t *bus, uint16_t ctrl_flags, uint16_t slave_rw)
{
	uint16_t ext_conf = (bus->speed_hz <= 100000u)
	    ? MZ07_I2C_ST_START_CON
	    : (bus->ext_conf_fs ? bus->ext_conf_fs : MZ07_I2C_FS_START_CON);

	bus->wr16(bus->ctx, bus->regs->intr_mask, 0u);
	bus->wr16(bus->ctx, bus->regs->intr_stat, (uint16_t)MZ07_I2C_INTR_ALL);
	bus->wr16(bus->ctx, bus->regs->fifo_addr_clr, MZ07_I2C_FIFO_ADDR_CLR);
	bus->wr16(bus->ctx, bus->regs->control,
	    (uint16_t)(MZ07_I2C_CTRL_ACKERR_DET_EN | MZ07_I2C_CTRL_CLK_EXT_EN | ctrl_flags));
	bus->wr16(bus->ctx, bus->regs->ext_conf, ext_conf);
	if ((ctrl_flags & MZ07_I2C_CTRL_RS) == 0u) {
		bus->wr16(bus->ctx, bus->regs->delay_len, MZ07_I2C_DELAY_LEN_DEF);
	}
	bus->wr16(bus->ctx, bus->regs->io_config,
	    bus->use_push_pull ? MZ07_I2C_IO_PUSH_PULL : MZ07_I2C_IO_OPEN_DRAIN);
	if (bus->timing_reg != 0u) {
		bus->wr16(bus->ctx, bus->regs->timing, bus->timing_reg);
	}
	bus->wr16(bus->ctx, bus->regs->hs, 0u);
	bus->wr16(bus->ctx, bus->regs->slave_addr, slave_rw);
}

/* Single polled-PIO write (1..MZ07_I2C_PIO_FIFO_DEPTH bytes) */
static inline int
mz07_i2c_write(const mz07_i2c_bus_t *bus, uint8_t addr7, const uint8_t *tx, size_t len)
{
	if (!bus || !bus->regs || !bus->rd16 || !bus->wr16 || !tx ||
	    addr7 > 0x7Fu || len == 0u || len > MZ07_I2C_PIO_FIFO_DEPTH) {
		return MZ07_ERR_INVAL;
	}

	mz07_i2c_prepare_common(bus, 0u, (uint16_t)((uint16_t)addr7 << 1));
	bus->wr16(bus->ctx, bus->regs->transfer_len, (uint16_t)len);
	bus->wr16(bus->ctx, bus->regs->transac_len, 1u);

	for (size_t i = 0; i < len; i++) {
		bus->wr16(bus->ctx, bus->regs->data_port, (uint16_t)tx[i]);
	}
	bus->wr16(bus->ctx, bus->regs->start, MZ07_I2C_TRANSAC_START);

	return mz07_i2c_poll_complete(bus, NULL);
}

/* Single polled-PIO read (1..MZ07_I2C_PIO_FIFO_DEPTH bytes) */
static inline int
mz07_i2c_read(const mz07_i2c_bus_t *bus, uint8_t addr7, uint8_t *rx, size_t len)
{
	int rc;

	if (!bus || !bus->regs || !bus->rd16 || !bus->wr16 || !rx ||
	    addr7 > 0x7Fu || len == 0u || len > MZ07_I2C_PIO_FIFO_DEPTH) {
		return MZ07_ERR_INVAL;
	}

	mz07_i2c_prepare_common(bus, 0u, (uint16_t)(((uint16_t)addr7 << 1) | 1u));
	bus->wr16(bus->ctx, bus->regs->transfer_len, (uint16_t)len);
	bus->wr16(bus->ctx, bus->regs->transac_len, 1u);
	bus->wr16(bus->ctx, bus->regs->start, MZ07_I2C_TRANSAC_START);

	rc = mz07_i2c_poll_complete(bus, NULL);
	if (rc != MZ07_OK) {
		return rc;
	}
	for (size_t i = 0; i < len; i++) {
		rx[i] = (uint8_t)(bus->rd16(bus->ctx, bus->regs->data_port) & 0xFFu);
	}
	return MZ07_OK;
}

/*
 * Combined write-then-read with Repeated START (I2C_MASTER_WRRD).
 * Uses CONTROL = RS | DIR_CHANGE, TRANSFER_LEN = tx_len,
 * TRANSFER_LEN_AUX = rx_len, TRANSAC_LEN = 2 (i2c-mtk.c:707-752).
 * Both tx_len and rx_len fit in the 8-byte PIO FIFO per transaction.
 */
static inline int
mz07_i2c_wrrd(const mz07_i2c_bus_t *bus, uint8_t addr7,
    const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len)
{
	int rc;

	if (!bus || !bus->regs || !bus->rd16 || !bus->wr16 || !tx || !rx ||
	    addr7 > 0x7Fu ||
	    tx_len == 0u || tx_len > MZ07_I2C_PIO_FIFO_DEPTH ||
	    rx_len == 0u || rx_len > MZ07_I2C_PIO_FIFO_DEPTH) {
		return MZ07_ERR_INVAL;
	}

	mz07_i2c_prepare_common(bus,
	    (uint16_t)(MZ07_I2C_CTRL_RS | MZ07_I2C_CTRL_DIR_CHANGE),
	    (uint16_t)((uint16_t)addr7 << 1));
	bus->wr16(bus->ctx, bus->regs->transfer_len, (uint16_t)tx_len);
	bus->wr16(bus->ctx, bus->regs->transfer_len_aux, (uint16_t)rx_len);
	bus->wr16(bus->ctx, bus->regs->transac_len, 2u);

	for (size_t i = 0; i < tx_len; i++) {
		bus->wr16(bus->ctx, bus->regs->data_port, (uint16_t)tx[i]);
	}
	bus->wr16(bus->ctx, bus->regs->start, MZ07_I2C_TRANSAC_START);

	rc = mz07_i2c_poll_complete(bus, NULL);
	if (rc != MZ07_OK) {
		return rc;
	}
	for (size_t i = 0; i < rx_len; i++) {
		rx[i] = (uint8_t)(bus->rd16(bus->ctx, bus->regs->data_port) & 0xFFu);
	}
	return MZ07_OK;
}

/*
 * Chunked register read helper for devices whose register space auto-increments
 * (e.g. FocalTech 0x02..0x3E or Synaptics F12 data) or streaming FIFO reads
 * (ST FTS 0x86): splits rx_len > 8 into bounded PIO transactions cleanly.
 */
static inline int
mz07_i2c_read_reg_seq(const mz07_i2c_bus_t *bus, uint8_t addr7,
    uint8_t start_reg, uint8_t *rx, size_t rx_len, bool auto_inc_reg)
{
	size_t off = 0u;

	if (!bus || !rx || rx_len == 0u) {
		return MZ07_ERR_INVAL;
	}
	while (off < rx_len) {
		size_t chunk = rx_len - off;
		uint8_t reg;
		int rc;

		if (chunk > MZ07_I2C_PIO_FIFO_DEPTH) {
			chunk = MZ07_I2C_PIO_FIFO_DEPTH;
		}
		if (auto_inc_reg) {
			if ((uint32_t)start_reg + (uint32_t)off > 0xFFu) {
				return MZ07_ERR_INVAL;
			}
			reg = (uint8_t)(start_reg + off);
		} else {
			reg = start_reg;
		}
		rc = mz07_i2c_wrrd(bus, addr7, &reg, 1u, rx + off, chunk);
		if (rc != MZ07_OK) {
			return rc;
		}
		off += chunk;
	}
	return MZ07_OK;
}

/* =========================================================================
 * SECTION 2: MediaTek PWRAP WACS2 (0x1000D000) — READ-ONLY BY DEFAULT!
 *
 * Verified against:
 *   PRO 7S (MT6757CD + MT6355):
 *     pro7s-kernel-lts44/drivers/misc/mediatek/pmic_wrap/mt6757/pwrap_hal_v1.h:356-360
 *     pro7s-kernel-lts44/drivers/misc/mediatek/pmic_wrap/mt6757/pwrap_hal.h:233-237
 *   MX6 (MT6797 + MT6351):
 *     meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/pmic_wrap/mt6797/pwrap_hal.h:215-219
 *
 * CRITICAL DIFFERENCE vs upstream MT6768 (mtkpwrap.h: 0xC20/0xC24/0xC28):
 *   BOTH MT6757CD and MT6797 use the classic V1 WACS2 offsets:
 *     WACS2_EN=0x98, INIT_DONE2=0x9C, WACS2_CMD=0xA0, RDATA=0xA4, VLDCLR=0xA8!
 * ========================================================================= */

#define MZ07_PWRAP_FSM(rdata)        (((rdata) >> 16) & 0x7u)
#define MZ07_PWRAP_FSM_IDLE          0x0u
#define MZ07_PWRAP_FSM_REQ           0x2u
#define MZ07_PWRAP_FSM_WFDLE         0x4u
#define MZ07_PWRAP_FSM_WFVLDCLR      0x6u

#define MZ07_PWRAP_CMD_WRITE         (1u << 31)
#define MZ07_PWRAP_CMD_ADDR(reg16)   ((((uint32_t)(reg16) >> 1) & 0x7FFFu) << 16)

typedef struct {
	uint16_t wacs2_en;
	uint16_t init_done2;
	uint16_t wacs2_cmd;
	uint16_t wacs2_rdata;
	uint16_t wacs2_vldclr;
} mz07_pwrap_regs_t;

/* Verified MT6757CD (PRO 7S) WACS2 offsets */
static const mz07_pwrap_regs_t MZ07_PWRAP_REGS_MT6757 = {
	.wacs2_en     = 0x098u,
	.init_done2   = 0x09Cu,
	.wacs2_cmd    = 0x0A0u,
	.wacs2_rdata  = 0x0A4u,
	.wacs2_vldclr = 0x0A8u,
};

/* Verified MT6797 (MX6) WACS2 offsets */
static const mz07_pwrap_regs_t MZ07_PWRAP_REGS_MT6797 = {
	.wacs2_en     = 0x098u,
	.init_done2   = 0x09Cu,
	.wacs2_cmd    = 0x0A0u,
	.wacs2_rdata  = 0x0A4u,
	.wacs2_vldclr = 0x0A8u,
};

/* Reference MT6768 (upstream mtkpwrap.h) offsets — DO NOT use on MT6757/MT6797 */
static const mz07_pwrap_regs_t MZ07_PWRAP_REGS_MT6768_REF = {
	.wacs2_en     = 0x09Cu,
	.init_done2   = 0x0A0u,
	.wacs2_cmd    = 0xC20u,
	.wacs2_rdata  = 0xC24u,
	.wacs2_vldclr = 0xC28u,
};

/*
 * Verified PMIC register addresses:
 *   MT6355 (PRO 7S): pro7s-kernel-lts44/.../mt6757/include/mach/mt6355_hw.h
 *   MT6351 (MX6):    meizu_mx6_m95/.../mt6797/include/mach/upmu_hw.h
 */
typedef struct {
	uint16_t hwcid;
	uint16_t topstatus;
	uint8_t  pwrkey_deb_shift;  /* active-low: 0 = pressed */
	uint8_t  homekey_deb_shift; /* active-low: 0 = pressed (mBack dome!) */
	uint16_t chr_con0;
	uint8_t  chrdet_shift;      /* 1 = charger/USB attached */
	uint16_t auxadc_adc0;       /* [14:0] = BATADC counts, [15] = RDY */
	uint16_t auxadc_rqst0;      /* bit 0 = request ch0 conversion */
	uint16_t fgadc_con0;
	uint32_t batadc_nv_per_cnt; /* nanovolts per AUXADC count */
} mz07_pmic_regs_t;

static const mz07_pmic_regs_t MZ07_PMIC_MT6355 = {
	.hwcid             = 0x0000u, /* mt6355_hw.h:19 */
	.topstatus         = 0x0216u, /* mt6355_hw.h:32 */
	.pwrkey_deb_shift  = 1u,      /* mt6355_hw.h:2032-2034 */
	.homekey_deb_shift = 2u,      /* mt6355_hw.h:2035-2037 */
	.chr_con0          = 0x2200u, /* mt6355_hw.h:1388 */
	.chrdet_shift      = 5u,      /* mt6355_hw.h:13915-13917 */
	.auxadc_adc0       = 0x3200u, /* mt6355_hw.h:1549 */
	.auxadc_rqst0      = 0x32A0u, /* mt6355_hw.h:1629 */
	.fgadc_con0        = 0x3000u, /* mt6355_hw.h:1481 */
	.batadc_nv_per_cnt = 164795u, /* 1.8 V * 3 / 32768 = 164.795 uV/count */
};

static const mz07_pmic_regs_t MZ07_PMIC_MT6351 = {
	.hwcid             = 0x0200u, /* upmu_hw.h:46 */
	.topstatus         = 0x0220u, /* upmu_hw.h:62 */
	.pwrkey_deb_shift  = 1u,      /* upmu_hw.h:1830-1832 */
	.homekey_deb_shift = 2u,      /* upmu_hw.h:1833-1835 */
	.chr_con0          = 0x0F78u, /* upmu_hw.h:981 */
	.chrdet_shift      = 5u,      /* upmu_hw.h:11148-11150 */
	.auxadc_adc0       = 0x0E00u, /* upmu_hw.h:793 */
	.auxadc_rqst0      = 0x0E96u, /* upmu_hw.h:868 */
	.fgadc_con0        = 0x0CA4u, /* upmu_hw.h:721 */
	.batadc_nv_per_cnt = 164795u, /* 1.8 V * 3 / 32768 = 164.795 uV/count */
};

typedef uint32_t (*mz07_mmio_rd32_fn)(void *ctx, uint32_t offset);
typedef void (*mz07_mmio_wr32_fn)(void *ctx, uint32_t offset, uint32_t val);
typedef void (*mz07_lock_fn)(void *ctx);

typedef struct {
	const mz07_pwrap_regs_t *regs;
	const mz07_pmic_regs_t *pmic;
	void *ctx;
	mz07_mmio_rd32_fn rd32;
	mz07_mmio_wr32_fn wr32;
	mz07_lock_fn lock;   /* MUST serialize all PWRAP WACS2 callers */
	mz07_lock_fn unlock;
	uint32_t poll_limit;
	/*
	 * CRITICAL PMIC SAFETY GATE:
	 *   allow_write MUST default to false (meizu_pwrap_write=0).
	 *   Even when allow_write == true, only explicitly safe non-regulator
	 *   control registers (AUXADC_RQST0) are writable!
	 */
	bool allow_write;
	uint32_t write_denied_count;
} mz07_pwrap_t;

static inline bool
mz07_pwrap_wait_fsm_locked(const mz07_pwrap_t *pw, uint32_t want_state, uint32_t *out_rdata)
{
	uint32_t limit = pw->poll_limit ? pw->poll_limit : 200000u;

	for (uint32_t i = 0; i < limit; i++) {
		uint32_t r = pw->rd32(pw->ctx, pw->regs->wacs2_rdata);
		if (MZ07_PWRAP_FSM(r) == want_state) {
			if (out_rdata) {
				*out_rdata = r;
			}
			return true;
		}
	}
	return false;
}

static inline bool
mz07_pwrap_is_ready(const mz07_pwrap_t *pw)
{
	uint32_t init_done;

	if (!pw || !pw->regs || !pw->rd32) {
		return false;
	}
	if (pw->lock) {
		pw->lock(pw->ctx);
	}
	init_done = pw->rd32(pw->ctx, pw->regs->init_done2);
	if (pw->unlock) {
		pw->unlock(pw->ctx);
	}
	return (init_done & 1u) != 0u;
}

/* Safe PMIC register read over WACS2 (always allowed, serialized via lock) */
static inline int
mz07_pwrap_read(const mz07_pwrap_t *pw, uint16_t pmic_reg, uint16_t *out_val)
{
	uint32_t rdata = 0u;
	int rc = MZ07_ERR_TIMEDOUT;

	if (!pw || !pw->regs || !pw->rd32 || !pw->wr32 || !out_val) {
		return MZ07_ERR_INVAL;
	}
	if ((pmic_reg & 1u) != 0u) {
		/* MediaTek PMIC registers are 16-bit aligned (even byte offsets) */
		return MZ07_ERR_INVAL;
	}

	if (pw->lock) {
		pw->lock(pw->ctx);
	}
	if ((pw->rd32(pw->ctx, pw->regs->init_done2) & 1u) == 0u) {
		rc = MZ07_ERR_NODEV;
		goto done;
	}
	if (!mz07_pwrap_wait_fsm_locked(pw, MZ07_PWRAP_FSM_IDLE, NULL)) {
		rc = MZ07_ERR_BUSY;
		goto done;
	}
	pw->wr32(pw->ctx, pw->regs->wacs2_cmd, MZ07_PWRAP_CMD_ADDR(pmic_reg));
	if (!mz07_pwrap_wait_fsm_locked(pw, MZ07_PWRAP_FSM_WFVLDCLR, &rdata)) {
		rc = MZ07_ERR_TIMEDOUT;
		goto done;
	}
	*out_val = (uint16_t)(rdata & 0xFFFFu);
	pw->wr32(pw->ctx, pw->regs->wacs2_vldclr, 1u);
	rc = MZ07_OK;

done:
	if (pw->unlock) {
		pw->unlock(pw->ctx);
	}
	return rc;
}

/*
 * Safe write allowlist: ONLY permits triggering AUXADC conversion when
 * allow_write is explicitly enabled via boot-arg meizu_pwrap_write=1.
 * NEVER permits arbitrary PMIC buck/LDO/regulator voltage register writes!
 */
static inline bool
mz07_pwrap_reg_write_allowed(const mz07_pwrap_t *pw, uint16_t pmic_reg)
{
	if (!pw || !pw->pmic) {
		return false;
	}
	return pmic_reg == pw->pmic->auxadc_rqst0;
}

static inline int
mz07_pwrap_write(mz07_pwrap_t *pw, uint16_t pmic_reg, uint16_t val)
{
	int rc = MZ07_ERR_TIMEDOUT;

	if (!pw || !pw->regs || !pw->rd32 || !pw->wr32) {
		return MZ07_ERR_INVAL;
	}
	if ((pmic_reg & 1u) != 0u) {
		return MZ07_ERR_INVAL;
	}

	/* Enforce strict read-only default AND no uncontrolled regulator writes */
	if (!pw->allow_write || !mz07_pwrap_reg_write_allowed(pw, pmic_reg)) {
		pw->write_denied_count++;
		return MZ07_ERR_PERM;
	}

	if (pw->lock) {
		pw->lock(pw->ctx);
	}
	if ((pw->rd32(pw->ctx, pw->regs->init_done2) & 1u) == 0u) {
		rc = MZ07_ERR_NODEV;
		goto done;
	}
	if (!mz07_pwrap_wait_fsm_locked(pw, MZ07_PWRAP_FSM_IDLE, NULL)) {
		rc = MZ07_ERR_BUSY;
		goto done;
	}
	pw->wr32(pw->ctx, pw->regs->wacs2_cmd,
	    MZ07_PWRAP_CMD_WRITE | MZ07_PWRAP_CMD_ADDR(pmic_reg) | (uint32_t)val);
	if (!mz07_pwrap_wait_fsm_locked(pw, MZ07_PWRAP_FSM_IDLE, NULL)) {
		rc = MZ07_ERR_TIMEDOUT;
		goto done;
	}
	rc = MZ07_OK;

done:
	if (pw->unlock) {
		pw->unlock(pw->ctx);
	}
	return rc;
}

static inline bool
mz07_pmic_pwrkey_pressed(const mz07_pmic_regs_t *pmic, uint16_t topstatus)
{
	if (!pmic) {
		return false;
	}
	/* Active-low: bit == 0 means key is physically held down */
	return ((topstatus >> pmic->pwrkey_deb_shift) & 1u) == 0u;
}

static inline bool
mz07_pmic_homekey_pressed(const mz07_pmic_regs_t *pmic, uint16_t topstatus)
{
	if (!pmic) {
		return false;
	}
	/* Active-low: bit == 0 means mBack dome switch is pressed (0 TEE!) */
	return ((topstatus >> pmic->homekey_deb_shift) & 1u) == 0u;
}

static inline bool
mz07_pmic_chrdet_present(const mz07_pmic_regs_t *pmic, uint16_t chr_con0)
{
	if (!pmic) {
		return false;
	}
	return ((chr_con0 >> pmic->chrdet_shift) & 1u) != 0u;
}

static inline uint32_t
mz07_pmic_batadc_to_uv(const mz07_pmic_regs_t *pmic, uint16_t adc0_raw)
{
	uint32_t counts = (uint32_t)(adc0_raw & 0x7FFFu);
	uint64_t nv;

	if (!pmic) {
		return 0u;
	}
	nv = (uint64_t)counts * (uint64_t)pmic->batadc_nv_per_cnt;
	return (uint32_t)(nv / 1000ULL);
}

/* =========================================================================
 * SECTION 3: Battery / Fuel Gauge Decoders (BQ27532, BQ25892, PMIC OCV)
 *
 * Verified against:
 *   pro7s-kernel-lts44/drivers/power/bq27532_battery.c:53-91, 309-408
 *   meizu_mx6_m95/kernel/m685/include/linux/power/bq2589x_reg.h:220-319
 *   meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/power/mt6797/bq2589x_charger.c:232-247, 746-778
 * ========================================================================= */

/* BQ27532 16-bit little-endian SMBus command registers (bq27532_battery.c:53-69) */
#define MZ07_BQ27532_REG_CONTROL     0x00u
#define MZ07_BQ27532_REG_TEMP        0x06u /* 0.1 K */
#define MZ07_BQ27532_REG_VOLTAGE     0x08u /* mV */
#define MZ07_BQ27532_REG_FLAGS       0x0Au /* bit 1=SOCF, bit 15=OVERHEAT */
#define MZ07_BQ27532_REG_REM_CAP     0x10u /* mAh */
#define MZ07_BQ27532_REG_FULL_CAP    0x12u /* mAh */
#define MZ07_BQ27532_REG_CURRENT     0x14u /* signed mA (average) */
#define MZ07_BQ27532_REG_CYCLES      0x1Eu /* cycle count */
#define MZ07_BQ27532_REG_SOC         0x20u /* 0..100 % */
#define MZ07_BQ27532_REG_CURRENT_NOW 0x22u /* signed mA (instantaneous) */
#define MZ07_BQ27532_REG_TRUE_SOC    0x74u

#define MZ07_BQ27532_FLAG_SOCF       (1u << 1)
#define MZ07_BQ27532_FLAG_OVERHEAT   (1u << 15)

/* BQ25892 8-bit registers (bq2589x_reg.h:220-319) */
#define MZ07_BQ25892_REG_0B_STATUS   0x0Bu
#define MZ07_BQ25892_REG_0E_BATV     0x0Eu
#define MZ07_BQ25892_REG_11_VBUSV    0x11u
#define MZ07_BQ25892_REG_12_ICHGR    0x12u

#define MZ07_BQ25892_VBUS_STAT_SHIFT 5u
#define MZ07_BQ25892_VBUS_STAT_MASK  0x07u
#define MZ07_BQ25892_CHRG_STAT_SHIFT 3u
#define MZ07_BQ25892_CHRG_STAT_MASK  0x03u /* 0=idle, 1=pre, 2=fast, 3=done */
#define MZ07_BQ25892_PG_STAT_BIT     (1u << 2)

/* ABI-compatible with struct redwood_battery_state (xnu/files/bsd/sys/redwood_input.h) */
typedef struct {
	uint32_t size;
	int32_t  percent_hundredths;     /* 0..10000 */
	int32_t  voltage_uv;
	int32_t  current_ua;             /* >0 charging, <0 discharging */
	int32_t  temperature_hundredths; /* 0.01 degC */
	int32_t  present;                /* 1 if battery present */
	int32_t  external;               /* 1 if charger/USB attached */
	int32_t  status;                 /* 1=charging, 2=discharging, 3=not charging, 4=full */
	int32_t  charge_uah;
	int32_t  full_uah;
	int32_t  design_uah;
	int32_t  cycles;
	int32_t  usb_type;               /* 1=SDP, 2=DCP, 3=CDP, 5=USB-C */
	int32_t  usb_voltage_uv;
	int32_t  usb_current_ua;
} mz07_battery_state_t;

typedef struct {
	uint16_t raw_temp_dk;   /* reg 0x06 (0.1 K) */
	uint16_t raw_volt_mv;   /* reg 0x08 (mV) */
	uint16_t raw_flags;     /* reg 0x0A */
	uint16_t raw_rem_mah;   /* reg 0x10 (mAh) */
	uint16_t raw_full_mah;  /* reg 0x12 (mAh) */
	int16_t  raw_curr_ma;   /* reg 0x14 (signed mA) */
	uint16_t raw_cycles;    /* reg 0x1E */
	uint16_t raw_soc;       /* reg 0x20 (0..100) */
} mz07_bq27532_raw_t;

static inline int
mz07_bq27532_read_u16(const mz07_i2c_bus_t *bus, uint8_t reg, uint16_t *out_word)
{
	uint8_t buf[2];
	int rc;

	if (!bus || !out_word) {
		return MZ07_ERR_INVAL;
	}
	rc = mz07_i2c_wrrd(bus, MZ07_I2C_ADDR_BQ27532, &reg, 1u, buf, 2u);
	if (rc != MZ07_OK) {
		return rc;
	}
	*out_word = (uint16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
	return MZ07_OK;
}

static inline int32_t
mz07_bq27532_temp_to_hundredths_c(uint16_t raw_dk)
{
	/* 0.1 K -> 0.01 C: (raw_dk * 10) - 27315 */
	return (int32_t)raw_dk * 10 - 27315;
}

static inline int32_t
mz07_bq27532_clamp_soc(uint16_t raw_soc, int32_t voltage_uv)
{
	/* Matches bq27532_battery.c:385-390: 0% clamps to 1% when VBAT > 3.3V */
	if (raw_soc == 0u) {
		return (voltage_uv > 3300000) ? 1 : 0;
	}
	if (raw_soc > 100u) {
		return 100;
	}
	return (int32_t)raw_soc;
}

static inline void
mz07_bq27532_decode(const mz07_bq27532_raw_t *raw, bool external_present,
    int32_t design_uah, mz07_battery_state_t *out)
{
	int32_t soc_pct;

	if (!raw || !out) {
		return;
	}
	out->size                   = (uint32_t)sizeof(*out);
	out->voltage_uv             = (int32_t)raw->raw_volt_mv * 1000;
	out->current_ua             = (int32_t)raw->raw_curr_ma * 1000;
	out->temperature_hundredths = mz07_bq27532_temp_to_hundredths_c(raw->raw_temp_dk);
	soc_pct                     = mz07_bq27532_clamp_soc(raw->raw_soc, out->voltage_uv);
	out->percent_hundredths     = soc_pct * 100;
	out->present                = (out->voltage_uv > 2500000) ? 1 : 0;
	out->external               = external_present ? 1 : 0;
	out->charge_uah             = (int32_t)raw->raw_rem_mah * 1000;
	out->full_uah               = (int32_t)raw->raw_full_mah * 1000;
	out->design_uah             = design_uah;
	out->cycles                 = (int32_t)raw->raw_cycles;

	if (external_present) {
		if (soc_pct >= 100 && out->current_ua <= 50000) {
			out->status = 4; /* POWER_SUPPLY_STATUS_FULL */
		} else if (out->current_ua > 0) {
			out->status = 1; /* POWER_SUPPLY_STATUS_CHARGING */
		} else {
			out->status = 3; /* POWER_SUPPLY_STATUS_NOT_CHARGING */
		}
		out->usb_type       = 1; /* SDP default unless BQ25892 refines it */
		out->usb_voltage_uv = 5000000;
		out->usb_current_ua = 500000;
	} else {
		out->status         = 2; /* POWER_SUPPLY_STATUS_DISCHARGING */
		out->usb_type       = 0;
		out->usb_voltage_uv = 0;
		out->usb_current_ua = 0;
	}
}

typedef struct {
	uint8_t  vbus_stat;
	uint8_t  chrg_stat;
	bool     pg_good;
	bool     vbus_good;
	uint32_t vbat_mv;
	uint32_t vbus_mv;
	uint32_t ichg_ma;
} mz07_bq25892_info_t;

static inline void
mz07_bq25892_decode(uint8_t reg0b, uint8_t reg0e, uint8_t reg11, uint8_t reg12,
    mz07_bq25892_info_t *out)
{
	uint8_t batv_code = (uint8_t)(reg0e & 0x7Fu);
	uint8_t vbus_code = (uint8_t)(reg11 & 0x7Fu);
	uint8_t ichg_code = (uint8_t)(reg12 & 0x7Fu);

	if (!out) {
		return;
	}
	out->vbus_stat = (uint8_t)((reg0b >> MZ07_BQ25892_VBUS_STAT_SHIFT) & MZ07_BQ25892_VBUS_STAT_MASK);
	out->chrg_stat = (uint8_t)((reg0b >> MZ07_BQ25892_CHRG_STAT_SHIFT) & MZ07_BQ25892_CHRG_STAT_MASK);
	out->pg_good   = (reg0b & MZ07_BQ25892_PG_STAT_BIT) != 0u;
	out->vbus_good = (reg11 & 0x80u) != 0u;
	/* TI BQ25892 datasheet: BATV = 2304 mV + code * 20 mV (0 if code==0) */
	out->vbat_mv   = batv_code ? (2304u + (uint32_t)batv_code * 20u) : 0u;
	/* bq2589x_reg.h:310-311: VBUSV = 2600 mV + code * 100 mV */
	out->vbus_mv   = out->vbus_good ? (2600u + (uint32_t)vbus_code * 100u) : 0u;
	/* bq2589x_reg.h:318-319: ICHGR = code * 50 mA */
	out->ichg_ma   = (uint32_t)ichg_code * 50u;
}

/* Rough OCV-to-SOC fallback when fuel gauge is offline (mV -> 0..10000 hundredths) */
static inline int32_t
mz07_ocv_mv_to_hundredths(uint32_t mv)
{
	static const uint16_t ocv_mv[11] = {
		3400u, 3680u, 3740u, 3775u, 3810u, 3850u,
		3910u, 3985u, 4080u, 4200u, 4350u
	};

	if (mv <= ocv_mv[0]) {
		return 0;
	}
	if (mv >= ocv_mv[10]) {
		return 10000;
	}
	for (uint32_t i = 0; i < 10u; i++) {
		if (mv <= ocv_mv[i + 1u]) {
			uint32_t span = (uint32_t)ocv_mv[i + 1u] - (uint32_t)ocv_mv[i];
			uint32_t num  = (mv - (uint32_t)ocv_mv[i]) * 1000u;
			return (int32_t)(i * 1000u + (span ? (num / span) : 0u));
		}
	}
	return 10000;
}

/* =========================================================================
 * SECTION 4: Multi-Touch Parsers & State Machines
 * ========================================================================= */

typedef void (*mz07_touch_post_fn)(void *ctx, uint32_t type, uint32_t finger,
    uint32_t x_norm, uint32_t y_norm);

static inline uint32_t
mz07_clamp_u32(uint32_t val, uint32_t max_excl)
{
	if (max_excl == 0u) {
		return 0u;
	}
	return (val >= max_excl) ? (max_excl - 1u) : val;
}

/* Normalize pixel coordinate [0..max_dim-1] -> HakiOS [0..65535] */
static inline uint32_t
mz07_norm_coord(uint32_t px, uint32_t max_dim)
{
	uint32_t clamped;

	if (max_dim <= 1u) {
		return 0u;
	}
	clamped = mz07_clamp_u32(px, max_dim);
	return (uint32_t)(((uint64_t)clamped * (uint64_t)MZ07_COORD_MAX) / (uint64_t)(max_dim - 1u));
}

typedef struct {
	uint32_t max_x;
	uint32_t max_y;
	uint16_t active_mask;
	uint16_t last_x[MZ07_MAX_FINGERS];
	uint16_t last_y[MZ07_MAX_FINGERS];
	uint32_t events_emitted;
} mz07_touch_tracker_t;

static inline void
mz07_touch_tracker_init(mz07_touch_tracker_t *tr, uint32_t max_x, uint32_t max_y)
{
	if (!tr) {
		return;
	}
	tr->max_x = max_x;
	tr->max_y = max_y;
	tr->active_mask = 0u;
	tr->events_emitted = 0u;
	for (uint32_t i = 0; i < MZ07_MAX_FINGERS; i++) {
		tr->last_x[i] = 0u;
		tr->last_y[i] = 0u;
	}
}

static inline void
mz07_touch_tracker_finger(mz07_touch_tracker_t *tr, uint32_t id, bool down,
    uint32_t raw_x, uint32_t raw_y, mz07_touch_post_fn post, void *ctx)
{
	uint16_t bit;
	bool was_down;

	if (!tr || id >= MZ07_MAX_FINGERS) {
		return;
	}
	bit = (uint16_t)(1u << id);
	was_down = (tr->active_mask & bit) != 0u;

	if (down) {
		uint32_t cx = mz07_clamp_u32(raw_x, tr->max_x);
		uint32_t cy = mz07_clamp_u32(raw_y, tr->max_y);
		uint32_t nx = mz07_norm_coord(cx, tr->max_x);
		uint32_t ny = mz07_norm_coord(cy, tr->max_y);
		uint32_t ev = was_down ? MZ07_TOUCH_MOVE : MZ07_TOUCH_DOWN;

		tr->active_mask |= bit;
		tr->last_x[id] = (uint16_t)cx;
		tr->last_y[id] = (uint16_t)cy;
		if (post) {
			post(ctx, ev, id, nx, ny);
		}
		tr->events_emitted++;
	} else if (was_down) {
		uint32_t nx = mz07_norm_coord(tr->last_x[id], tr->max_x);
		uint32_t ny = mz07_norm_coord(tr->last_y[id], tr->max_y);

		tr->active_mask &= (uint16_t)~bit;
		if (post) {
			post(ctx, MZ07_TOUCH_UP, id, nx, ny);
		}
		tr->events_emitted++;
	}
}

/* ---- 4A. PRO 7S Main Touch: ST FingerTipS (FTS @ I2C4 0x49, 1080x1920) ----
 * Verified against pro7s-kernel-lts44/drivers/input/touchscreen/meizu_stm_fts/meizu_stm_fts.c:44-104, 302-418
 */
#define MZ07_ST_FTS_CHIP_ID          0x3980u
#define MZ07_ST_FTS_CMD_HW_REG_R     0xB6u
#define MZ07_ST_FTS_CMD_SLEEPOUT     0x91u
#define MZ07_ST_FTS_CMD_SENSEON      0x93u
#define MZ07_ST_FTS_CMD_FLUSH        0xA1u
#define MZ07_ST_FTS_CMD_READ_ONE     0x85u
#define MZ07_ST_FTS_CMD_READ_ALL     0x86u
#define MZ07_ST_FTS_EVENT_SIZE       8u
#define MZ07_ST_FTS_FIFO_MAX         32u

#define MZ07_ST_FTS_EVT_NO_EVENT     0x00u
#define MZ07_ST_FTS_EVT_ENTER        0x03u
#define MZ07_ST_FTS_EVT_LEAVE        0x04u
#define MZ07_ST_FTS_EVT_MOTION       0x05u
#define MZ07_ST_FTS_EVT_READY        0x10u
#define MZ07_ST_FTS_EVT_SLEEPOUT_RDY 0x11u
#define MZ07_ST_FTS_EVT_STATUS       0x16u

#define MZ07_PRO7S_MAIN_MAX_X        1080u
#define MZ07_PRO7S_MAIN_MAX_Y        1920u

static inline uint8_t
mz07_st_fts_left_events(const uint8_t evt[MZ07_ST_FTS_EVENT_SIZE])
{
	uint8_t left = (uint8_t)(evt[7] & 0x1Fu);
	if (left > MZ07_ST_FTS_FIFO_MAX - 1u) {
		left = MZ07_ST_FTS_FIFO_MAX - 1u;
	}
	return left;
}

/* Parse a single 8-byte ST FTS event packet (meizu_stm_fts.c:85-99, 344-366) */
static inline bool
mz07_st_fts_parse_event(mz07_touch_tracker_t *tr,
    const uint8_t evt[MZ07_ST_FTS_EVENT_SIZE],
    mz07_touch_post_fn post, void *ctx)
{
	uint8_t ev_id;
	uint32_t finger_id, x, y;

	if (!tr || !evt) {
		return false;
	}
	ev_id = evt[0];
	switch (ev_id) {
	case MZ07_ST_FTS_EVT_ENTER:
	case MZ07_ST_FTS_EVT_MOTION:
		finger_id = (uint32_t)(evt[1] & 0x0Fu);
		x = ((uint32_t)evt[2] << 4) | (((uint32_t)evt[4] >> 4) & 0x0Fu);
		y = ((uint32_t)evt[3] << 4) | ((uint32_t)evt[4] & 0x0Fu);
		if (finger_id < MZ07_MAX_FINGERS) {
			mz07_touch_tracker_finger(tr, finger_id, true, x, y, post, ctx);
			return true;
		}
		return false;

	case MZ07_ST_FTS_EVT_LEAVE:
		finger_id = (uint32_t)(evt[1] & 0x0Fu);
		if (finger_id < MZ07_MAX_FINGERS) {
			mz07_touch_tracker_finger(tr, finger_id, false, 0u, 0u, post, ctx);
			/* If touch_count == 0 (evt[1] >> 4 == 0), release any stale fingers */
			if (((evt[1] >> 4) & 0x0Fu) == 0u && tr->active_mask != 0u) {
				for (uint32_t i = 0; i < MZ07_MAX_FINGERS; i++) {
					if ((tr->active_mask & (1u << i)) != 0u) {
						mz07_touch_tracker_finger(tr, i, false, 0u, 0u, post, ctx);
					}
				}
			}
			return true;
		}
		return false;

	case MZ07_ST_FTS_EVT_NO_EVENT:
	case MZ07_ST_FTS_EVT_READY:
	case MZ07_ST_FTS_EVT_SLEEPOUT_RDY:
	case MZ07_ST_FTS_EVT_STATUS:
	default:
		return false;
	}
}

/* Drain a multi-event buffer (1..32 events * 8 bytes) from 0x85 + 0x86 */
static inline uint32_t
mz07_st_fts_parse_fifo(mz07_touch_tracker_t *tr, const uint8_t *buf, size_t len,
    mz07_touch_post_fn post, void *ctx)
{
	uint32_t handled = 0u;
	size_t count;

	if (!tr || !buf || len < MZ07_ST_FTS_EVENT_SIZE) {
		return 0u;
	}
	count = len / MZ07_ST_FTS_EVENT_SIZE;
	if (count > MZ07_ST_FTS_FIFO_MAX) {
		count = MZ07_ST_FTS_FIFO_MAX;
	}
	for (size_t i = 0; i < count; i++) {
		const uint8_t *evt = buf + i * MZ07_ST_FTS_EVENT_SIZE;
		if (evt[0] == MZ07_ST_FTS_EVT_NO_EVENT) {
			break;
		}
		if (mz07_st_fts_parse_event(tr, evt, post, ctx)) {
			handled++;
		}
	}
	return handled;
}

/* ---- 4B. FocalTech Protocol (PRO 7S Rear 240x536 @ 0x38 & MX6 FT8716 1080x1920 @ 0x38) ----
 * Verified against:
 *   pro7s-kernel-lts44/drivers/input/touchscreen/meizu_sub_fts/meizu_sub_fts.c:54-115, 299-395
 *   meizu_mx6_m95/kernel/m685/drivers/input/touchscreen/mediatek/Mz_ft8716/focaltech_core.h:105-155
 *   meizu_mx6_m95/kernel/m685/drivers/input/touchscreen/mediatek/Mz_ft8716/focaltech_core.c:487-590
 */
#define MZ07_FT_REG_TD_STATUS        0x02u /* [3:0] = touch point count */
#define MZ07_FT_REG_P1_XH            0x03u /* 10 * 6-byte point records follow */
#define MZ07_FT_REG_CHIP_ID          0xA3u
#define MZ07_FT_REG_POWER_MODE       0xA5u
#define MZ07_FT_REG_FW_VER           0xA6u
#define MZ07_FT_REG_VENDOR_ID        0xA8u
#define MZ07_FT_REG_GESTURE_MODE     0xD0u
#define MZ07_FT_REG_GESTURE_EN1      0xD1u
#define MZ07_FT_REG_GESTURE_EN2      0xD2u
#define MZ07_FT_REG_GESTURE_DATA     0xD3u
#define MZ07_FT_REG_GESTURE_EN6      0xD6u

#define MZ07_FT_POINT_SIZE           6u
#define MZ07_FT_EVENT_DOWN           0x00u
#define MZ07_FT_EVENT_UP             0x01u
#define MZ07_FT_EVENT_CONTACT        0x02u
#define MZ07_FT_EVENT_NONE           0x03u

#define MZ07_FT_GEST_LEFT            0x20u
#define MZ07_FT_GEST_RIGHT           0x21u
#define MZ07_FT_GEST_UP              0x22u
#define MZ07_FT_GEST_DOWN            0x23u
#define MZ07_FT_GEST_DOUBLECLICK     0x24u

#define MZ07_PRO7S_REAR_MAX_X        240u  /* DTB <0 0 0xf0 0x218> */
#define MZ07_PRO7S_REAR_MAX_Y        536u
#define MZ07_MX6_MAIN_MAX_X          1080u
#define MZ07_MX6_MAIN_MAX_Y          1920u

/* Rear touch character device record (/dev/meizu-rear-touch) */
#define MZ07_REAR_EVT_TOUCH_DOWN     1u
#define MZ07_REAR_EVT_TOUCH_MOVE     2u
#define MZ07_REAR_EVT_TOUCH_UP       3u
#define MZ07_REAR_EVT_DOUBLE_TAP     10u /* wake rear AMOLED! */
#define MZ07_REAR_EVT_SWIPE_LEFT     11u
#define MZ07_REAR_EVT_SWIPE_RIGHT    12u
#define MZ07_REAR_EVT_SWIPE_UP       13u
#define MZ07_REAR_EVT_SWIPE_DOWN     14u

typedef struct {
	uint64_t time;
	uint32_t type;   /* MZ07_REAR_EVT_* */
	uint32_t finger; /* 0..9 for touch, gesture_id for gesture */
	uint32_t x;      /* 0..239 raw or 0..65535 normalized */
	uint32_t y;      /* 0..535 raw or 0..65535 normalized */
} mz07_rear_touch_event_t;

/*
 * Parse FocalTech TD_STATUS + 6-byte points frame.
 * Frame starts at register 0x02 (TD_STATUS):
 *   buf[0] & 0x0F = touch point count (0..10)
 *   buf[1 + 6*i + 0]: [7:6]=event, [3:0]=X[11:8]
 *   buf[1 + 6*i + 1]: X[7:0]
 *   buf[1 + 6*i + 2]: [7:4]=finger_id (0..9, 0xF=none), [3:0]=Y[11:8]
 *   buf[1 + 6*i + 3]: Y[7:0]
 *   buf[1 + 6*i + 4]: pressure/weight
 *   buf[1 + 6*i + 5]: area/misc
 *
 * Also handles implicit lifts for any previously-active finger absent in this frame.
 */
static inline uint32_t
mz07_focaltech_parse_td_frame(mz07_touch_tracker_t *tr,
    const uint8_t *buf, size_t len,
    mz07_touch_post_fn post, void *ctx)
{
	uint8_t npts;
	uint16_t seen_down = 0u;
	uint32_t changes = 0u;

	if (!tr || !buf || len < 1u) {
		return 0u;
	}
	npts = (uint8_t)(buf[0] & 0x0Fu);
	if (npts > MZ07_MAX_FINGERS) {
		npts = MZ07_MAX_FINGERS;
	}

	for (uint8_t i = 0; i < npts; i++) {
		size_t off = 1u + (size_t)i * MZ07_FT_POINT_SIZE;
		const uint8_t *p;
		uint8_t ev, fid;
		uint32_t x, y;

		if (off + MZ07_FT_POINT_SIZE > len) {
			break;
		}
		p   = buf + off;
		ev  = (uint8_t)((p[0] >> 6) & 0x03u);
		fid = (uint8_t)((p[2] >> 4) & 0x0Fu);
		if (fid >= MZ07_MAX_FINGERS) {
			continue;
		}
		x = (((uint32_t)p[0] & 0x0Fu) << 8) | (uint32_t)p[1];
		y = (((uint32_t)p[2] & 0x0Fu) << 8) | (uint32_t)p[3];

		if (ev == MZ07_FT_EVENT_DOWN || ev == MZ07_FT_EVENT_CONTACT) {
			seen_down |= (uint16_t)(1u << fid);
			mz07_touch_tracker_finger(tr, fid, true, x, y, post, ctx);
			changes++;
		} else if (ev == MZ07_FT_EVENT_UP) {
			mz07_touch_tracker_finger(tr, fid, false, x, y, post, ctx);
			changes++;
		}
	}

	/* Release any previously-active finger no longer reported as down */
	for (uint32_t fid = 0; fid < MZ07_MAX_FINGERS; fid++) {
		uint16_t bit = (uint16_t)(1u << fid);
		if ((tr->active_mask & bit) != 0u && (seen_down & bit) == 0u) {
			mz07_touch_tracker_finger(tr, fid, false, 0u, 0u, post, ctx);
			changes++;
		}
	}
	return changes;
}

/* Decode FocalTech off-screen gesture header from reg 0xD3 (8 bytes) */
static inline uint32_t
mz07_focaltech_parse_gesture(const uint8_t hdr[8])
{
	if (!hdr) {
		return 0u;
	}
	switch (hdr[0]) {
	case MZ07_FT_GEST_DOUBLECLICK: return MZ07_REAR_EVT_DOUBLE_TAP;
	case MZ07_FT_GEST_LEFT:        return MZ07_REAR_EVT_SWIPE_LEFT;
	case MZ07_FT_GEST_RIGHT:       return MZ07_REAR_EVT_SWIPE_RIGHT;
	case MZ07_FT_GEST_UP:          return MZ07_REAR_EVT_SWIPE_UP;
	case MZ07_FT_GEST_DOWN:        return MZ07_REAR_EVT_SWIPE_DOWN;
	default:                       return 0u;
	}
}

/* ---- 4C. MX6 Alternate Touch: Synaptics DSX RMI4 F12 (@ I2C4 0x20, 1080x1920) ----
 * Verified against meizu_mx6_m95/.../synaptics_dsx/synaptics_dsx_core.c:510-523, 1201-1235
 * Each 2D finger object is 8 bytes:
 *   [0] object_type_and_status (0=no object, 1=finger, 2=stylus, 6=gloved)
 *   [1] x_lsb, [2] x_msb
 *   [3] y_lsb, [4] y_msb
 *   [5] z, [6] wx, [7] wy
 */
#define MZ07_SYNAPTICS_F12_OBJ_SIZE  8u

static inline uint32_t
mz07_synaptics_f12_parse(mz07_touch_tracker_t *tr,
    const uint8_t *buf, size_t len, uint32_t num_fingers,
    mz07_touch_post_fn post, void *ctx)
{
	uint32_t changes = 0u;

	if (!tr || !buf) {
		return 0u;
	}
	if (num_fingers > MZ07_MAX_FINGERS) {
		num_fingers = MZ07_MAX_FINGERS;
	}
	for (uint32_t fid = 0; fid < num_fingers; fid++) {
		size_t off = (size_t)fid * MZ07_SYNAPTICS_F12_OBJ_SIZE;
		const uint8_t *obj;
		uint8_t status;
		uint32_t x, y;

		if (off + MZ07_SYNAPTICS_F12_OBJ_SIZE > len) {
			break;
		}
		obj    = buf + off;
		status = obj[0];
		x      = (uint32_t)obj[1] | ((uint32_t)obj[2] << 8);
		y      = (uint32_t)obj[3] | ((uint32_t)obj[4] << 8);

		if (status != 0u) {
			mz07_touch_tracker_finger(tr, fid, true, x, y, post, ctx);
			changes++;
		} else if ((tr->active_mask & (1u << fid)) != 0u) {
			mz07_touch_tracker_finger(tr, fid, false, 0u, 0u, post, ctx);
			changes++;
		}
	}
	return changes;
}

/* =========================================================================
 * SECTION 5: mBack Physical Home Button + Power/Vol Keys + DRV2604 Haptics
 *
 * Verified against:
 *   pro7s-stock-boot-dtb.dts:2128-2145 & mx6-stock-boot-dtb.dts:2262-2279:
 *     KP_MEM1 (0x10010004) bit 0 = 0x72 (KEY_VOLUMEDOWN), bit 1 = 0x73 (KEY_VOLUMEUP)
 *     kpd-sw-pwrkey = 0x74 (KEY_POWER)  -> PMIC TOPSTATUS PWRKEY_DEB  (bit 1, active-low)
 *     kpd-sw-rstkey = 0x66 (KEY_HOME)   -> PMIC TOPSTATUS HOMEKEY_DEB (bit 2, active-low)
 *   Zero Goodix TEE dependency! Physical mBack click works 100% standalone!
 * ========================================================================= */

#define MZ07_KPD_STA          0x00u
#define MZ07_KPD_MEM1         0x04u /* bits [15:0]: active-low keypad matrix */
#define MZ07_KPD_MEM2         0x08u
#define MZ07_KPD_DEBOUNCE     0x18u
#define MZ07_KPD_EN           0x24u

#define MZ07_KEY_IDX_VOL_DOWN 0u
#define MZ07_KEY_IDX_VOL_UP   1u
#define MZ07_KEY_IDX_POWER    2u
#define MZ07_KEY_IDX_MBACK    3u
#define MZ07_KEY_COUNT        4u

typedef enum {
	MZ07_MBACK_EVENT_NONE       = 0,
	MZ07_MBACK_EVENT_HOME_DOWN  = 1, /* physical dome click down -> HAKIOS_BUTTON_HOME */
	MZ07_MBACK_EVENT_HOME_UP    = 2, /* physical dome click up */
	MZ07_MBACK_EVENT_CAP_TAP    = 3  /* optional capacitive short-tap without click */
} mz07_mback_event_t;

typedef struct {
	uint32_t button_id; /* MZ07_BUTTON_* */
	bool     down;      /* debounced reported state */
	bool     seen;      /* previous raw sample (2-sample debounce) */
	uint32_t press_count;
} mz07_key_channel_t;

typedef struct {
	mz07_key_channel_t keys[MZ07_KEY_COUNT];
	bool     cap_touch_active;
	bool     cap_saw_click;
	uint64_t cap_down_ms;
	uint32_t cap_tap_max_ms; /* e.g. 220 ms */
} mz07_keys_state_t;

typedef void (*mz07_haptic_cb_fn)(void *ctx);

static inline void
mz07_keys_init(mz07_keys_state_t *ks)
{
	static const uint32_t map[MZ07_KEY_COUNT] = {
		MZ07_BUTTON_VOL_DOWN,
		MZ07_BUTTON_VOL_UP,
		MZ07_BUTTON_LOCK,
		MZ07_BUTTON_HOME
	};

	if (!ks) {
		return;
	}
	for (uint32_t i = 0; i < MZ07_KEY_COUNT; i++) {
		ks->keys[i].button_id   = map[i];
		ks->keys[i].down        = false;
		ks->keys[i].seen        = false;
		ks->keys[i].press_count = 0u;
	}
	ks->cap_touch_active = false;
	ks->cap_saw_click    = false;
	ks->cap_down_ms      = 0u;
	ks->cap_tap_max_ms   = 220u;
}

/*
 * Poll step for physical keys (KPD KP_MEM1 + PMIC TOPSTATUS + optional mBack GPIO).
 * Two consecutive identical samples commit a state transition (matches redwood_mtkkeys.c).
 * Returns bitmask of buttons that changed state (bit i == keys[i]).
 */
static inline uint32_t
mz07_keys_poll_step(mz07_keys_state_t *ks, const mz07_pmic_regs_t *pmic,
    uint16_t kp_mem1, uint16_t pmic_topstatus, bool mback_gpio_pressed,
    mz07_touch_post_fn post, void *post_ctx,
    mz07_haptic_cb_fn on_mback_click, void *haptic_ctx)
{
	bool now[MZ07_KEY_COUNT];
	uint32_t changed = 0u;

	if (!ks) {
		return 0u;
	}
	/* Active-low keypad matrix (pro7s/mx6 DTB: idx0=0x72 VOL_DOWN, idx1=0x73 VOL_UP) */
	now[MZ07_KEY_IDX_VOL_DOWN] = (kp_mem1 & (1u << 0)) == 0u;
	now[MZ07_KEY_IDX_VOL_UP]   = (kp_mem1 & (1u << 1)) == 0u;
	now[MZ07_KEY_IDX_POWER]    = mz07_pmic_pwrkey_pressed(pmic, pmic_topstatus);
	now[MZ07_KEY_IDX_MBACK]    = mz07_pmic_homekey_pressed(pmic, pmic_topstatus) || mback_gpio_pressed;

	for (uint32_t i = 0; i < MZ07_KEY_COUNT; i++) {
		mz07_key_channel_t *k = &ks->keys[i];
		if (now[i] == k->seen && now[i] != k->down) {
			k->down = now[i];
			changed |= (1u << i);
			if (k->down) {
				k->press_count++;
				if (i == MZ07_KEY_IDX_MBACK) {
					ks->cap_saw_click = true;
					if (on_mback_click) {
						on_mback_click(haptic_ctx);
					}
				}
			}
			if (post) {
				post(post_ctx,
				    k->down ? MZ07_BUTTON_DOWN : MZ07_BUTTON_UP,
				    k->button_id, 0u, 0u);
			}
		}
		k->seen = now[i];
	}
	return changed;
}

/*
 * Optional mBack capacitive touch vs physical press discriminator:
 *   - If mechanical click happens while finger touches sensor -> physical HOME
 *     already emitted; capacitive release is suppressed (no duplicate Back tap).
 *   - If finger touches and releases within cap_tap_max_ms without a physical
 *     dome click -> returns MZ07_MBACK_EVENT_CAP_TAP.
 */
static inline mz07_mback_event_t
mz07_mback_cap_update(mz07_keys_state_t *ks, bool cap_down, uint64_t now_ms)
{
	if (!ks) {
		return MZ07_MBACK_EVENT_NONE;
	}
	if (cap_down && !ks->cap_touch_active) {
		ks->cap_touch_active = true;
		ks->cap_saw_click    = ks->keys[MZ07_KEY_IDX_MBACK].down;
		ks->cap_down_ms      = now_ms;
		return MZ07_MBACK_EVENT_NONE;
	}
	if (!cap_down && ks->cap_touch_active) {
		uint64_t dur = (now_ms >= ks->cap_down_ms) ? (now_ms - ks->cap_down_ms) : 0u;
		bool saw_click = ks->cap_saw_click || ks->keys[MZ07_KEY_IDX_MBACK].down;
		ks->cap_touch_active = false;
		ks->cap_saw_click    = false;
		if (!saw_click && dur <= (uint64_t)ks->cap_tap_max_ms) {
			return MZ07_MBACK_EVENT_CAP_TAP;
		}
	}
	return MZ07_MBACK_EVENT_NONE;
}

/* ---- 5B. TI DRV2604 / DRV2605 LRA Haptics (@ 0x5A, opt-in meizu_haptic=1) ----
 * Verified against pro7s-kernel-lts44/drivers/input/misc/drv260x.c:33-123, 299-310, 465-487
 */
#define MZ07_DRV260X_REG_STATUS        0x00u
#define MZ07_DRV260X_REG_MODE          0x01u
#define MZ07_DRV260X_REG_RT_PB_IN      0x02u
#define MZ07_DRV260X_REG_LIB_SEL       0x03u
#define MZ07_DRV260X_REG_WV_SEQ_1      0x04u
#define MZ07_DRV260X_REG_WV_SEQ_2      0x05u
#define MZ07_DRV260X_REG_GO            0x0Cu
#define MZ07_DRV260X_REG_RATED_VOLT    0x16u
#define MZ07_DRV260X_REG_OD_CLAMP_VOLT 0x17u
#define MZ07_DRV260X_REG_CAL_COMP      0x18u
#define MZ07_DRV260X_REG_CAL_BACK_EMF  0x19u
#define MZ07_DRV260X_REG_FEEDBACK_CTRL 0x1Au
#define MZ07_DRV260X_REG_CTRL1         0x1Bu
#define MZ07_DRV260X_REG_CTRL2         0x1Cu
#define MZ07_DRV260X_REG_CTRL3         0x1Du
#define MZ07_DRV260X_REG_CTRL4         0x1Eu

#define MZ07_DRV260X_STATUS_ID_MASK    0xE0u
#define MZ07_DRV260X_ID_DRV2604        0x60u /* PRO 7S */
#define MZ07_DRV260X_ID_DRV2605        0x80u /* MX6 */

#define MZ07_DRV260X_MODE_INT_TRIG     0x00u
#define MZ07_DRV260X_MODE_RTP          0x05u
#define MZ07_DRV260X_MODE_STANDBY      0x40u

/* Meizu LRA0825 verified tuning constants (drv260x.c:115-123) */
#define MZ07_DRV2604_MEIZU_RATED_VOLT  0x16u
#define MZ07_DRV2604_MEIZU_OD_CLAMP    0x23u
#define MZ07_DRV2604_MEIZU_CAL_COMP    0x88u
#define MZ07_DRV2604_MEIZU_BACK_EMF    0xABu
#define MZ07_DRV2604_MEIZU_FEEDBACK    0xB6u
#define MZ07_DRV2604_MEIZU_CTRL1       0x93u
#define MZ07_DRV2604_MEIZU_CTRL2       0xF5u
#define MZ07_DRV2604_MEIZU_CTRL3       0x80u
#define MZ07_DRV2604_MEIZU_CTRL4       0x30u

static inline int
mz07_drv260x_write_reg(const mz07_i2c_bus_t *bus, uint8_t reg, uint8_t val)
{
	uint8_t pair[2] = { reg, val };
	return mz07_i2c_write(bus, MZ07_I2C_ADDR_DRV260X, pair, 2u);
}

static inline int
mz07_drv260x_probe(const mz07_i2c_bus_t *bus, uint8_t *out_chip_id)
{
	uint8_t reg = MZ07_DRV260X_REG_STATUS;
	uint8_t status = 0u;
	uint8_t id;
	int rc;

	if (!bus) {
		return MZ07_ERR_INVAL;
	}
	rc = mz07_i2c_wrrd(bus, MZ07_I2C_ADDR_DRV260X, &reg, 1u, &status, 1u);
	if (rc != MZ07_OK) {
		return rc;
	}
	id = (uint8_t)(status & MZ07_DRV260X_STATUS_ID_MASK);
	if (out_chip_id) {
		*out_chip_id = id;
	}
	if (id != MZ07_DRV260X_ID_DRV2604 && id != MZ07_DRV260X_ID_DRV2605) {
		return MZ07_ERR_NODEV;
	}
	return MZ07_OK;
}

/* Apply Meizu LRA0825 tuning & fire crisp RTP click (strictly gated on enabled=true) */
static inline int
mz07_drv260x_trigger_click(const mz07_i2c_bus_t *bus, bool haptic_enabled,
    uint8_t chip_id, uint8_t rtp_magnitude, uint32_t pulse_us)
{
	static const uint8_t meizu_init[][2] = {
		{ MZ07_DRV260X_REG_RATED_VOLT,    MZ07_DRV2604_MEIZU_RATED_VOLT },
		{ MZ07_DRV260X_REG_OD_CLAMP_VOLT, MZ07_DRV2604_MEIZU_OD_CLAMP },
		{ MZ07_DRV260X_REG_CAL_COMP,      MZ07_DRV2604_MEIZU_CAL_COMP },
		{ MZ07_DRV260X_REG_CAL_BACK_EMF,  MZ07_DRV2604_MEIZU_BACK_EMF },
		{ MZ07_DRV260X_REG_FEEDBACK_CTRL, MZ07_DRV2604_MEIZU_FEEDBACK },
		{ MZ07_DRV260X_REG_CTRL1,         MZ07_DRV2604_MEIZU_CTRL1 },
		{ MZ07_DRV260X_REG_CTRL2,         MZ07_DRV2604_MEIZU_CTRL2 },
		{ MZ07_DRV260X_REG_CTRL3,         MZ07_DRV2604_MEIZU_CTRL3 },
		{ MZ07_DRV260X_REG_CTRL4,         MZ07_DRV2604_MEIZU_CTRL4 },
	};
	int rc;

	if (!haptic_enabled) {
		return MZ07_ERR_PERM;
	}
	if (!bus) {
		return MZ07_ERR_INVAL;
	}

	if (chip_id == MZ07_DRV260X_ID_DRV2605) {
		/* DRV2605 (MX6): ROM waveform #1 (strong click 100%) */
		rc = mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_MODE, MZ07_DRV260X_MODE_INT_TRIG);
		if (rc != MZ07_OK) return rc;
		rc = mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_LIB_SEL, 0x06u); /* LRA ROM lib */
		if (rc != MZ07_OK) return rc;
		rc = mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_WV_SEQ_1, 0x01u);
		if (rc != MZ07_OK) return rc;
		rc = mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_WV_SEQ_2, 0x00u);
		if (rc != MZ07_OK) return rc;
		return mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_GO, 0x01u);
	}

	/* DRV2604 (PRO 7S): no ROM library -> Meizu LRA0825 tuning + RTP pulse */
	for (size_t i = 0; i < sizeof(meizu_init) / sizeof(meizu_init[0]); i++) {
		rc = mz07_drv260x_write_reg(bus, meizu_init[i][0], meizu_init[i][1]);
		if (rc != MZ07_OK) {
			return rc;
		}
	}
	rc = mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_MODE, MZ07_DRV260X_MODE_RTP);
	if (rc != MZ07_OK) return rc;
	rc = mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_RT_PB_IN, rtp_magnitude);
	if (rc != MZ07_OK) return rc;
	if (bus->udelay && pulse_us > 0u) {
		bus->udelay(bus->ctx, pulse_us);
	}
	rc = mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_RT_PB_IN, 0x00u);
	if (rc != MZ07_OK) return rc;
	return mz07_drv260x_write_reg(bus, MZ07_DRV260X_REG_MODE, MZ07_DRV260X_MODE_STANDBY);
}

/* =========================================================================
 * XNU Kernel Cross-Module Prototypes (guarded by #ifdef KERNEL)
 * ========================================================================= */
#ifdef KERNEL
/* Shared PWRAP WACS2 lock (mtk_meizu_pwrap_batt.c) */
void meizu_pwrap_lock(void);
void meizu_pwrap_unlock(void);
int  meizu_pwrap_read_reg(uint16_t pmic_reg, uint16_t *out_val);
int  meizu_pwrap_write_reg(uint16_t pmic_reg, uint16_t val);

/* Polled-PIO I2C bus API (mtk_meizu_i2c.c) */
int  meizu_i2c_init_platform(mz07_platform_t plat);
int  meizu_i2c_write(uint32_t bus_id, uint8_t addr7, const uint8_t *tx, size_t len);
int  meizu_i2c_read(uint32_t bus_id, uint8_t addr7, uint8_t *rx, size_t len);
int  meizu_i2c_wrrd(uint32_t bus_id, uint8_t addr7,
    const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len);
int  meizu_i2c_read_seq(uint32_t bus_id, uint8_t addr7,
    uint8_t start_reg, uint8_t *rx, size_t rx_len, bool auto_inc);
void meizu_haptic_click(void);

/* Subsystem init entry points (called from redwood_input_init) */
void mtk_meizu_i2c_init(void);
void mtk_meizu_touch_init(void);
void mtk_meizu_pwrap_batt_init(void);
void mtk_meizu_keys_init(void);
#endif /* KERNEL */

#ifdef __cplusplus
}
#endif

#endif /* MTK_MEIZU_I2C_PWRAP_LOGIC_H */

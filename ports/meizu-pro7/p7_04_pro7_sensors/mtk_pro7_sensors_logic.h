/*
 * mtk_pro7_sensors_logic.h
 *
 * Pure freestanding C11 physical sensors hardware logic & Smart Flip-to-Rear-AMOLED
 * state machine for Meizu PRO 7 Standard (M1792L, MediaTek MT6757CD / Helio P25)
 * on HakiOS / XNU-8796.
 *
 * Compiles cleanly under both XNU (-DKERNEL -mcpu=cortex-a53) and host C11
 * (-std=c11 -Wall -Wextra -Wpedantic -Werror). Zero libc dependencies.
 *
 * SILICON-VERIFIED PHYSICAL SENSORS ON MEIZU PRO 7 (M1792L):
 *   1. 6-Axis IMU (Accel + Gyro): InvenSense ICM-20608-D
 *        Bus: I2C2 (0x11015000, id=2, 200 kHz, open-drain), addr 0x68, EINT 1
 *        WHO_AM_I (0x75) = 0xAE (live silicon twrp-dmesg.txt:3129-3156)
 *        Stock DTS axis map: axis_map={1,0,2}, negate={1,0,0} -> (-Y, +X, +Z)
 *        Second-source DTS fallback: ST LSM6DS3 @ I2C2 0x6A, WHO_AM_I (0x0F) = 0x69
 *   2. Ambient Light Sensor (RGB+Clear): ROHM BH1745NUC
 *        Bus: I2C1 (0x11014000, id=1, 400 kHz, open-drain), addr 0x38
 *        MANUF_ID (0x92) = 0xE0, PART_ID (0x40[5:0]) = 0x0B (twrp-dmesg.txt:1271)
 *   3. Proximity Sensor (+ Fallback ALS): Sensortek STK3311-SR
 *        Bus: I2C1 (0x11014000, id=1, 400 kHz, open-drain), addr 0x48, EINT 3 (GPIO 3)
 *        PDT_ID (0x3E) = 0x15 (RID 0xCA; twrp-dmesg.txt:1266), family 0x10..0x3F
 *        Second-source DTS fallback: Broadcom APDS-9922 @ I2C1 0x53, PART_ID (0x06) = 0xB3
 *   4. 3-Axis Magnetometer: MEMSIC MMC3530X
 *        Bus: I2C1 (0x11014000, id=1, 400 kHz, open-drain), addr 0x30
 *        PRODUCT_ID (0x20) = 0x09 (twrp-dmesg.txt:3160-3161)
 *        Second-source DTS fallback: AKM AK09911C @ I2C1 0x0C, WIA1/2 = 0x48/0x05
 *   5. Hall Magnetic Flip-Cover Switch: ROHM BU52013HFV ("meizu, hall")
 *        Read-only GPIO 13 DIN (0x10005000 + 0x0200, bit 13, active-low)
 *        EINT 13 (0x0D), debounce 32000 us (pro7s-stock-boot-dtb.dts:4955-4965)
 *
 * SAFETY:
 *   Every I2C/MMIO hardware write is gated by `allow_hw_writes` (bound to
 *   boot-arg `meizu_sensors=0|1`, default 0 = ZERO hardware writes).
 */

#ifndef MTK_PRO7_SENSORS_LOGIC_H
#define MTK_PRO7_SENSORS_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Error Codes (POSIX-compatible, freestanding)
 * ========================================================================= */

#define PRO7_SENS_OK            0
#define PRO7_SENS_ERR_PERM     (-1)   /* EPERM: blocked by meizu_sensors=0 gate */
#define PRO7_SENS_ERR_IO       (-5)   /* EIO: bus or MMIO failure */
#define PRO7_SENS_ERR_NXIO     (-6)   /* ENXIO: I2C NACK / ACKERR */
#define PRO7_SENS_ERR_AGAIN    (-11)  /* EAGAIN: data-ready bit not set yet */
#define PRO7_SENS_ERR_BUSY     (-16)  /* EBUSY: controller busy */
#define PRO7_SENS_ERR_NODEV    (-19)  /* ENODEV: chip absent or wrong WHO_AM_I */
#define PRO7_SENS_ERR_INVAL    (-22)  /* EINVAL: bad parameter */
#define PRO7_SENS_ERR_TIMEDOUT (-110) /* ETIMEDOUT: PIO poll timeout */

/* =========================================================================
 * 2. Verified MT6757CD (PRO 7 / M1792L) Physical Bases & I2C Bus Map
 *
 * Verified from pro7s-stock-boot-dtb.dts:2708-3199 & MZ07:
 *   NOTE (MZ07 I2C3/I2C5 reg-swap trap!):
 *     DT node i2c@1100f000 has id=<3> and reg=<0x11011000> (BQ27532 @ 0x55)
 *     DT node i2c@11011000 has id=<5> and reg=<0x1100f000> (RT5081 @ 0x34/0x4E)
 *   Sensor buses I2C1 (0x11014000) and I2C2 (0x11015000) are NOT swapped:
 *     DT node i2c@11014000 has id=<1> and reg=<0x11014000> (400 kHz, SPI 270)
 *     DT node i2c@11015000 has id=<2> and reg=<0x11015000> (200 kHz, SPI 271)
 * ========================================================================= */

#define PRO7_I2C_MMIO_SIZE          0x1000u

#define PRO7_I2C0_BUS_ID            0u
#define PRO7_I2C0_PHYS              0x11007000ULL /* DRV2604 @ 0x5A, 400 kHz */

#define PRO7_I2C1_BUS_ID            1u
#define PRO7_I2C1_PHYS              0x11014000ULL /* BH1745, STK3311, MMC3530 */
#define PRO7_I2C1_DMA_PHYS          0x11000380ULL
#define PRO7_I2C1_SPI               270u          /* 0x10E */
#define PRO7_I2C1_FREQ_HZ           400000u       /* 0x61A80 */

#define PRO7_I2C2_BUS_ID            2u
#define PRO7_I2C2_PHYS              0x11015000ULL /* ICM20608D, LSM6DS3, CS43130, TFA98xx */
#define PRO7_I2C2_DMA_PHYS          0x11000400ULL
#define PRO7_I2C2_SPI               271u          /* 0x10F */
#define PRO7_I2C2_FREQ_HZ           200000u       /* 0x30D40 */

/* Documented MZ07 swap trap buses (not touched by sensor driver) */
#define PRO7_I2C3_BUS_ID            3u
#define PRO7_I2C3_PHYS              0x11011000ULL /* DT node i2c@1100f000, reg=0x11011000 */
#define PRO7_I2C5_BUS_ID            5u
#define PRO7_I2C5_PHYS              0x1100F000ULL /* DT node i2c@11011000, reg=0x1100f000 */

/* GPIO & EINT physical bases (pro7s-stock-boot-dtb.dts:2030-2069, mtk_gpio_base.h:48) */
#define PRO7_GPIO_PHYS              0x10005000ULL
#define PRO7_GPIO_MMIO_SIZE         0x1000u
#define PRO7_GPIO_DIN0_OFF          0x0200u /* GPIO 0..31 input level register (read-only) */
#define PRO7_EINTC_PHYS             0x1000B000ULL

/* Verified sensor EINTs / GPIOs */
#define PRO7_IMU_EINT_NUM           1u    /* pro7s-stock-boot-dtb.dts:3083 (rising edge) */
#define PRO7_ALSPS_EINT_NUM         3u    /* pro7s-stock-boot-dtb.dts:2987 (falling edge, GPIO 3) */
#define PRO7_HALL_EINT_NUM          13u   /* pro7s-stock-boot-dtb.dts:4958 (level-low, GPIO 13) */
#define PRO7_HALL_GPIO_BIT          (1u << PRO7_HALL_EINT_NUM) /* 0x2000 */
#define PRO7_HALL_DEBOUNCE_US       32000u /* 0x7D00 = 32 ms */
#define PRO7_HALL_DEBOUNCE_MS       32u

/* Verified 7-bit I2C addresses */
#define PRO7_ADDR_ICM20608D         0x68u /* I2C2: Primary 6-axis Accel+Gyro */
#define PRO7_ADDR_LSM6DS3           0x6Au /* I2C2: Second-source 6-axis Accel+Gyro */
#define PRO7_ADDR_BH1745            0x38u /* I2C1: Primary RGB+Clear ALS */
#define PRO7_ADDR_STK3311           0x48u /* I2C1: Primary PS (+ fallback ALS) */
#define PRO7_ADDR_APDS9922          0x53u /* I2C1: Second-source ALS/PS */
#define PRO7_ADDR_MMC3530           0x30u /* I2C1: Primary 3-axis Magnetometer */
#define PRO7_ADDR_AK09911           0x0Cu /* I2C1: Second-source 3-axis Magnetometer */
#define PRO7_ADDR_AF8133            0x1Eu /* I2C1: Alternate DTS magnetometer */

/* =========================================================================
 * 3. MT6757 mt65xx_i2c V1 Polled-PIO Engine (MZ07-compatible)
 *
 * Verified against pro7s-kernel-lts44/drivers/i2c/busses/i2c-mtk.h:144-169
 * and meizu-ios-work/mz07_i2c_touch_mback_pwrap/mtk_meizu_i2c_pwrap_logic.h
 * ========================================================================= */

#define PRO7_I2C_REG_DATA_PORT        0x00u
#define PRO7_I2C_REG_SLAVE_ADDR       0x04u
#define PRO7_I2C_REG_INTR_MASK        0x08u
#define PRO7_I2C_REG_INTR_STAT        0x0Cu
#define PRO7_I2C_REG_CONTROL          0x10u
#define PRO7_I2C_REG_TRANSFER_LEN     0x14u
#define PRO7_I2C_REG_TRANSAC_LEN      0x18u
#define PRO7_I2C_REG_DELAY_LEN        0x1Cu
#define PRO7_I2C_REG_TIMING           0x20u
#define PRO7_I2C_REG_START            0x24u
#define PRO7_I2C_REG_EXT_CONF         0x28u
#define PRO7_I2C_REG_FIFO_STAT        0x30u
#define PRO7_I2C_REG_FIFO_THRESH      0x34u
#define PRO7_I2C_REG_FIFO_ADDR_CLR    0x38u
#define PRO7_I2C_REG_IO_CONFIG        0x40u
#define PRO7_I2C_REG_HS               0x48u
#define PRO7_I2C_REG_SOFTRESET        0x50u
#define PRO7_I2C_REG_DCM_EN           0x54u
#define PRO7_I2C_REG_DEBUGSTAT        0x64u
#define PRO7_I2C_REG_TRANSFER_LEN_AUX 0x6Cu
#define PRO7_I2C_REG_CLOCK_DIV        0x70u

#define PRO7_I2C_INTR_COMP            (1u << 0)
#define PRO7_I2C_INTR_ACKERR          (1u << 1)
#define PRO7_I2C_INTR_HS_NACKERR      (1u << 2)
#define PRO7_I2C_INTR_ALL             (PRO7_I2C_INTR_COMP | PRO7_I2C_INTR_ACKERR | PRO7_I2C_INTR_HS_NACKERR)

#define PRO7_I2C_CTRL_RS              (1u << 1)
#define PRO7_I2C_CTRL_CLK_EXT_EN      (1u << 3)
#define PRO7_I2C_CTRL_DIR_CHANGE      (1u << 4)
#define PRO7_I2C_CTRL_ACKERR_DET_EN   (1u << 5)

#define PRO7_I2C_MT6757_EXT_CONF      0x0201u
#define PRO7_I2C_IO_OPEN_DRAIN        0x0003u
#define PRO7_I2C_PIO_FIFO_DEPTH       8u

typedef uint16_t (*pro7_mmio_rd16_fn)(void *ctx, uint32_t offset);
typedef void     (*pro7_mmio_wr16_fn)(void *ctx, uint32_t offset, uint16_t val);
typedef uint32_t (*pro7_mmio_rd32_fn)(void *ctx, uint32_t offset);
typedef void     (*pro7_udelay_fn)(void *ctx, uint32_t us);

typedef struct {
	void              *ctx;
	pro7_mmio_rd16_fn  rd16;
	pro7_mmio_wr16_fn  wr16;
	pro7_udelay_fn     udelay;
	uint32_t           bus_id;
	uint64_t           phys_base;
	uint32_t           speed_hz;
	uint16_t           timing_reg;   /* 0 = preserve LK timing */
	uint16_t           ext_conf;     /* PRO7_I2C_MT6757_EXT_CONF (0x0201) */
	uint32_t           poll_limit;
	bool               allow_hw_writes; /* STRICT BOOT-ARG GATE: default false! */
	uint32_t           tx_count;
	uint32_t           err_nack_count;
	uint32_t           err_timeout_count;
	uint32_t           write_blocked_count;
} pro7_mt65xx_i2c_t;

static inline int
pro7_mt65xx_i2c_wait_comp(pro7_mt65xx_i2c_t *bus, uint16_t *out_stat)
{
	uint32_t limit = bus->poll_limit != 0u ? bus->poll_limit : 50000u;
	uint32_t i;

	for (i = 0u; i < limit; i++) {
		uint16_t st = bus->rd16(bus->ctx, PRO7_I2C_REG_INTR_STAT);
		if ((st & PRO7_I2C_INTR_ALL) != 0u) {
			bus->wr16(bus->ctx, PRO7_I2C_REG_INTR_STAT, st & PRO7_I2C_INTR_ALL);
			if (out_stat != NULL) {
				*out_stat = st;
			}
			if ((st & (PRO7_I2C_INTR_ACKERR | PRO7_I2C_INTR_HS_NACKERR)) != 0u) {
				bus->err_nack_count++;
				/* Soft-reset controller to clear stuck FSM after NACK */
				bus->wr16(bus->ctx, PRO7_I2C_REG_SOFTRESET, 0x0001u);
				bus->wr16(bus->ctx, PRO7_I2C_REG_FIFO_ADDR_CLR, 0x0001u);
				return PRO7_SENS_ERR_NXIO;
			}
			return PRO7_SENS_OK;
		}
		if (bus->udelay != NULL) {
			bus->udelay(bus->ctx, 2u);
		}
	}
	bus->err_timeout_count++;
	bus->wr16(bus->ctx, PRO7_I2C_REG_SOFTRESET, 0x0001u);
	return PRO7_SENS_ERR_TIMEDOUT;
}

static inline int
pro7_mt65xx_i2c_xfer_pio(pro7_mt65xx_i2c_t *bus, uint8_t addr7,
    const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len)
{
	uint16_t ctrl = PRO7_I2C_CTRL_ACKERR_DET_EN | PRO7_I2C_CTRL_CLK_EXT_EN;
	size_t i;
	int rc;

	if (bus == NULL || bus->rd16 == NULL || bus->wr16 == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	if (!bus->allow_hw_writes) {
		bus->write_blocked_count++;
		return PRO7_SENS_ERR_PERM;
	}
	if (addr7 > 0x7Fu || (tx_len == 0u && rx_len == 0u)) {
		return PRO7_SENS_ERR_INVAL;
	}
	if (tx_len > PRO7_I2C_PIO_FIFO_DEPTH || rx_len > PRO7_I2C_PIO_FIFO_DEPTH) {
		return PRO7_SENS_ERR_INVAL;
	}
	if ((tx_len > 0u && tx == NULL) || (rx_len > 0u && rx == NULL)) {
		return PRO7_SENS_ERR_INVAL;
	}

	bus->wr16(bus->ctx, PRO7_I2C_REG_INTR_MASK, 0x0000u);
	bus->wr16(bus->ctx, PRO7_I2C_REG_INTR_STAT, PRO7_I2C_INTR_ALL);
	bus->wr16(bus->ctx, PRO7_I2C_REG_FIFO_ADDR_CLR, 0x0001u);
	bus->wr16(bus->ctx, PRO7_I2C_REG_IO_CONFIG, PRO7_I2C_IO_OPEN_DRAIN);
	bus->wr16(bus->ctx, PRO7_I2C_REG_DCM_EN, 0x0000u);
	bus->wr16(bus->ctx, PRO7_I2C_REG_DELAY_LEN, 0x0002u);
	bus->wr16(bus->ctx, PRO7_I2C_REG_EXT_CONF,
	    bus->ext_conf != 0u ? bus->ext_conf : PRO7_I2C_MT6757_EXT_CONF);
	if (bus->timing_reg != 0u) {
		bus->wr16(bus->ctx, PRO7_I2C_REG_TIMING, bus->timing_reg);
	}

	if (tx_len > 0u && rx_len > 0u) {
		/* Combined write-then-read (WRRD) with repeated START */
		ctrl |= PRO7_I2C_CTRL_RS | PRO7_I2C_CTRL_DIR_CHANGE;
		bus->wr16(bus->ctx, PRO7_I2C_REG_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
		bus->wr16(bus->ctx, PRO7_I2C_REG_CONTROL, ctrl);
		bus->wr16(bus->ctx, PRO7_I2C_REG_TRANSFER_LEN, (uint16_t)tx_len);
		bus->wr16(bus->ctx, PRO7_I2C_REG_TRANSFER_LEN_AUX, (uint16_t)rx_len);
		bus->wr16(bus->ctx, PRO7_I2C_REG_TRANSAC_LEN, 2u);
		for (i = 0u; i < tx_len; i++) {
			bus->wr16(bus->ctx, PRO7_I2C_REG_DATA_PORT, (uint16_t)tx[i]);
		}
	} else if (tx_len > 0u) {
		/* Pure write */
		bus->wr16(bus->ctx, PRO7_I2C_REG_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
		bus->wr16(bus->ctx, PRO7_I2C_REG_CONTROL, ctrl);
		bus->wr16(bus->ctx, PRO7_I2C_REG_TRANSFER_LEN, (uint16_t)tx_len);
		bus->wr16(bus->ctx, PRO7_I2C_REG_TRANSAC_LEN, 1u);
		for (i = 0u; i < tx_len; i++) {
			bus->wr16(bus->ctx, PRO7_I2C_REG_DATA_PORT, (uint16_t)tx[i]);
		}
	} else {
		/* Pure read */
		bus->wr16(bus->ctx, PRO7_I2C_REG_SLAVE_ADDR,
		    (uint16_t)(((uint16_t)addr7 << 1) | 1u));
		bus->wr16(bus->ctx, PRO7_I2C_REG_CONTROL, ctrl);
		bus->wr16(bus->ctx, PRO7_I2C_REG_TRANSFER_LEN, (uint16_t)rx_len);
		bus->wr16(bus->ctx, PRO7_I2C_REG_TRANSAC_LEN, 1u);
	}

	bus->wr16(bus->ctx, PRO7_I2C_REG_START, 0x0001u);
	rc = pro7_mt65xx_i2c_wait_comp(bus, NULL);
	if (rc != PRO7_SENS_OK) {
		return rc;
	}
	for (i = 0u; i < rx_len; i++) {
		rx[i] = (uint8_t)(bus->rd16(bus->ctx, PRO7_I2C_REG_DATA_PORT) & 0xFFu);
	}
	bus->tx_count++;
	return PRO7_SENS_OK;
}

/* Chunked register read helper (handles > 8 byte bursts cleanly over 8-byte PIO FIFO) */
static inline int
pro7_mt65xx_i2c_read_reg(pro7_mt65xx_i2c_t *bus, uint8_t addr7,
    uint8_t start_reg, uint8_t *rx, size_t rx_len)
{
	size_t off = 0u;

	if (rx == NULL || rx_len == 0u) {
		return PRO7_SENS_ERR_INVAL;
	}
	while (off < rx_len) {
		size_t chunk = rx_len - off;
		uint8_t reg;
		int rc;

		if (chunk > PRO7_I2C_PIO_FIFO_DEPTH) {
			chunk = PRO7_I2C_PIO_FIFO_DEPTH;
		}
		reg = (uint8_t)(start_reg + (uint8_t)off);
		rc = pro7_mt65xx_i2c_xfer_pio(bus, addr7, &reg, 1u, &rx[off], chunk);
		if (rc != PRO7_SENS_OK) {
			return rc;
		}
		off += chunk;
	}
	return PRO7_SENS_OK;
}

static inline int
pro7_mt65xx_i2c_write_reg(pro7_mt65xx_i2c_t *bus, uint8_t addr7,
    uint8_t reg, uint8_t val)
{
	uint8_t buf[2];
	buf[0] = reg;
	buf[1] = val;
	return pro7_mt65xx_i2c_xfer_pio(bus, addr7, buf, 2u, NULL, 0u);
}

/* Pluggable bus ops used by all sensor drivers (works with mt65xx_i2c or host mocks) */
typedef int  (*pro7_bus_read_reg_fn)(void *ctx, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t *buf, size_t len);
typedef int  (*pro7_bus_write_reg_fn)(void *ctx, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t val);
typedef void (*pro7_bus_mdelay_fn)(void *ctx, uint32_t ms);

typedef struct {
	void                  *ctx;
	pro7_bus_read_reg_fn   read_reg;
	pro7_bus_write_reg_fn  write_reg;
	pro7_bus_mdelay_fn     mdelay;
	bool                   allow_hw_writes; /* Mirrors boot-arg meizu_sensors=1 */
} pro7_sensor_bus_ops_t;

static inline int
pro7_bus_read(const pro7_sensor_bus_ops_t *ops, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t *buf, size_t len)
{
	if (ops == NULL || ops->read_reg == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	if (!ops->allow_hw_writes) {
		return PRO7_SENS_ERR_PERM;
	}
	return ops->read_reg(ops->ctx, bus_id, addr7, reg, buf, len);
}

static inline int
pro7_bus_write(const pro7_sensor_bus_ops_t *ops, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t val)
{
	if (ops == NULL || ops->write_reg == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	if (!ops->allow_hw_writes) {
		return PRO7_SENS_ERR_PERM;
	}
	return ops->write_reg(ops->ctx, bus_id, addr7, reg, val);
}

static inline void
pro7_bus_delay_ms(const pro7_sensor_bus_ops_t *ops, uint32_t ms)
{
	if (ops != NULL && ops->mdelay != NULL && ms > 0u) {
		ops->mdelay(ops->ctx, ms);
	}
}

/* =========================================================================
 * 4. Axis Remapping & Orientation Matrices -> iOS CoreMotion Convention
 *
 * iOS CoreMotion / backboardd frame (standing portrait, viewing front OLED):
 *   +X: right edge of device
 *   +Y: top edge of device
 *   +Z: straight out of front OLED screen (toward user)
 *   1g = 9.80665 m/s^2 = 9806.65 mm/s^2 = 9,806,650 um/s^2
 *
 * Gravity proper-acceleration readout (matches iOS & Android sensor convention):
 *   Face-up flat on desk   : ( 0,      0,     +9807 mm/s^2 )
 *   Face-down flat on desk : ( 0,      0,     -9807 mm/s^2 )  [rear 1.91" AMOLED up!]
 *   Portrait upright       : ( 0,    +9807,    0    mm/s^2 )
 *   Landscape-left         : (+9807,  0,       0    mm/s^2 )
 * ========================================================================= */

#define PRO7_GRAVITY_UM_S2          9806650LL /* 9.80665 m/s^2 in um/s^2 */
#define PRO7_GRAVITY_MM_S2          9807      /* rounded mm/s^2 */

typedef struct {
	uint8_t map[3];   /* output axis i takes raw axis map[i] (0=x, 1=y, 2=z) */
	int8_t  sign[3];  /* +1 or -1 */
} pro7_axis_map_t;

/* Stock PRO 7 ICM-20608-D DTS map (pro7s-stock-boot-dtb.dts:3085-3090):
 *   axis_map_x=<1>, axis_map_y=<0>, axis_map_z=<2>
 *   negate_x=<1>,   negate_y=<0>,   negate_z=<0>
 *   => board_x = -raw_y, board_y = +raw_x, board_z = +raw_z  (det = +1)
 */
static inline pro7_axis_map_t
pro7_axis_map_icm20608d_stock(void)
{
	pro7_axis_map_t m = { { 1u, 0u, 2u }, { -1, 1, 1 } };
	return m;
}

/* MediaTek hwmsensor direction table (0..7), all proper right-handed rotations (det = +1).
 * Stock DTS cust_accel@0 (lsm6ds3hg), cust_gyro@0 (lsm6ds3hgy), cust_mag@0 (akm09911)
 * specify direction = <7>.
 */
static inline pro7_axis_map_t
pro7_axis_map_mtk_direction(uint8_t direction)
{
	static const pro7_axis_map_t table[8] = {
		{ { 0u, 1u, 2u }, {  1,  1,  1 } }, /* 0: (+X, +Y, +Z) */
		{ { 1u, 0u, 2u }, { -1,  1,  1 } }, /* 1: (-Y, +X, +Z) [matches ICM20608D DTS!] */
		{ { 0u, 1u, 2u }, { -1, -1,  1 } }, /* 2: (-X, -Y, +Z) */
		{ { 1u, 0u, 2u }, {  1, -1,  1 } }, /* 3: (+Y, -X, +Z) */
		{ { 0u, 1u, 2u }, { -1,  1, -1 } }, /* 4: (-X, +Y, -Z) */
		{ { 1u, 0u, 2u }, {  1,  1, -1 } }, /* 5: (+Y, +X, -Z) */
		{ { 0u, 1u, 2u }, {  1, -1, -1 } }, /* 6: (+X, -Y, -Z) */
		{ { 1u, 0u, 2u }, { -1, -1, -1 } }  /* 7: (-Y, -X, -Z) [cust_accel/gyro/mag] */
	};
	return table[direction & 7u];
}

static inline void
pro7_apply_axis_map_i32(const pro7_axis_map_t *m, const int32_t in[3], int32_t out[3])
{
	int32_t tmp[3];
	uint32_t i;

	for (i = 0u; i < 3u; i++) {
		uint8_t idx = (m->map[i] < 3u) ? m->map[i] : (uint8_t)i;
		int32_t v   = in[idx];
		tmp[i] = (m->sign[i] < 0) ? -v : v;
	}
	out[0] = tmp[0];
	out[1] = tmp[1];
	out[2] = tmp[2];
}

static inline int32_t
pro7_axis_map_determinant(const pro7_axis_map_t *m)
{
	int32_t mat[3][3] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
	uint32_t i;

	for (i = 0u; i < 3u; i++) {
		if (m->map[i] < 3u) {
			mat[i][m->map[i]] = (int32_t)m->sign[i];
		}
	}
	return mat[0][0] * (mat[1][1] * mat[2][2] - mat[1][2] * mat[2][1])
	     - mat[0][1] * (mat[1][0] * mat[2][2] - mat[1][2] * mat[2][0])
	     + mat[0][2] * (mat[1][0] * mat[2][1] - mat[1][1] * mat[2][0]);
}

/* =========================================================================
 * 5. Sensor Chip #1: InvenSense ICM-20608-D (Primary 6-Axis IMU, I2C2 0x68)
 *    + Second-Source ST LSM6DS3 (I2C2 0x6A)
 * ========================================================================= */

/* ICM-20608-D registers (verified icm20608d.h:15-46 & datasheet) */
#define ICM20608D_REG_SMPLRT_DIV      0x19u
#define ICM20608D_REG_CONFIG          0x1Au
#define ICM20608D_REG_GYRO_CONFIG     0x1Bu
#define ICM20608D_REG_ACCEL_CONFIG    0x1Cu
#define ICM20608D_REG_ACCEL_CONFIG2   0x1Du
#define ICM20608D_REG_ACCEL_XOUT_H    0x3Bu /* 14-byte big-endian burst 0x3B..0x48 */
#define ICM20608D_REG_TEMP_OUT_H      0x41u
#define ICM20608D_REG_GYRO_XOUT_H     0x43u
#define ICM20608D_REG_USER_CTRL       0x6Au
#define ICM20608D_REG_PWR_MGMT_1      0x6Bu
#define ICM20608D_REG_PWR_MGMT_2      0x6Cu
#define ICM20608D_REG_WHO_AM_I        0x75u

#define ICM20608D_WHO_AM_I_VAL        0xAEu /* Confirmed live silicon twrp-dmesg.txt:3130 */
#define ICM20608D_PWR_RESET           0x80u
#define ICM20608D_PWR_CLK_PLL         0x01u
#define ICM20608D_CFG_DLPF_41HZ       0x03u
#define ICM20608D_GYRO_FS_2000DPS     0x18u /* FS_SEL=3 -> 16.4 LSB/dps */
#define ICM20608D_ACCEL_FS_2G         0x00u /* AFS_SEL=0 -> 16384 LSB/g */
#define ICM20608D_ACCEL_DLPF_44HZ     0x03u

/* ST LSM6DS3 second-source registers (pro7s-stock-boot-dtb.dts:3071, lsm6ds3-acc.h:23,45) */
#define LSM6DS3_REG_WHO_AM_I          0x0Fu
#define LSM6DS3_WHO_AM_I_VAL          0x69u /* LSM6DS3 / LSM6DS3H */
#define LSM6DS3_WHO_AM_I_VAL_C        0x6Au /* LSM6DS3TR-C variant */
#define LSM6DS3_REG_CTRL1_XL          0x10u
#define LSM6DS3_REG_CTRL2_G           0x11u
#define LSM6DS3_REG_CTRL3_C           0x12u
#define LSM6DS3_REG_OUTX_L_G          0x22u /* 12-byte little-endian burst 0x22..0x2D */
#define LSM6DS3_REG_OUTX_L_XL         0x28u

typedef enum {
	PRO7_IMU_NONE      = 0,
	PRO7_IMU_ICM20608D = 1,
	PRO7_IMU_LSM6DS3   = 2
} pro7_imu_kind_t;

typedef struct {
	pro7_imu_kind_t kind;
	uint8_t         addr7;
	uint8_t         chip_id;
	uint8_t         accel_fs_sel; /* ICM: 0=2g, 1=4g, 2=8g, 3=16g */
	uint8_t         gyro_fs_sel;  /* ICM: 0=250, 1=500, 2=1000, 3=2000 dps */
	pro7_axis_map_t axis_map;
} pro7_imu_state_t;

typedef struct {
	int32_t accel_um_s2[3]; /* Board / CoreMotion frame, um/s^2 (1g = 9,806,650) */
	int32_t accel_mm_s2[3]; /* Board / CoreMotion frame, mm/s^2 (1g = 9,807) */
	int32_t gyro_urad_s[3]; /* Board / CoreMotion frame, urad/s */
	int32_t gyro_mrad_s[3]; /* Board / CoreMotion frame, mrad/s */
	int32_t temp_mdegc;     /* Die temperature in milli-degC */
	int16_t raw_accel[3];   /* Unmapped sensor raw counts */
	int16_t raw_gyro[3];    /* Unmapped sensor raw counts */
} pro7_imu_sample_t;

static inline int16_t
pro7_be16_to_s16(uint8_t hi, uint8_t lo)
{
	uint16_t u = (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
	return (int16_t)u;
}

static inline int16_t
pro7_le16_to_s16(uint8_t lo, uint8_t hi)
{
	uint16_t u = (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
	return (int16_t)u;
}

static inline int32_t
pro7_div_round_i64(int64_t num, int64_t den)
{
	if (den <= 0LL) {
		return 0;
	}
	if (num >= 0LL) {
		return (int32_t)((num + (den / 2LL)) / den);
	}
	return (int32_t)((num - (den / 2LL)) / den);
}

static inline void
pro7_icm20608d_decode_burst(const pro7_imu_state_t *st, const uint8_t raw14[14],
    pro7_imu_sample_t *out)
{
	static const int64_t accel_lsb_per_g[4] = { 16384LL, 8192LL, 4096LL, 2048LL };
	/* Gyro LSB per 10 dps: 131.0, 65.5, 32.8, 16.4 -> x10 = 1310, 655, 328, 164 */
	static const int64_t gyro_lsb_x10[4] = { 1310LL, 655LL, 328LL, 164LL };
	int32_t a_sensor_um[3];
	int32_t g_sensor_urad[3];
	int16_t temp_raw;
	int64_t a_div = accel_lsb_per_g[st->accel_fs_sel & 3u];
	int64_t g_div = gyro_lsb_x10[st->gyro_fs_sel & 3u] * 100LL;
	uint32_t i;

	/* ICM-20608-D outputs BIG-ENDIAN 16-bit two's-complement words (0x3B..0x48).
	 * NOTE: This fixes the little-endian byte-swap bug in pro7s-kernel-lts44's
	 * icm20608d.c:167 & icm20608d_gyro.c:127.
	 */
	for (i = 0u; i < 3u; i++) {
		out->raw_accel[i] = pro7_be16_to_s16(raw14[2u * i], raw14[2u * i + 1u]);
		out->raw_gyro[i]  = pro7_be16_to_s16(raw14[8u + 2u * i], raw14[8u + 2u * i + 1u]);
		a_sensor_um[i]    = pro7_div_round_i64((int64_t)out->raw_accel[i] * PRO7_GRAVITY_UM_S2, a_div);
		/* 1 dps = 17453.29252 urad/s -> raw * 17453293 / (lsb_x10 * 100) */
		g_sensor_urad[i]  = pro7_div_round_i64((int64_t)out->raw_gyro[i] * 17453293LL, g_div);
	}
	temp_raw = pro7_be16_to_s16(raw14[6], raw14[7]);
	out->temp_mdegc = pro7_div_round_i64((int64_t)temp_raw * 10000LL, 3268LL) + 25000;

	pro7_apply_axis_map_i32(&st->axis_map, a_sensor_um, out->accel_um_s2);
	pro7_apply_axis_map_i32(&st->axis_map, g_sensor_urad, out->gyro_urad_s);
	for (i = 0u; i < 3u; i++) {
		out->accel_mm_s2[i] = pro7_div_round_i64((int64_t)out->accel_um_s2[i], 1000LL);
		out->gyro_mrad_s[i] = pro7_div_round_i64((int64_t)out->gyro_urad_s[i], 1000LL);
	}
}

static inline void
pro7_lsm6ds3_decode_burst(const pro7_imu_state_t *st, const uint8_t raw12[12],
    pro7_imu_sample_t *out)
{
	int32_t a_sensor_um[3];
	int32_t g_sensor_urad[3];
	uint32_t i;

	/* LSM6DS3 outputs LITTLE-ENDIAN: 0x22..0x27 gyro (70 mdps/LSB @ +-2000 dps),
	 * 0x28..0x2D accel (0.061 mg/LSB @ +-2g).
	 */
	for (i = 0u; i < 3u; i++) {
		out->raw_gyro[i]  = pro7_le16_to_s16(raw12[2u * i], raw12[2u * i + 1u]);
		out->raw_accel[i] = pro7_le16_to_s16(raw12[6u + 2u * i], raw12[6u + 2u * i + 1u]);
		/* 0.061 mg/LSB = 0.061e-3 * 9806650 um/s^2 = 598.20565 um/s^2 */
		a_sensor_um[i]    = pro7_div_round_i64((int64_t)out->raw_accel[i] * 598206LL, 1000LL);
		/* 70 mdps/LSB = 0.07 * 17453.29252 urad/s = 1221.7305 urad/s */
		g_sensor_urad[i]  = pro7_div_round_i64((int64_t)out->raw_gyro[i] * 1221730LL, 1000LL);
	}
	out->temp_mdegc = 25000;

	pro7_apply_axis_map_i32(&st->axis_map, a_sensor_um, out->accel_um_s2);
	pro7_apply_axis_map_i32(&st->axis_map, g_sensor_urad, out->gyro_urad_s);
	for (i = 0u; i < 3u; i++) {
		out->accel_mm_s2[i] = pro7_div_round_i64((int64_t)out->accel_um_s2[i], 1000LL);
		out->gyro_mrad_s[i] = pro7_div_round_i64((int64_t)out->gyro_urad_s[i], 1000LL);
	}
}

static inline int
pro7_imu_probe_and_init(const pro7_sensor_bus_ops_t *ops, pro7_imu_state_t *st,
    uint32_t sample_hz)
{
	uint8_t whoami = 0u;
	uint8_t smplrt_div;
	int rc;

	if (ops == NULL || st == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	st->kind         = PRO7_IMU_NONE;
	st->addr7        = 0u;
	st->chip_id      = 0u;
	st->accel_fs_sel = 0u;
	st->gyro_fs_sel  = 3u;
	st->axis_map     = pro7_axis_map_icm20608d_stock();

	if (!ops->allow_hw_writes) {
		return PRO7_SENS_ERR_PERM;
	}

	/* 1) Primary silicon: InvenSense ICM-20608-D @ I2C2 0x68 */
	rc = pro7_bus_read(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
	    ICM20608D_REG_WHO_AM_I, &whoami, 1u);
	if (rc == PRO7_SENS_OK && whoami == ICM20608D_WHO_AM_I_VAL) {
		uint32_t hz = (sample_hz >= 10u && sample_hz <= 200u) ? sample_hz : 50u;
		smplrt_div = (uint8_t)((1000u / hz) - 1u);

		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_PWR_MGMT_1, ICM20608D_PWR_RESET);
		if (rc != PRO7_SENS_OK) return rc;
		pro7_bus_delay_ms(ops, 100u);

		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_PWR_MGMT_1, ICM20608D_PWR_CLK_PLL);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_PWR_MGMT_2, 0x00u);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_CONFIG, ICM20608D_CFG_DLPF_41HZ);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_SMPLRT_DIV, smplrt_div);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_GYRO_CONFIG, ICM20608D_GYRO_FS_2000DPS);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_ACCEL_CONFIG, ICM20608D_ACCEL_FS_2G);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D,
		    ICM20608D_REG_ACCEL_CONFIG2, ICM20608D_ACCEL_DLPF_44HZ);
		if (rc != PRO7_SENS_OK) return rc;

		st->kind         = PRO7_IMU_ICM20608D;
		st->addr7        = PRO7_ADDR_ICM20608D;
		st->chip_id      = whoami;
		st->accel_fs_sel = 0u;
		st->gyro_fs_sel  = 3u;
		st->axis_map     = pro7_axis_map_icm20608d_stock();
		return PRO7_SENS_OK;
	}

	/* 2) Second-source fallback: ST LSM6DS3 @ I2C2 0x6A */
	whoami = 0u;
	rc = pro7_bus_read(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_LSM6DS3,
	    LSM6DS3_REG_WHO_AM_I, &whoami, 1u);
	if (rc == PRO7_SENS_OK &&
	    (whoami == LSM6DS3_WHO_AM_I_VAL || whoami == LSM6DS3_WHO_AM_I_VAL_C)) {
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_LSM6DS3,
		    LSM6DS3_REG_CTRL3_C, 0x44u); /* BDU + IF_INC */
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_LSM6DS3,
		    LSM6DS3_REG_CTRL1_XL, 0x30u); /* 52 Hz, +-2g */
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C2_BUS_ID, PRO7_ADDR_LSM6DS3,
		    LSM6DS3_REG_CTRL2_G, 0x3Cu); /* 52 Hz, +-2000 dps */
		if (rc != PRO7_SENS_OK) return rc;

		st->kind     = PRO7_IMU_LSM6DS3;
		st->addr7    = PRO7_ADDR_LSM6DS3;
		st->chip_id  = whoami;
		st->axis_map = pro7_axis_map_mtk_direction(7u); /* DTS cust_accel@0 direction=7 */
		return PRO7_SENS_OK;
	}

	return PRO7_SENS_ERR_NODEV;
}

static inline int
pro7_imu_read_sample(const pro7_sensor_bus_ops_t *ops, const pro7_imu_state_t *st,
    pro7_imu_sample_t *out)
{
	int rc;

	if (ops == NULL || st == NULL || out == NULL || st->kind == PRO7_IMU_NONE) {
		return PRO7_SENS_ERR_NODEV;
	}
	if (st->kind == PRO7_IMU_ICM20608D) {
		uint8_t raw14[14];
		rc = pro7_bus_read(ops, PRO7_I2C2_BUS_ID, st->addr7,
		    ICM20608D_REG_ACCEL_XOUT_H, raw14, sizeof(raw14));
		if (rc != PRO7_SENS_OK) {
			return rc;
		}
		pro7_icm20608d_decode_burst(st, raw14, out);
		return PRO7_SENS_OK;
	}
	if (st->kind == PRO7_IMU_LSM6DS3) {
		uint8_t raw12[12];
		rc = pro7_bus_read(ops, PRO7_I2C2_BUS_ID, st->addr7,
		    LSM6DS3_REG_OUTX_L_G, raw12, sizeof(raw12));
		if (rc != PRO7_SENS_OK) {
			return rc;
		}
		pro7_lsm6ds3_decode_burst(st, raw12, out);
		return PRO7_SENS_OK;
	}
	return PRO7_SENS_ERR_NODEV;
}

/* =========================================================================
 * 6. Sensor Chip #2: ROHM BH1745NUC RGB+Clear Ambient Light Sensor
 *    Bus: I2C1 (0x11014000), addr 0x38
 *    Verified: twrp-dmesg.txt:1271 (id=0xE0), bh1745.h & bh1745.c
 * ========================================================================= */

#define BH1745_REG_SYSTEM_CTRL     0x40u /* bit7 SW_RST, bit6 INT_RST, bits5:0 PART_ID=0x0B */
#define BH1745_REG_MODE_CTRL1      0x41u /* bits2:0 MEAS_TIME */
#define BH1745_REG_MODE_CTRL2      0x42u /* bit7 VALID, bit4 RGBC_EN, bits1:0 GAIN */
#define BH1745_REG_MODE_CTRL3      0x44u /* must write 0x02 */
#define BH1745_REG_RED_LSB         0x50u /* 0x50..0x57 = R, G, B, C (16-bit LE) */
#define BH1745_REG_MANUF_ID        0x92u /* 0xE0 = ROHM */

#define BH1745_MANUF_ID_VAL        0xE0u
#define BH1745_PART_ID_MASK        0x3Fu
#define BH1745_PART_ID_VAL         0x0Bu

#define BH1745_MC2_VALID           0x80u
#define BH1745_MC2_RGBC_EN         0x10u
#define BH1745_GAIN_1X             0x00u
#define BH1745_GAIN_2X             0x01u
#define BH1745_GAIN_16X            0x02u

/* Stock Flyme dual-branch lux coefficients (bh1745.h:42-48) */
#define BH1745_CLEAR_THRESHOLD     198u
#define BH1745_COEF_R_IR           176u
#define BH1745_COEF_G_IR           641u
#define BH1745_COEF_R              115u
#define BH1745_COEF_G              559u
#define BH1745_SCALE               2560u

typedef struct {
	bool     present;
	uint8_t  addr7;
	uint8_t  manuf_id;
	uint8_t  part_id;
	uint8_t  gain_code;  /* 0=1x, 1=2x, 2=16x */
	uint8_t  mt_code;    /* 0=160ms..5=5120ms */
	uint16_t rgbc[4];    /* latest R, G, B, C */
	int32_t  lux_milli;  /* thousandths of lux */
} pro7_bh1745_state_t;

static inline int32_t
pro7_bh1745_calc_lux_milli(uint16_t r, uint16_t g, uint16_t c,
    uint8_t gain_code, uint8_t mt_code)
{
	static const uint16_t mt_table[8]  = { 160u, 320u, 640u, 1280u, 2560u, 5120u, 0u, 0u };
	static const uint8_t  gain_table[4] = { 1u, 2u, 16u, 0u };
	uint32_t mt   = mt_table[mt_code & 7u];
	uint32_t gain = gain_table[gain_code & 3u];
	uint64_t v;
	uint64_t lux_milli;

	if (mt == 0u || gain == 0u) {
		return 0;
	}
	if ((uint64_t)c * 1000ULL >= (uint64_t)g * (uint64_t)BH1745_CLEAR_THRESHOLD) {
		v = (uint64_t)g * (uint64_t)BH1745_COEF_G + (uint64_t)r * (uint64_t)BH1745_COEF_R;
	} else {
		v = (uint64_t)g * (uint64_t)BH1745_COEF_G_IR + (uint64_t)r * (uint64_t)BH1745_COEF_R_IR;
	}
	/* Stock formula: lux = ((((v * 2560) / gain) / mt) >> 3) / 125
	 * Since 8 * 125 = 1000, lux_milli = (v * 2560) / (gain * mt)!
	 */
	lux_milli = (v * (uint64_t)BH1745_SCALE) / ((uint64_t)gain * (uint64_t)mt);
	if (lux_milli > 2147483647ULL) {
		lux_milli = 2147483647ULL;
	}
	return (int32_t)lux_milli;
}

static inline int
pro7_bh1745_probe_and_init(const pro7_sensor_bus_ops_t *ops, pro7_bh1745_state_t *st)
{
	uint8_t mid = 0u, sys = 0u;
	int rc;

	if (ops == NULL || st == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	st->present   = false;
	st->addr7     = PRO7_ADDR_BH1745;
	st->manuf_id  = 0u;
	st->part_id   = 0u;
	st->gain_code = BH1745_GAIN_16X;
	st->mt_code   = 0u;
	st->lux_milli = 0;

	if (!ops->allow_hw_writes) {
		return PRO7_SENS_ERR_PERM;
	}

	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_BH1745,
	    BH1745_REG_MANUF_ID, &mid, 1u);
	if (rc != PRO7_SENS_OK || mid != BH1745_MANUF_ID_VAL) {
		return PRO7_SENS_ERR_NODEV;
	}
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_BH1745,
	    BH1745_REG_SYSTEM_CTRL, &sys, 1u);
	if (rc != PRO7_SENS_OK || (sys & BH1745_PART_ID_MASK) != BH1745_PART_ID_VAL) {
		return PRO7_SENS_ERR_NODEV;
	}

	/* Stock init sequence + RGBC_EN (bit 4) active */
	rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_BH1745,
	    BH1745_REG_SYSTEM_CTRL, 0x40u); /* INT_RESET */
	if (rc != PRO7_SENS_OK) return rc;
	rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_BH1745,
	    BH1745_REG_MODE_CTRL1, 0x00u); /* 160 ms measurement time */
	if (rc != PRO7_SENS_OK) return rc;
	rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_BH1745,
	    BH1745_REG_MODE_CTRL2, (uint8_t)(BH1745_MC2_RGBC_EN | BH1745_GAIN_16X));
	if (rc != PRO7_SENS_OK) return rc;
	rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_BH1745,
	    BH1745_REG_MODE_CTRL3, 0x02u);
	if (rc != PRO7_SENS_OK) return rc;

	st->present  = true;
	st->manuf_id = mid;
	st->part_id  = (uint8_t)(sys & BH1745_PART_ID_MASK);
	return PRO7_SENS_OK;
}

static inline int
pro7_bh1745_read_lux(const pro7_sensor_bus_ops_t *ops, pro7_bh1745_state_t *st,
    int32_t *out_lux_milli)
{
	uint8_t mc2 = 0u, mc1 = 0u;
	uint8_t raw8[8];
	uint32_t i;
	int32_t lux_milli, lux_int;
	int rc;

	if (ops == NULL || st == NULL || !st->present) {
		return PRO7_SENS_ERR_NODEV;
	}
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7, BH1745_REG_MODE_CTRL2, &mc2, 1u);
	if (rc != PRO7_SENS_OK) {
		return rc;
	}
	if ((mc2 & BH1745_MC2_VALID) == 0u) {
		return PRO7_SENS_ERR_AGAIN;
	}
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7, BH1745_REG_MODE_CTRL1, &mc1, 1u);
	if (rc != PRO7_SENS_OK) {
		return rc;
	}
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7, BH1745_REG_RED_LSB, raw8, 8u);
	if (rc != PRO7_SENS_OK) {
		return rc;
	}
	for (i = 0u; i < 4u; i++) {
		st->rgbc[i] = (uint16_t)(((uint16_t)raw8[2u * i + 1u] << 8) | raw8[2u * i]);
	}
	st->gain_code = (uint8_t)(mc2 & 0x03u);
	st->mt_code   = (uint8_t)(mc1 & 0x07u);
	lux_milli     = pro7_bh1745_calc_lux_milli(st->rgbc[0], st->rgbc[1], st->rgbc[3],
	    st->gain_code, st->mt_code);
	st->lux_milli = lux_milli;
	lux_int       = lux_milli / 1000;

	/* Stock auto-ranging (bh1745.c:263-280), preserving RGBC_EN bit 4 */
	if (st->gain_code == BH1745_GAIN_16X && lux_int > 21000) {
		uint8_t next_mc2 = (uint8_t)((mc2 & (uint8_t)(~0x03u)) | BH1745_MC2_RGBC_EN | BH1745_GAIN_2X);
		(void)pro7_bus_write(ops, PRO7_I2C1_BUS_ID, st->addr7, BH1745_REG_MODE_CTRL2, next_mc2);
		st->gain_code = BH1745_GAIN_2X;
	} else if (st->gain_code == BH1745_GAIN_2X && lux_int <= 15999) {
		uint8_t next_mc2 = (uint8_t)((mc2 & (uint8_t)(~0x03u)) | BH1745_MC2_RGBC_EN | BH1745_GAIN_16X);
		(void)pro7_bus_write(ops, PRO7_I2C1_BUS_ID, st->addr7, BH1745_REG_MODE_CTRL2, next_mc2);
		st->gain_code = BH1745_GAIN_16X;
	}

	if (out_lux_milli != NULL) {
		*out_lux_milli = lux_milli;
	}
	return PRO7_SENS_OK;
}

/* =========================================================================
 * 7. Sensor Chip #3: Sensortek STK3311-SR Proximity (+ Fallback ALS)
 *    Bus: I2C1 (0x11014000), addr 0x48, EINT 3 (GPIO 3)
 *    Verified: pro7s-stock-boot-dtb.dts:2984-3002, twrp-dmesg.txt:1264-1269
 *    Second-source fallback: Broadcom APDS-9922 @ I2C1 0x53 (PART_ID=0xB3)
 * ========================================================================= */

#define STK3X1X_REG_STATE          0x00u
#define STK3X1X_REG_PSCTRL         0x01u
#define STK3X1X_REG_ALSCTRL        0x02u
#define STK3X1X_REG_LEDCTRL        0x03u
#define STK3X1X_REG_INT            0x04u
#define STK3X1X_REG_WAIT           0x05u
#define STK3X1X_REG_THDH1_PS       0x06u /* Big-endian 16-bit */
#define STK3X1X_REG_THDH2_PS       0x07u
#define STK3X1X_REG_THDL1_PS       0x08u /* Big-endian 16-bit */
#define STK3X1X_REG_THDL2_PS       0x09u
#define STK3X1X_REG_FLAG           0x10u /* bit0 = NF (0=NEAR, 1=FAR) */
#define STK3X1X_REG_DATA1_PS       0x11u /* Big-endian 16-bit */
#define STK3X1X_REG_DATA1_ALS      0x13u /* Big-endian 16-bit */
#define STK3X1X_REG_PDT_ID         0x3Eu /* Live PRO 7 silicon = 0x15 (RID 0xCA) */
#define STK3X1X_REG_RSRVD          0x3Fu
#define STK3X1X_REG_SW_RESET       0x80u

#define STK3X1X_STATE_EN_PS        0x01u
#define STK3X1X_STATE_EN_ALS       0x02u
#define STK3X1X_STATE_EN_WAIT      0x04u
#define STK3X1X_FLG_NF_MASK        0x01u /* 1 = FAR, 0 = NEAR */

/* Verified stock DTS defaults (pro7s-stock-boot-dtb.dts:2989-2998) */
#define PRO7_STK_DEF_PSCTRL        0x31u
#define PRO7_STK_DEF_ALSCTRL       0x3Au
#define PRO7_STK_DEF_LEDCTRL       0xFFu
#define PRO7_STK_DEF_WAIT          0x0Fu
#define PRO7_STK_DEF_INT           0x03u
#define PRO7_STK_DEF_PS_THD_H      0x0250u /* 592 */
#define PRO7_STK_DEF_PS_THD_L      0x0240u /* 576 */
#define PRO7_STK_DEF_TRANSMITTANCE 0x010Cu /* 268 */
#define PRO7_STK_SILICON_PID       0x15u   /* twrp-dmesg.txt:1266 */

/* Second-source APDS-9922 (pro7s-stock-boot-dtb.dts:2974-2982) */
#define APDS9922_REG_MAIN_CTRL     0x00u
#define APDS9922_REG_PART_ID       0x06u
#define APDS9922_REG_PS_DATA_0     0x08u /* 11-bit LE */
#define APDS9922_REG_ALS_DATA_0    0x0Du /* 20-bit LE */
#define APDS9922_PART_ID_MASK      0xF0u
#define APDS9922_PART_ID_VAL       0xB0u /* 0xB3 on APDS-9922 */

typedef enum {
	PRO7_PROX_NONE     = 0,
	PRO7_PROX_STK3311  = 1,
	PRO7_PROX_APDS9922 = 2
} pro7_prox_kind_t;

typedef struct {
	pro7_prox_kind_t kind;
	uint8_t          addr7;
	uint8_t          pid;
	uint8_t          rid;
	uint16_t         ps_thd_h;
	uint16_t         ps_thd_l;
	uint16_t         transmittance;
	bool             enable_fallback_als;
	int32_t          near_state; /* -1 unknown, 0 far, 1 near */
	uint16_t         last_ps_raw;
	uint16_t         last_als_raw;
} pro7_prox_state_t;

static inline bool
pro7_stk3x1x_pid_valid(uint8_t pid)
{
	uint8_t msb = (uint8_t)(pid & 0xF0u);
	return (pid != 0u) && (msb == 0x10u || msb == 0x20u || msb == 0x30u);
}

/* Hysteresis classifier: raw >= thd_h -> NEAR (1), raw <= thd_l -> FAR (0),
 * deadband (thd_l < raw < thd_h) preserves previous state (defaults FAR if unknown).
 */
static inline int32_t
pro7_prox_apply_hysteresis(int32_t prev_near, uint16_t raw_ps,
    uint16_t thd_h, uint16_t thd_l)
{
	if (thd_h < thd_l) {
		uint16_t t = thd_h;
		thd_h = thd_l;
		thd_l = t;
	}
	if (raw_ps >= thd_h) {
		return 1;
	}
	if (raw_ps <= thd_l) {
		return 0;
	}
	return (prev_near == 1) ? 1 : 0;
}

static inline int
pro7_prox_probe_and_init(const pro7_sensor_bus_ops_t *ops, pro7_prox_state_t *st,
    bool enable_fallback_als)
{
	uint8_t ids[2] = { 0u, 0u };
	uint8_t part_id = 0u;
	uint8_t state_val;
	int rc;

	if (ops == NULL || st == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	st->kind                = PRO7_PROX_NONE;
	st->addr7               = 0u;
	st->pid                 = 0u;
	st->rid                 = 0u;
	st->ps_thd_h            = PRO7_STK_DEF_PS_THD_H;
	st->ps_thd_l            = PRO7_STK_DEF_PS_THD_L;
	st->transmittance       = PRO7_STK_DEF_TRANSMITTANCE;
	st->enable_fallback_als = enable_fallback_als;
	st->near_state          = -1;
	st->last_ps_raw         = 0u;
	st->last_als_raw        = 0u;

	if (!ops->allow_hw_writes) {
		return PRO7_SENS_ERR_PERM;
	}

	/* 1) Primary silicon: Sensortek STK3311-SR @ I2C1 0x48 */
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
	    STK3X1X_REG_PDT_ID, ids, 2u);
	if (rc == PRO7_SENS_OK && pro7_stk3x1x_pid_valid(ids[0])) {
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_SW_RESET, 0x00u);
		if (rc != PRO7_SENS_OK) return rc;
		pro7_bus_delay_ms(ops, 10u);

		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_PSCTRL, PRO7_STK_DEF_PSCTRL);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_ALSCTRL, PRO7_STK_DEF_ALSCTRL);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_LEDCTRL, PRO7_STK_DEF_LEDCTRL);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_WAIT, PRO7_STK_DEF_WAIT);
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_INT, PRO7_STK_DEF_INT);
		if (rc != PRO7_SENS_OK) return rc;

		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_THDH1_PS, (uint8_t)(st->ps_thd_h >> 8));
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_THDH2_PS, (uint8_t)(st->ps_thd_h & 0xFFu));
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_THDL1_PS, (uint8_t)(st->ps_thd_l >> 8));
		if (rc != PRO7_SENS_OK) return rc;
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_THDL2_PS, (uint8_t)(st->ps_thd_l & 0xFFu));
		if (rc != PRO7_SENS_OK) return rc;

		state_val = (uint8_t)(STK3X1X_STATE_EN_PS | STK3X1X_STATE_EN_WAIT |
		    (enable_fallback_als ? STK3X1X_STATE_EN_ALS : 0u));
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311,
		    STK3X1X_REG_STATE, state_val);
		if (rc != PRO7_SENS_OK) return rc;

		st->kind  = PRO7_PROX_STK3311;
		st->addr7 = PRO7_ADDR_STK3311;
		st->pid   = ids[0];
		st->rid   = ids[1];
		return PRO7_SENS_OK;
	}

	/* 2) Second-source fallback: Broadcom APDS-9922 @ I2C1 0x53 */
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_APDS9922,
	    APDS9922_REG_PART_ID, &part_id, 1u);
	if (rc == PRO7_SENS_OK && (part_id & APDS9922_PART_ID_MASK) == APDS9922_PART_ID_VAL) {
		uint8_t ctrl = (uint8_t)(0x01u | (enable_fallback_als ? 0x02u : 0u));
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_APDS9922,
		    APDS9922_REG_MAIN_CTRL, ctrl);
		if (rc != PRO7_SENS_OK) return rc;

		st->kind  = PRO7_PROX_APDS9922;
		st->addr7 = PRO7_ADDR_APDS9922;
		st->pid   = part_id;
		return PRO7_SENS_OK;
	}

	return PRO7_SENS_ERR_NODEV;
}

static inline int
pro7_prox_read(const pro7_sensor_bus_ops_t *ops, pro7_prox_state_t *st,
    int32_t *out_near, uint16_t *out_raw_ps, int32_t *out_fallback_lux_milli)
{
	int rc;

	if (ops == NULL || st == NULL || st->kind == PRO7_PROX_NONE) {
		return PRO7_SENS_ERR_NODEV;
	}
	if (st->kind == PRO7_PROX_STK3311) {
		uint8_t buf[5]; /* 0x10 FLAG, 0x11..0x12 PS(BE), 0x13..0x14 ALS(BE) */
		uint16_t raw_ps, raw_als;
		int32_t near_val;

		rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7,
		    STK3X1X_REG_FLAG, buf, sizeof(buf));
		if (rc != PRO7_SENS_OK) {
			return rc;
		}
		raw_ps  = (uint16_t)(((uint16_t)buf[1] << 8) | buf[2]);
		raw_als = (uint16_t)(((uint16_t)buf[3] << 8) | buf[4]);
		near_val = pro7_prox_apply_hysteresis(st->near_state, raw_ps,
		    st->ps_thd_h, st->ps_thd_l);
		st->last_ps_raw  = raw_ps;
		st->last_als_raw = raw_als;
		st->near_state   = near_val;

		if (out_near != NULL) *out_near = near_val;
		if (out_raw_ps != NULL) *out_raw_ps = raw_ps;
		if (out_fallback_lux_milli != NULL && st->enable_fallback_als) {
			/* STK3311 ALS approximation scaled by DTS transmittance (0x10C = 268) */
			*out_fallback_lux_milli = (int32_t)(((uint64_t)raw_als * 6ULL *
			    (uint64_t)st->transmittance));
		}
		return PRO7_SENS_OK;
	}
	if (st->kind == PRO7_PROX_APDS9922) {
		uint8_t pbuf[2];
		uint16_t raw_ps;

		rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7,
		    APDS9922_REG_PS_DATA_0, pbuf, 2u);
		if (rc != PRO7_SENS_OK) {
			return rc;
		}
		raw_ps = (uint16_t)((((uint16_t)pbuf[1] & 0x07u) << 8) | pbuf[0]);
		st->last_ps_raw = raw_ps;
		st->near_state  = pro7_prox_apply_hysteresis(st->near_state, raw_ps,
		    st->ps_thd_h, st->ps_thd_l);
		if (out_near != NULL) *out_near = st->near_state;
		if (out_raw_ps != NULL) *out_raw_ps = raw_ps;
		return PRO7_SENS_OK;
	}
	return PRO7_SENS_ERR_NODEV;
}

/* =========================================================================
 * 8. Sensor Chip #4: MEMSIC MMC3530X 3-Axis Magnetometer (I2C1 0x30)
 *    + Second-Source AKM AK09911C (I2C1 0x0C)
 *    Verified: mmc3530x.h & mmc3530x.c, twrp-dmesg.txt:3160-3161 (id=0x09)
 * ========================================================================= */

#define MMC3530X_REG_DATA          0x00u /* 6 bytes LE: X, Y, Z unsigned 16-bit */
#define MMC3530X_REG_STATUS        0x06u /* bit0 = MEAS_M_DONE */
#define MMC3530X_REG_CTRL          0x07u /* 0x01 TM, 0x20 SET, 0x40 RESET, 0x80 REFILL */
#define MMC3530X_REG_CTRL2         0x08u
#define MMC3530X_REG_TRIM          0x1Bu /* 4-byte sensitivity trim */
#define MMC3530X_REG_ID            0x20u
#define MMC3530X_ID_VAL            0x09u

/* Second-source AKM AK09911C (pro7s-stock-boot-dtb.dts:3010-3014, akm09911.h) */
#define AK09911_REG_WIA1           0x00u
#define AK09911_REG_WIA2           0x01u
#define AK09911_WIA1_VAL           0x48u
#define AK09911_WIA2_VAL           0x05u
#define AK09911_REG_ST1            0x10u
#define AK09911_REG_HXL            0x11u /* 8 bytes: HXL..HZH + TMPS + ST2 */
#define AK09911_REG_CNTL2          0x31u
#define AK09911_MODE_CONT_50HZ     0x06u

typedef enum {
	PRO7_MAG_NONE     = 0,
	PRO7_MAG_MMC3530X = 1,
	PRO7_MAG_AK09911  = 2
} pro7_mag_kind_t;

typedef struct {
	pro7_mag_kind_t kind;
	uint8_t         addr7;
	uint8_t         chip_id;
	uint32_t        gain[3];  /* 1000-based sensitivity trim */
	pro7_axis_map_t axis_map;
} pro7_mag_state_t;

typedef struct {
	int32_t mag_nut[3]; /* nano-Tesla (milli-uT) in board/CoreMotion frame */
	int32_t mag_ut[3];  /* micro-Tesla in board/CoreMotion frame */
} pro7_mag_sample_t;

static inline void
pro7_mmc3530x_decode_trim(const uint8_t trim[4], uint32_t gain[3])
{
	uint32_t t = (((uint32_t)trim[1] & 0x03u) << 4) | ((uint32_t)trim[2] >> 4);
	uint32_t v = (uint32_t)trim[3] & 0x3Fu;

	/* Signed-magnitude 6-bit OTP trim (0..31 positive, 32..63 negative).
	 * NOTE: Stock mmc3530x.c omitted the +1000 base on gain[2], crushing Z;
	 * here we use the proper 1000-based MEMSIC datasheet scale (+13.5 per LSB).
	 */
	int32_t ty = (t > 0x1Fu) ? -(int32_t)(t - 0x20u) : (int32_t)t;
	int32_t tz = (v > 0x1Fu) ? -(int32_t)(v - 0x20u) : (int32_t)v;
	int32_t gy = 1000 + ty * 6;
	int32_t gz = 1000 + (tz * 135) / 10;

	gain[0] = 1000u;
	gain[1] = (gy > 500 && gy < 2000) ? (uint32_t)gy : 1000u;
	gain[2] = (gz > 500 && gz < 2000) ? (uint32_t)gz : 1000u;
}

static inline void
pro7_mmc3530x_decode_raw(const pro7_mag_state_t *st, const uint8_t raw6[6],
    pro7_mag_sample_t *out)
{
	uint32_t w0 = ((uint32_t)raw6[1] << 8) | raw6[0];
	uint32_t w1 = ((uint32_t)raw6[3] << 8) | raw6[2];
	uint32_t w2 = ((uint32_t)raw6[5] << 8) | raw6[4];
	int32_t  bridge[3];
	int32_t  sensor_nut[3];
	uint32_t i;

	/* 45-degree Wheatstone bridge transform (verified mmc3530x.c:218-241) */
	bridge[0] = (int32_t)w0 - 32768;
	bridge[1] = (int32_t)w1 - (int32_t)w2;
	bridge[2] = -((int32_t)w1 + (int32_t)w2 - 65536);

	/* 16-bit full-scale +-16 Gauss (+-1600 uT) => 20.48 counts/uT => 48.828125 nT/count.
	 * Apply sensitivity trim (gain/1000) and convert to nT (milli-uT):
	 *   nT = bridge * gain * 100 / 2048.
	 */
	for (i = 0u; i < 3u; i++) {
		int64_t num = (int64_t)bridge[i] * (int64_t)st->gain[i] * 100LL;
		sensor_nut[i] = pro7_div_round_i64(num, 2048LL);
	}
	pro7_apply_axis_map_i32(&st->axis_map, sensor_nut, out->mag_nut);
	for (i = 0u; i < 3u; i++) {
		out->mag_ut[i] = pro7_div_round_i64((int64_t)out->mag_nut[i], 1000LL);
	}
}

static inline int
pro7_mag_probe_and_init(const pro7_sensor_bus_ops_t *ops, pro7_mag_state_t *st)
{
	static const struct { uint8_t reg; uint8_t val; uint16_t delay_ms; } seq[9] = {
		{ MMC3530X_REG_CTRL,  0x80u, 50u },
		{ MMC3530X_REG_CTRL,  0x40u,  1u },
		{ MMC3530X_REG_CTRL,  0x00u, 50u },
		{ MMC3530X_REG_CTRL,  0x80u, 50u },
		{ MMC3530X_REG_CTRL,  0x20u,  1u },
		{ MMC3530X_REG_CTRL,  0x00u,  1u },
		{ MMC3530X_REG_CTRL2, 0x00u, 10u },
		{ MMC3530X_REG_CTRL,  0x01u, 10u },
		{ MMC3530X_REG_CTRL,  0x01u,  0u }
	};
	uint8_t id = 0u;
	uint8_t trim[4] = { 0u, 0u, 0u, 0u };
	uint8_t wia[2]  = { 0u, 0u };
	size_t i;
	int rc;

	if (ops == NULL || st == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	st->kind    = PRO7_MAG_NONE;
	st->addr7   = 0u;
	st->chip_id = 0u;
	st->gain[0] = 1000u;
	st->gain[1] = 1000u;
	st->gain[2] = 1000u;
	/* Stock MMC3530Sensor::processEvent negates Y (VENDOR_CAMERA_SENSORS_RE.md §3.4) */
	st->axis_map.map[0] = 0u; st->axis_map.sign[0] =  1;
	st->axis_map.map[1] = 1u; st->axis_map.sign[1] = -1;
	st->axis_map.map[2] = 2u; st->axis_map.sign[2] =  1;

	if (!ops->allow_hw_writes) {
		return PRO7_SENS_ERR_PERM;
	}

	/* 1) Primary silicon: MEMSIC MMC3530X @ I2C1 0x30 */
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_MMC3530,
	    MMC3530X_REG_ID, &id, 1u);
	if (rc == PRO7_SENS_OK && id == MMC3530X_ID_VAL) {
		for (i = 0u; i < 9u; i++) {
			rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_MMC3530,
			    seq[i].reg, seq[i].val);
			if (rc != PRO7_SENS_OK) return rc;
			if (seq[i].delay_ms > 0u) {
				pro7_bus_delay_ms(ops, seq[i].delay_ms);
			}
		}
		if (pro7_bus_read(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_MMC3530,
		        MMC3530X_REG_TRIM, trim, 4u) == PRO7_SENS_OK) {
			pro7_mmc3530x_decode_trim(trim, st->gain);
		}
		st->kind    = PRO7_MAG_MMC3530X;
		st->addr7   = PRO7_ADDR_MMC3530;
		st->chip_id = id;
		return PRO7_SENS_OK;
	}

	/* 2) Second-source fallback: AKM AK09911C @ I2C1 0x0C */
	rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_AK09911,
	    AK09911_REG_WIA1, wia, 2u);
	if (rc == PRO7_SENS_OK && wia[0] == AK09911_WIA1_VAL && wia[1] == AK09911_WIA2_VAL) {
		rc = pro7_bus_write(ops, PRO7_I2C1_BUS_ID, PRO7_ADDR_AK09911,
		    AK09911_REG_CNTL2, AK09911_MODE_CONT_50HZ);
		if (rc != PRO7_SENS_OK) return rc;
		st->kind     = PRO7_MAG_AK09911;
		st->addr7    = PRO7_ADDR_AK09911;
		st->chip_id  = wia[1];
		st->axis_map = pro7_axis_map_mtk_direction(7u); /* DTS cust_mag@0 direction=7 */
		return PRO7_SENS_OK;
	}

	return PRO7_SENS_ERR_NODEV;
}

static inline int
pro7_mag_read_sample(const pro7_sensor_bus_ops_t *ops, const pro7_mag_state_t *st,
    pro7_mag_sample_t *out)
{
	int rc;

	if (ops == NULL || st == NULL || out == NULL || st->kind == PRO7_MAG_NONE) {
		return PRO7_SENS_ERR_NODEV;
	}
	if (st->kind == PRO7_MAG_MMC3530X) {
		uint8_t status = 0u;
		uint8_t raw6[6];

		rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7,
		    MMC3530X_REG_STATUS, &status, 1u);
		if (rc != PRO7_SENS_OK) return rc;
		if ((status & 0x01u) == 0u) {
			/* Re-trigger single-shot measurement for next poll */
			(void)pro7_bus_write(ops, PRO7_I2C1_BUS_ID, st->addr7,
			    MMC3530X_REG_CTRL, 0x01u);
			return PRO7_SENS_ERR_AGAIN;
		}
		rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7,
		    MMC3530X_REG_DATA, raw6, 6u);
		if (rc != PRO7_SENS_OK) return rc;
		pro7_mmc3530x_decode_raw(st, raw6, out);
		/* Arm next measurement */
		(void)pro7_bus_write(ops, PRO7_I2C1_BUS_ID, st->addr7,
		    MMC3530X_REG_CTRL, 0x01u);
		return PRO7_SENS_OK;
	}
	if (st->kind == PRO7_MAG_AK09911) {
		uint8_t st1 = 0u;
		uint8_t raw8[8];
		int32_t sensor_nut[3];
		uint32_t i;

		rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7,
		    AK09911_REG_ST1, &st1, 1u);
		if (rc != PRO7_SENS_OK) return rc;
		if ((st1 & 0x01u) == 0u) return PRO7_SENS_ERR_AGAIN;
		rc = pro7_bus_read(ops, PRO7_I2C1_BUS_ID, st->addr7,
		    AK09911_REG_HXL, raw8, 8u);
		if (rc != PRO7_SENS_OK) return rc;
		/* AK09911C: 0.6 uT/LSB = 600 nT/LSB */
		for (i = 0u; i < 3u; i++) {
			int16_t raw = pro7_le16_to_s16(raw8[2u * i], raw8[2u * i + 1u]);
			sensor_nut[i] = (int32_t)raw * 600;
		}
		pro7_apply_axis_map_i32(&st->axis_map, sensor_nut, out->mag_nut);
		for (i = 0u; i < 3u; i++) {
			out->mag_ut[i] = pro7_div_round_i64((int64_t)out->mag_nut[i], 1000LL);
		}
		return PRO7_SENS_OK;
	}
	return PRO7_SENS_ERR_NODEV;
}

/* =========================================================================
 * 9. Sensor Chip #5: Hall Magnetic Flip-Cover Switch (ROHM BU52013HFV)
 *    Read-only MT6757 GPIO 13 DIN (0x10005000 + 0x0200, bit 13, active-low)
 *    Verified: pro7s-stock-boot-dtb.dts:4955-4965, gpio_cfg.h:3016,3214
 * ========================================================================= */

typedef struct {
	bool     initialized;
	bool     closed;            /* Debounced state: true=COVER_CLOSED (1), false=OPEN (0) */
	bool     candidate_closed;
	uint64_t candidate_since_ms;
	uint32_t debounce_ms;       /* Default 32 ms (DTS 0x7D00 us) */
	uint32_t transitions;
} pro7_hall_state_t;

static inline void
pro7_hall_init(pro7_hall_state_t *st, uint32_t debounce_ms)
{
	if (st == NULL) return;
	st->initialized        = false;
	st->closed             = false;
	st->candidate_closed   = false;
	st->candidate_since_ms = 0ULL;
	st->debounce_ms        = (debounce_ms > 0u) ? debounce_ms : PRO7_HALL_DEBOUNCE_MS;
	st->transitions        = 0u;
}

/* Active-low decode: DIN0 bit 13 == 0 => magnet present (cover closed) */
static inline bool
pro7_hall_decode_din0(uint32_t gpio_din0)
{
	return (gpio_din0 & PRO7_HALL_GPIO_BIT) == 0u;
}

/* Returns true if debounced state changed */
static inline bool
pro7_hall_update(pro7_hall_state_t *st, uint32_t gpio_din0, uint64_t now_ms)
{
	bool raw_closed = pro7_hall_decode_din0(gpio_din0);

	if (st == NULL) return false;
	if (!st->initialized) {
		st->initialized        = true;
		st->closed             = raw_closed;
		st->candidate_closed   = raw_closed;
		st->candidate_since_ms = now_ms;
		return false;
	}
	if (raw_closed == st->closed) {
		st->candidate_closed   = raw_closed;
		st->candidate_since_ms = now_ms;
		return false;
	}
	if (raw_closed != st->candidate_closed) {
		st->candidate_closed   = raw_closed;
		st->candidate_since_ms = now_ms;
		return false;
	}
	if (now_ms >= st->candidate_since_ms &&
	    (now_ms - st->candidate_since_ms) >= (uint64_t)st->debounce_ms) {
		st->closed = raw_closed;
		st->transitions++;
		return true;
	}
	return false;
}

/* =========================================================================
 * 10. iOS Portrait / Landscape / Face-Up / Face-Down Orientation Classifier
 * ========================================================================= */

typedef enum {
	PRO7_ORIENT_UNKNOWN              = 0,
	PRO7_ORIENT_PORTRAIT             = 1, /* +Y dominant (home/mBack at bottom) */
	PRO7_ORIENT_PORTRAIT_UPSIDE_DOWN = 2, /* -Y dominant */
	PRO7_ORIENT_LANDSCAPE_LEFT       = 3, /* +X dominant */
	PRO7_ORIENT_LANDSCAPE_RIGHT      = 4, /* -X dominant */
	PRO7_ORIENT_FACE_UP              = 5, /* +Z dominant */
	PRO7_ORIENT_FACE_DOWN            = 6  /* -Z dominant (rear 1.91" AMOLED up) */
} pro7_orientation_t;

typedef struct {
	pro7_orientation_t published;
	pro7_orientation_t candidate;
	uint64_t           candidate_since_ms;
	uint32_t           debounce_ms;    /* Default 250 ms */
	int32_t            min_dom_mm_s2;  /* Default 6500 mm/s^2 (~41 deg from plane) */
	int32_t            hyst_margin_mm; /* Default 1500 mm/s^2 winner margin over runner-up */
	uint32_t           changes;
} pro7_orient_filter_t;

static inline int32_t
pro7_abs_i32(int32_t v)
{
	return (v < 0) ? -v : v;
}

static inline void
pro7_orient_init(pro7_orient_filter_t *f)
{
	if (f == NULL) return;
	f->published          = PRO7_ORIENT_UNKNOWN;
	f->candidate          = PRO7_ORIENT_UNKNOWN;
	f->candidate_since_ms = 0ULL;
	f->debounce_ms        = 250u;
	f->min_dom_mm_s2      = 6500;
	f->hyst_margin_mm     = 1500;
	f->changes            = 0u;
}

static inline pro7_orientation_t
pro7_orient_classify_instant(const int32_t accel_mm_s2[3], int32_t min_dom, int32_t margin)
{
	int32_t ax = pro7_abs_i32(accel_mm_s2[0]);
	int32_t ay = pro7_abs_i32(accel_mm_s2[1]);
	int32_t az = pro7_abs_i32(accel_mm_s2[2]);

	if (az >= ax + margin && az >= ay + margin && az >= min_dom) {
		return (accel_mm_s2[2] >= 0) ? PRO7_ORIENT_FACE_UP : PRO7_ORIENT_FACE_DOWN;
	}
	if (ay >= ax + margin && ay >= az + margin && ay >= min_dom) {
		return (accel_mm_s2[1] >= 0) ? PRO7_ORIENT_PORTRAIT : PRO7_ORIENT_PORTRAIT_UPSIDE_DOWN;
	}
	if (ax >= ay + margin && ax >= az + margin && ax >= min_dom) {
		return (accel_mm_s2[0] >= 0) ? PRO7_ORIENT_LANDSCAPE_LEFT : PRO7_ORIENT_LANDSCAPE_RIGHT;
	}
	return PRO7_ORIENT_UNKNOWN;
}

static inline bool
pro7_orient_update(pro7_orient_filter_t *f, const int32_t accel_mm_s2[3], uint64_t now_ms)
{
	pro7_orientation_t inst;

	if (f == NULL) return false;
	inst = pro7_orient_classify_instant(accel_mm_s2, f->min_dom_mm_s2, f->hyst_margin_mm);
	if (inst == PRO7_ORIENT_UNKNOWN || inst == f->published) {
		f->candidate          = f->published;
		f->candidate_since_ms = now_ms;
		return false;
	}
	if (inst != f->candidate) {
		f->candidate          = inst;
		f->candidate_since_ms = now_ms;
		return false;
	}
	if (now_ms >= f->candidate_since_ms &&
	    (now_ms - f->candidate_since_ms) >= (uint64_t)f->debounce_ms) {
		f->published = inst;
		f->changes++;
		return true;
	}
	return false;
}

/* =========================================================================
 * 11. Smart Flip-to-Rear-AMOLED State Machine (meizu_flip_detector_t)
 *
 * Fuses:
 *   - ICM-20608-D Accelerometer Z-gravity (az < -7.8 m/s^2 face-down,
 *     hysteresis release > -5.5 m/s^2, 450 ms stability debounce)
 *   - ICM-20608-D Gyroscope angular-velocity flip impulse (|wx| or |wy| >= 1.2 rad/s)
 *     + settled-stillness check (rejects walking/tumbling in pocket!)
 *   - STK3311-SR Front Proximity (near when laid face-down on desk; ear-near in calls)
 *   - BH1745NUC Front ALS (dark confirmation + pocket discrimination)
 *   - BU52013HFV Hall Cover Switch (cover-closed suppresses rear AMOLED wake)
 *   - Rear selfie viewfinder guard (matches Flyme DeviceControlService)
 * ========================================================================= */

typedef enum {
	MEIZU_FLIP_STATE_UNKNOWN     = 0,
	MEIZU_FLIP_STATE_FACE_UP     = 1,
	MEIZU_FLIP_STATE_FACE_DOWN   = 2, /* Rear 1.91" AMOLED active */
	MEIZU_FLIP_STATE_POCKET      = 3, /* Front covered + vertical/moving -> NO rear wake */
	MEIZU_FLIP_STATE_IN_CALL_EAR = 4  /* Voice call active + proximity near -> front blank */
} meizu_flip_state_t;

typedef enum {
	MEIZU_FLIP_NONE         = 0,
	MEIZU_FLIP_FACE_DOWN    = 1, /* Auto-wake Rear 1.91" AMOLED RM67162 + dim Front */
	MEIZU_FLIP_FACE_UP      = 2, /* Sleep Rear AMOLED + wake Front */
	MEIZU_FLIP_EAR_NEAR     = 3, /* Voice call ear proximity near -> blank Front */
	MEIZU_FLIP_EAR_FAR      = 4, /* Voice call ear proximity far -> wake Front */
	MEIZU_FLIP_COVER_CLOSED = 5, /* Hall cover closed -> suppress both displays */
	MEIZU_FLIP_COVER_OPEN   = 6  /* Hall cover opened */
} meizu_flip_event_t;

typedef struct {
	int32_t  accel_mm_s2[3];     /* CoreMotion frame, mm/s^2 */
	int32_t  gyro_mrad_s[3];     /* CoreMotion frame, mrad/s */
	int32_t  prox_near;          /* 1=near, 0=far, -1=unknown/no prox chip */
	int32_t  lux_milli;          /* thousandths of lux */
	bool     hall_closed;        /* true=magnetic cover closed */
	bool     voice_call_active;  /* true=telephony/CallKit active */
	bool     rear_camera_active; /* true=rear selfie viewfinder open (Flyme guard) */
	uint64_t now_ms;
} meizu_flip_input_t;

typedef struct {
	/* Tunable thresholds */
	int32_t  az_down_enter_mm;    /* Default -7800 mm/s^2 (-7.8 m/s^2) */
	int32_t  az_down_exit_mm;     /* Default -5500 mm/s^2 (hysteresis) */
	int32_t  az_up_enter_mm;      /* Default +5500 mm/s^2 */
	int32_t  gyro_flip_mrad_s;    /* Default 1200 mrad/s (~69 deg/s turnover impulse) */
	int32_t  gyro_still_mrad_s;   /* Default 1200 mrad/s max settled rate during debounce */
	int32_t  accel_jitter_mm;     /* Default 2200 mm/s^2 max ||a|-g| during settle */
	uint32_t down_debounce_ms;    /* Default 450 ms */
	uint32_t up_debounce_ms;      /* Default 250 ms */
	uint32_t impulse_window_ms;   /* Default 2500 ms */
	uint32_t ear_near_debounce_ms;/* Default 120 ms */
	uint32_t ear_far_debounce_ms; /* Default 200 ms */
	bool     require_prox_desk;   /* If true & prox available, require prox_near==1 on desk */
	bool     require_flip_impulse;/* If true, require recent gyro turnover impulse */

	/* Live internal state */
	meizu_flip_state_t state;
	bool               rear_should_wake;
	bool               front_should_dim;
	bool               ear_near_active;
	bool               last_hall_closed;
	bool               hall_initialized;

	bool               down_pending;
	uint64_t           down_since_ms;
	bool               up_pending;
	uint64_t           up_since_ms;

	bool               impulse_seen;
	uint64_t           last_impulse_ms;

	bool               ear_pending;
	bool               ear_target;
	uint64_t           ear_since_ms;

	/* Diagnostic counters */
	uint32_t           face_down_count;
	uint32_t           face_up_count;
	uint32_t           pocket_reject_count;
	uint32_t           jitter_reject_count;
	uint32_t           ear_near_count;
	uint32_t           ear_far_count;
} meizu_flip_detector_t;

static inline void
meizu_flip_detector_init(meizu_flip_detector_t *d)
{
	uint8_t *p = (uint8_t *)d;
	size_t i;

	if (d == NULL) return;
	for (i = 0u; i < sizeof(*d); i++) {
		p[i] = 0u;
	}
	d->az_down_enter_mm     = -7800;
	d->az_down_exit_mm      = -5500;
	d->az_up_enter_mm       =  5500;
	d->gyro_flip_mrad_s     =  1200;
	d->gyro_still_mrad_s    =  1200;
	d->accel_jitter_mm      =  2200;
	d->down_debounce_ms     =  450u;
	d->up_debounce_ms       =  250u;
	d->impulse_window_ms    = 2500u;
	d->ear_near_debounce_ms =  120u;
	d->ear_far_debounce_ms  =  200u;
	d->require_prox_desk    = true;
	d->require_flip_impulse = true;
	d->state                = MEIZU_FLIP_STATE_UNKNOWN;
}

static inline uint32_t
pro7_isqrt_u64(uint64_t x)
{
	uint64_t r = 0ULL;
	uint64_t bit = 1ULL << 62;

	while (bit > x) {
		bit >>= 2;
	}
	while (bit != 0ULL) {
		if (x >= r + bit) {
			x -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)r;
}

static inline meizu_flip_event_t
meizu_flip_detector_step(meizu_flip_detector_t *d, const meizu_flip_input_t *in)
{
	int32_t ax, ay, az;
	int32_t wx, wy, wz, max_flip_w, max_w;
	uint64_t norm_sq;
	int32_t  accel_mag;
	int32_t  g_err;
	bool     stationary;
	bool     impulse_fresh;
	bool     face_down_cond;
	bool     face_up_cond;
	bool     prox_ok;

	if (d == NULL || in == NULL) {
		return MEIZU_FLIP_NONE;
	}

	/* 1) Hall magnetic cover transitions take highest priority */
	if (!d->hall_initialized) {
		d->hall_initialized = true;
		d->last_hall_closed = in->hall_closed;
	} else if (in->hall_closed != d->last_hall_closed) {
		d->last_hall_closed = in->hall_closed;
		if (in->hall_closed) {
			d->down_pending     = false;
			d->up_pending       = false;
			d->rear_should_wake = false;
			d->front_should_dim = true;
			return MEIZU_FLIP_COVER_CLOSED;
		}
		return MEIZU_FLIP_COVER_OPEN;
	}
	if (in->hall_closed) {
		d->down_pending     = false;
		d->rear_should_wake = false;
		return MEIZU_FLIP_NONE;
	}

	/* 2) Voice call ear proximity detection (overrides flip wake during calls!) */
	if (in->voice_call_active) {
		d->down_pending = false;
		if (in->prox_near >= 0) {
			bool want_near = (in->prox_near == 1);
			if (want_near != d->ear_near_active) {
				if (!d->ear_pending || d->ear_target != want_near) {
					d->ear_pending  = true;
					d->ear_target   = want_near;
					d->ear_since_ms = in->now_ms;
				} else {
					uint32_t need = want_near ? d->ear_near_debounce_ms : d->ear_far_debounce_ms;
					if (in->now_ms >= d->ear_since_ms &&
					    (in->now_ms - d->ear_since_ms) >= (uint64_t)need) {
						d->ear_pending      = false;
						d->ear_near_active  = want_near;
						d->rear_should_wake = false;
						d->front_should_dim = want_near;
						d->state = want_near ? MEIZU_FLIP_STATE_IN_CALL_EAR : MEIZU_FLIP_STATE_FACE_UP;
						if (want_near) {
							d->ear_near_count++;
							return MEIZU_FLIP_EAR_NEAR;
						}
						d->ear_far_count++;
						return MEIZU_FLIP_EAR_FAR;
					}
				}
			} else {
				d->ear_pending = false;
			}
		}
		return MEIZU_FLIP_NONE;
	} else if (d->ear_near_active) {
		/* Call ended while ear was near -> restore front screen */
		d->ear_near_active  = false;
		d->ear_pending      = false;
		d->front_should_dim = false;
		d->state            = MEIZU_FLIP_STATE_FACE_UP;
		d->ear_far_count++;
		return MEIZU_FLIP_EAR_FAR;
	}

	/* 3) Compute kinematics */
	ax = in->accel_mm_s2[0];
	ay = in->accel_mm_s2[1];
	az = in->accel_mm_s2[2];
	wx = pro7_abs_i32(in->gyro_mrad_s[0]);
	wy = pro7_abs_i32(in->gyro_mrad_s[1]);
	wz = pro7_abs_i32(in->gyro_mrad_s[2]);

	max_flip_w = (wx > wy) ? wx : wy;
	max_w      = (max_flip_w > wz) ? max_flip_w : wz;

	if (max_flip_w >= d->gyro_flip_mrad_s) {
		d->impulse_seen    = true;
		d->last_impulse_ms = in->now_ms;
	}
	impulse_fresh = d->impulse_seen &&
	    (in->now_ms >= d->last_impulse_ms) &&
	    ((in->now_ms - d->last_impulse_ms) <= (uint64_t)d->impulse_window_ms);

	norm_sq   = (uint64_t)((int64_t)ax * (int64_t)ax +
	                       (int64_t)ay * (int64_t)ay +
	                       (int64_t)az * (int64_t)az);
	accel_mag = (int32_t)pro7_isqrt_u64(norm_sq);
	g_err     = pro7_abs_i32(accel_mag - PRO7_GRAVITY_MM_S2);
	stationary = (g_err <= d->accel_jitter_mm) && (max_w <= d->gyro_still_mrad_s);

	/* 4) Pocket discrimination: covered + dark + vertical/moving => pocket! */
	if (d->state != MEIZU_FLIP_STATE_FACE_DOWN) {
		bool vertical_or_tilted = (az > d->az_down_enter_mm);
		if (in->prox_near == 1 && in->lux_milli < 5000 &&
		    (vertical_or_tilted || !stationary)) {
			if (d->down_pending) {
				d->jitter_reject_count++;
			}
			d->down_pending = false;
			d->state        = MEIZU_FLIP_STATE_POCKET;
			d->pocket_reject_count++;
			return MEIZU_FLIP_NONE;
		}
	}

	/* 5) Face-down detection -> MEIZU_FLIP_FACE_DOWN (wake Rear 1.91" AMOLED!) */
	prox_ok = (!d->require_prox_desk) || (in->prox_near < 0) || (in->prox_near == 1);
	face_down_cond = (az <= d->az_down_enter_mm) && prox_ok;

	if (d->state != MEIZU_FLIP_STATE_FACE_DOWN) {
		if (face_down_cond && stationary &&
		    (!d->require_flip_impulse || impulse_fresh)) {
			if (!d->down_pending) {
				d->down_pending  = true;
				d->down_since_ms = in->now_ms;
			} else if (in->now_ms >= d->down_since_ms &&
			    (in->now_ms - d->down_since_ms) >= (uint64_t)d->down_debounce_ms) {
				d->down_pending     = false;
				d->up_pending       = false;
				d->state            = MEIZU_FLIP_STATE_FACE_DOWN;
				d->rear_should_wake = true;
				d->front_should_dim = true;
				d->face_down_count++;
				return MEIZU_FLIP_FACE_DOWN;
			}
		} else {
			if (d->down_pending) {
				d->jitter_reject_count++;
				d->down_pending = false;
			} else if (face_down_cond && !stationary) {
				d->jitter_reject_count++;
			} else if (face_down_cond && d->require_flip_impulse && !impulse_fresh) {
				d->pocket_reject_count++;
			}
			if (az >= d->az_up_enter_mm && stationary) {
				d->state = MEIZU_FLIP_STATE_FACE_UP;
			}
		}
		return MEIZU_FLIP_NONE;
	}

	/* 6) Currently FACE_DOWN -> detect flip back to FACE_UP */
	/* Flyme guard: do NOT sleep rear display while rear selfie viewfinder is active */
	if (in->rear_camera_active) {
		d->up_pending = false;
		return MEIZU_FLIP_NONE;
	}

	/* Hysteresis exit: must rise above az_down_exit_mm (-5.5 m/s^2) and either face up
	 * (+5.5 m/s^2) or upright (prox far + |ax|/|ay| >= 6.5 m/s^2).
	 */
	face_up_cond = (az >= d->az_up_enter_mm) ||
	    (az >= d->az_down_exit_mm && in->prox_near != 1 &&
	     (pro7_abs_i32(ax) >= 6500 || pro7_abs_i32(ay) >= 6500));

	if (face_up_cond) {
		if (!d->up_pending) {
			d->up_pending  = true;
			d->up_since_ms = in->now_ms;
		} else if (in->now_ms >= d->up_since_ms &&
		    (in->now_ms - d->up_since_ms) >= (uint64_t)d->up_debounce_ms) {
			d->up_pending       = false;
			d->down_pending     = false;
			d->state            = MEIZU_FLIP_STATE_FACE_UP;
			d->rear_should_wake = false;
			d->front_should_dim = false;
			d->face_up_count++;
			return MEIZU_FLIP_FACE_UP;
		}
	} else {
		d->up_pending = false;
	}

	return MEIZU_FLIP_NONE;
}

/* =========================================================================
 * 12. Character Device ABI (/dev/meizu-sensors & /dev/hakios-sensors)
 *     + Lockless/Spinlock Ring Buffer for CoreMotion & meizu_rear_iosd
 * ========================================================================= */

#define MEIZU_SENSORS_ABI_VERSION  1u
#define MEIZU_SENSOR_RING_CAP      64u /* Power of 2 */

/* Capability bitmask (discovered physical chips) */
#define MEIZU_SENS_CAP_ACCEL       (1u << 0)
#define MEIZU_SENS_CAP_GYRO        (1u << 1)
#define MEIZU_SENS_CAP_MAG         (1u << 2)
#define MEIZU_SENS_CAP_ALS         (1u << 3)
#define MEIZU_SENS_CAP_PROX        (1u << 4)
#define MEIZU_SENS_CAP_HALL        (1u << 5)
#define MEIZU_SENS_CAP_FLIP        (1u << 6)

typedef enum {
	MEIZU_SENSOR_EVT_NONE        = 0,
	MEIZU_SENSOR_EVT_ACCEL       = 1, /* v[0..2] = mm/s^2 */
	MEIZU_SENSOR_EVT_GYRO        = 2, /* v[0..2] = mrad/s */
	MEIZU_SENSOR_EVT_MAG         = 3, /* v[0..2] = nT (milli-uT) */
	MEIZU_SENSOR_EVT_ALS         = 4, /* v[0] = lux_milli, v[1..2] = R,G */
	MEIZU_SENSOR_EVT_PROX        = 5, /* v[0] = near(0/1), v[1] = raw_ps */
	MEIZU_SENSOR_EVT_HALL        = 6, /* v[0] = closed(0/1) */
	MEIZU_SENSOR_EVT_ORIENTATION = 7, /* v[0] = pro7_orientation_t */
	MEIZU_SENSOR_EVT_FLIP        = 8  /* v[0] = meizu_flip_event_t, v[1] = meizu_flip_state_t */
} meizu_sensor_evt_type_t;

typedef struct {
	uint32_t version;
	uint32_t seq;
	uint32_t type;         /* meizu_sensor_evt_type_t */
	uint32_t flags;
	uint64_t timestamp_ns;
	int32_t  v[3];
	int32_t  aux;
} meizu_sensor_event_t;    /* 40 bytes fixed ABI */

typedef struct {
	uint32_t version;
	uint32_t caps_mask;
	uint32_t seq;
	uint32_t orientation;       /* pro7_orientation_t */
	uint32_t flip_state;        /* meizu_flip_state_t */
	uint32_t last_flip_event;   /* meizu_flip_event_t */
	uint64_t timestamp_ns;
	int32_t  accel_mm_s2[3];    /* CoreMotion frame, mm/s^2 */
	int32_t  accel_um_s2[3];    /* CoreMotion frame, um/s^2 */
	int32_t  gyro_mrad_s[3];    /* CoreMotion frame, mrad/s */
	int32_t  mag_ut[3];         /* CoreMotion frame, uT */
	int32_t  mag_nut[3];        /* CoreMotion frame, nT */
	int32_t  lux_milli;         /* Ambient light in thousandths of lux */
	int32_t  prox_near;         /* 1=near, 0=far, -1=unknown */
	uint32_t prox_raw;          /* Raw STK3311 PS counts */
	uint32_t hall_closed;       /* 1=cover closed, 0=open */
	int32_t  temp_mdegc;        /* IMU die temp, milli-degC */
	uint32_t rear_should_wake;  /* 1=wake RM67162 rear AMOLED */
	uint32_t front_should_dim;  /* 1=dim/blank front AMOLED */
} meizu_sensors_snapshot_t;

typedef struct {
	uint32_t version;
	uint32_t caps_mask;
	uint32_t imu_kind;          /* pro7_imu_kind_t */
	uint32_t imu_chip_id;
	uint32_t als_chip_id;       /* BH1745 0xE0 */
	uint32_t prox_kind;         /* pro7_prox_kind_t */
	uint32_t prox_chip_id;      /* STK3311 0x15 */
	uint32_t mag_kind;          /* pro7_mag_kind_t */
	uint32_t mag_chip_id;       /* MMC3530X 0x09 */
	uint32_t i2c1_phys;         /* 0x11014000 */
	uint32_t i2c2_phys;         /* 0x11015000 */
	uint32_t hall_eint;         /* 13 */
} meizu_sensors_caps_t;

typedef struct {
	uint32_t poll_hz;           /* 10..200 */
	uint32_t flip_wake_enable;  /* 0|1 */
	uint32_t voice_call_active; /* 0|1 */
	uint32_t rear_camera_active;/* 0|1 */
	uint16_t ps_thd_h;
	uint16_t ps_thd_l;
} meizu_sensors_config_t;

typedef struct {
	uint32_t state;
	uint32_t rear_should_wake;
	uint32_t front_should_dim;
	uint32_t face_down_count;
	uint32_t face_up_count;
	uint32_t pocket_reject_count;
	uint32_t jitter_reject_count;
	uint32_t ear_near_count;
	uint32_t ear_far_count;
} meizu_sensors_flip_status_t;

/* Freestanding BSD/Darwin-compatible ioctl encoding (group 'M' = 0x4D) */
#define PRO7_IOC_OUT        0x40000000UL
#define PRO7_IOC_IN         0x80000000UL
#define PRO7_IOC_VOID       0x20000000UL
#define PRO7_IOC_ENCODE(dir, grp, num, len) \
	((unsigned long)((dir) | ((((unsigned long)(len)) & 0x1FFFUL) << 16) | \
	 (((unsigned long)(grp)) << 8) | ((unsigned long)(num))))

#define MEIZU_SENSOR_IOC_GET_CAPS       PRO7_IOC_ENCODE(PRO7_IOC_OUT,  'M', 1u, sizeof(meizu_sensors_caps_t))
#define MEIZU_SENSOR_IOC_GET_SNAPSHOT   PRO7_IOC_ENCODE(PRO7_IOC_OUT,  'M', 2u, sizeof(meizu_sensors_snapshot_t))
#define MEIZU_SENSOR_IOC_SET_CONFIG     PRO7_IOC_ENCODE(PRO7_IOC_IN,   'M', 3u, sizeof(meizu_sensors_config_t))
#define MEIZU_SENSOR_IOC_GET_FLIP_STATE PRO7_IOC_ENCODE(PRO7_IOC_OUT,  'M', 4u, sizeof(meizu_sensors_flip_status_t))
#define MEIZU_SENSOR_IOC_FLUSH_RING     PRO7_IOC_ENCODE(PRO7_IOC_VOID, 'M', 5u, 0u)
#define MEIZU_SENSOR_IOC_SET_CALL_MODE  PRO7_IOC_ENCODE(PRO7_IOC_IN,   'M', 6u, sizeof(uint32_t))

typedef struct {
	meizu_sensor_event_t slots[MEIZU_SENSOR_RING_CAP];
	uint32_t             head;     /* next write index */
	uint32_t             tail;     /* next read index */
	uint32_t             count;    /* occupied slots */
	uint32_t             next_seq; /* monotonic sequence counter */
	uint32_t             dropped;  /* overwritten oldest events */
} meizu_sensor_ring_t;

static inline void
meizu_sensor_ring_init(meizu_sensor_ring_t *r)
{
	if (r == NULL) return;
	r->head     = 0u;
	r->tail     = 0u;
	r->count    = 0u;
	r->next_seq = 1u;
	r->dropped  = 0u;
}

static inline void
meizu_sensor_ring_flush(meizu_sensor_ring_t *r)
{
	if (r == NULL) return;
	r->tail  = r->head;
	r->count = 0u;
}

static inline bool
meizu_sensor_ring_readable(const meizu_sensor_ring_t *r)
{
	return (r != NULL) && (r->count > 0u);
}

static inline void
meizu_sensor_ring_push(meizu_sensor_ring_t *r, meizu_sensor_evt_type_t type,
    uint64_t timestamp_ns, int32_t v0, int32_t v1, int32_t v2, int32_t aux)
{
	meizu_sensor_event_t *e;

	if (r == NULL) return;
	if (r->count >= MEIZU_SENSOR_RING_CAP) {
		r->tail = (r->tail + 1u) & (MEIZU_SENSOR_RING_CAP - 1u);
		r->count = MEIZU_SENSOR_RING_CAP - 1u;
		r->dropped++;
	}
	e = &r->slots[r->head];
	e->version      = MEIZU_SENSORS_ABI_VERSION;
	e->seq          = r->next_seq++;
	e->type         = (uint32_t)type;
	e->flags        = 0u;
	e->timestamp_ns = timestamp_ns;
	e->v[0]         = v0;
	e->v[1]         = v1;
	e->v[2]         = v2;
	e->aux          = aux;

	r->head = (r->head + 1u) & (MEIZU_SENSOR_RING_CAP - 1u);
	r->count++;
}

static inline bool
meizu_sensor_ring_pop(meizu_sensor_ring_t *r, meizu_sensor_event_t *out)
{
	if (r == NULL || out == NULL || r->count == 0u) {
		return false;
	}
	*out    = r->slots[r->tail];
	r->tail = (r->tail + 1u) & (MEIZU_SENSOR_RING_CAP - 1u);
	r->count--;
	return true;
}

/* =========================================================================
 * 13. Unified PRO 7 Sensor Hub Orchestrator (Freestanding)
 * ========================================================================= */

typedef struct {
	pro7_imu_state_t      imu;
	pro7_bh1745_state_t   als;
	pro7_prox_state_t     prox;
	pro7_mag_state_t      mag;
	pro7_hall_state_t     hall;
	pro7_orient_filter_t  orient;
	meizu_flip_detector_t flip;
	meizu_sensor_ring_t   ring;

	uint32_t              caps_mask;
	uint32_t              poll_hz;
	uint32_t              tick_count;
	bool                  voice_call_active;
	bool                  rear_camera_active;
	bool                  flip_wake_enabled;

	meizu_sensors_snapshot_t snap;
} pro7_sensors_hub_t;

static inline void
pro7_sensors_hub_init(pro7_sensors_hub_t *h, uint32_t poll_hz, bool flip_wake_enabled)
{
	uint8_t *p = (uint8_t *)h;
	size_t i;

	if (h == NULL) return;
	for (i = 0u; i < sizeof(*h); i++) {
		p[i] = 0u;
	}
	h->poll_hz           = (poll_hz >= 10u && poll_hz <= 200u) ? poll_hz : 50u;
	h->flip_wake_enabled = flip_wake_enabled;
	pro7_hall_init(&h->hall, PRO7_HALL_DEBOUNCE_MS);
	pro7_orient_init(&h->orient);
	meizu_flip_detector_init(&h->flip);
	meizu_sensor_ring_init(&h->ring);
	h->snap.version   = MEIZU_SENSORS_ABI_VERSION;
	h->snap.prox_near = -1;
}

/* Probe all physical sensors gracefully; missing chips are skipped without aborting */
static inline int
pro7_sensors_hub_probe(pro7_sensors_hub_t *h, const pro7_sensor_bus_ops_t *ops,
    bool hall_gpio_mapped)
{
	int rc_imu, rc_als, rc_prox, rc_mag;

	if (h == NULL || ops == NULL) {
		return PRO7_SENS_ERR_INVAL;
	}
	if (!ops->allow_hw_writes) {
		return PRO7_SENS_ERR_PERM;
	}
	h->caps_mask = 0u;

	rc_imu = pro7_imu_probe_and_init(ops, &h->imu, h->poll_hz);
	if (rc_imu == PRO7_SENS_OK) {
		h->caps_mask |= MEIZU_SENS_CAP_ACCEL | MEIZU_SENS_CAP_GYRO | MEIZU_SENS_CAP_FLIP;
	}

	rc_als = pro7_bh1745_probe_and_init(ops, &h->als);
	if (rc_als == PRO7_SENS_OK) {
		h->caps_mask |= MEIZU_SENS_CAP_ALS;
	}

	/* Enable STK3311 fallback ALS automatically if BH1745 is absent */
	rc_prox = pro7_prox_probe_and_init(ops, &h->prox, !h->als.present);
	if (rc_prox == PRO7_SENS_OK) {
		h->caps_mask |= MEIZU_SENS_CAP_PROX;
		if (!h->als.present) {
			h->caps_mask |= MEIZU_SENS_CAP_ALS;
		}
	}

	rc_mag = pro7_mag_probe_and_init(ops, &h->mag);
	if (rc_mag == PRO7_SENS_OK) {
		h->caps_mask |= MEIZU_SENS_CAP_MAG;
	}

	if (hall_gpio_mapped) {
		h->caps_mask |= MEIZU_SENS_CAP_HALL;
	}

	h->snap.caps_mask = h->caps_mask;
	return (h->caps_mask != 0u) ? PRO7_SENS_OK : PRO7_SENS_ERR_NODEV;
}

/* Single poll step: reads IMU every tick, ALS/Prox/Mag every 5 ticks (~10 Hz @ 50 Hz) */
static inline meizu_flip_event_t
pro7_sensors_hub_poll_step(pro7_sensors_hub_t *h, const pro7_sensor_bus_ops_t *ops,
    uint32_t gpio_din0, bool hall_valid, uint64_t now_ns)
{
	uint64_t now_ms = now_ns / 1000000ULL;
	meizu_flip_event_t fevt = MEIZU_FLIP_NONE;
	bool slow_tick;
	uint32_t i;

	if (h == NULL || ops == NULL || !ops->allow_hw_writes) {
		return MEIZU_FLIP_NONE;
	}
	slow_tick = (h->tick_count % 5u) == 0u;
	h->tick_count++;
	h->snap.timestamp_ns = now_ns;

	/* 1) Hall switch (read-only GPIO DIN0 bit 13) */
	if (hall_valid) {
		if (pro7_hall_update(&h->hall, gpio_din0, now_ms)) {
			h->snap.hall_closed = h->hall.closed ? 1u : 0u;
			meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_HALL, now_ns,
			    (int32_t)h->snap.hall_closed, 0, 0, 0);
		} else {
			h->snap.hall_closed = h->hall.closed ? 1u : 0u;
		}
	}

	/* 2) IMU (Accel + Gyro) */
	if (h->imu.kind != PRO7_IMU_NONE) {
		pro7_imu_sample_t isamp;
		if (pro7_imu_read_sample(ops, &h->imu, &isamp) == PRO7_SENS_OK) {
			for (i = 0u; i < 3u; i++) {
				h->snap.accel_mm_s2[i] = isamp.accel_mm_s2[i];
				h->snap.accel_um_s2[i] = isamp.accel_um_s2[i];
				h->snap.gyro_mrad_s[i] = isamp.gyro_mrad_s[i];
			}
			h->snap.temp_mdegc = isamp.temp_mdegc;
			h->snap.seq++;
			meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_ACCEL, now_ns,
			    isamp.accel_mm_s2[0], isamp.accel_mm_s2[1], isamp.accel_mm_s2[2],
			    isamp.temp_mdegc);
			meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_GYRO, now_ns,
			    isamp.gyro_mrad_s[0], isamp.gyro_mrad_s[1], isamp.gyro_mrad_s[2], 0);

			if (pro7_orient_update(&h->orient, isamp.accel_mm_s2, now_ms)) {
				h->snap.orientation = (uint32_t)h->orient.published;
				meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_ORIENTATION, now_ns,
				    (int32_t)h->orient.published, 0, 0, 0);
			}
		}
	}

	/* 3) ALS, Proximity, Magnetometer at ~10 Hz */
	if (slow_tick) {
		if (h->als.present) {
			int32_t lux_m = 0;
			if (pro7_bh1745_read_lux(ops, &h->als, &lux_m) == PRO7_SENS_OK) {
				h->snap.lux_milli = lux_m;
				meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_ALS, now_ns,
				    lux_m, (int32_t)h->als.rgbc[0], (int32_t)h->als.rgbc[1],
				    (int32_t)h->als.rgbc[3]);
			}
		}

		if (h->prox.kind != PRO7_PROX_NONE) {
			int32_t near = -1;
			uint16_t raw_ps = 0u;
			int32_t fb_lux = 0;
			int32_t prev_near = h->snap.prox_near;
			if (pro7_prox_read(ops, &h->prox, &near, &raw_ps,
			        !h->als.present ? &fb_lux : NULL) == PRO7_SENS_OK) {
				h->snap.prox_near = near;
				h->snap.prox_raw  = raw_ps;
				if (!h->als.present) {
					h->snap.lux_milli = fb_lux;
				}
				if (near != prev_near) {
					meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_PROX, now_ns,
					    near, (int32_t)raw_ps, 0, 0);
				}
			}
		}

		if (h->mag.kind != PRO7_MAG_NONE) {
			pro7_mag_sample_t msamp;
			if (pro7_mag_read_sample(ops, &h->mag, &msamp) == PRO7_SENS_OK) {
				for (i = 0u; i < 3u; i++) {
					h->snap.mag_ut[i]  = msamp.mag_ut[i];
					h->snap.mag_nut[i] = msamp.mag_nut[i];
				}
				meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_MAG, now_ns,
				    msamp.mag_nut[0], msamp.mag_nut[1], msamp.mag_nut[2], 0);
			}
		}
	}

	/* 4) Smart Flip-to-Rear-AMOLED State Machine */
	if (h->imu.kind != PRO7_IMU_NONE) {
		meizu_flip_input_t fin;
		fin.accel_mm_s2[0]     = h->snap.accel_mm_s2[0];
		fin.accel_mm_s2[1]     = h->snap.accel_mm_s2[1];
		fin.accel_mm_s2[2]     = h->snap.accel_mm_s2[2];
		fin.gyro_mrad_s[0]     = h->snap.gyro_mrad_s[0];
		fin.gyro_mrad_s[1]     = h->snap.gyro_mrad_s[1];
		fin.gyro_mrad_s[2]     = h->snap.gyro_mrad_s[2];
		fin.prox_near          = h->snap.prox_near;
		fin.lux_milli          = h->snap.lux_milli;
		fin.hall_closed        = h->hall.closed;
		fin.voice_call_active  = h->voice_call_active;
		fin.rear_camera_active = h->rear_camera_active;
		fin.now_ms             = now_ms;

		fevt = meizu_flip_detector_step(&h->flip, &fin);
		h->snap.flip_state       = (uint32_t)h->flip.state;
		h->snap.rear_should_wake = h->flip.rear_should_wake ? 1u : 0u;
		h->snap.front_should_dim = h->flip.front_should_dim ? 1u : 0u;
		if (fevt != MEIZU_FLIP_NONE) {
			h->snap.last_flip_event = (uint32_t)fevt;
			meizu_sensor_ring_push(&h->ring, MEIZU_SENSOR_EVT_FLIP, now_ns,
			    (int32_t)fevt, (int32_t)h->flip.state,
			    (int32_t)h->snap.rear_should_wake, (int32_t)h->snap.front_should_dim);
		}
	}

	return fevt;
}

static inline void
pro7_sensors_hub_fill_caps(const pro7_sensors_hub_t *h, meizu_sensors_caps_t *c)
{
	if (h == NULL || c == NULL) return;
	c->version      = MEIZU_SENSORS_ABI_VERSION;
	c->caps_mask    = h->caps_mask;
	c->imu_kind     = (uint32_t)h->imu.kind;
	c->imu_chip_id  = (uint32_t)h->imu.chip_id;
	c->als_chip_id  = h->als.present ? (uint32_t)h->als.manuf_id : 0u;
	c->prox_kind    = (uint32_t)h->prox.kind;
	c->prox_chip_id = (uint32_t)h->prox.pid;
	c->mag_kind     = (uint32_t)h->mag.kind;
	c->mag_chip_id  = (uint32_t)h->mag.chip_id;
	c->i2c1_phys    = (uint32_t)PRO7_I2C1_PHYS;
	c->i2c2_phys    = (uint32_t)PRO7_I2C2_PHYS;
	c->hall_eint    = PRO7_HALL_EINT_NUM;
}

static inline void
pro7_sensors_hub_fill_flip_status(const pro7_sensors_hub_t *h,
    meizu_sensors_flip_status_t *s)
{
	if (h == NULL || s == NULL) return;
	s->state               = (uint32_t)h->flip.state;
	s->rear_should_wake    = h->flip.rear_should_wake ? 1u : 0u;
	s->front_should_dim    = h->flip.front_should_dim ? 1u : 0u;
	s->face_down_count     = h->flip.face_down_count;
	s->face_up_count       = h->flip.face_up_count;
	s->pocket_reject_count = h->flip.pocket_reject_count;
	s->jitter_reject_count = h->flip.jitter_reject_count;
	s->ear_near_count      = h->flip.ear_near_count;
	s->ear_far_count       = h->flip.ear_far_count;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_SENSORS_LOGIC_H */

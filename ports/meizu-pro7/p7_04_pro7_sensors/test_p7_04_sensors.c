/*
 * test_p7_04_sensors.c
 *
 * Comprehensive host C11 ASan+UBSan verification suite for Meizu PRO 7 (M1792L)
 * Physical Sensors Driver & Smart Flip-to-Rear-AMOLED State Machine (P7-04).
 *
 * Build & run (GCC & Clang):
 *   gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined \
 *       test_p7_04_sensors.c -o test_p7_04_gcc && setarch $(uname -m) -R ./test_p7_04_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined \
 *       test_p7_04_sensors.c -o test_p7_04_clang && setarch $(uname -m) -R ./test_p7_04_clang
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_sensors_logic.h"

/* =========================================================================
 * Minimal Test Harness
 * ========================================================================= */

static uint32_t g_tests_run    = 0u;
static uint32_t g_tests_passed = 0u;
static uint32_t g_asserts_pass = 0u;
static uint32_t g_asserts_fail = 0u;

#define CHECK(cond) do {                                                        \
	if (cond) {                                                                 \
		g_asserts_pass++;                                                       \
	} else {                                                                    \
		g_asserts_fail++;                                                       \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
	}                                                                           \
} while (0)

#define CHECK_EQ_I64(a, b) do {                                                 \
	int64_t _a = (int64_t)(a);                                                  \
	int64_t _b = (int64_t)(b);                                                  \
	if (_a == _b) {                                                             \
		g_asserts_pass++;                                                       \
	} else {                                                                    \
		g_asserts_fail++;                                                       \
		fprintf(stderr, "FAIL %s:%d: %s (%lld) != %s (%lld)\n",                 \
		    __FILE__, __LINE__, #a, (long long)_a, #b, (long long)_b);          \
	}                                                                           \
} while (0)

#define CHECK_NEAR_I32(a, b, tol) do {                                          \
	int32_t _a = (int32_t)(a);                                                  \
	int32_t _b = (int32_t)(b);                                                  \
	int32_t _d = (_a >= _b) ? (_a - _b) : (_b - _a);                            \
	if (_d <= (tol)) {                                                          \
		g_asserts_pass++;                                                       \
	} else {                                                                    \
		g_asserts_fail++;                                                       \
		fprintf(stderr, "FAIL %s:%d: |%s(%d) - %s(%d)| = %d > %d\n",            \
		    __FILE__, __LINE__, #a, _a, #b, _b, _d, (int)(tol));                \
	}                                                                           \
} while (0)

#define RUN_TEST(fn) do {                                                       \
	uint32_t _before = g_asserts_fail;                                          \
	g_tests_run++;                                                              \
	fn();                                                                       \
	if (g_asserts_fail == _before) {                                            \
		g_tests_passed++;                                                       \
		printf("[PASS] %s\n", #fn);                                             \
	} else {                                                                    \
		printf("[FAIL] %s (%u new failures)\n", #fn, g_asserts_fail - _before); \
	}                                                                           \
} while (0)

/* =========================================================================
 * Simulated I2C Sensor Banks + MT6757 mt65xx_i2c PIO Controller Mock
 * ========================================================================= */

#define SIM_MAX_SLAVES 8u

typedef struct {
	bool     present;
	uint32_t bus_id;
	uint8_t  addr7;
	uint8_t  regs[256];
	uint32_t rd_count;
	uint32_t wr_count;
	uint8_t  wr_log_reg[64];
	uint8_t  wr_log_val[64];
	uint32_t wr_log_len;
} sim_i2c_chip_t;

typedef struct {
	sim_i2c_chip_t chips[SIM_MAX_SLAVES];
	uint32_t       chip_count;
	uint32_t       total_reads;
	uint32_t       total_writes;
	uint32_t       total_delay_ms;
} sim_sensor_board_t;

static sim_i2c_chip_t *
sim_board_add_chip(sim_sensor_board_t *b, uint32_t bus_id, uint8_t addr7)
{
	sim_i2c_chip_t *c;

	if (b->chip_count >= SIM_MAX_SLAVES) {
		return NULL;
	}
	c = &b->chips[b->chip_count++];
	memset(c, 0, sizeof(*c));
	c->present = true;
	c->bus_id  = bus_id;
	c->addr7   = addr7;
	return c;
}

static sim_i2c_chip_t *
sim_board_find(sim_sensor_board_t *b, uint32_t bus_id, uint8_t addr7)
{
	uint32_t i;

	for (i = 0u; i < b->chip_count; i++) {
		if (b->chips[i].present &&
		    b->chips[i].bus_id == bus_id &&
		    b->chips[i].addr7 == addr7) {
			return &b->chips[i];
		}
	}
	return NULL;
}

static int
sim_bus_read_reg(void *ctx, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t *buf, size_t len)
{
	sim_sensor_board_t *b = (sim_sensor_board_t *)ctx;
	sim_i2c_chip_t *c = sim_board_find(b, bus_id, addr7);
	size_t i;

	if (c == NULL) {
		return PRO7_SENS_ERR_NXIO;
	}
	for (i = 0u; i < len; i++) {
		buf[i] = c->regs[(uint8_t)(reg + (uint8_t)i)];
	}
	c->rd_count++;
	b->total_reads++;
	return PRO7_SENS_OK;
}

static int
sim_bus_write_reg(void *ctx, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t val)
{
	sim_sensor_board_t *b = (sim_sensor_board_t *)ctx;
	sim_i2c_chip_t *c = sim_board_find(b, bus_id, addr7);

	if (c == NULL) {
		return PRO7_SENS_ERR_NXIO;
	}
	c->regs[reg] = val;
	if (c->wr_log_len < 64u) {
		c->wr_log_reg[c->wr_log_len] = reg;
		c->wr_log_val[c->wr_log_len] = val;
		c->wr_log_len++;
	}
	c->wr_count++;
	b->total_writes++;
	return PRO7_SENS_OK;
}

static void
sim_bus_mdelay(void *ctx, uint32_t ms)
{
	sim_sensor_board_t *b = (sim_sensor_board_t *)ctx;
	b->total_delay_ms += ms;
}

static void
sim_populate_pro7_silicon(sim_sensor_board_t *b,
    sim_i2c_chip_t **out_icm, sim_i2c_chip_t **out_bh,
    sim_i2c_chip_t **out_stk, sim_i2c_chip_t **out_mmc)
{
	sim_i2c_chip_t *icm, *bh, *stk, *mmc;

	memset(b, 0, sizeof(*b));

	/* 1) ICM-20608-D @ I2C2 0x68, WHO_AM_I = 0xAE */
	icm = sim_board_add_chip(b, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D);
	icm->regs[ICM20608D_REG_WHO_AM_I] = ICM20608D_WHO_AM_I_VAL;

	/* 2) BH1745NUC @ I2C1 0x38, MANUF_ID = 0xE0, PART_ID = 0x0B */
	bh = sim_board_add_chip(b, PRO7_I2C1_BUS_ID, PRO7_ADDR_BH1745);
	bh->regs[BH1745_REG_MANUF_ID]    = BH1745_MANUF_ID_VAL;
	bh->regs[BH1745_REG_SYSTEM_CTRL] = BH1745_PART_ID_VAL;

	/* 3) STK3311-SR @ I2C1 0x48, PID = 0x15, RID = 0xCA */
	stk = sim_board_add_chip(b, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311);
	stk->regs[STK3X1X_REG_PDT_ID] = PRO7_STK_SILICON_PID;
	stk->regs[STK3X1X_REG_RSRVD]  = 0xCAu;
	stk->regs[STK3X1X_REG_FLAG]   = STK3X1X_FLG_NF_MASK; /* FAR */

	/* 4) MMC3530X @ I2C1 0x30, ID = 0x09 */
	mmc = sim_board_add_chip(b, PRO7_I2C1_BUS_ID, PRO7_ADDR_MMC3530);
	mmc->regs[MMC3530X_REG_ID]     = MMC3530X_ID_VAL;
	mmc->regs[MMC3530X_REG_STATUS] = 0x01u; /* DRDY */
	mmc->regs[MMC3530X_REG_TRIM + 0] = 0x00u;
	mmc->regs[MMC3530X_REG_TRIM + 1] = 0x00u;
	mmc->regs[MMC3530X_REG_TRIM + 2] = 0x00u;
	mmc->regs[MMC3530X_REG_TRIM + 3] = 0x00u;

	if (out_icm != NULL) *out_icm = icm;
	if (out_bh  != NULL) *out_bh  = bh;
	if (out_stk != NULL) *out_stk = stk;
	if (out_mmc != NULL) *out_mmc = mmc;
}

/* Helper to set ICM-20608-D big-endian raw registers */
static void
sim_icm_set_raw(sim_i2c_chip_t *icm, int16_t ax, int16_t ay, int16_t az,
    int16_t temp, int16_t gx, int16_t gy, int16_t gz)
{
	int16_t vals[7] = { ax, ay, az, temp, gx, gy, gz };
	uint32_t i;

	for (i = 0u; i < 7u; i++) {
		uint16_t u = (uint16_t)vals[i];
		icm->regs[ICM20608D_REG_ACCEL_XOUT_H + 2u * i]     = (uint8_t)(u >> 8);
		icm->regs[ICM20608D_REG_ACCEL_XOUT_H + 2u * i + 1] = (uint8_t)(u & 0xFFu);
	}
}

/* =========================================================================
 * Simulated MT6757 mt65xx_i2c PIO Register Bank (for Test #2)
 * ========================================================================= */

typedef struct {
	sim_sensor_board_t *board;
	uint32_t            bus_id;
	uint16_t            regs[0x80 / 2];
	uint8_t             tx_fifo[8];
	uint32_t            tx_pos;
	uint8_t             rx_fifo[8];
	uint32_t            rx_pos;
	uint32_t            rx_len;
	uint32_t            mmio_wr_count;
	bool                force_timeout;
} sim_mtk_i2c_ctrl_t;

static uint16_t
sim_mtk_rd16(void *ctx, uint32_t off)
{
	sim_mtk_i2c_ctrl_t *c = (sim_mtk_i2c_ctrl_t *)ctx;

	if (off == PRO7_I2C_REG_DATA_PORT) {
		if (c->rx_pos < c->rx_len) {
			return (uint16_t)c->rx_fifo[c->rx_pos++];
		}
		return 0u;
	}
	if (off < 0x80u) {
		return c->regs[off / 2u];
	}
	return 0u;
}

static void
sim_mtk_wr16(void *ctx, uint32_t off, uint16_t val)
{
	sim_mtk_i2c_ctrl_t *c = (sim_mtk_i2c_ctrl_t *)ctx;

	c->mmio_wr_count++;
	if (off == PRO7_I2C_REG_FIFO_ADDR_CLR) {
		c->tx_pos = 0u;
		c->rx_pos = 0u;
		c->rx_len = 0u;
		return;
	}
	if (off == PRO7_I2C_REG_DATA_PORT) {
		if (c->tx_pos < 8u) {
			c->tx_fifo[c->tx_pos++] = (uint8_t)(val & 0xFFu);
		}
		return;
	}
	if (off == PRO7_I2C_REG_INTR_STAT) {
		c->regs[off / 2u] &= (uint16_t)(~val);
		return;
	}
	if (off < 0x80u) {
		c->regs[off / 2u] = val;
	}
	if (off == PRO7_I2C_REG_START && (val & 1u) != 0u) {
		uint16_t saddr = c->regs[PRO7_I2C_REG_SLAVE_ADDR / 2u];
		uint8_t  addr7 = (uint8_t)(saddr >> 1);
		uint16_t ctrl  = c->regs[PRO7_I2C_REG_CONTROL / 2u];
		uint16_t tlen  = c->regs[PRO7_I2C_REG_TRANSFER_LEN / 2u];
		uint16_t aux   = c->regs[PRO7_I2C_REG_TRANSFER_LEN_AUX / 2u];
		sim_i2c_chip_t *chip;

		if (c->force_timeout) {
			c->regs[PRO7_I2C_REG_INTR_STAT / 2u] = 0u;
			return;
		}
		chip = sim_board_find(c->board, c->bus_id, addr7);
		if (chip == NULL) {
			c->regs[PRO7_I2C_REG_INTR_STAT / 2u] = PRO7_I2C_INTR_ACKERR | PRO7_I2C_INTR_COMP;
			return;
		}
		if ((ctrl & PRO7_I2C_CTRL_DIR_CHANGE) != 0u) {
			/* WRRD: tx_fifo[0] = register, read `aux` bytes */
			uint8_t reg = c->tx_fifo[0];
			uint32_t i;
			c->rx_pos = 0u;
			c->rx_len = aux;
			for (i = 0u; i < aux && i < 8u; i++) {
				c->rx_fifo[i] = chip->regs[(uint8_t)(reg + (uint8_t)i)];
			}
			chip->rd_count++;
		} else if ((saddr & 1u) == 0u && tlen >= 2u) {
			/* Write reg + bytes */
			uint8_t reg = c->tx_fifo[0];
			uint32_t i;
			for (i = 1u; i < tlen && i < 8u; i++) {
				chip->regs[(uint8_t)(reg + (uint8_t)(i - 1u))] = c->tx_fifo[i];
			}
			chip->wr_count++;
		}
		c->regs[PRO7_I2C_REG_INTR_STAT / 2u] = PRO7_I2C_INTR_COMP;
	}
}

/* =========================================================================
 * TEST 1: Strict Boot-Arg Safety Gate (meizu_sensors=0 => ZERO bus writes!)
 * ========================================================================= */

static void
test_safety_gate_zero_writes(void)
{
	sim_sensor_board_t board;
	sim_mtk_i2c_ctrl_t ctrl;
	pro7_mt65xx_i2c_t  i2c;
	pro7_sensor_bus_ops_t ops;
	pro7_sensors_hub_t hub;
	uint8_t rx = 0u;

	sim_populate_pro7_silicon(&board, NULL, NULL, NULL, NULL);
	memset(&ctrl, 0, sizeof(ctrl));
	ctrl.board  = &board;
	ctrl.bus_id = PRO7_I2C2_BUS_ID;

	memset(&i2c, 0, sizeof(i2c));
	i2c.ctx             = &ctrl;
	i2c.rd16            = sim_mtk_rd16;
	i2c.wr16            = sim_mtk_wr16;
	i2c.bus_id          = PRO7_I2C2_BUS_ID;
	i2c.phys_base       = PRO7_I2C2_PHYS;
	i2c.allow_hw_writes = false; /* DEFAULT meizu_sensors=0 */

	CHECK_EQ_I64(pro7_mt65xx_i2c_read_reg(&i2c, PRO7_ADDR_ICM20608D,
	    ICM20608D_REG_WHO_AM_I, &rx, 1u), PRO7_SENS_ERR_PERM);
	CHECK_EQ_I64(pro7_mt65xx_i2c_write_reg(&i2c, PRO7_ADDR_ICM20608D,
	    ICM20608D_REG_PWR_MGMT_1, 0x01u), PRO7_SENS_ERR_PERM);
	CHECK_EQ_I64(ctrl.mmio_wr_count, 0);
	CHECK_EQ_I64(i2c.write_blocked_count, 2);

	ops.ctx             = &board;
	ops.read_reg        = sim_bus_read_reg;
	ops.write_reg       = sim_bus_write_reg;
	ops.mdelay          = sim_bus_mdelay;
	ops.allow_hw_writes = false;

	pro7_sensors_hub_init(&hub, 50u, false);
	CHECK_EQ_I64(pro7_sensors_hub_probe(&hub, &ops, true), PRO7_SENS_ERR_PERM);
	CHECK_EQ_I64(board.total_reads, 0);
	CHECK_EQ_I64(board.total_writes, 0);
	CHECK_EQ_I64(pro7_sensors_hub_poll_step(&hub, &ops, 0u, true, 1000000ULL), MEIZU_FLIP_NONE);
	CHECK_EQ_I64(board.total_reads, 0);
	CHECK_EQ_I64(board.total_writes, 0);
}

/* =========================================================================
 * TEST 2: MT6757 mt65xx_i2c Polled-PIO Engine & Bus Address Verification
 * ========================================================================= */

static void
test_mt65xx_i2c_pio_and_bus_map(void)
{
	sim_sensor_board_t board;
	sim_i2c_chip_t *icm = NULL;
	sim_mtk_i2c_ctrl_t ctrl;
	pro7_mt65xx_i2c_t  i2c;
	uint8_t whoami = 0u;
	uint8_t burst14[14];

	/* Verify MZ07 I2C3/I2C5 reg-swap awareness & unswapped I2C1/I2C2 bases */
	CHECK_EQ_I64(PRO7_I2C1_PHYS, 0x11014000ULL);
	CHECK_EQ_I64(PRO7_I2C2_PHYS, 0x11015000ULL);
	CHECK_EQ_I64(PRO7_I2C3_PHYS, 0x11011000ULL); /* DT node i2c@1100f000 */
	CHECK_EQ_I64(PRO7_I2C5_PHYS, 0x1100F000ULL); /* DT node i2c@11011000 */

	sim_populate_pro7_silicon(&board, &icm, NULL, NULL, NULL);
	sim_icm_set_raw(icm, 0x1234, -0x2345, 16384, 327, 164, -328, 0);

	memset(&ctrl, 0, sizeof(ctrl));
	ctrl.board  = &board;
	ctrl.bus_id = PRO7_I2C2_BUS_ID;

	memset(&i2c, 0, sizeof(i2c));
	i2c.ctx             = &ctrl;
	i2c.rd16            = sim_mtk_rd16;
	i2c.wr16            = sim_mtk_wr16;
	i2c.bus_id          = PRO7_I2C2_BUS_ID;
	i2c.phys_base       = PRO7_I2C2_PHYS;
	i2c.ext_conf        = PRO7_I2C_MT6757_EXT_CONF;
	i2c.poll_limit      = 32u;
	i2c.allow_hw_writes = true;

	/* WRRD WHO_AM_I */
	CHECK_EQ_I64(pro7_mt65xx_i2c_read_reg(&i2c, PRO7_ADDR_ICM20608D,
	    ICM20608D_REG_WHO_AM_I, &whoami, 1u), PRO7_SENS_OK);
	CHECK_EQ_I64(whoami, ICM20608D_WHO_AM_I_VAL);

	/* 14-byte chunked burst across 8-byte PIO FIFO (8 + 6 bytes) */
	memset(burst14, 0, sizeof(burst14));
	CHECK_EQ_I64(pro7_mt65xx_i2c_read_reg(&i2c, PRO7_ADDR_ICM20608D,
	    ICM20608D_REG_ACCEL_XOUT_H, burst14, sizeof(burst14)), PRO7_SENS_OK);
	CHECK_EQ_I64(pro7_be16_to_s16(burst14[0], burst14[1]), 0x1234);
	CHECK_EQ_I64(pro7_be16_to_s16(burst14[4], burst14[5]), 16384);
	CHECK_EQ_I64(pro7_be16_to_s16(burst14[8], burst14[9]), 164);

	/* Write register */
	CHECK_EQ_I64(pro7_mt65xx_i2c_write_reg(&i2c, PRO7_ADDR_ICM20608D,
	    ICM20608D_REG_PWR_MGMT_1, ICM20608D_PWR_CLK_PLL), PRO7_SENS_OK);
	CHECK_EQ_I64(icm->regs[ICM20608D_REG_PWR_MGMT_1], ICM20608D_PWR_CLK_PLL);

	/* NACK / ACKERR on absent address */
	CHECK_EQ_I64(pro7_mt65xx_i2c_read_reg(&i2c, 0x77u, 0x00u, &whoami, 1u), PRO7_SENS_ERR_NXIO);
	CHECK_EQ_I64(i2c.err_nack_count, 1);

	/* Timeout recovery */
	ctrl.force_timeout = true;
	CHECK_EQ_I64(pro7_mt65xx_i2c_read_reg(&i2c, PRO7_ADDR_ICM20608D,
	    ICM20608D_REG_WHO_AM_I, &whoami, 1u), PRO7_SENS_ERR_TIMEDOUT);
	CHECK_EQ_I64(i2c.err_timeout_count, 1);
}

/* =========================================================================
 * TEST 3: WHO_AM_I Probe, Missing-Chip Graceful Skip & Second-Source Fallbacks
 * ========================================================================= */

static void
test_probe_and_missing_chip_skip(void)
{
	sim_sensor_board_t board;
	sim_i2c_chip_t *icm = NULL, *bh = NULL, *stk = NULL, *mmc = NULL;
	pro7_sensor_bus_ops_t ops;
	pro7_sensors_hub_t hub;
	meizu_sensors_caps_t caps;

	/* 3a: Full real Meizu PRO 7 silicon bank */
	sim_populate_pro7_silicon(&board, &icm, &bh, &stk, &mmc);
	ops.ctx             = &board;
	ops.read_reg        = sim_bus_read_reg;
	ops.write_reg       = sim_bus_write_reg;
	ops.mdelay          = sim_bus_mdelay;
	ops.allow_hw_writes = true;

	pro7_sensors_hub_init(&hub, 50u, true);
	CHECK_EQ_I64(pro7_sensors_hub_probe(&hub, &ops, true), PRO7_SENS_OK);
	pro7_sensors_hub_fill_caps(&hub, &caps);
	CHECK_EQ_I64(caps.imu_kind, PRO7_IMU_ICM20608D);
	CHECK_EQ_I64(caps.imu_chip_id, 0xAE);
	CHECK_EQ_I64(caps.als_chip_id, 0xE0);
	CHECK_EQ_I64(caps.prox_kind, PRO7_PROX_STK3311);
	CHECK_EQ_I64(caps.prox_chip_id, 0x15);
	CHECK_EQ_I64(caps.mag_kind, PRO7_MAG_MMC3530X);
	CHECK_EQ_I64(caps.mag_chip_id, 0x09);
	CHECK((caps.caps_mask & MEIZU_SENS_CAP_ACCEL) != 0u);
	CHECK((caps.caps_mask & MEIZU_SENS_CAP_GYRO)  != 0u);
	CHECK((caps.caps_mask & MEIZU_SENS_CAP_MAG)   != 0u);
	CHECK((caps.caps_mask & MEIZU_SENS_CAP_ALS)   != 0u);
	CHECK((caps.caps_mask & MEIZU_SENS_CAP_PROX)  != 0u);
	CHECK((caps.caps_mask & MEIZU_SENS_CAP_HALL)  != 0u);
	CHECK((caps.caps_mask & MEIZU_SENS_CAP_FLIP)  != 0u);
	/* Verify STK3311 did NOT enable fallback ALS since BH1745 is present */
	CHECK_EQ_I64(stk->regs[STK3X1X_REG_STATE], STK3X1X_STATE_EN_PS | STK3X1X_STATE_EN_WAIT);
	/* Verify BH1745 RGBC_EN + 16x gain written */
	CHECK_EQ_I64(bh->regs[BH1745_REG_MODE_CTRL2], BH1745_MC2_RGBC_EN | BH1745_GAIN_16X);
	/* Verify MMC3530X 9-step init sequence ran */
	CHECK_EQ_I64(mmc->wr_log_len, 9);
	CHECK_EQ_I64(mmc->wr_log_reg[0], MMC3530X_REG_CTRL);
	CHECK_EQ_I64(mmc->wr_log_val[0], 0x80u);
	CHECK_EQ_I64(mmc->wr_log_reg[6], MMC3530X_REG_CTRL2);
	CHECK_EQ_I64(mmc->wr_log_val[8], 0x01u);

	/* 3b: Partial board — missing BH1745 & MMC3530X; STK3311 auto-enables fallback ALS! */
	bh->present  = false;
	mmc->present = false;
	pro7_sensors_hub_init(&hub, 50u, false);
	CHECK_EQ_I64(pro7_sensors_hub_probe(&hub, &ops, false), PRO7_SENS_OK);
	CHECK(hub.imu.kind == PRO7_IMU_ICM20608D);
	CHECK(!hub.als.present);
	CHECK(hub.prox.kind == PRO7_PROX_STK3311);
	CHECK(hub.prox.enable_fallback_als);
	CHECK_EQ_I64(stk->regs[STK3X1X_REG_STATE],
	    STK3X1X_STATE_EN_PS | STK3X1X_STATE_EN_ALS | STK3X1X_STATE_EN_WAIT);
	CHECK(hub.mag.kind == PRO7_MAG_NONE);
	CHECK((hub.caps_mask & MEIZU_SENS_CAP_MAG) == 0u);
	CHECK((hub.caps_mask & MEIZU_SENS_CAP_ALS) != 0u);

	/* 3c: Wrong WHO_AM_I values rejected cleanly */
	memset(&board, 0, sizeof(board));
	icm = sim_board_add_chip(&board, PRO7_I2C2_BUS_ID, PRO7_ADDR_ICM20608D);
	icm->regs[ICM20608D_REG_WHO_AM_I] = 0x71u; /* MPU9250, not ICM20608D */
	stk = sim_board_add_chip(&board, PRO7_I2C1_BUS_ID, PRO7_ADDR_STK3311);
	stk->regs[STK3X1X_REG_PDT_ID] = 0x00u; /* invalid */
	pro7_sensors_hub_init(&hub, 50u, false);
	CHECK_EQ_I64(pro7_sensors_hub_probe(&hub, &ops, false), PRO7_SENS_ERR_NODEV);
	CHECK_EQ_I64(hub.caps_mask, 0);

	/* 3d: Second-source DTS fallback chips: LSM6DS3 + APDS9922 + AK09911C */
	memset(&board, 0, sizeof(board));
	{
		sim_i2c_chip_t *lsm  = sim_board_add_chip(&board, PRO7_I2C2_BUS_ID, PRO7_ADDR_LSM6DS3);
		sim_i2c_chip_t *apds = sim_board_add_chip(&board, PRO7_I2C1_BUS_ID, PRO7_ADDR_APDS9922);
		sim_i2c_chip_t *akm  = sim_board_add_chip(&board, PRO7_I2C1_BUS_ID, PRO7_ADDR_AK09911);
		lsm->regs[LSM6DS3_REG_WHO_AM_I]   = LSM6DS3_WHO_AM_I_VAL;
		apds->regs[APDS9922_REG_PART_ID]  = 0xB3u;
		akm->regs[AK09911_REG_WIA1]       = AK09911_WIA1_VAL;
		akm->regs[AK09911_REG_WIA2]       = AK09911_WIA2_VAL;

		pro7_sensors_hub_init(&hub, 50u, false);
		CHECK_EQ_I64(pro7_sensors_hub_probe(&hub, &ops, false), PRO7_SENS_OK);
		CHECK_EQ_I64(hub.imu.kind, PRO7_IMU_LSM6DS3);
		CHECK_EQ_I64(hub.prox.kind, PRO7_PROX_APDS9922);
		CHECK_EQ_I64(hub.mag.kind, PRO7_MAG_AK09911);
	}
}

/* =========================================================================
 * TEST 4: Raw-to-SI Conversion & Stock PRO 7 DTS Axis-Remapping Math
 * ========================================================================= */

static void
test_imu_si_and_axis_remap(void)
{
	pro7_axis_map_t stock_map = pro7_axis_map_icm20608d_stock();
	pro7_imu_state_t st;
	pro7_imu_sample_t samp;
	uint8_t raw14[14];
	uint32_t d;

	/* Verify determinant == +1 (proper right-handed rotation) for stock map & all 8 MTK directions */
	CHECK_EQ_I64(pro7_axis_map_determinant(&stock_map), 1);
	for (d = 0u; d < 8u; d++) {
		pro7_axis_map_t m = pro7_axis_map_mtk_direction((uint8_t)d);
		CHECK_EQ_I64(pro7_axis_map_determinant(&m), 1);
	}

	/* Stock DTS ICM-20608-D map: board_x = -raw_y, board_y = +raw_x, board_z = +raw_z */
	memset(&st, 0, sizeof(st));
	st.kind         = PRO7_IMU_ICM20608D;
	st.accel_fs_sel = 0u; /* +-2g, 16384 LSB/g */
	st.gyro_fs_sel  = 3u; /* +-2000 dps, 16.4 LSB/dps */
	st.axis_map     = stock_map;

	/* Feed raw accel (+16384, +8192, -16384) -> sensor (+1g, +0.5g, -1g)
	 * After DTS remap: board_x = -0.5g, board_y = +1g, board_z = -1g
	 * Raw gyro (+1640, -820, +328) -> sensor (+100 dps, -50 dps, +20 dps)
	 * After DTS remap: board_gx = +50 dps, board_gy = +100 dps, board_gz = +20 dps
	 * Raw temp = 3268 -> 25 + 10 = 35.0 degC (35000 mdegC)
	 */
	{
		int16_t vals[7] = { 16384, 8192, -16384, 3268, 1640, -820, 328 };
		uint32_t i;
		for (i = 0u; i < 7u; i++) {
			uint16_t u = (uint16_t)vals[i];
			raw14[2u * i]     = (uint8_t)(u >> 8);
			raw14[2u * i + 1] = (uint8_t)(u & 0xFFu);
		}
	}
	pro7_icm20608d_decode_burst(&st, raw14, &samp);

	CHECK_EQ_I64(samp.accel_um_s2[0], -4903325);
	CHECK_EQ_I64(samp.accel_um_s2[1],  9806650);
	CHECK_EQ_I64(samp.accel_um_s2[2], -9806650);
	CHECK_EQ_I64(samp.accel_mm_s2[0], -4903);
	CHECK_EQ_I64(samp.accel_mm_s2[1],  9807);
	CHECK_EQ_I64(samp.accel_mm_s2[2], -9807);

	/* 50 dps = 0.872665 rad/s (873 mrad/s), 100 dps = 1.745329 rad/s (1745 mrad/s), 20 dps = 349 mrad/s */
	CHECK_NEAR_I32(samp.gyro_urad_s[0],  872665, 2);
	CHECK_NEAR_I32(samp.gyro_urad_s[1], 1745329, 2);
	CHECK_NEAR_I32(samp.gyro_urad_s[2],  349066, 2);
	CHECK_EQ_I64(samp.gyro_mrad_s[0],  873);
	CHECK_EQ_I64(samp.gyro_mrad_s[1], 1745);
	CHECK_EQ_I64(samp.gyro_mrad_s[2],  349);
	CHECK_EQ_I64(samp.temp_mdegc, 35000);

	/* LSM6DS3 little-endian decode & direction=7 (-Y, -X, -Z) */
	st.kind     = PRO7_IMU_LSM6DS3;
	st.axis_map = pro7_axis_map_mtk_direction(7u);
	{
		uint8_t raw12[12];
		/* Gyro: (0, 0, 1000) -> 70 dps -> 1222 mrad/s -> negated to -1222 */
		/* Accel: (0, 0, -16393) -> -1g -> negated to +1g (+9806 mm/s^2) */
		int16_t vals[6] = { 0, 0, 1000, 0, 0, -16393 };
		uint32_t i;
		for (i = 0u; i < 6u; i++) {
			uint16_t u = (uint16_t)vals[i];
			raw12[2u * i]     = (uint8_t)(u & 0xFFu);
			raw12[2u * i + 1] = (uint8_t)(u >> 8);
		}
		pro7_lsm6ds3_decode_burst(&st, raw12, &samp);
		CHECK_NEAR_I32(samp.accel_mm_s2[2], 9806, 2);
		CHECK_NEAR_I32(samp.gyro_mrad_s[2], -1222, 2);
	}
}

/* =========================================================================
 * TEST 5: BH1745NUC Lux Formula + Auto-Range & STK3311-SR Proximity Hysteresis
 * ========================================================================= */

static void
test_bh1745_and_stk3311_hysteresis(void)
{
	sim_sensor_board_t board;
	sim_i2c_chip_t *bh = NULL, *stk = NULL;
	pro7_sensor_bus_ops_t ops;
	pro7_bh1745_state_t als;
	pro7_prox_state_t prox;
	int32_t lux_m = 0, near = -1;
	uint16_t raw_ps = 0u;

	sim_populate_pro7_silicon(&board, NULL, &bh, &stk, NULL);
	ops.ctx             = &board;
	ops.read_reg        = sim_bus_read_reg;
	ops.write_reg       = sim_bus_write_reg;
	ops.mdelay          = sim_bus_mdelay;
	ops.allow_hw_writes = true;

	CHECK_EQ_I64(pro7_bh1745_probe_and_init(&ops, &als), PRO7_SENS_OK);

	/* Before VALID bit set -> EAGAIN */
	CHECK_EQ_I64(pro7_bh1745_read_lux(&ops, &als, &lux_m), PRO7_SENS_ERR_AGAIN);

	/* Visible light branch: C*1000 >= G*198; R=100, G=200, C=100 -> v = 200*559 + 100*115 = 123300
	 * gain=16, mt=160 -> lux_milli = (123300 * 2560) / (16 * 160) = 123300 (123.3 lux)
	 */
	bh->regs[BH1745_REG_MODE_CTRL2] = (uint8_t)(BH1745_MC2_VALID | BH1745_MC2_RGBC_EN | BH1745_GAIN_16X);
	bh->regs[BH1745_REG_MODE_CTRL1] = 0x00u; /* 160 ms */
	bh->regs[BH1745_REG_RED_LSB + 0] = 100u; bh->regs[BH1745_REG_RED_LSB + 1] = 0u; /* R=100 */
	bh->regs[BH1745_REG_RED_LSB + 2] = 200u; bh->regs[BH1745_REG_RED_LSB + 3] = 0u; /* G=200 */
	bh->regs[BH1745_REG_RED_LSB + 4] = 50u;  bh->regs[BH1745_REG_RED_LSB + 5] = 0u; /* B=50 */
	bh->regs[BH1745_REG_RED_LSB + 6] = 100u; bh->regs[BH1745_REG_RED_LSB + 7] = 0u; /* C=100 */
	CHECK_EQ_I64(pro7_bh1745_read_lux(&ops, &als, &lux_m), PRO7_SENS_OK);
	CHECK_EQ_I64(lux_m, 123300);
	CHECK_EQ_I64(als.gain_code, BH1745_GAIN_16X);

	/* IR-dominated branch: C*1000 < G*198; R=100, G=200, C=10 -> v = 200*641 + 100*176 = 145800 */
	bh->regs[BH1745_REG_RED_LSB + 6] = 10u;
	CHECK_EQ_I64(pro7_bh1745_read_lux(&ops, &als, &lux_m), PRO7_SENS_OK);
	CHECK_EQ_I64(lux_m, 145800);

	/* Auto-range downshift: gain=16 & lux > 21000 -> switches to 2x while preserving RGBC_EN
	 * R=20000 (0x4E20), G=45000 (0xAFC8), C=30000 (0x7530) -> v=27,455,000 -> lux=27,455 > 21,000
	 */
	bh->regs[BH1745_REG_RED_LSB + 0] = 0x20u; bh->regs[BH1745_REG_RED_LSB + 1] = 0x4Eu; /* R=20000 */
	bh->regs[BH1745_REG_RED_LSB + 2] = 0xC8u; bh->regs[BH1745_REG_RED_LSB + 3] = 0xAFu; /* G=45000 */
	bh->regs[BH1745_REG_RED_LSB + 6] = 0x30u; bh->regs[BH1745_REG_RED_LSB + 7] = 0x75u; /* C=30000 */
	CHECK_EQ_I64(pro7_bh1745_read_lux(&ops, &als, &lux_m), PRO7_SENS_OK);
	CHECK(lux_m / 1000 > 21000);
	CHECK_EQ_I64(als.gain_code, BH1745_GAIN_2X);
	CHECK((bh->regs[BH1745_REG_MODE_CTRL2] & BH1745_MC2_RGBC_EN) != 0u);
	CHECK_EQ_I64(bh->regs[BH1745_REG_MODE_CTRL2] & 0x03u, BH1745_GAIN_2X);

	/* Auto-range upshift: gain=2 & lux <= 15999 -> switches back to 16x */
	bh->regs[BH1745_REG_MODE_CTRL2]  = (uint8_t)(BH1745_MC2_VALID | BH1745_MC2_RGBC_EN | BH1745_GAIN_2X);
	bh->regs[BH1745_REG_RED_LSB + 0] = 50u;   bh->regs[BH1745_REG_RED_LSB + 1] = 0u;
	bh->regs[BH1745_REG_RED_LSB + 2] = 100u;  bh->regs[BH1745_REG_RED_LSB + 3] = 0u;
	CHECK_EQ_I64(pro7_bh1745_read_lux(&ops, &als, &lux_m), PRO7_SENS_OK);
	CHECK_EQ_I64(als.gain_code, BH1745_GAIN_16X);

	/* STK3311-SR Proximity Hysteresis (DTS thd_h=0x250=592, thd_l=0x240=576) */
	CHECK_EQ_I64(pro7_prox_probe_and_init(&ops, &prox, false), PRO7_SENS_OK);
	/* Start far (ps=300 <= 576) */
	stk->regs[STK3X1X_REG_DATA1_PS] = 0x01u; stk->regs[STK3X1X_REG_DATA1_PS + 1] = 0x2Cu;
	CHECK_EQ_I64(pro7_prox_read(&ops, &prox, &near, &raw_ps, NULL), PRO7_SENS_OK);
	CHECK_EQ_I64(raw_ps, 300);
	CHECK_EQ_I64(near, 0);

	/* Enter deadband (ps=584, between 576 and 592) -> MUST hold FAR (0) */
	stk->regs[STK3X1X_REG_DATA1_PS] = 0x02u; stk->regs[STK3X1X_REG_DATA1_PS + 1] = 0x48u;
	CHECK_EQ_I64(pro7_prox_read(&ops, &prox, &near, &raw_ps, NULL), PRO7_SENS_OK);
	CHECK_EQ_I64(raw_ps, 584);
	CHECK_EQ_I64(near, 0);

	/* Cross high threshold (ps=600 >= 592) -> NEAR (1) */
	stk->regs[STK3X1X_REG_DATA1_PS] = 0x02u; stk->regs[STK3X1X_REG_DATA1_PS + 1] = 0x58u;
	CHECK_EQ_I64(pro7_prox_read(&ops, &prox, &near, &raw_ps, NULL), PRO7_SENS_OK);
	CHECK_EQ_I64(near, 1);

	/* Drop back into deadband (ps=580) -> MUST hold NEAR (1) */
	stk->regs[STK3X1X_REG_DATA1_PS] = 0x02u; stk->regs[STK3X1X_REG_DATA1_PS + 1] = 0x44u;
	CHECK_EQ_I64(pro7_prox_read(&ops, &prox, &near, &raw_ps, NULL), PRO7_SENS_OK);
	CHECK_EQ_I64(near, 1);

	/* Drop below low threshold (ps=570 <= 576) -> FAR (0) */
	stk->regs[STK3X1X_REG_DATA1_PS] = 0x02u; stk->regs[STK3X1X_REG_DATA1_PS + 1] = 0x3Au;
	CHECK_EQ_I64(pro7_prox_read(&ops, &prox, &near, &raw_ps, NULL), PRO7_SENS_OK);
	CHECK_EQ_I64(near, 0);
}

/* =========================================================================
 * TEST 6: MMC3530X Magnetometer Trim & 45-Degree Bridge Transform
 * ========================================================================= */

static void
test_mmc3530x_magnetometer(void)
{
	sim_sensor_board_t board;
	sim_i2c_chip_t *mmc = NULL;
	pro7_sensor_bus_ops_t ops;
	pro7_mag_state_t mag;
	pro7_mag_sample_t samp;

	sim_populate_pro7_silicon(&board, NULL, NULL, NULL, &mmc);
	ops.ctx             = &board;
	ops.read_reg        = sim_bus_read_reg;
	ops.write_reg       = sim_bus_write_reg;
	ops.mdelay          = sim_bus_mdelay;
	ops.allow_hw_writes = true;

	CHECK_EQ_I64(pro7_mag_probe_and_init(&ops, &mag), PRO7_SENS_OK);
	CHECK_EQ_I64(mag.gain[0], 1000);
	CHECK_EQ_I64(mag.gain[1], 1000);
	CHECK_EQ_I64(mag.gain[2], 1000);

	/* Set raw bridge words (LE):
	 *   w0 = 32768 + 1024 = 33792 -> bridge_x = +1024 -> +50.0 uT (+50000 nT)
	 *   w1 = 33792, w2 = 32768    -> bridge_y = +1024 -> board_y negated = -50.0 uT (-50000 nT)
	 *                             -> bridge_z = -(33792 + 32768 - 65536) = -1024 -> -50.0 uT (-50000 nT)
	 */
	mmc->regs[MMC3530X_REG_DATA + 0] = (uint8_t)(33792u & 0xFFu);
	mmc->regs[MMC3530X_REG_DATA + 1] = (uint8_t)(33792u >> 8);
	mmc->regs[MMC3530X_REG_DATA + 2] = (uint8_t)(33792u & 0xFFu);
	mmc->regs[MMC3530X_REG_DATA + 3] = (uint8_t)(33792u >> 8);
	mmc->regs[MMC3530X_REG_DATA + 4] = (uint8_t)(32768u & 0xFFu);
	mmc->regs[MMC3530X_REG_DATA + 5] = (uint8_t)(32768u >> 8);

	CHECK_EQ_I64(pro7_mag_read_sample(&ops, &mag, &samp), PRO7_SENS_OK);
	CHECK_EQ_I64(samp.mag_nut[0],  50000);
	CHECK_EQ_I64(samp.mag_nut[1], -50000);
	CHECK_EQ_I64(samp.mag_nut[2], -50000);
	CHECK_EQ_I64(samp.mag_ut[0],  50);
	CHECK_EQ_I64(samp.mag_ut[1], -50);
	CHECK_EQ_I64(samp.mag_ut[2], -50);

	/* Non-zero trim verification (ensure Z gain stays ~1000-based, NOT crushed near 0) */
	{
		uint8_t trim[4] = { 0x00u, 0x00u, 0xA0u, 0x0Au }; /* ty=10 -> 1060, tz=10 -> 1135 */
		uint32_t g[3] = { 0u, 0u, 0u };
		pro7_mmc3530x_decode_trim(trim, g);
		CHECK_EQ_I64(g[0], 1000);
		CHECK_EQ_I64(g[1], 1060);
		CHECK_EQ_I64(g[2], 1135);
	}
}

/* =========================================================================
 * TEST 7: Hall Switch (GPIO 13 Active-Low Read-Only + 32 ms Debounce)
 * ========================================================================= */

static void
test_hall_gpio_debounce(void)
{
	pro7_hall_state_t hall;

	pro7_hall_init(&hall, PRO7_HALL_DEBOUNCE_MS);
	/* Bit 13 HIGH = cover open */
	CHECK(!pro7_hall_decode_din0(PRO7_HALL_GPIO_BIT));
	/* Bit 13 LOW = magnet near = cover closed */
	CHECK(pro7_hall_decode_din0(0u));

	/* Initial sample: OPEN at t=0 */
	CHECK(!pro7_hall_update(&hall, PRO7_HALL_GPIO_BIT, 0ULL));
	CHECK(!hall.closed);

	/* Glitch LOW for 20 ms (< 32 ms debounce) -> rejected */
	CHECK(!pro7_hall_update(&hall, 0u, 10ULL));
	CHECK(!pro7_hall_update(&hall, 0u, 30ULL));
	CHECK(!pro7_hall_update(&hall, PRO7_HALL_GPIO_BIT, 35ULL));
	CHECK(!hall.closed);
	CHECK_EQ_I64(hall.transitions, 0);

	/* Sustained LOW for >= 32 ms -> CLOSED */
	CHECK(!pro7_hall_update(&hall, 0u, 100ULL));
	CHECK(!pro7_hall_update(&hall, 0u, 125ULL));
	CHECK(pro7_hall_update(&hall, 0u, 132ULL));
	CHECK(hall.closed);
	CHECK_EQ_I64(hall.transitions, 1);

	/* Sustained HIGH for >= 32 ms -> OPEN */
	CHECK(!pro7_hall_update(&hall, PRO7_HALL_GPIO_BIT, 200ULL));
	CHECK(pro7_hall_update(&hall, PRO7_HALL_GPIO_BIT, 235ULL));
	CHECK(!hall.closed);
	CHECK_EQ_I64(hall.transitions, 2);
}

/* =========================================================================
 * TEST 8: Portrait / Landscape / Face-Up / Face-Down Orientation Classifier
 * ========================================================================= */

static void
test_orientation_classification(void)
{
	pro7_orient_filter_t f;
	const int32_t portrait[3]       = {     0,  9807,     0 };
	const int32_t portrait_inv[3]   = {     0, -9807,     0 };
	const int32_t landscape_l[3]    = {  9807,     0,     0 };
	const int32_t landscape_r[3]    = { -9807,     0,     0 };
	const int32_t face_up[3]        = {     0,     0,  9807 };
	const int32_t face_down[3]      = {     0,     0, -9807 };
	const int32_t diagonal_45[3]    = {  6934,  6934,     0 }; /* ambiguous 45 deg */

	pro7_orient_init(&f);

	/* Ambiguous diagonal must NOT classify */
	CHECK_EQ_I64(pro7_orient_classify_instant(diagonal_45, 6500, 1500), PRO7_ORIENT_UNKNOWN);

	/* Portrait stabilizes after 250 ms */
	CHECK(!pro7_orient_update(&f, portrait, 0ULL));
	CHECK(!pro7_orient_update(&f, portrait, 200ULL));
	CHECK(pro7_orient_update(&f, portrait, 250ULL));
	CHECK_EQ_I64(f.published, PRO7_ORIENT_PORTRAIT);

	/* Brief landscape glitch (150 ms) must NOT rotate */
	CHECK(!pro7_orient_update(&f, landscape_l, 300ULL));
	CHECK(!pro7_orient_update(&f, landscape_l, 450ULL));
	CHECK(!pro7_orient_update(&f, portrait, 480ULL));
	CHECK_EQ_I64(f.published, PRO7_ORIENT_PORTRAIT);

	/* Sustained Landscape-Left -> Portrait Upside-Down -> Landscape-Right -> Face-Up -> Face-Down */
	CHECK(!pro7_orient_update(&f, landscape_l, 1000ULL));
	CHECK(pro7_orient_update(&f, landscape_l, 1260ULL));
	CHECK_EQ_I64(f.published, PRO7_ORIENT_LANDSCAPE_LEFT);

	CHECK(!pro7_orient_update(&f, portrait_inv, 2000ULL));
	CHECK(pro7_orient_update(&f, portrait_inv, 2260ULL));
	CHECK_EQ_I64(f.published, PRO7_ORIENT_PORTRAIT_UPSIDE_DOWN);

	CHECK(!pro7_orient_update(&f, landscape_r, 3000ULL));
	CHECK(pro7_orient_update(&f, landscape_r, 3260ULL));
	CHECK_EQ_I64(f.published, PRO7_ORIENT_LANDSCAPE_RIGHT);

	CHECK(!pro7_orient_update(&f, face_up, 4000ULL));
	CHECK(pro7_orient_update(&f, face_up, 4260ULL));
	CHECK_EQ_I64(f.published, PRO7_ORIENT_FACE_UP);

	CHECK(!pro7_orient_update(&f, face_down, 5000ULL));
	CHECK(pro7_orient_update(&f, face_down, 5260ULL));
	CHECK_EQ_I64(f.published, PRO7_ORIENT_FACE_DOWN);
	CHECK_EQ_I64(f.changes, 6);
}

/* =========================================================================
 * TEST 9: Smart Flip-to-Rear-AMOLED State Machine (Debounce, Jitter, Pocket,
 *         Rear Camera Guard, Voice Call Ear Proximity, Hall Cover)
 * ========================================================================= */

static void
test_flip_to_rear_amoled_fsm(void)
{
	meizu_flip_detector_t d;
	meizu_flip_input_t in;
	meizu_flip_event_t ev;
	uint64_t t;

	meizu_flip_detector_init(&d);
	memset(&in, 0, sizeof(in));

	/* 9a: Phone starts face-up on desk (az=+9807, prox=far, bright 300 lux) */
	in.accel_mm_s2[2] = 9807;
	in.prox_near      = 0;
	in.lux_milli      = 300000;
	in.now_ms         = 1000ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	CHECK_EQ_I64(d.state, MEIZU_FLIP_STATE_FACE_UP);

	/* 9b: Pocket scenario! Walking in pocket: prox=near, dark (1 lux), vertical/tilted & jittering */
	for (t = 1100ULL; t <= 2500ULL; t += 50ULL) {
		in.accel_mm_s2[0] = ((t / 50ULL) % 2ULL == 0ULL) ? 1800 : -1800;
		in.accel_mm_s2[1] = 8900;
		in.accel_mm_s2[2] = -2000;
		in.gyro_mrad_s[0] = 2200;
		in.prox_near      = 1;
		in.lux_milli      = 1000;
		in.now_ms         = t;
		ev = meizu_flip_detector_step(&d, &in);
		CHECK_EQ_I64(ev, MEIZU_FLIP_NONE);
		CHECK(!d.rear_should_wake);
	}
	CHECK(d.pocket_reject_count > 0u);

	/* 9c: Brief face-down jitter (< 450 ms) in pocket/hand -> MUST NOT wake rear AMOLED! */
	in.accel_mm_s2[0] = 0; in.accel_mm_s2[1] = 0; in.accel_mm_s2[2] = -9500;
	in.gyro_mrad_s[0] = 0; in.gyro_mrad_s[1] = 2000; in.gyro_mrad_s[2] = 0;
	in.prox_near      = 1; in.lux_milli = 500;
	in.now_ms         = 3000ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.gyro_mrad_s[1] = 100;
	in.now_ms         = 3100ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.now_ms         = 3400ULL; /* only 300 ms settled (< 450 ms) */
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	/* Sudden bump/tilt cancels debounce */
	in.accel_mm_s2[2] = -3000; in.accel_mm_s2[1] = 9200;
	in.now_ms         = 3450ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	CHECK(!d.rear_should_wake);
	CHECK(d.jitter_reject_count > 0u);

	/* 9d: Real intentional flip face-down onto desk!
	 * Step 1: Gyro flip impulse |wy| = 2600 mrad/s at t=5000 ms
	 * Step 2: Settles face-down (az = -9807 < -7800, prox=near, stationary) from t=5200..5650 ms
	 */
	in.accel_mm_s2[0] = 0; in.accel_mm_s2[1] = 3000; in.accel_mm_s2[2] = -6000;
	in.gyro_mrad_s[0] = 0; in.gyro_mrad_s[1] = 2600; in.gyro_mrad_s[2] = 0;
	in.prox_near      = 0; in.lux_milli = 200000;
	in.now_ms         = 5000ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);

	in.accel_mm_s2[0] = 100; in.accel_mm_s2[1] = -150; in.accel_mm_s2[2] = -9800;
	in.gyro_mrad_s[0] = 40;  in.gyro_mrad_s[1] = 30;   in.gyro_mrad_s[2] = 20;
	in.prox_near      = 1;   in.lux_milli = 1000;

	in.now_ms = 5200ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.now_ms = 5600ULL; /* 400 ms < 450 ms */
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.now_ms = 5650ULL; /* 450 ms reached -> WAKE REAR AMOLED! */
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_FACE_DOWN);
	CHECK_EQ_I64(d.state, MEIZU_FLIP_STATE_FACE_DOWN);
	CHECK(d.rear_should_wake);
	CHECK(d.front_should_dim);
	CHECK_EQ_I64(d.face_down_count, 1);

	/* 9e: Rear selfie camera guard (Flyme DeviceControlService):
	 * Turning face-up while rear_camera_active=true MUST keep rear display awake!
	 */
	in.rear_camera_active = true;
	in.accel_mm_s2[2]     = 9807;
	in.prox_near          = 0;
	in.now_ms             = 6000ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.now_ms             = 6500ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	CHECK(d.rear_should_wake);

	/* 9f: Close rear camera, flip back face-up -> MEIZU_FLIP_FACE_UP after 250 ms */
	in.rear_camera_active = false;
	in.now_ms             = 7000ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.now_ms             = 7250ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_FACE_UP);
	CHECK_EQ_I64(d.state, MEIZU_FLIP_STATE_FACE_UP);
	CHECK(!d.rear_should_wake);
	CHECK(!d.front_should_dim);
	CHECK_EQ_I64(d.face_up_count, 1);

	/* 9g: Voice call ear proximity detection -> blanks front, never wakes rear */
	in.voice_call_active = true;
	in.accel_mm_s2[1]    = 8000; in.accel_mm_s2[2] = -5500;
	in.prox_near         = 1;
	in.now_ms            = 8000ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.now_ms            = 8120ULL; /* 120 ms ear-near debounce */
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_EAR_NEAR);
	CHECK(d.front_should_dim);
	CHECK(!d.rear_should_wake);
	CHECK_EQ_I64(d.ear_near_count, 1);

	/* Pull phone away from ear -> MEIZU_FLIP_EAR_FAR after 200 ms */
	in.prox_near = 0;
	in.now_ms    = 8500ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_NONE);
	in.now_ms    = 8700ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_EAR_FAR);
	CHECK(!d.front_should_dim);
	CHECK_EQ_I64(d.ear_far_count, 1);
	in.voice_call_active = false;

	/* 9h: Hall magnetic cover closed -> emits COVER_CLOSED & suppresses rear wake */
	in.hall_closed = true;
	in.now_ms      = 9000ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_COVER_CLOSED);
	CHECK(!d.rear_should_wake);
	in.hall_closed = false;
	in.now_ms      = 9200ULL;
	CHECK_EQ_I64(meizu_flip_detector_step(&d, &in), MEIZU_FLIP_COVER_OPEN);
}

/* =========================================================================
 * TEST 10: End-to-End Hub Poll Loop + Character Device Ring Buffer & ABI
 * ========================================================================= */

static void
test_hub_end_to_end_and_ring_abi(void)
{
	sim_sensor_board_t board;
	sim_i2c_chip_t *icm = NULL, *bh = NULL, *stk = NULL, *mmc = NULL;
	pro7_sensor_bus_ops_t ops;
	pro7_sensors_hub_t hub;
	meizu_sensor_event_t ev;
	meizu_sensors_flip_status_t fs;
	uint32_t i, popped = 0u;
	bool saw_flip_event = false;

	/* ABI struct sizes & ioctl uniqueness */
	CHECK_EQ_I64(sizeof(meizu_sensor_event_t), 40);
	CHECK(MEIZU_SENSOR_IOC_GET_CAPS       != MEIZU_SENSOR_IOC_GET_SNAPSHOT);
	CHECK(MEIZU_SENSOR_IOC_SET_CONFIG     != MEIZU_SENSOR_IOC_GET_FLIP_STATE);
	CHECK(MEIZU_SENSOR_IOC_FLUSH_RING     != MEIZU_SENSOR_IOC_SET_CALL_MODE);

	/* Ring buffer wraparound & overflow drop counter */
	{
		meizu_sensor_ring_t ring;
		meizu_sensor_ring_init(&ring);
		CHECK(!meizu_sensor_ring_readable(&ring));
		for (i = 0u; i < MEIZU_SENSOR_RING_CAP + 5u; i++) {
			meizu_sensor_ring_push(&ring, MEIZU_SENSOR_EVT_ACCEL,
			    (uint64_t)i * 1000ULL, (int32_t)i, 0, 0, 0);
		}
		CHECK(meizu_sensor_ring_readable(&ring));
		CHECK_EQ_I64(ring.count, MEIZU_SENSOR_RING_CAP);
		CHECK_EQ_I64(ring.dropped, 5);
		CHECK(meizu_sensor_ring_pop(&ring, &ev));
		CHECK_EQ_I64(ev.v[0], 5); /* oldest 5 dropped cleanly */
		meizu_sensor_ring_flush(&ring);
		CHECK(!meizu_sensor_ring_readable(&ring));
		CHECK(!meizu_sensor_ring_pop(&ring, &ev));
	}

	/* End-to-end hub simulation: probe all 5 sensors -> turnover -> wake rear AMOLED */
	sim_populate_pro7_silicon(&board, &icm, &bh, &stk, &mmc);
	ops.ctx             = &board;
	ops.read_reg        = sim_bus_read_reg;
	ops.write_reg       = sim_bus_write_reg;
	ops.mdelay          = sim_bus_mdelay;
	ops.allow_hw_writes = true;

	pro7_sensors_hub_init(&hub, 50u, true);
	CHECK_EQ_I64(pro7_sensors_hub_probe(&hub, &ops, true), PRO7_SENS_OK);

	/* Set BH1745 dark on desk + STK3311 near (ps=700 >= 592) */
	bh->regs[BH1745_REG_MODE_CTRL2] = (uint8_t)(BH1745_MC2_VALID | BH1745_MC2_RGBC_EN | BH1745_GAIN_16X);
	bh->regs[BH1745_REG_RED_LSB + 2] = 2u; bh->regs[BH1745_REG_RED_LSB + 6] = 2u;
	stk->regs[STK3X1X_REG_DATA1_PS]     = (uint8_t)(700u >> 8);
	stk->regs[STK3X1X_REG_DATA1_PS + 1] = (uint8_t)(700u & 0xFFu);

	/* Tick 0 (t=0 ms): gyro flip impulse (raw gx=2460 -> board_gy = +150 dps = 2618 mrad/s) */
	sim_icm_set_raw(icm, 0, 0, -16384, 0, 2460, 0, 0);
	CHECK_EQ_I64(pro7_sensors_hub_poll_step(&hub, &ops, PRO7_HALL_GPIO_BIT, true, 0ULL),
	    MEIZU_FLIP_NONE);

	/* Ticks 1..25 (t=20..500 ms @ 50 Hz): settled face-down (az = -1g = -9807 mm/s^2) */
	sim_icm_set_raw(icm, 0, 0, -16384, 0, 0, 0, 0);
	for (i = 1u; i <= 25u; i++) {
		meizu_flip_event_t fevt = pro7_sensors_hub_poll_step(&hub, &ops,
		    PRO7_HALL_GPIO_BIT, true, (uint64_t)i * 20ULL * 1000000ULL);
		if (fevt == MEIZU_FLIP_FACE_DOWN) {
			saw_flip_event = true;
		}
	}
	CHECK(saw_flip_event);
	CHECK_EQ_I64(hub.snap.rear_should_wake, 1);
	CHECK_EQ_I64(hub.snap.front_should_dim, 1);
	CHECK_EQ_I64(hub.snap.prox_near, 1);
	CHECK_EQ_I64(hub.snap.orientation, PRO7_ORIENT_FACE_DOWN);

	pro7_sensors_hub_fill_flip_status(&hub, &fs);
	CHECK_EQ_I64(fs.face_down_count, 1);
	CHECK_EQ_I64(fs.rear_should_wake, 1);

	/* Drain ring buffer and verify FLIP event was recorded */
	{
		bool found_ring_flip = false;
		while (meizu_sensor_ring_pop(&hub.ring, &ev)) {
			popped++;
			if (ev.type == MEIZU_SENSOR_EVT_FLIP && ev.v[0] == (int32_t)MEIZU_FLIP_FACE_DOWN) {
				found_ring_flip = true;
			}
		}
		CHECK(popped > 0u);
		CHECK(found_ring_flip);
	}
}

int
main(void)
{
	RUN_TEST(test_safety_gate_zero_writes);
	RUN_TEST(test_mt65xx_i2c_pio_and_bus_map);
	RUN_TEST(test_probe_and_missing_chip_skip);
	RUN_TEST(test_imu_si_and_axis_remap);
	RUN_TEST(test_bh1745_and_stk3311_hysteresis);
	RUN_TEST(test_mmc3530x_magnetometer);
	RUN_TEST(test_hall_gpio_debounce);
	RUN_TEST(test_orientation_classification);
	RUN_TEST(test_flip_to_rear_amoled_fsm);
	RUN_TEST(test_hub_end_to_end_and_ring_abi);

	printf("\nSummary: %u/%u tests passed, %u assertions passed, %u failed\n",
	    g_tests_passed, g_tests_run, g_asserts_pass, g_asserts_fail);
	return (g_asserts_fail == 0u) ? EXIT_SUCCESS : EXIT_FAILURE;
}

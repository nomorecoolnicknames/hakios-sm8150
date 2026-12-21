/*
 * test_mz07_i2c_touch_pwrap.c
 *
 * Host C11 ASan+UBSan verification suite for MZ07:
 *   - mt65xx_i2c polled-PIO master (TX/RX/WRRD/chunked/ACKERR/HS_NACKERR/timeout)
 *   - PWRAP WACS2 (PRO 7S MT6757CD+MT6355 & MX6 MT6797+MT6351) + READ-ONLY gate
 *     + regulator write protection + lock/unlock discipline
 *   - PRO 7S ST FTS main 10-finger 8B event FIFO (1080x1920)
 *   - PRO 7S FocalTech rear subdisplay (240x536) + 0xD3 double-tap wake
 *   - MX6 FT8716 + Synaptics DSX F12 multi-touch (1080x1920)
 *   - mBack physical Home button (HAKIOS_BUTTON_HOME = 4, 0 TEE!) + Vol/Power
 *     debounce + cap-tap vs click discrimination + DRV2604/DRV2605 opt-in haptics
 *   - BQ27532 fuel gauge + BQ25892 charger + MT6355/MT6351 AUXADC/OCV fallback
 *
 * Build & run with GCC and Clang:
 *   gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined \
 *       test_mz07_i2c_touch_pwrap.c -o test_mz07_gcc && ./test_mz07_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined \
 *       test_mz07_i2c_touch_pwrap.c -o test_mz07_clang && ./test_mz07_clang
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_meizu_i2c_pwrap_logic.h"

static uint32_t g_tests_run = 0;
static uint32_t g_tests_passed = 0;
static uint32_t g_assertions = 0;

#define CHECK(cond) do { \
	g_assertions++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

#define RUN_TEST(fn) do { \
	g_tests_run++; \
	fn(); \
	g_tests_passed++; \
	printf("  [PASS] %s\n", #fn); \
} while (0)

/* =========================================================================
 * Mock mt65xx_i2c MMIO Controller
 * ========================================================================= */

typedef struct {
	uint16_t regs[0x100];
	uint8_t  tx_fifo[64];
	size_t   tx_count;
	uint8_t  rx_fifo[64];
	size_t   rx_len;
	size_t   rx_pos;
	/* Log of all completed transfers */
	uint8_t  last_slave_rw;
	uint16_t last_ctrl;
	uint16_t last_tlen;
	uint16_t last_tlen_aux;
	uint16_t last_transac;
	uint32_t start_count;
	uint32_t reset_count;
	uint32_t fifo_clr_count;
	uint32_t udelay_calls;
	/* Fault injection */
	uint16_t inject_intr_stat; /* default MZ07_I2C_TRANSAC_COMP */
	bool     inject_timeout;
	/* Optional register-backed slave memory for DRV260x / BQ27532 / touch tests */
	bool     slave_mem_enable;
	uint8_t  slave_mem[256];
	uint8_t  slave_wr_log_reg[64];
	uint8_t  slave_wr_log_val[64];
	size_t   slave_wr_log_cnt;
} mock_i2c_t;

static uint16_t
mock_i2c_rd16(void *ctx, uint32_t off)
{
	mock_i2c_t *m = (mock_i2c_t *)ctx;
	if (off == 0x00u) {
		/* DATA_PORT read pops RX FIFO */
		if (m->rx_pos < m->rx_len) {
			return (uint16_t)m->rx_fifo[m->rx_pos++];
		}
		return 0xFFu;
	}
	if (off == 0x0Cu && m->inject_timeout) {
		return 0u;
	}
	return m->regs[off & 0xFFu];
}

static void
mock_i2c_wr16(void *ctx, uint32_t off, uint16_t val)
{
	mock_i2c_t *m = (mock_i2c_t *)ctx;

	if (off == 0x00u) {
		if (m->tx_count < sizeof(m->tx_fifo)) {
			m->tx_fifo[m->tx_count++] = (uint8_t)(val & 0xFFu);
		}
		return;
	}
	if (off == 0x38u && (val & MZ07_I2C_FIFO_ADDR_CLR) != 0u) {
		m->fifo_clr_count++;
		m->tx_count = 0u;
		m->rx_pos   = 0u;
		return;
	}
	if (off == 0x50u && (val & MZ07_I2C_SOFT_RST) != 0u) {
		m->reset_count++;
		m->regs[0x0Cu] = 0u;
		return;
	}
	if (off == 0x0Cu) {
		/* W1C interrupt status */
		m->regs[0x0Cu] &= (uint16_t)~val;
		return;
	}
	m->regs[off & 0xFFu] = val;

	if (off == 0x24u && (val & MZ07_I2C_TRANSAC_START) != 0u) {
		m->start_count++;
		m->last_slave_rw = (uint8_t)(m->regs[0x04u] & 0xFFu);
		m->last_ctrl     = m->regs[0x10u];
		m->last_tlen     = m->regs[0x14u];
		m->last_tlen_aux = m->regs[0x6Cu];
		m->last_transac  = m->regs[0x18u];
		m->rx_pos        = 0u;

		if (m->slave_mem_enable && !m->inject_timeout &&
		    m->inject_intr_stat == MZ07_I2C_TRANSAC_COMP) {
			if ((m->last_ctrl & MZ07_I2C_CTRL_DIR_CHANGE) != 0u && m->tx_count >= 1u) {
				uint8_t reg = m->tx_fifo[0];
				size_t rlen = m->last_tlen_aux;
				if (rlen > sizeof(m->rx_fifo)) rlen = sizeof(m->rx_fifo);
				for (size_t i = 0; i < rlen; i++) {
					m->rx_fifo[i] = m->slave_mem[(uint8_t)(reg + i)];
				}
				m->rx_len = rlen;
			} else if ((m->last_slave_rw & 1u) == 0u && m->tx_count == 2u) {
				uint8_t reg = m->tx_fifo[0];
				uint8_t dat = m->tx_fifo[1];
				m->slave_mem[reg] = dat;
				if (m->slave_wr_log_cnt < 64u) {
					m->slave_wr_log_reg[m->slave_wr_log_cnt] = reg;
					m->slave_wr_log_val[m->slave_wr_log_cnt] = dat;
					m->slave_wr_log_cnt++;
				}
			}
		}

		if (!m->inject_timeout) {
			m->regs[0x0Cu] = m->inject_intr_stat ? m->inject_intr_stat : MZ07_I2C_TRANSAC_COMP;
		}
	}
}

static void
mock_i2c_udelay(void *ctx, uint32_t us)
{
	mock_i2c_t *m = (mock_i2c_t *)ctx;
	(void)us;
	m->udelay_calls++;
}

static void
mock_i2c_setup(mock_i2c_t *m, mz07_i2c_bus_t *bus, const mz07_i2c_regs_t *regs)
{
	memset(m, 0, sizeof(*m));
	m->inject_intr_stat = MZ07_I2C_TRANSAC_COMP;
	memset(bus, 0, sizeof(*bus));
	bus->regs        = regs;
	bus->ctx         = m;
	bus->rd16        = mock_i2c_rd16;
	bus->wr16        = mock_i2c_wr16;
	bus->udelay      = mock_i2c_udelay;
	bus->speed_hz    = 400000u;
	bus->ext_conf_fs = MZ07_I2C_MT6757_EXT_CONF;
	bus->poll_limit  = 64u;
}

/* =========================================================================
 * Mock PWRAP WACS2 MMIO Controller
 * ========================================================================= */

typedef struct {
	const mz07_pwrap_regs_t *regs;
	uint32_t init_done2;
	uint32_t fsm_state;
	uint16_t pmic_mem[0x4000]; /* indexed by reg >> 1 */
	uint16_t pending_rdata;
	uint32_t cmd_writes;
	uint32_t cmd_read_ops;
	uint32_t cmd_write_ops;
	uint32_t vldclr_writes;
	int32_t  lock_depth;
	uint32_t lock_calls;
	uint32_t unlock_calls;
	bool     stick_busy;
	bool     stick_no_vld;
} mock_pwrap_t;

static void
mock_pwrap_lock(void *ctx)
{
	mock_pwrap_t *mp = (mock_pwrap_t *)ctx;
	CHECK(mp->lock_depth == 0);
	mp->lock_depth++;
	mp->lock_calls++;
}

static void
mock_pwrap_unlock(void *ctx)
{
	mock_pwrap_t *mp = (mock_pwrap_t *)ctx;
	CHECK(mp->lock_depth == 1);
	mp->lock_depth--;
	mp->unlock_calls++;
}

static uint32_t
mock_pwrap_rd32(void *ctx, uint32_t off)
{
	mock_pwrap_t *mp = (mock_pwrap_t *)ctx;
	CHECK(mp->lock_depth == 1);
	if (off == mp->regs->init_done2) {
		return mp->init_done2;
	}
	if (off == mp->regs->wacs2_rdata) {
		uint32_t st = mp->stick_busy ? MZ07_PWRAP_FSM_REQ : mp->fsm_state;
		return (st << 16) | (uint32_t)mp->pending_rdata;
	}
	return 0u;
}

static void
mock_pwrap_wr32(void *ctx, uint32_t off, uint32_t val)
{
	mock_pwrap_t *mp = (mock_pwrap_t *)ctx;
	CHECK(mp->lock_depth == 1);
	if (off == mp->regs->wacs2_cmd) {
		uint32_t idx = (val >> 16) & 0x7FFFu;
		mp->cmd_writes++;
		if ((val & MZ07_PWRAP_CMD_WRITE) != 0u) {
			mp->cmd_write_ops++;
			if (idx < 0x4000u) {
				mp->pmic_mem[idx] = (uint16_t)(val & 0xFFFFu);
			}
			mp->fsm_state = MZ07_PWRAP_FSM_IDLE;
		} else {
			mp->cmd_read_ops++;
			mp->pending_rdata = (idx < 0x4000u) ? mp->pmic_mem[idx] : 0xBEEFu;
			mp->fsm_state = mp->stick_no_vld ? MZ07_PWRAP_FSM_WFDLE : MZ07_PWRAP_FSM_WFVLDCLR;
		}
		return;
	}
	if (off == mp->regs->wacs2_vldclr) {
		mp->vldclr_writes++;
		if ((val & 1u) != 0u) {
			mp->fsm_state = MZ07_PWRAP_FSM_IDLE;
		}
	}
}

static void
mock_pwrap_setup(mock_pwrap_t *mp, mz07_pwrap_t *pw,
    const mz07_pwrap_regs_t *regs, const mz07_pmic_regs_t *pmic)
{
	memset(mp, 0, sizeof(*mp));
	mp->regs       = regs;
	mp->init_done2 = 1u;
	mp->fsm_state  = MZ07_PWRAP_FSM_IDLE;

	memset(pw, 0, sizeof(*pw));
	pw->regs       = regs;
	pw->pmic       = pmic;
	pw->ctx        = mp;
	pw->rd32       = mock_pwrap_rd32;
	pw->wr32       = mock_pwrap_wr32;
	pw->lock       = mock_pwrap_lock;
	pw->unlock     = mock_pwrap_unlock;
	pw->poll_limit = 64u;
	pw->allow_write = false; /* CRITICAL DEFAULT: READ-ONLY */
}

/* =========================================================================
 * Event Capture Helper (Touch & Buttons)
 * ========================================================================= */

typedef struct {
	uint32_t type;
	uint32_t finger;
	uint32_t x;
	uint32_t y;
} cap_ev_t;

typedef struct {
	cap_ev_t evs[128];
	size_t   count;
} ev_log_t;

static void
capture_post(void *ctx, uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	ev_log_t *log = (ev_log_t *)ctx;
	CHECK(log->count < 128u);
	log->evs[log->count].type   = type;
	log->evs[log->count].finger = finger;
	log->evs[log->count].x      = x;
	log->evs[log->count].y      = y;
	log->count++;
}

/* =========================================================================
 * TEST GROUP 1: mt65xx_i2c Polled-PIO Master
 * ========================================================================= */

static void
test_i2c_reg_tables_v1_vs_v2(void)
{
	CHECK(MZ07_I2C_REGS_V1_MT6757.slave_addr == 0x04u);
	CHECK(MZ07_I2C_REGS_V1_MT6757.fifo_stat == 0x30u);
	CHECK(MZ07_I2C_REGS_V1_MT6757.transfer_len_aux == 0x6Cu);
	CHECK(MZ07_I2C_REGS_V1_MT6757.clock_div == 0x70u);

	CHECK(MZ07_I2C_REGS_V1_MT6797.fifo_stat == 0x30u);
	CHECK(MZ07_I2C_REGS_V1_MT6797.clock_div == 0xFFFFu);

	CHECK(MZ07_I2C_REGS_V2_NEWER.fifo_stat == 0xF4u);
	CHECK(MZ07_I2C_REGS_V2_NEWER.debugstat == 0xE0u);
}

static void
test_i2c_pio_write_read_wrrd(void)
{
	mock_i2c_t m;
	mz07_i2c_bus_t bus;
	uint8_t tx[4] = { 0xB6u, 0x00u, 0x07u, 0xA5u };
	uint8_t rx[8];

	mock_i2c_setup(&m, &bus, &MZ07_I2C_REGS_V1_MT6757);

	/* 7-bit write */
	CHECK(mz07_i2c_write(&bus, 0x49u, tx, 4u) == MZ07_OK);
	CHECK(m.start_count == 1u);
	CHECK(m.fifo_clr_count == 1u);
	CHECK(m.last_slave_rw == (0x49u << 1));
	CHECK(m.last_tlen == 4u);
	CHECK(m.last_transac == 1u);
	CHECK((m.last_ctrl & MZ07_I2C_CTRL_RS) == 0u);
	CHECK((m.last_ctrl & MZ07_I2C_CTRL_ACKERR_DET_EN) != 0u);
	CHECK(memcmp(m.tx_fifo, tx, 4u) == 0);
	CHECK(m.regs[0x0Cu] == 0u); /* W1C cleared */

	/* 7-bit read */
	m.rx_fifo[0] = 0x39u;
	m.rx_fifo[1] = 0x80u;
	m.rx_len     = 2u;
	memset(rx, 0, sizeof(rx));
	CHECK(mz07_i2c_read(&bus, 0x49u, rx, 2u) == MZ07_OK);
	CHECK(m.last_slave_rw == ((0x49u << 1) | 1u));
	CHECK(rx[0] == 0x39u && rx[1] == 0x80u);

	/* Combined WRRD (Repeated START + DIR_CHANGE) */
	m.rx_fifo[0] = 0x00u;
	m.rx_fifo[1] = 0x39u;
	m.rx_fifo[2] = 0x80u;
	m.rx_len     = 3u;
	memset(rx, 0, sizeof(rx));
	CHECK(mz07_i2c_wrrd(&bus, 0x49u, tx, 3u, rx, 3u) == MZ07_OK);
	CHECK(m.last_slave_rw == (0x49u << 1));
	CHECK((m.last_ctrl & (MZ07_I2C_CTRL_RS | MZ07_I2C_CTRL_DIR_CHANGE)) ==
	      (MZ07_I2C_CTRL_RS | MZ07_I2C_CTRL_DIR_CHANGE));
	CHECK(m.last_tlen == 3u);
	CHECK(m.last_tlen_aux == 3u);
	CHECK(m.last_transac == 2u);
	CHECK(rx[1] == 0x39u && rx[2] == 0x80u);
}

static void
test_i2c_errors_and_chunking(void)
{
	mock_i2c_t m;
	mz07_i2c_bus_t bus;
	uint8_t cmd = 0x02u;
	uint8_t buf[20];

	mock_i2c_setup(&m, &bus, &MZ07_I2C_REGS_V1_MT6797);

	/* Invalid inputs */
	CHECK(mz07_i2c_write(&bus, 0x80u, &cmd, 1u) == MZ07_ERR_INVAL);
	CHECK(mz07_i2c_write(&bus, 0x38u, &cmd, 0u) == MZ07_ERR_INVAL);
	CHECK(mz07_i2c_write(&bus, 0x38u, buf, 9u) == MZ07_ERR_INVAL);
	CHECK(mz07_i2c_wrrd(&bus, 0x38u, &cmd, 1u, buf, 9u) == MZ07_ERR_INVAL);

	/* ACKERR -> ENXIO + soft reset */
	m.inject_intr_stat = MZ07_I2C_ACKERR;
	CHECK(mz07_i2c_write(&bus, 0x38u, &cmd, 1u) == MZ07_ERR_NXIO);
	CHECK(m.reset_count == 1u);

	/* HS_NACKERR -> ENXIO + soft reset */
	m.inject_intr_stat = MZ07_I2C_HS_NACKERR | MZ07_I2C_TRANSAC_COMP;
	CHECK(mz07_i2c_read(&bus, 0x38u, buf, 2u) == MZ07_ERR_NXIO);
	CHECK(m.reset_count == 2u);

	/* Timeout -> ETIMEDOUT + soft reset */
	m.inject_intr_stat = MZ07_I2C_TRANSAC_COMP;
	m.inject_timeout   = true;
	CHECK(mz07_i2c_wrrd(&bus, 0x38u, &cmd, 1u, buf, 2u) == MZ07_ERR_TIMEDOUT);
	CHECK(m.reset_count == 3u);
	CHECK(m.udelay_calls == 64u);

	/* Chunked 20-byte auto-increment read across 3 PIO transactions (8+8+4) */
	m.inject_timeout   = false;
	m.slave_mem_enable = true;
	for (uint32_t i = 0; i < 20u; i++) {
		m.slave_mem[0x10u + i] = (uint8_t)(0xA0u + i);
	}
	m.start_count = 0u;
	CHECK(mz07_i2c_read_reg_seq(&bus, 0x38u, 0x10u, buf, 20u, true) == MZ07_OK);
	CHECK(m.start_count == 3u);
	for (uint32_t i = 0; i < 20u; i++) {
		CHECK(buf[i] == (uint8_t)(0xA0u + i));
	}
}

/* =========================================================================
 * TEST GROUP 2: PWRAP WACS2 & PMIC SAFETY GATES
 * ========================================================================= */

static void
test_pwrap_read_pro7s_and_mx6(void)
{
	mock_pwrap_t mp;
	mz07_pwrap_t pw;
	uint16_t val = 0u;

	/* Verify V1 vs MT6768 V2 offsets */
	CHECK(MZ07_PWRAP_REGS_MT6757.wacs2_en == 0x098u);
	CHECK(MZ07_PWRAP_REGS_MT6757.init_done2 == 0x09Cu);
	CHECK(MZ07_PWRAP_REGS_MT6757.wacs2_cmd == 0x0A0u);
	CHECK(MZ07_PWRAP_REGS_MT6757.wacs2_rdata == 0x0A4u);
	CHECK(MZ07_PWRAP_REGS_MT6757.wacs2_vldclr == 0x0A8u);
	CHECK(MZ07_PWRAP_REGS_MT6797.wacs2_cmd == 0x0A0u);
	CHECK(MZ07_PWRAP_REGS_MT6768_REF.wacs2_cmd == 0xC20u);

	/* PRO 7S: MT6757CD + MT6355 */
	mock_pwrap_setup(&mp, &pw, &MZ07_PWRAP_REGS_MT6757, &MZ07_PMIC_MT6355);
	mp.pmic_mem[MZ07_PMIC_MT6355.hwcid >> 1]     = 0x5510u;
	mp.pmic_mem[MZ07_PMIC_MT6355.topstatus >> 1] = 0x0002u; /* PWRKEY=1(up), HOMEKEY=0(down!) */
	mp.pmic_mem[MZ07_PMIC_MT6355.chr_con0 >> 1]  = (1u << 5);
	mp.pmic_mem[MZ07_PMIC_MT6355.auxadc_adc0 >> 1] = 0x8000u | 25486u; /* ~4200 mV */

	CHECK(mz07_pwrap_is_ready(&pw));
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6355.hwcid, &val) == MZ07_OK);
	CHECK(val == 0x5510u);
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6355.topstatus, &val) == MZ07_OK);
	CHECK(!mz07_pmic_pwrkey_pressed(&MZ07_PMIC_MT6355, val));
	CHECK(mz07_pmic_homekey_pressed(&MZ07_PMIC_MT6355, val));
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6355.chr_con0, &val) == MZ07_OK);
	CHECK(mz07_pmic_chrdet_present(&MZ07_PMIC_MT6355, val));
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6355.auxadc_adc0, &val) == MZ07_OK);
	{
		uint32_t uv = mz07_pmic_batadc_to_uv(&MZ07_PMIC_MT6355, val);
		CHECK(uv >= 4195000u && uv <= 4205000u);
	}
	CHECK(mp.vldclr_writes == 4u);
	CHECK(mp.lock_depth == 0);
	CHECK(mp.lock_calls == mp.unlock_calls);

	/* MX6: MT6797 + MT6351 */
	mock_pwrap_setup(&mp, &pw, &MZ07_PWRAP_REGS_MT6797, &MZ07_PMIC_MT6351);
	mp.pmic_mem[MZ07_PMIC_MT6351.hwcid >> 1]     = 0x5110u;
	mp.pmic_mem[MZ07_PMIC_MT6351.topstatus >> 1] = 0x0004u; /* PWRKEY=0(down!), HOMEKEY=1(up) */
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6351.hwcid, &val) == MZ07_OK);
	CHECK(val == 0x5110u);
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6351.topstatus, &val) == MZ07_OK);
	CHECK(mz07_pmic_pwrkey_pressed(&MZ07_PMIC_MT6351, val));
	CHECK(!mz07_pmic_homekey_pressed(&MZ07_PMIC_MT6351, val));
	CHECK(mp.lock_depth == 0);
}

static void
test_pwrap_readonly_safety_and_faults(void)
{
	mock_pwrap_t mp;
	mz07_pwrap_t pw;
	uint16_t val = 0u;

	mock_pwrap_setup(&mp, &pw, &MZ07_PWRAP_REGS_MT6757, &MZ07_PMIC_MT6355);

	/* SAFETY GATE 1: default allow_write=false denies EVERY write (0 MMIO writes!) */
	CHECK(pw.allow_write == false);
	CHECK(mz07_pwrap_write(&pw, MZ07_PMIC_MT6355.auxadc_rqst0, 0x0001u) == MZ07_ERR_PERM);
	CHECK(mz07_pwrap_write(&pw, 0x0400u, 0x1234u) == MZ07_ERR_PERM);
	CHECK(mp.cmd_writes == 0u);
	CHECK(pw.write_denied_count == 2u);

	/* SAFETY GATE 2: even with allow_write=true, regulator/arbitrary writes stay DENIED! */
	pw.allow_write = true;
	CHECK(mz07_pwrap_write(&pw, 0x0400u, 0x00FFu) == MZ07_ERR_PERM); /* buck/LDO reg blocked */
	CHECK(mz07_pwrap_write(&pw, MZ07_PMIC_MT6355.topstatus, 0x0000u) == MZ07_ERR_PERM);
	CHECK(mp.cmd_writes == 0u);
	CHECK(pw.write_denied_count == 4u);

	/* Only allowlisted AUXADC_RQST0 succeeds when allow_write=true */
	CHECK(mz07_pwrap_write(&pw, MZ07_PMIC_MT6355.auxadc_rqst0, 0x0001u) == MZ07_OK);
	CHECK(mp.cmd_write_ops == 1u);
	CHECK(mp.pmic_mem[MZ07_PMIC_MT6355.auxadc_rqst0 >> 1] == 0x0001u);
	CHECK(mp.lock_depth == 0);

	/* Odd PMIC register address rejected */
	CHECK(mz07_pwrap_read(&pw, 0x0217u, &val) == MZ07_ERR_INVAL);
	CHECK(mz07_pwrap_write(&pw, 0x32A1u, 1u) == MZ07_ERR_INVAL);

	/* INIT_DONE2 == 0 fails cleanly with lock balanced */
	mp.init_done2 = 0u;
	CHECK(!mz07_pwrap_is_ready(&pw));
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6355.hwcid, &val) == MZ07_ERR_NODEV);
	CHECK(mp.lock_depth == 0);

	/* FSM stuck busy / no VLDCLR fails cleanly with lock balanced */
	mp.init_done2 = 1u;
	mp.stick_busy = true;
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6355.hwcid, &val) == MZ07_ERR_BUSY);
	CHECK(mp.lock_depth == 0);

	mp.stick_busy   = false;
	mp.stick_no_vld = true;
	CHECK(mz07_pwrap_read(&pw, MZ07_PMIC_MT6355.hwcid, &val) == MZ07_ERR_TIMEDOUT);
	CHECK(mp.lock_depth == 0);
	CHECK(mp.lock_calls == mp.unlock_calls);
}

/* =========================================================================
 * TEST GROUP 3: ST FTS Main Touch (PRO 7S, 1080x1920, 10 Fingers)
 * ========================================================================= */

static void
make_st_fts_evt(uint8_t out[8], uint8_t ev_id, uint8_t finger, uint8_t count,
    uint16_t x, uint16_t y, uint8_t z, uint8_t left)
{
	out[0] = ev_id;
	out[1] = (uint8_t)(((count & 0x0Fu) << 4) | (finger & 0x0Fu));
	out[2] = (uint8_t)((x >> 4) & 0xFFu);
	out[3] = (uint8_t)((y >> 4) & 0xFFu);
	out[4] = (uint8_t)(((x & 0x0Fu) << 4) | (y & 0x0Fu));
	out[5] = (uint8_t)(z & 0x3Fu);
	out[6] = 0u;
	out[7] = (uint8_t)(left & 0x1Fu);
}

static void
test_st_fts_10finger_fifo_and_clamp(void)
{
	mz07_touch_tracker_t tr;
	ev_log_t log;
	uint8_t fifo[8 * 12];

	mz07_touch_tracker_init(&tr, MZ07_PRO7S_MAIN_MAX_X, MZ07_PRO7S_MAIN_MAX_Y);
	memset(&log, 0, sizeof(log));
	memset(fifo, 0, sizeof(fifo));

	/* 10 fingers ENTER in one FIFO batch + 1 status event + 1 out-of-range finger */
	for (uint8_t f = 0; f < 10u; f++) {
		uint16_t x = (uint16_t)(f * 120u);     /* f=9 -> 1080 (clamps to 1079 -> 65535) */
		uint16_t y = (uint16_t)(f * 220u);     /* f=9 -> 1980 (clamps to 1919 -> 65535) */
		make_st_fts_evt(fifo + f * 8u, MZ07_ST_FTS_EVT_ENTER, f, (uint8_t)(f + 1u),
		    x, y, 20u, (uint8_t)(11u - f));
	}
	make_st_fts_evt(fifo + 10u * 8u, MZ07_ST_FTS_EVT_STATUS, 0u, 0u, 0u, 0u, 0u, 1u);
	make_st_fts_evt(fifo + 11u * 8u, MZ07_ST_FTS_EVT_ENTER, 12u, 11u, 100u, 100u, 10u, 0u);

	CHECK(mz07_st_fts_left_events(fifo) == 11u);
	CHECK(mz07_st_fts_parse_fifo(&tr, fifo, sizeof(fifo), capture_post, &log) == 10u);
	CHECK(tr.active_mask == 0x03FFu); /* all 10 fingers down */
	CHECK(log.count == 10u);
	CHECK(log.evs[0].type == MZ07_TOUCH_DOWN && log.evs[0].finger == 0u &&
	      log.evs[0].x == 0u && log.evs[0].y == 0u);
	CHECK(log.evs[9].type == MZ07_TOUCH_DOWN && log.evs[9].finger == 9u &&
	      log.evs[9].x == 65535u && log.evs[9].y == 65535u);

	/* MOTION on finger 3 */
	log.count = 0u;
	make_st_fts_evt(fifo, MZ07_ST_FTS_EVT_MOTION, 3u, 10u, 540u, 960u, 25u, 0u);
	CHECK(mz07_st_fts_parse_event(&tr, fifo, capture_post, &log));
	CHECK(log.count == 1u);
	CHECK(log.evs[0].type == MZ07_TOUCH_MOVE && log.evs[0].finger == 3u);
	CHECK(log.evs[0].x > 32700u && log.evs[0].x < 32900u);
	CHECK(log.evs[0].y > 32700u && log.evs[0].y < 32900u);

	/* LEAVE finger 3 (count=9 still down) */
	log.count = 0u;
	make_st_fts_evt(fifo, MZ07_ST_FTS_EVT_LEAVE, 3u, 9u, 0u, 0u, 0u, 0u);
	CHECK(mz07_st_fts_parse_event(&tr, fifo, capture_post, &log));
	CHECK(log.count == 1u);
	CHECK(log.evs[0].type == MZ07_TOUCH_UP && log.evs[0].finger == 3u);
	CHECK((tr.active_mask & (1u << 3)) == 0u);
	CHECK(tr.active_mask == (0x03FFu & ~(1u << 3)));

	/* Final LEAVE with count=0 cleans up all remaining 9 fingers cleanly */
	log.count = 0u;
	make_st_fts_evt(fifo, MZ07_ST_FTS_EVT_LEAVE, 0u, 0u, 0u, 0u, 0u, 0u);
	CHECK(mz07_st_fts_parse_event(&tr, fifo, capture_post, &log));
	CHECK(tr.active_mask == 0u);
	CHECK(log.count == 9u);
	for (size_t i = 0; i < log.count; i++) {
		CHECK(log.evs[i].type == MZ07_TOUCH_UP);
	}
}

/* =========================================================================
 * TEST GROUP 4: FocalTech Rear Touch (240x536) + Double-Tap Wake & MX6 Touch
 * ========================================================================= */

static void
pack_ft_point(uint8_t p[6], uint8_t ev, uint8_t fid, uint16_t x, uint16_t y)
{
	p[0] = (uint8_t)(((ev & 0x03u) << 6) | ((x >> 8) & 0x0Fu));
	p[1] = (uint8_t)(x & 0xFFu);
	p[2] = (uint8_t)(((fid & 0x0Fu) << 4) | ((y >> 8) & 0x0Fu));
	p[3] = (uint8_t)(y & 0xFFu);
	p[4] = 0x20u;
	p[5] = 0x10u;
}

static void
test_focaltech_rear_240x536_and_doubletap(void)
{
	mz07_touch_tracker_t tr;
	ev_log_t log;
	uint8_t frame[1 + 6 * 10];
	uint8_t gest_hdr[8];

	mz07_touch_tracker_init(&tr, MZ07_PRO7S_REAR_MAX_X, MZ07_PRO7S_REAR_MAX_Y);
	memset(&log, 0, sizeof(log));
	memset(frame, 0, sizeof(frame));

	/* Frame 1: 2 fingers down on 240x536 rear AMOLED (finger 1 out-of-bounds clamps) */
	frame[0] = 2u;
	pack_ft_point(frame + 1, MZ07_FT_EVENT_DOWN, 0u, 120u, 268u);
	pack_ft_point(frame + 7, MZ07_FT_EVENT_DOWN, 1u, 300u, 600u);
	CHECK(mz07_focaltech_parse_td_frame(&tr, frame, sizeof(frame), capture_post, &log) == 2u);
	CHECK(tr.active_mask == 0x03u);
	CHECK(log.count == 2u);
	CHECK(log.evs[0].type == MZ07_TOUCH_DOWN && log.evs[0].finger == 0u);
	CHECK(log.evs[0].x > 32700u && log.evs[0].x < 33100u);
	CHECK(log.evs[1].x == 65535u && log.evs[1].y == 65535u);

	/* Frame 2: only finger 0 still present -> finger 1 gets implicit UP! */
	log.count = 0u;
	frame[0] = 1u;
	pack_ft_point(frame + 1, MZ07_FT_EVENT_CONTACT, 0u, 125u, 270u);
	CHECK(mz07_focaltech_parse_td_frame(&tr, frame, sizeof(frame), capture_post, &log) == 2u);
	CHECK(tr.active_mask == 0x01u);
	CHECK(log.count == 2u);
	CHECK(log.evs[0].type == MZ07_TOUCH_MOVE && log.evs[0].finger == 0u);
	CHECK(log.evs[1].type == MZ07_TOUCH_UP && log.evs[1].finger == 1u);

	/* Off-screen 0xD3 gesture decode: double-tap wake + swipes */
	memset(gest_hdr, 0, sizeof(gest_hdr));
	gest_hdr[0] = MZ07_FT_GEST_DOUBLECLICK;
	CHECK(mz07_focaltech_parse_gesture(gest_hdr) == MZ07_REAR_EVT_DOUBLE_TAP);
	gest_hdr[0] = MZ07_FT_GEST_LEFT;
	CHECK(mz07_focaltech_parse_gesture(gest_hdr) == MZ07_REAR_EVT_SWIPE_LEFT);
	gest_hdr[0] = MZ07_FT_GEST_RIGHT;
	CHECK(mz07_focaltech_parse_gesture(gest_hdr) == MZ07_REAR_EVT_SWIPE_RIGHT);
	gest_hdr[0] = MZ07_FT_GEST_UP;
	CHECK(mz07_focaltech_parse_gesture(gest_hdr) == MZ07_REAR_EVT_SWIPE_UP);
	gest_hdr[0] = MZ07_FT_GEST_DOWN;
	CHECK(mz07_focaltech_parse_gesture(gest_hdr) == MZ07_REAR_EVT_SWIPE_DOWN);
	gest_hdr[0] = 0x99u;
	CHECK(mz07_focaltech_parse_gesture(gest_hdr) == 0u);
}

static void
test_mx6_ft8716_and_synaptics_f12(void)
{
	mz07_touch_tracker_t tr;
	ev_log_t log;
	uint8_t f12[8 * 4];

	/* MX6 FT8716 (1080x1920) */
	mz07_touch_tracker_init(&tr, MZ07_MX6_MAIN_MAX_X, MZ07_MX6_MAIN_MAX_Y);
	memset(&log, 0, sizeof(log));
	{
		uint8_t frame[1 + 6 * 2];
		frame[0] = 2u;
		pack_ft_point(frame + 1, MZ07_FT_EVENT_DOWN, 2u, 0u, 1919u);
		pack_ft_point(frame + 7, MZ07_FT_EVENT_DOWN, 5u, 1079u, 0u);
		CHECK(mz07_focaltech_parse_td_frame(&tr, frame, sizeof(frame), capture_post, &log) == 2u);
		CHECK(log.count == 2u);
		CHECK(log.evs[0].finger == 2u && log.evs[0].x == 0u && log.evs[0].y == 65535u);
		CHECK(log.evs[1].finger == 5u && log.evs[1].x == 65535u && log.evs[1].y == 0u);
	}

	/* MX6 Synaptics DSX F12 (1080x1920, 8-byte finger objects) */
	mz07_touch_tracker_init(&tr, MZ07_MX6_MAIN_MAX_X, MZ07_MX6_MAIN_MAX_Y);
	memset(&log, 0, sizeof(log));
	memset(f12, 0, sizeof(f12));
	/* Finger 0 down at (540, 960), Finger 2 down at (1079, 1919) */
	f12[0] = 0x01u; f12[1] = 540u & 0xFFu; f12[2] = 540u >> 8;
	f12[3] = 960u & 0xFFu; f12[4] = 960u >> 8;
	f12[16] = 0x01u; f12[17] = 1079u & 0xFFu; f12[18] = 1079u >> 8;
	f12[19] = 1919u & 0xFFu; f12[20] = 1919u >> 8;

	CHECK(mz07_synaptics_f12_parse(&tr, f12, sizeof(f12), 4u, capture_post, &log) == 2u);
	CHECK(tr.active_mask == ((1u << 0) | (1u << 2)));
	CHECK(log.count == 2u);
	CHECK(log.evs[0].type == MZ07_TOUCH_DOWN && log.evs[0].finger == 0u);
	CHECK(log.evs[1].type == MZ07_TOUCH_DOWN && log.evs[1].finger == 2u &&
	      log.evs[1].x == 65535u && log.evs[1].y == 65535u);

	/* Release finger 2 */
	log.count = 0u;
	f12[16] = 0x00u;
	CHECK(mz07_synaptics_f12_parse(&tr, f12, sizeof(f12), 4u, capture_post, &log) == 2u);
	CHECK(tr.active_mask == (1u << 0));
	CHECK(log.evs[1].type == MZ07_TOUCH_UP && log.evs[1].finger == 2u);
}

/* =========================================================================
 * TEST GROUP 5: mBack Physical Home (0 TEE!) + Keys + DRV2604 Haptics
 * ========================================================================= */

static void
haptic_counter_cb(void *ctx)
{
	uint32_t *cnt = (uint32_t *)ctx;
	(*cnt)++;
}

static void
test_mback_home_debounce_and_cap_tap(void)
{
	mz07_keys_state_t ks;
	ev_log_t log;
	uint32_t haptic_clicks = 0u;
	const uint16_t idle_kpd = 0xFFFFu;
	const uint16_t idle_top = (uint16_t)((1u << 1) | (1u << 2)); /* PWRKEY=1, HOMEKEY=1 */
	const uint16_t home_top = (uint16_t)(1u << 1);               /* HOMEKEY=0 (pressed!) */
	const uint16_t pwr_top  = (uint16_t)(1u << 2);               /* PWRKEY=0 (pressed!) */

	mz07_keys_init(&ks);
	memset(&log, 0, sizeof(log));

	/* Single-sample glitch on mBack HOMEKEY -> MUST NOT fire! */
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, home_top, false,
	    capture_post, &log, haptic_counter_cb, &haptic_clicks) == 0u);
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, idle_top, false,
	    capture_post, &log, haptic_counter_cb, &haptic_clicks) == 0u);
	CHECK(log.count == 0u && haptic_clicks == 0u);

	/* Two consecutive pressed samples on mBack HOMEKEY -> HAKIOS_BUTTON_HOME (4) DOWN + haptic! */
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, home_top, false,
	    capture_post, &log, haptic_counter_cb, &haptic_clicks) == 0u);
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, home_top, false,
	    capture_post, &log, haptic_counter_cb, &haptic_clicks) == (1u << MZ07_KEY_IDX_MBACK));
	CHECK(log.count == 1u);
	CHECK(log.evs[0].type == MZ07_BUTTON_DOWN && log.evs[0].finger == MZ07_BUTTON_HOME);
	CHECK(haptic_clicks == 1u);

	/* Release mBack (2 consecutive released samples) -> BUTTON_UP */
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, idle_top, false,
	    capture_post, &log, haptic_counter_cb, &haptic_clicks) == 0u);
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, idle_top, false,
	    capture_post, &log, haptic_counter_cb, &haptic_clicks) == (1u << MZ07_KEY_IDX_MBACK));
	CHECK(log.count == 2u);
	CHECK(log.evs[1].type == MZ07_BUTTON_UP && log.evs[1].finger == MZ07_BUTTON_HOME);

	/* Vol Down (bit 0) + Vol Up (bit 1) + Power (PWRKEY_DEB) */
	log.count = 0u;
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6351, (uint16_t)(idle_kpd & ~0x0003u), pwr_top, false,
	    capture_post, &log, NULL, NULL) == 0u);
	CHECK(mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6351, (uint16_t)(idle_kpd & ~0x0003u), pwr_top, false,
	    capture_post, &log, NULL, NULL) == 0x07u);
	CHECK(log.count == 3u);
	CHECK(log.evs[0].finger == MZ07_BUTTON_VOL_DOWN);
	CHECK(log.evs[1].finger == MZ07_BUTTON_VOL_UP);
	CHECK(log.evs[2].finger == MZ07_BUTTON_LOCK);

	/* Capacitive short-tap (< 220 ms) without click -> MZ07_MBACK_EVENT_CAP_TAP */
	CHECK(mz07_mback_cap_update(&ks, true, 1000u) == MZ07_MBACK_EVENT_NONE);
	CHECK(mz07_mback_cap_update(&ks, false, 1120u) == MZ07_MBACK_EVENT_CAP_TAP);

	/* Capacitive touch accompanied by physical dome click -> suppressed (no duplicate tap) */
	CHECK(mz07_mback_cap_update(&ks, true, 2000u) == MZ07_MBACK_EVENT_NONE);
	(void)mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, home_top, false, NULL, NULL, NULL, NULL);
	(void)mz07_keys_poll_step(&ks, &MZ07_PMIC_MT6355, idle_kpd, home_top, false, NULL, NULL, NULL, NULL);
	CHECK(mz07_mback_cap_update(&ks, false, 2080u) == MZ07_MBACK_EVENT_NONE);
}

static void
test_drv2604_and_drv2605_haptics(void)
{
	mock_i2c_t m;
	mz07_i2c_bus_t bus;
	uint8_t chip_id = 0u;

	mock_i2c_setup(&m, &bus, &MZ07_I2C_REGS_V1_MT6757);
	m.slave_mem_enable = true;
	m.slave_mem[MZ07_DRV260X_REG_STATUS] = MZ07_DRV260X_ID_DRV2604 | 0x01u;

	/* Probe returns DRV2604 (0x60) */
	CHECK(mz07_drv260x_probe(&bus, &chip_id) == MZ07_OK);
	CHECK(chip_id == MZ07_DRV260X_ID_DRV2604);

	/* Disabled by default (meizu_haptic=0) -> EPERM & ZERO writes */
	CHECK(mz07_drv260x_trigger_click(&bus, false, chip_id, 0x60u, 12000u) == MZ07_ERR_PERM);
	CHECK(m.slave_wr_log_cnt == 0u);

	/* Enabled (meizu_haptic=1) -> 9 Meizu LRA0825 tuning regs + RTP pulse + standby (13 writes) */
	CHECK(mz07_drv260x_trigger_click(&bus, true, chip_id, 0x60u, 12000u) == MZ07_OK);
	CHECK(m.slave_wr_log_cnt == 13u);
	CHECK(m.slave_mem[MZ07_DRV260X_REG_RATED_VOLT] == MZ07_DRV2604_MEIZU_RATED_VOLT);
	CHECK(m.slave_mem[MZ07_DRV260X_REG_FEEDBACK_CTRL] == MZ07_DRV2604_MEIZU_FEEDBACK);
	CHECK(m.slave_mem[MZ07_DRV260X_REG_RT_PB_IN] == 0x00u);
	CHECK(m.slave_mem[MZ07_DRV260X_REG_MODE] == MZ07_DRV260X_MODE_STANDBY);

	/* DRV2605 (MX6, 0x80) -> ROM waveform sequence + GO */
	m.slave_wr_log_cnt = 0u;
	m.slave_mem[MZ07_DRV260X_REG_STATUS] = MZ07_DRV260X_ID_DRV2605;
	CHECK(mz07_drv260x_probe(&bus, &chip_id) == MZ07_OK);
	CHECK(chip_id == MZ07_DRV260X_ID_DRV2605);
	CHECK(mz07_drv260x_trigger_click(&bus, true, chip_id, 0x60u, 0u) == MZ07_OK);
	CHECK(m.slave_wr_log_cnt == 5u);
	CHECK(m.slave_mem[MZ07_DRV260X_REG_LIB_SEL] == 0x06u);
	CHECK(m.slave_mem[MZ07_DRV260X_REG_WV_SEQ_1] == 0x01u);
	CHECK(m.slave_mem[MZ07_DRV260X_REG_GO] == 0x01u);
}

/* =========================================================================
 * TEST GROUP 6: BQ27532 Fuel Gauge + BQ25892 Charger + OCV Fallback
 * ========================================================================= */

static void
test_bq27532_and_bq25892_battery(void)
{
	mock_i2c_t m;
	mz07_i2c_bus_t bus;
	mz07_bq27532_raw_t raw;
	mz07_battery_state_t st;
	mz07_bq25892_info_t chg;
	uint16_t word = 0u;

	/* Verify little-endian SMBus word read over mt65xx_i2c */
	mock_i2c_setup(&m, &bus, &MZ07_I2C_REGS_V1_MT6757);
	m.slave_mem_enable = true;
	m.slave_mem[MZ07_BQ27532_REG_VOLTAGE]     = 0x2Cu; /* 4140 mV = 0x102C */
	m.slave_mem[MZ07_BQ27532_REG_VOLTAGE + 1] = 0x10u;
	CHECK(mz07_bq27532_read_u16(&bus, MZ07_BQ27532_REG_VOLTAGE, &word) == MZ07_OK);
	CHECK(word == 4140u);

	/* Charging sample */
	memset(&raw, 0, sizeof(raw));
	raw.raw_temp_dk  = 3015u; /* 301.5 K = 28.35 C -> 2835 */
	raw.raw_volt_mv  = 4140u;
	raw.raw_rem_mah  = 2400u;
	raw.raw_full_mah = 2950u;
	raw.raw_curr_ma  = 1250;  /* +1250 mA charging */
	raw.raw_cycles   = 87u;
	raw.raw_soc      = 81u;
	mz07_bq27532_decode(&raw, true, 3000000, &st);
	CHECK(st.size == sizeof(st));
	CHECK(st.voltage_uv == 4140000);
	CHECK(st.current_ua == 1250000);
	CHECK(st.temperature_hundredths == 2835);
	CHECK(st.percent_hundredths == 8100);
	CHECK(st.external == 1 && st.status == 1 && st.present == 1);
	CHECK(st.charge_uah == 2400000 && st.full_uah == 2950000 && st.cycles == 87);

	/* Discharging sample with negative signed current + 0% above 3.3V clamp -> 1% */
	raw.raw_volt_mv = 3450u;
	raw.raw_curr_ma = -420;
	raw.raw_soc     = 0u;
	mz07_bq27532_decode(&raw, false, 3000000, &st);
	CHECK(st.current_ua == -420000);
	CHECK(st.percent_hundredths == 100); /* 1% clamp matches bq27532_battery.c:387 */
	CHECK(st.external == 0 && st.status == 2);

	/* 0% below 3.3V stays 0% */
	raw.raw_volt_mv = 3200u;
	mz07_bq27532_decode(&raw, false, 3000000, &st);
	CHECK(st.percent_hundredths == 0);

	/* BQ25892 (MX6 charger @ 0x6B) decode: DCP, fast-charge, PG=1, VBAT=4104mV, VBUS=5100mV, ICHG=1500mA */
	mz07_bq25892_decode(
	    (uint8_t)((3u << 5) | (2u << 3) | (1u << 2)), /* REG0B: DCP + fastchg + PG */
	    90u,                                          /* REG0E: 2304 + 90*20 = 4104 mV */
	    (uint8_t)(0x80u | 25u),                       /* REG11: VBUS_GD + 2600 + 25*100 = 5100 mV */
	    30u,                                          /* REG12: 30*50 = 1500 mA */
	    &chg);
	CHECK(chg.pg_good && chg.vbus_good);
	CHECK(chg.vbus_stat == 3u && chg.chrg_stat == 2u);
	CHECK(chg.vbat_mv == 4104u);
	CHECK(chg.vbus_mv == 5100u);
	CHECK(chg.ichg_ma == 1500u);

	/* OCV monotonicity check */
	CHECK(mz07_ocv_mv_to_hundredths(3300u) == 0);
	CHECK(mz07_ocv_mv_to_hundredths(4400u) == 10000);
	{
		int32_t prev = -1;
		for (uint32_t mv = 3400u; mv <= 4350u; mv += 25u) {
			int32_t cur = mz07_ocv_mv_to_hundredths(mv);
			CHECK(cur >= prev);
			prev = cur;
		}
	}
}

int
main(void)
{
	printf("=== MZ07 Host C11 Verification Suite ===\n");
	RUN_TEST(test_i2c_reg_tables_v1_vs_v2);
	RUN_TEST(test_i2c_pio_write_read_wrrd);
	RUN_TEST(test_i2c_errors_and_chunking);
	RUN_TEST(test_pwrap_read_pro7s_and_mx6);
	RUN_TEST(test_pwrap_readonly_safety_and_faults);
	RUN_TEST(test_st_fts_10finger_fifo_and_clamp);
	RUN_TEST(test_focaltech_rear_240x536_and_doubletap);
	RUN_TEST(test_mx6_ft8716_and_synaptics_f12);
	RUN_TEST(test_mback_home_debounce_and_cap_tap);
	RUN_TEST(test_drv2604_and_drv2605_haptics);
	RUN_TEST(test_bq27532_and_bq25892_battery);
	printf("=== ALL %u/%u TESTS PASSED (%u assertions) ===\n",
	    g_tests_passed, g_tests_run, g_assertions);
	return 0;
}

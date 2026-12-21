/*
 * test_p7_09.c
 *
 * Host C11 ASan + UBSan unit test suite for Task P7-09:
 *   - pro7_bootmenu.h (100% read-only PWRAP WACS2, KPD, 1080x1920 AMOLED
 *     renderer, Command-Mode OVL0/MUTEX/DSI0 flush every frame, navigation,
 *     debounce, 3 s timeout -> ALWAYS Android invariant)
 *   - pro7_selftest.h (CPU/Timer, TOPRGU, GICv3, MSDC0 GPT UTF-16LE scan,
 *     PWRAP MT6355 HWCID RO, 5x I2C probes, DSI1 Rear AMOLED 240x536 bars
 *     when live active vs zero blind writes when DSI1 OFF)
 *   - meizu_pro7_mtkloader_v3.c (core state machine, ramoops, pmsg, rescue)
 *
 * Build & run (GCC and Clang, with setarch $(uname -m) -R on Linux 6.8+):
 *   gcc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -DMEIZU_HOST_TEST -DTARGET_MEIZU_PRO7 \
 *       test_p7_09.c meizu_pro7_mtkloader_v3.c -o test_p7_09_gcc
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "meizu_mtkloader.h"
#include "meizu_ovl_dsi.h"
#include "meizu_msdc_pio.h"
#include "pro7_bootmenu.h"
#include "pro7_selftest.h"

static uint32_t g_checks = 0U;
static uint32_t g_failures = 0U;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failures++; \
    } \
} while (0)

/* =========================================================================
 * Comprehensive Mock PRO 7 (MT6757CD) SoC Hardware Model
 * ========================================================================= */

#define MOCK_KEY_SCRIPT_MAX 64U

struct mock_key_step {
    uint64_t at_ms;
    uint16_t kp_mem1;        /* active-low: bit0=VOL-, bit1=VOL+ */
    uint16_t pmic_topstatus; /* active-low: bit1=POWER, bit2=mBack */
};

struct mock_i2c_dev {
    uint64_t bus_base;
    uint8_t  addr7;
    bool     present;
    uint8_t  rx_bytes[8];
    uint32_t rx_len;
    uint32_t probe_hits;
    uint8_t  last_tx[8];
    uint32_t last_tx_len;
};

struct mock_pro7_soc {
    /* Virtual clock */
    uint64_t now_ms;
    uint64_t cntpct;

    /* Key playback script */
    struct mock_key_step script[MOCK_KEY_SCRIPT_MAX];
    uint32_t             script_len;
    uint16_t             kp_mem1;
    uint16_t             pmic_topstatus;

    /* PWRAP state & strict read-only audit */
    bool     pwrap_init_done;
    bool     pwrap_force_busy;
    uint32_t pwrap_fsm;
    uint16_t pwrap_last_reg;
    uint16_t pmic_hwcid;
    uint16_t pmic_chr_con0;
    uint32_t pwrap_read_ops;
    uint32_t pwrap_write_cmd_violations; /* MUST STAY 0! */

    /* OVL0 / MUTEX / DSI0 */
    uint32_t ovl0_l0_con;
    uint32_t ovl0_src_con;
    uint32_t mutex0_runs;
    uint32_t dsi0_con;
    uint32_t dsi0_mode;
    uint32_t dsi0_start_prev;
    uint32_t dsi0_start_pulses;

    /* OVL1 / MUTEX1 / DSI1 (Rear AMOLED) */
    uint32_t ovl1_en;
    uint32_t ovl1_src_con;
    uint32_t ovl1_l0_addr;
    uint32_t ovl1_l0_pitch;
    uint32_t dsi1_con;
    uint32_t dsi1_mode;
    uint32_t mutex1_runs;
    uint32_t dsi1_start_prev;
    uint32_t dsi1_start_pulses;

    /* TOPRGU & GICv3 */
    uint32_t wdt_mode;
    uint32_t wdt_length;
    uint32_t wdt_status;
    uint32_t gicd_ctlr;
    uint32_t gicd_typer;
    uint32_t gicd_iidr;
    uint32_t gicr_iidr;
    uint64_t gicr_typer;
    uint32_t gicr_waker;

    /* MSDC0 PIO mock (LBA 0..33 = 34 sectors) */
    uint8_t  emmc_sectors[35][512];
    uint32_t msdc_cfg;
    uint32_t msdc_int;
    uint32_t msdc_arg;
    uint32_t msdc_word_pos;
    bool     msdc_active;
    bool     msdc_fail_tmo;

    /* I2C mock buses */
    struct mock_i2c_dev i2c_devs[8];
    uint32_t            i2c_dev_count;
    uint16_t            i2c_slave;
    uint16_t            i2c_tx_len;
    uint16_t            i2c_rx_len;
    uint8_t             i2c_tx_buf[8];
    uint32_t            i2c_tx_pos;
    uint8_t             i2c_rx_buf[8];
    uint32_t            i2c_rx_pos;
    uint16_t            i2c_intr_stat;
    uint64_t            i2c_active_bus;
};

static void mock_soc_apply_script(struct mock_pro7_soc *m)
{
    for (uint32_t i = 0U; i < m->script_len; i++) {
        if (m->now_ms >= m->script[i].at_ms) {
            m->kp_mem1 = m->script[i].kp_mem1;
            m->pmic_topstatus = m->script[i].pmic_topstatus;
        }
    }
}

static uint32_t mock_rd32(void *ctx, uint64_t addr)
{
    struct mock_pro7_soc *m = (struct mock_pro7_soc *)ctx;
    mock_soc_apply_script(m);

    /* KPD */
    if (addr == PRO7_KPD_BASE + PRO7_KPD_MEM1) {
        return (uint32_t)m->kp_mem1;
    }

    /* PWRAP WACS2 */
    if (addr == PRO7_PWRAP_BASE + PRO7_PWRAP_INIT_DONE2) {
        return m->pwrap_init_done ? 1U : 0U;
    }
    if (addr == PRO7_PWRAP_BASE + PRO7_PWRAP_WACS2_RDATA) {
        if (m->pwrap_force_busy) {
            return (2U << PRO7_PWRAP_FSM_SHIFT); /* stuck REQ */
        }
        uint16_t val = 0xFFFFU;
        if (m->pwrap_last_reg == PRO7_MT6355_HWCID) {
            val = m->pmic_hwcid;
        } else if (m->pwrap_last_reg == PRO7_MT6355_TOPSTATUS) {
            val = m->pmic_topstatus;
        } else if (m->pwrap_last_reg == PRO7_MT6355_CHR_CON0) {
            val = m->pmic_chr_con0;
        }
        return (m->pwrap_fsm << PRO7_PWRAP_FSM_SHIFT) | (uint32_t)val;
    }

    /* OVL0 / DSI0 */
    if (addr == MZ_DISP_OVL0_BASE + MZ_OVL_L0_CON) return m->ovl0_l0_con;
    if (addr == MZ_DISP_OVL0_BASE + MZ_OVL_SRC_CON) return m->ovl0_src_con;
    if (addr == MZ_DSI0_BASE + MZ_DSI_CON_CTRL) return m->dsi0_con;
    if (addr == MZ_DSI0_BASE + MZ_DSI_MODE_CTRL) return m->dsi0_mode;
    if (addr == MZ_DSI0_BASE + MZ_DSI_INTSTA) return MZ_DSI_INTSTA_FRAME_DONE;

    /* OVL1 / DSI1 */
    if (addr == PRO7_DISP_OVL1_BASE + PRO7_OVL_EN) return m->ovl1_en;
    if (addr == PRO7_DISP_OVL1_BASE + MZ_OVL_SRC_CON) return m->ovl1_src_con;
    if (addr == PRO7_DISP_OVL1_BASE + MZ_OVL_L0_ADDR) return m->ovl1_l0_addr;
    if (addr == PRO7_DISP_OVL1_BASE + MZ_OVL_L0_PITCH) return m->ovl1_l0_pitch;
    if (addr == PRO7_DISP_DSI1_BASE + MZ_DSI_CON_CTRL) return m->dsi1_con;
    if (addr == PRO7_DISP_DSI1_BASE + MZ_DSI_MODE_CTRL) return m->dsi1_mode;
    if (addr == PRO7_DISP_DSI1_BASE + MZ_DSI_INTSTA) return MZ_DSI_INTSTA_FRAME_DONE;

    /* TOPRGU */
    if (addr == MZ_TOPRGU_BASE + MZ_WDT_MODE) return m->wdt_mode;
    if (addr == MZ_TOPRGU_BASE + MZ_WDT_LENGTH) return m->wdt_length;
    if (addr == MZ_TOPRGU_BASE + MZ_WDT_STATUS) return m->wdt_status;

    /* GICv3 */
    if (addr == MZ_GICD_BASE + PRO7_GICD_CTLR) return m->gicd_ctlr;
    if (addr == MZ_GICD_BASE + PRO7_GICD_TYPER) return m->gicd_typer;
    if (addr == MZ_GICD_BASE + PRO7_GICD_IIDR) return m->gicd_iidr;
    if (addr == MZ_GICR_BASE + PRO7_GICR_IIDR) return m->gicr_iidr;
    if (addr == MZ_GICR_BASE + PRO7_GICR_TYPER_LO) return (uint32_t)(m->gicr_typer & 0xFFFFFFFFULL);
    if (addr == MZ_GICR_BASE + PRO7_GICR_TYPER_HI) return (uint32_t)(m->gicr_typer >> 32);
    if (addr == MZ_GICR_BASE + PRO7_GICR_WAKER) return m->gicr_waker;

    /* MSDC0 */
    if (addr >= MZ_MSDC0_BASE && addr < MZ_MSDC0_BASE + 0x100ULL) {
        uint32_t off = (uint32_t)(addr - MZ_MSDC0_BASE);
        if (off == MZ_MSDC_CFG) return m->msdc_cfg;
        if (off == MZ_SDC_STS) return 0U;
        if (off == MZ_MSDC_INT) return m->msdc_int;
        if (off == MZ_MSDC_FIFOCS) {
            if (m->msdc_active && m->msdc_word_pos < 128U) {
                uint32_t rem_bytes = (128U - m->msdc_word_pos) * 4U;
                return (rem_bytes > 64U) ? 64U : rem_bytes;
            }
            return 0U;
        }
        if (off == MZ_MSDC_RXDATA && m->msdc_active && m->msdc_word_pos < 128U && m->msdc_arg < 35U) {
            const uint8_t *p = &m->emmc_sectors[m->msdc_arg][m->msdc_word_pos * 4U];
            uint32_t w = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            m->msdc_word_pos++;
            if (m->msdc_word_pos == 128U) {
                m->msdc_int |= MZ_MSDC_INT_XFER_COMPL;
                m->msdc_active = false;
            }
            return w;
        }
    }

    return 0U;
}

static void mock_wr32(void *ctx, uint64_t addr, uint32_t val)
{
    struct mock_pro7_soc *m = (struct mock_pro7_soc *)ctx;

    /* PWRAP WACS2 */
    if (addr == PRO7_PWRAP_BASE + PRO7_PWRAP_WACS2_CMD) {
        if ((val & PRO7_PWRAP_CMD_WRITE_BIT) != 0U) {
            m->pwrap_write_cmd_violations++;
        } else {
            m->pwrap_read_ops++;
            m->pwrap_last_reg = (uint16_t)(((val >> 16) & 0x7FFFU) << 1);
            m->pwrap_fsm = PRO7_PWRAP_FSM_WFVLDCLR;
        }
        return;
    }
    if (addr == PRO7_PWRAP_BASE + PRO7_PWRAP_WACS2_VLDCLR) {
        if ((val & 1U) != 0U) {
            m->pwrap_fsm = PRO7_PWRAP_FSM_IDLE;
        }
        return;
    }

    /* OVL0 / MUTEX0 / DSI0 */
    if (addr == MZ_DISP_OVL0_BASE + MZ_OVL_L0_CON) { m->ovl0_l0_con = val; return; }
    if (addr == MZ_DISP_OVL0_BASE + MZ_OVL_SRC_CON) { m->ovl0_src_con = val; return; }
    if (addr == MZ_DISP_MUTEX_BASE + MZ_MUTEX0_RUN && (val & 1U)) { m->mutex0_runs++; return; }
    if (addr == MZ_DSI0_BASE + MZ_DSI_START) {
        if (m->dsi0_start_prev == 0U && (val & MZ_DSI_START_BIT) != 0U) {
            m->dsi0_start_pulses++;
        }
        m->dsi0_start_prev = val;
        return;
    }

    /* MUTEX1 / DSI1 */
    if (addr == MZ_DISP_MUTEX_BASE + PRO7_MUTEX1_RUN && (val & 1U)) { m->mutex1_runs++; return; }
    if (addr == PRO7_DISP_DSI1_BASE + MZ_DSI_START) {
        if (m->dsi1_start_prev == 0U && (val & MZ_DSI_START_BIT) != 0U) {
            m->dsi1_start_pulses++;
        }
        m->dsi1_start_prev = val;
        return;
    }

    /* MSDC0 */
    if (addr >= MZ_MSDC0_BASE && addr < MZ_MSDC0_BASE + 0x100ULL) {
        uint32_t off = (uint32_t)(addr - MZ_MSDC0_BASE);
        if (off == MZ_MSDC_CFG) { m->msdc_cfg = val; return; }
        if (off == MZ_MSDC_INT) { m->msdc_int &= ~val; return; }
        if (off == MZ_SDC_ARG) { m->msdc_arg = val; return; }
        if (off == MZ_SDC_CMD) {
            if (m->msdc_fail_tmo) {
                m->msdc_int |= MZ_MSDC_INT_CMDTMO;
            } else {
                m->msdc_int |= MZ_MSDC_INT_CMDRDY;
                m->msdc_word_pos = 0U;
                m->msdc_active = true;
            }
            return;
        }
    }
}

static bool is_i2c_addr(uint64_t addr, uint64_t *bus_base, uint32_t *off)
{
    uint64_t bases[4] = { PRO7_I2C0_BASE, PRO7_I2C2_BASE, PRO7_I2C3_BASE, PRO7_I2C4_BASE };
    for (uint32_t i = 0U; i < 4U; i++) {
        if (addr >= bases[i] && addr < bases[i] + 0x100ULL) {
            *bus_base = bases[i];
            *off = (uint32_t)(addr - bases[i]);
            return true;
        }
    }
    return false;
}

static uint16_t mock_rd16(void *ctx, uint64_t addr)
{
    struct mock_pro7_soc *m = (struct mock_pro7_soc *)ctx;
    uint64_t base = 0ULL;
    uint32_t off = 0U;
    if (!is_i2c_addr(addr, &base, &off)) {
        return (uint16_t)(mock_rd32(ctx, addr) & 0xFFFFU);
    }
    if (off == PRO7_I2C_INTR_STAT) {
        return (base == m->i2c_active_bus) ? m->i2c_intr_stat : 0U;
    }
    if (off == PRO7_I2C_DATA_PORT && m->i2c_rx_pos < m->i2c_rx_len) {
        return (uint16_t)m->i2c_rx_buf[m->i2c_rx_pos++];
    }
    return 0U;
}

static void mock_wr16(void *ctx, uint64_t addr, uint16_t val)
{
    struct mock_pro7_soc *m = (struct mock_pro7_soc *)ctx;
    uint64_t base = 0ULL;
    uint32_t off = 0U;
    if (!is_i2c_addr(addr, &base, &off)) {
        mock_wr32(ctx, addr, (uint32_t)val);
        return;
    }
    m->i2c_active_bus = base;
    if (off == PRO7_I2C_INTR_STAT) { m->i2c_intr_stat &= (uint16_t)~val; return; }
    if (off == PRO7_I2C_FIFO_ADDR_CLR) { m->i2c_tx_pos = 0U; m->i2c_rx_pos = 0U; return; }
    if (off == PRO7_I2C_SLAVE_ADDR) { m->i2c_slave = val; return; }
    if (off == PRO7_I2C_TRANSFER_LEN) { m->i2c_tx_len = val; return; }
    if (off == PRO7_I2C_TRANSFER_LEN_AUX) { m->i2c_rx_len = val; return; }
    if (off == PRO7_I2C_DATA_PORT && m->i2c_tx_pos < 8U) {
        m->i2c_tx_buf[m->i2c_tx_pos++] = (uint8_t)(val & 0xFFU);
        return;
    }
    if (off == PRO7_I2C_START && (val & 1U) != 0U) {
        uint8_t addr7 = (uint8_t)(m->i2c_slave >> 1);
        bool matched = false;
        for (uint32_t i = 0U; i < m->i2c_dev_count; i++) {
            struct mock_i2c_dev *d = &m->i2c_devs[i];
            if (d->bus_base == base && d->addr7 == addr7 && d->present) {
                d->probe_hits++;
                d->last_tx_len = m->i2c_tx_pos;
                memcpy(d->last_tx, m->i2c_tx_buf, m->i2c_tx_pos);
                memcpy(m->i2c_rx_buf, d->rx_bytes, d->rx_len);
                m->i2c_rx_pos = 0U;
                m->i2c_intr_stat = PRO7_I2C_INTR_COMP;
                matched = true;
                break;
            }
        }
        if (!matched) {
            m->i2c_intr_stat = PRO7_I2C_INTR_ACKERR;
        }
    }
}

static uint64_t mock_now_ms(void *ctx)
{
    struct mock_pro7_soc *m = (struct mock_pro7_soc *)ctx;
    return m->now_ms;
}

static void mock_delay_ms(void *ctx, uint32_t ms)
{
    struct mock_pro7_soc *m = (struct mock_pro7_soc *)ctx;
    m->now_ms += ms;
    m->cntpct += (uint64_t)ms * (MZ_TIMER_FREQ_HZ / 1000ULL);
}

static void mock_dsb(void *ctx) { (void)ctx; }

static void mock_read_sysregs(void *ctx, uint64_t *el, uint64_t *mpidr,
                              uint64_t *cntfrq, uint64_t *cntpct)
{
    struct mock_pro7_soc *m = (struct mock_pro7_soc *)ctx;
    if (el)     *el = (1ULL << 2); /* EL1 */
    if (mpidr)  *mpidr = 0x80000000ULL;
    if (cntfrq) *cntfrq = MZ_TIMER_FREQ_HZ;
    if (cntpct) *cntpct = m->cntpct;
}

static void mock_soc_init(struct mock_pro7_soc *m, struct pro7_hw_ops *ops)
{
    memset(m, 0, sizeof(*m));
    m->kp_mem1 = 0xFFFFU;        /* all keys released (active-low) */
    m->pmic_topstatus = 0xFFFFU; /* POWER & mBack released (active-low) */
    m->pwrap_init_done = true;
    m->pmic_hwcid = 0x5520U;     /* MT6355 */
    m->pmic_chr_con0 = (1U << 5); /* USB attached */

    m->ovl0_l0_con = MZ_OVL_CON_AEN | 0xFFU;
    m->ovl0_src_con = 0x9U;      /* layer 0 + layer 3 Orange State */
    m->dsi0_con = MZ_DSI_CON_EN;
    m->dsi0_mode = MZ_DSI_MODE_CMD;

    m->wdt_mode = 0x0000U;       /* disarmed */
    m->wdt_length = 0xFFE0U;
    m->wdt_status = 0x0000U;
    m->gicd_ctlr = 0x00000037U;
    m->gicd_typer = 0x037A000AU; /* 352 IRQs */
    m->gicd_iidr = 0x0100043BU;  /* ARM GIC-500 */
    m->gicr_typer = 0x0000000000000010ULL;
    m->gicr_iidr = 0x0100043BU;
    m->gicr_waker = 0x00000000U;

    ops->ctx = m;
    ops->rd32 = mock_rd32;
    ops->wr32 = mock_wr32;
    ops->rd16 = mock_rd16;
    ops->wr16 = mock_wr16;
    ops->now_ms = mock_now_ms;
    ops->delay_ms = mock_delay_ms;
    ops->dsb = mock_dsb;
    ops->read_sysregs = mock_read_sysregs;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static void mock_populate_gpt(struct mock_pro7_soc *m)
{
    uint8_t *hdr = m->emmc_sectors[1];
    memcpy(hdr, "EFI PART", 8U);
    put_le64(hdr + 72U, 2ULL); /* entries_lba = 2 */
    put_le32(hdr + 80U, 16U);  /* entry_count = 16 */
    put_le32(hdr + 84U, 128U); /* entry_size = 128 */

    static const struct {
        const char *name;
        uint64_t first;
        uint64_t last;
    } parts[5] = {
        { "proinfo",  2048ULL,    8191ULL },
        { "boot",     8192ULL,    73727ULL },   /* 32 MiB */
        { "system",   73728ULL,   6365183ULL }, /* ~3 GiB */
        { "userdata", 6365184ULL, 50000000ULL },
        { "xnusys",   50000001ULL, 58388608ULL } /* ~4 GiB */
    };

    for (uint32_t i = 0U; i < 5U; i++) {
        uint32_t sec = 2U + (i / 4U);
        uint8_t *ent = &m->emmc_sectors[sec][(i % 4U) * 128U];
        ent[0] = 0xAAU; /* non-zero TypeGUID */
        put_le64(ent + 32U, parts[i].first);
        put_le64(ent + 40U, parts[i].last);
        for (size_t c = 0U; parts[i].name[c] != '\0'; c++) {
            ent[56U + c * 2U] = (uint8_t)parts[i].name[c];
            ent[56U + c * 2U + 1U] = 0U;
        }
    }
}

/* =========================================================================
 * Suite 1: 100% Read-Only PWRAP WACS2 Enforcement
 * ========================================================================= */

static void test_suite1_pwrap_readonly(void)
{
    struct mock_pro7_soc soc;
    struct pro7_hw_ops ops;
    mock_soc_init(&soc, &ops);

    uint16_t val = 0U;
    CHECK(pro7_pwrap_read_only(&ops, PRO7_PWRAP_BASE, PRO7_MT6355_HWCID, &val));
    CHECK(val == 0x5520U);
    CHECK(soc.pwrap_read_ops == 1U);
    CHECK(soc.pwrap_write_cmd_violations == 0U);

    /* Reject unaligned odd PMIC address */
    CHECK(!pro7_pwrap_read_only(&ops, PRO7_PWRAP_BASE, 0x0217U, &val));

    /* Active-low key decoding (POWER=bit1, mBack=bit2, VOL-=bit0, VOL+=bit1) */
    soc.kp_mem1 = (uint16_t)(0xFFFFU & ~(PRO7_KPD_BIT_VOL_UP | PRO7_KPD_BIT_VOL_DOWN));
    soc.pmic_topstatus = (uint16_t)(0xFFFFU & ~(PRO7_MT6355_PWRKEY_BIT | PRO7_MT6355_HOMEKEY_BIT));
    struct pro7_key_sample ks;
    pro7_keys_sample(&ops, PRO7_KPD_BASE, PRO7_PWRAP_BASE, &ks);
    CHECK(ks.pwrap_ok);
    CHECK((ks.mask & PRO7_KEY_VOL_UP) != 0U);
    CHECK((ks.mask & PRO7_KEY_VOL_DOWN) != 0U);
    CHECK((ks.mask & PRO7_KEY_POWER) != 0U);
    CHECK((ks.mask & PRO7_KEY_MBACK) != 0U);
    CHECK(soc.pwrap_write_cmd_violations == 0U);

    /* PWRAP offline (INIT_DONE2=0) -> graceful false, KPD still works */
    soc.pwrap_init_done = false;
    pro7_keys_sample(&ops, PRO7_KPD_BASE, PRO7_PWRAP_BASE, &ks);
    CHECK(!ks.pwrap_ok);
    CHECK((ks.mask & PRO7_KEY_VOL_UP) != 0U);
    CHECK((ks.mask & PRO7_KEY_POWER) == 0U);

    /* PWRAP FSM busy -> bounded timeout, zero hang */
    soc.pwrap_init_done = true;
    soc.pwrap_force_busy = true;
    CHECK(!pro7_pwrap_read_only(&ops, PRO7_PWRAP_BASE, PRO7_MT6355_TOPSTATUS, &val));
    CHECK(soc.pwrap_write_cmd_violations == 0U);
}

/* =========================================================================
 * Suite 2: Boot Menu Navigation, Rendering & Command-Mode DSI0 Flush
 * ========================================================================= */

static void test_suite2_bootmenu_navigation_and_render(void)
{
    uint8_t *fb_mem = (uint8_t *)calloc(1U, (size_t)MZ_PANEL_PITCH * MZ_PANEL_H);
    CHECK(fb_mem != NULL);
    if (fb_mem == NULL) return;

    /* 2A. VOL_UP held at boot -> release -> VOL_DOWN once -> POWER -> selects [2] XNU! */
    struct mock_pro7_soc soc;
    struct pro7_hw_ops ops;
    mock_soc_init(&soc, &ops);

    soc.kp_mem1 = (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_UP);
    CHECK(pro7_bootmenu_vol_up_held(&ops, PRO7_KPD_BASE));

    uint64_t t0 = soc.now_ms;
    soc.script[0] = (struct mock_key_step){ t0 + 0U,   (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_UP), 0xFFFFU };
    soc.script[1] = (struct mock_key_step){ t0 + 80U,  0xFFFFU, 0xFFFFU }; /* release VOL_UP */
    soc.script[2] = (struct mock_key_step){ t0 + 160U, (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_DOWN), 0xFFFFU }; /* glitch 1 tick only? No, held 80ms */
    soc.script[3] = (struct mock_key_step){ t0 + 240U, 0xFFFFU, 0xFFFFU }; /* release VOL_DOWN */
    soc.script[4] = (struct mock_key_step){ t0 + 320U, 0xFFFFU, (uint16_t)(0xFFFFU & ~PRO7_MT6355_PWRKEY_BIT) }; /* POWER press */
    soc.script_len = 5U;

    struct mz_display_state disp;
    memset(&disp, 0, sizeof(disp));
    disp.fb_va = (uintptr_t)fb_mem;
    disp.width = MZ_PANEL_W;
    disp.height = MZ_PANEL_H;
    disp.pitch = MZ_PANEL_PITCH;

    struct pro7_menu_result mr = pro7_bootmenu_run(
        &ops, &disp, PRO7_KPD_BASE, PRO7_PWRAP_BASE,
        MZ_DISP_OVL0_BASE, MZ_DISP_MUTEX_BASE, MZ_DSI0_BASE,
        PRO7_MENU_TIMEOUT_MS);

    CHECK(mr.choice == PRO7_MENU_BOOT_XNU);
    CHECK(!mr.timed_out);
    CHECK(mr.selected_by_power);
    CHECK(!mr.selected_by_mback);
    CHECK(mr.frames_rendered >= 2U);
    CHECK(mr.dsi_flushes == mr.frames_rendered);
    CHECK(soc.dsi0_start_pulses == mr.frames_rendered);
    CHECK(soc.mutex0_runs == mr.frames_rendered);
    CHECK((soc.ovl0_l0_con & MZ_OVL_CON_AEN) == 0U);
    CHECK(soc.ovl0_src_con == 1U); /* Orange State layer 3 hidden */
    CHECK(soc.pwrap_write_cmd_violations == 0U);

    /* Verify rendered framebuffer pixels: card 1 (y=530) has selected cobalt background */
    const uint32_t *px = (const uint32_t *)fb_mem;
    uint32_t stride_px = MZ_PANEL_PITCH / 4U;
    CHECK(px[10U * stride_px + 10U] == PRO7_COL_HEADER_BG);
    CHECK(px[280U * stride_px + 60U] == PRO7_COL_CARD_BG); /* card 0 unselected */
    CHECK(px[540U * stride_px + 60U] == PRO7_COL_SEL_BG);  /* card 1 selected! */

    /* 2B. Wrap-around VOL_UP from 0 -> 3 ([4] Rescue) + mBack dome select! */
    mock_soc_init(&soc, &ops);
    memset(&disp, 0, sizeof(disp));
    disp.fb_va = (uintptr_t)fb_mem;
    disp.width = MZ_PANEL_W;
    disp.height = MZ_PANEL_H;
    disp.pitch = MZ_PANEL_PITCH;

    soc.script[0] = (struct mock_key_step){ 0U,   0xFFFFU, 0xFFFFU };
    /* Single 20ms glitch on VOL_DOWN must be ignored by 2-sample debouncer */
    soc.script[1] = (struct mock_key_step){ 40U,  (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_DOWN), 0xFFFFU };
    soc.script[2] = (struct mock_key_step){ 60U,  0xFFFFU, 0xFFFFU };
    /* Stable VOL_UP press -> wraps 0 -> 3 */
    soc.script[3] = (struct mock_key_step){ 120U, (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_UP), 0xFFFFU };
    soc.script[4] = (struct mock_key_step){ 200U, 0xFFFFU, 0xFFFFU };
    /* mBack dome press -> selects item 3 */
    soc.script[5] = (struct mock_key_step){ 260U, 0xFFFFU, (uint16_t)(0xFFFFU & ~PRO7_MT6355_HOMEKEY_BIT) };
    soc.script_len = 6U;

    mr = pro7_bootmenu_run(
        &ops, &disp, PRO7_KPD_BASE, PRO7_PWRAP_BASE,
        MZ_DISP_OVL0_BASE, MZ_DISP_MUTEX_BASE, MZ_DSI0_BASE,
        PRO7_MENU_TIMEOUT_MS);
    CHECK(mr.choice == PRO7_MENU_RESCUE_LOG);
    CHECK(!mr.timed_out);
    CHECK(mr.selected_by_mback);
    CHECK(soc.pwrap_write_cmd_violations == 0U);

    /* 2C. Navigate VOL_DOWN x2 -> [3] Self-Test + mBack select */
    mock_soc_init(&soc, &ops);
    memset(&disp, 0, sizeof(disp));
    disp.fb_va = (uintptr_t)fb_mem;
    disp.width = MZ_PANEL_W;
    disp.height = MZ_PANEL_H;
    disp.pitch = MZ_PANEL_PITCH;

    soc.script[0] = (struct mock_key_step){ 0U,   0xFFFFU, 0xFFFFU };
    soc.script[1] = (struct mock_key_step){ 60U,  (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_DOWN), 0xFFFFU };
    soc.script[2] = (struct mock_key_step){ 140U, 0xFFFFU, 0xFFFFU };
    soc.script[3] = (struct mock_key_step){ 200U, (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_DOWN), 0xFFFFU };
    soc.script[4] = (struct mock_key_step){ 280U, 0xFFFFU, 0xFFFFU };
    soc.script[5] = (struct mock_key_step){ 340U, 0xFFFFU, (uint16_t)(0xFFFFU & ~PRO7_MT6355_HOMEKEY_BIT) };
    soc.script_len = 6U;

    mr = pro7_bootmenu_run(
        &ops, &disp, PRO7_KPD_BASE, PRO7_PWRAP_BASE,
        MZ_DISP_OVL0_BASE, MZ_DISP_MUTEX_BASE, MZ_DSI0_BASE,
        PRO7_MENU_TIMEOUT_MS);
    CHECK(mr.choice == PRO7_MENU_SELFTEST);
    CHECK(!mr.timed_out);
    CHECK(mr.selected_by_mback);

    free(fb_mem);
}

/* =========================================================================
 * Suite 3: Timeout -> Android Safety Invariant (Impossible to Bootloop!)
 * ========================================================================= */

static void test_suite3_timeout_always_android_invariant(void)
{
    uint8_t *fb_mem = (uint8_t *)calloc(1U, (size_t)MZ_PANEL_PITCH * MZ_PANEL_H);
    CHECK(fb_mem != NULL);
    if (fb_mem == NULL) return;

    struct mock_pro7_soc soc;
    struct pro7_hw_ops ops;
    mock_soc_init(&soc, &ops);

    /* Move highlight to [2] Boot iOS 16.5, then DO NOT press select -> 3s timeout! */
    soc.script[0] = (struct mock_key_step){ 0U,   0xFFFFU, 0xFFFFU };
    soc.script[1] = (struct mock_key_step){ 80U,  (uint16_t)(0xFFFFU & ~PRO7_KPD_BIT_VOL_DOWN), 0xFFFFU };
    soc.script[2] = (struct mock_key_step){ 160U, 0xFFFFU, 0xFFFFU };
    soc.script_len = 3U;

    struct mz_display_state disp;
    memset(&disp, 0, sizeof(disp));
    disp.fb_va = (uintptr_t)fb_mem;
    disp.width = MZ_PANEL_W;
    disp.height = MZ_PANEL_H;
    disp.pitch = MZ_PANEL_PITCH;

    struct pro7_menu_result mr = pro7_bootmenu_run(
        &ops, &disp, PRO7_KPD_BASE, PRO7_PWRAP_BASE,
        MZ_DISP_OVL0_BASE, MZ_DISP_MUTEX_BASE, MZ_DSI0_BASE,
        PRO7_MENU_TIMEOUT_MS);

    /* CRITICAL INVARIANT: Even though [2] iOS was highlighted, timeout MUST boot Android! */
    CHECK(mr.timed_out);
    CHECK(mr.highlighted_at_exit == PRO7_MENU_BOOT_XNU);
    CHECK(mr.choice == PRO7_MENU_BOOT_ANDROID);
    CHECK(mr.frames_rendered >= 4U); /* initial + selection move + countdown ticks */
    CHECK(soc.dsi0_start_pulses == mr.frames_rendered);
    CHECK(soc.pwrap_write_cmd_violations == 0U);

    /* Also verify unattended default boot action with no pmsg & no ramboot flag -> Android */
    uint8_t marker_mem[256];
    uint8_t pmsg_mem[4096];
    memset(marker_mem, 0, sizeof(marker_mem));
    memset(pmsg_mem, 0, sizeof(pmsg_mem));
    enum mz_boot_action act = mz_decide_boot_action(
        (uintptr_t)marker_mem, (uintptr_t)pmsg_mem, sizeof(pmsg_mem), false, false);
    CHECK(act == MZ_ACTION_CHAIN_ANDROID);

    /* Explicit MEIZU_FORCE_XNU_RAMBOOT=1 -> boots XNU (RAM probe only) */
    act = mz_decide_boot_action(
        (uintptr_t)marker_mem, (uintptr_t)pmsg_mem, sizeof(pmsg_mem), true, false);
    CHECK(act == MZ_ACTION_BOOT_XNU);

    free(fb_mem);
}

/* =========================================================================
 * Suite 4: Read-Only Hardware Self-Test & Rear AMOLED DSI1 Live-Gating
 * ========================================================================= */

static void test_suite4_selftest_full_and_rear_gating(void)
{
    uint8_t *main_fb = (uint8_t *)calloc(1U, (size_t)MZ_PANEL_PITCH * MZ_PANEL_H);
    uint8_t *rear_fb = (uint8_t *)calloc(1U, (size_t)PRO7_REAR_W * 4U * PRO7_REAR_H);
    uint8_t *cons_buf = (uint8_t *)calloc(1U, 65536U);
    CHECK(main_fb != NULL && rear_fb != NULL && cons_buf != NULL);
    if (!main_fb || !rear_fb || !cons_buf) {
        free(main_fb); free(rear_fb); free(cons_buf);
        return;
    }

    /* 4A. Full Self-Test with all 5 I2C peripherals & DSI1 Rear AMOLED ACTIVE */
    struct mock_pro7_soc soc;
    struct pro7_hw_ops ops;
    mock_soc_init(&soc, &ops);
    mock_populate_gpt(&soc);

    /* Configure all 5 PRO 7 I2C peripherals */
    soc.i2c_devs[0] = (struct mock_i2c_dev){ PRO7_I2C2_BASE, PRO7_ADDR_CS43130,   true, {0x43, 0x13, 0x00}, 3U, 0U, {0}, 0U };
    soc.i2c_devs[1] = (struct mock_i2c_dev){ PRO7_I2C4_BASE, PRO7_ADDR_ST_FTS,    true, {0x10, 0x01},       2U, 0U, {0}, 0U };
    soc.i2c_devs[2] = (struct mock_i2c_dev){ PRO7_I2C4_BASE, PRO7_ADDR_FOCALTECH, true, {0x54},             1U, 0U, {0}, 0U };
    soc.i2c_devs[3] = (struct mock_i2c_dev){ PRO7_I2C3_BASE, PRO7_ADDR_BQ27532,   true, {0x18, 0x10},       2U, 0U, {0}, 0U }; /* 0x1018 = 4120 mV */
    soc.i2c_devs[4] = (struct mock_i2c_dev){ PRO7_I2C0_BASE, PRO7_ADDR_DRV2604,   true, {0x60},             1U, 0U, {0}, 0U };
    soc.i2c_dev_count = 5U;

    /* Enable DSI1 + OVL1 for Rear AMOLED 240x536 test bars */
    soc.dsi1_con = MZ_DSI_CON_EN;
    soc.dsi1_mode = MZ_DSI_MODE_CMD;
    soc.ovl1_en = 1U;
    soc.ovl1_src_con = 1U;
    soc.ovl1_l0_addr = 0xBF000000U;
    soc.ovl1_l0_pitch = PRO7_REAR_W * 4U;

    struct mz_plog pl;
    mz_plog_setup(&pl, (uintptr_t)cons_buf, 0x4445F000ULL, 65536U, 0U, 0ULL, 0U);
    mz_plog_reset(&pl);

    struct pro7_selftest_cfg scfg;
    pro7_selftest_cfg_defaults(&scfg);
    scfg.rear_fb_override_va = (uintptr_t)rear_fb;

    struct pro7_st_logger lg = { &pl, NULL, NULL };
    struct pro7_selftest_report rep;
    pro7_selftest_run(&ops, &scfg, &lg, &rep);

    CHECK(rep.current_el == 1U);
    CHECK(rep.mpidr == 0x80000000ULL);
    CHECK(rep.cntfrq == MZ_TIMER_FREQ_HZ);
    CHECK(rep.timer_ok);
    CHECK(rep.wdt_disarmed);
    CHECK(rep.gic_ok && rep.gic_max_irqs == 352U);
    CHECK(rep.msdc_ok && rep.gpt_non_empty == 5U);
    CHECK(rep.part_boot.found && rep.part_boot.size_mib == 32U);
    CHECK(rep.part_system.found);
    CHECK(rep.part_userdata.found);
    CHECK(rep.part_xnusys.found);
    CHECK(rep.pwrap_ok && rep.pmic_hwcid == 0x5520U);
    CHECK(soc.pwrap_write_cmd_violations == 0U);
    CHECK(rep.i2c_present_count == 5U);
    CHECK(rep.i2c[0].id_or_val == 0x43130U); /* CS43130 DEVID */
    CHECK(rep.i2c[3].id_or_val == 4120U);    /* BQ27532 mV */
    CHECK(rep.i2c[4].id_or_val == 0x60U);    /* DRV2604 ID */
    CHECK(rep.rear_bars_drawn);
    CHECK(rep.rear_dsi1_flushed);
    CHECK(soc.mutex1_runs == 1U && soc.dsi1_start_pulses == 1U);
    CHECK(rep.checks_passed == rep.checks_total && rep.checks_total == 7U);

    /* Verify Rear AMOLED 240x536 top bar = White, 6th bar = Red */
    const uint32_t *rpx = (const uint32_t *)rear_fb;
    CHECK(rpx[0] == 0xFFFFFFFFU);
    CHECK(rpx[(5U * (PRO7_REAR_H / 8U) + 10U) * PRO7_REAR_W + 120U] == 0xFFFF0000U);

    /* Verify console-ramoops-0 ("DBGC") contains key formatted lines */
    const struct mz_ramoops_hdr *hdr = (const struct mz_ramoops_hdr *)cons_buf;
    CHECK(hdr->sig == MZ_RAMOOPS_SIG);
    CHECK(hdr->size > 200U && hdr->size < 65000U);
    char *log_str = (char *)calloc(1U, hdr->size + 1U);
    CHECK(log_str != NULL);
    if (log_str != NULL) {
        memcpy(log_str, cons_buf + sizeof(struct mz_ramoops_hdr), hdr->size);
        CHECK(strstr(log_str, "=== P7-09 HARDWARE SELF-TEST BEGIN") != NULL);
        CHECK(strstr(log_str, "ST[CPU] CurrentEL=EL1") != NULL);
        CHECK(strstr(log_str, "ST[WDT] TOPRGU@0x10007000") != NULL);
        CHECK(strstr(log_str, "ST[GIC] GICD_TYPER=0x37a000a") != NULL);
        CHECK(strstr(log_str, "ST[GPT] key: boot=OK system=OK userdata=OK xnusys=OK") != NULL);
        CHECK(strstr(log_str, "ST[PWRAP] MT6355 HWCID=0x5520") != NULL);
        CHECK(strstr(log_str, "ST[I2C2] CS43130@0x30: ACK val=0x43130") != NULL);
        CHECK(strstr(log_str, "ST[I2C4] ST_FTS@0x49: ACK") != NULL);
        CHECK(strstr(log_str, "ST[I2C4] FocalTech@0x38: ACK") != NULL);
        CHECK(strstr(log_str, "ST[I2C3] BQ27532@0x55: ACK") != NULL);
        CHECK(strstr(log_str, "ST[I2C0] DRV2604@0x5a: ACK") != NULL);
        CHECK(strstr(log_str, "ST[DSI1] Rear AMOLED") != NULL);
        CHECK(strstr(log_str, "BARS=DRAWN FLUSH=OK [PASS]") != NULL);
        CHECK(strstr(log_str, "=== P7-09 HARDWARE SELF-TEST END (passed=7/7) ===") != NULL);
        free(log_str);
    }

    /* Render on-screen self-test summary onto main 1080x1920 AMOLED */
    struct mz_display_state disp;
    memset(&disp, 0, sizeof(disp));
    disp.fb_va = (uintptr_t)main_fb;
    disp.width = MZ_PANEL_W;
    disp.height = MZ_PANEL_H;
    disp.pitch = MZ_PANEL_PITCH;
    pro7_selftest_render_summary(&ops, &disp, MZ_DISP_OVL0_BASE, MZ_DISP_MUTEX_BASE, MZ_DSI0_BASE, &rep);
    CHECK(soc.dsi0_start_pulses == 1U);

    /* 4B. Safety check: When DSI1 is OFF, ZERO writes to rear FB / MUTEX1 / DSI1! */
    memset(rear_fb, 0x5A, (size_t)PRO7_REAR_W * 4U * PRO7_REAR_H);
    soc.dsi1_con = 0U; /* DSI1 OFF */
    soc.ovl1_en = 0U;
    soc.mutex1_runs = 0U;
    soc.dsi1_start_pulses = 0U;
    mz_plog_reset(&pl);

    pro7_selftest_run(&ops, &scfg, &lg, &rep);
    CHECK(!rep.dsi1_enabled);
    CHECK(!rep.rear_bars_drawn);
    CHECK(!rep.rear_dsi1_flushed);
    CHECK(soc.mutex1_runs == 0U);
    CHECK(soc.dsi1_start_pulses == 0U);
    CHECK(rear_fb[0] == 0x5AU && rear_fb[1024] == 0x5AU); /* untouched! */
    CHECK(soc.pwrap_write_cmd_violations == 0U);

    free(main_fb);
    free(rear_fb);
    free(cons_buf);
}

/* =========================================================================
 * Suite 5: One-Shot pmsg + NXRN/NXDN State Machine Verification
 * ========================================================================= */

static void test_suite5_pmsg_and_marker_state_machine(void)
{
    uint8_t marker_mem[256];
    uint8_t pmsg_mem[4096];
    memset(marker_mem, 0, sizeof(marker_mem));
    memset(pmsg_mem, 0, sizeof(pmsg_mem));

    /* Write DARWIN-REDWOOD:BOOT-XNU into pmsg -> consumed exactly ONCE */
    struct mz_ramoops_hdr *ph = (struct mz_ramoops_hdr *)pmsg_mem;
    ph->sig = MZ_RAMOOPS_SIG;
    memcpy(pmsg_mem + sizeof(*ph), MZ_BOOT_XNU_PMSG_FLAG, MZ_BOOT_XNU_PMSG_LEN);
    ph->start = MZ_BOOT_XNU_PMSG_LEN;
    ph->size = MZ_BOOT_XNU_PMSG_LEN;

    CHECK(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                sizeof(pmsg_mem), false, false) == MZ_ACTION_BOOT_XNU);
    /* Second boot MUST be Android (token wiped with '-') */
    CHECK(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                sizeof(pmsg_mem), false, false) == MZ_ACTION_CHAIN_ANDROID);

    /* NXRN majority vote (even with 1 corrupted copy!) -> rescue & Android */
    mz_marker_set((uintptr_t)marker_mem, MZ_MARK_RUNNING);
    *(uint32_t *)(marker_mem + MZ_MARKER_STRIDE) = 0xDEADBEEFU;
    CHECK(mz_marker_get((uintptr_t)marker_mem) == MZ_MARK_RUNNING);
    CHECK(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                sizeof(pmsg_mem), false, false) == MZ_ACTION_RESCUE_HUNG_XNU_AND_ANDROID);

    /* NXDN -> clears marker and returns to Android preserving ramoops */
    mz_marker_set((uintptr_t)marker_mem, MZ_MARK_DONE);
    CHECK(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                sizeof(pmsg_mem), false, false) == MZ_ACTION_DONE_RETURN_TO_ANDROID);
    CHECK(mz_marker_get((uintptr_t)marker_mem) == MZ_MARK_NONE);
}

int main(void)
{
    test_suite1_pwrap_readonly();
    test_suite2_bootmenu_navigation_and_render();
    test_suite3_timeout_always_android_invariant();
    test_suite4_selftest_full_and_rear_gating();
    test_suite5_pmsg_and_marker_state_machine();

    printf("test_p7_09: %u checks, %u failures\n", g_checks, g_failures);
    return (g_failures == 0U) ? 0 : 1;
}

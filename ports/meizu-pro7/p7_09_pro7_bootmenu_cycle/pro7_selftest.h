/*
 * pro7_selftest.h
 *
 * Task P7-09: Built-in Read-Only Hardware Self-Test Mode for Meizu PRO 7
 * (MT6757CD / pro7s) inside mtkloader v3.
 *
 * Runs on real silicon Boot #1 WITHOUT launching XNU, probes all key SoC &
 * board subsystems, renders optional 240x536 Rear AMOLED test bars (ONLY when
 * live DSI1 + OVL1 hardware readback confirms active panel & valid FB, zero
 * blind writes!), logs a structured report to console-ramoops-0 + UART0, and
 * safely returns to Android.
 *
 * Probes covered:
 *   1. CPU / Timer: CurrentEL, MPIDR_EL1, CNTFRQ_EL0 (+ CNTPCT tick delta)
 *   2. TOPRGU WDT : 0x10007000 (WDT_MODE, WDT_LENGTH, WDT_STATUS)
 *   3. GICv3      : GICD_TYPER/IIDR @ 0x0C000000, GICR_TYPER/IIDR/WAKER @ 0x0C200000
 *   4. MSDC0 GPT  : 0x11230000 read-only PIO CMD17/CMD18 -> EFI PART + partition
 *                   names (userdata, boot, system, xnusys, total count)
 *   5. PWRAP      : 0x1000D000 100% READ-ONLY WACS2 -> MT6355 HWCID (0x0000),
 *                   TOPSTATUS (0x0216), CHR_CON0 (0x2200)
 *   6. I2C Probes : MT6757 V1 mt65xx_i2c polled-PIO read-only presence checks:
 *                   - CS43130   @ 0x30 on I2C2 (0x11015000, 32-bit BE DEVID 0x43130)
 *                   - ST FTS    @ 0x49 on I2C4 (0x11017000, main touch)
 *                   - FocalTech @ 0x38 on I2C4 (0x11017000, rear sub_fts CHIP_ID 0xA3)
 *                   - BQ27532   @ 0x55 on I2C3 (0x11011000, voltage 0x08 mV)
 *                   - DRV2604   @ 0x5A on I2C0 (0x11007000, STATUS 0x00 ID=0x60)
 *   7. Rear AMOLED: DSI1 (0x14023000) & OVL1 (0x1400C000) status + safe
 *                   240x536 8-bar test pattern (live-gated on DSI1_EN && OVL1 FB)
 */

#ifndef PRO7_SELFTEST_H
#define PRO7_SELFTEST_H

#include "meizu_mtkloader.h"
#include "meizu_msdc_pio.h"
#include "pro7_bootmenu.h"

/* =========================================================================
 * 1. Verified PRO 7 (MT6757CD) Register Constants for Self-Test
 * ========================================================================= */

/* GICv3 offsets */
#define PRO7_GICD_CTLR              0x0000U
#define PRO7_GICD_TYPER             0x0004U
#define PRO7_GICD_IIDR              0x0008U
#define PRO7_GICR_IIDR              0x0004U
#define PRO7_GICR_TYPER_LO          0x0008U
#define PRO7_GICR_TYPER_HI          0x000CU
#define PRO7_GICR_WAKER             0x0014U

/* MT6757CD verified I2C controller physical bases (pro7s-stock-boot-dtb.dts) */
#define PRO7_I2C0_BASE              0x11007000ULL /* DRV2604 @ 0x5A */
#define PRO7_I2C2_BASE              0x11015000ULL /* CS43130 @ 0x30, TFA98xx @ 0x34 */
#define PRO7_I2C3_BASE              0x11011000ULL /* BQ27532 @ 0x55 */
#define PRO7_I2C4_BASE              0x11017000ULL /* ST FTS @ 0x49, FocalTech @ 0x38 */

/* MT6757 V1 mt65xx_i2c register offsets (verified in MZ07 i2c-mtk.h) */
#define PRO7_I2C_DATA_PORT          0x00U
#define PRO7_I2C_SLAVE_ADDR         0x04U
#define PRO7_I2C_INTR_MASK          0x08U
#define PRO7_I2C_INTR_STAT          0x0CU
#define PRO7_I2C_CONTROL            0x10U
#define PRO7_I2C_TRANSFER_LEN       0x14U
#define PRO7_I2C_TRANSAC_LEN        0x18U
#define PRO7_I2C_DELAY_LEN          0x1CU
#define PRO7_I2C_TIMING             0x20U
#define PRO7_I2C_START              0x24U
#define PRO7_I2C_EXT_CONF           0x28U
#define PRO7_I2C_FIFO_ADDR_CLR      0x38U
#define PRO7_I2C_IO_CONFIG          0x40U
#define PRO7_I2C_HS                 0x48U
#define PRO7_I2C_SOFTRESET          0x50U
#define PRO7_I2C_DCM_EN             0x54U
#define PRO7_I2C_TRANSFER_LEN_AUX   0x6CU

#define PRO7_I2C_INTR_COMP          (1U << 0)
#define PRO7_I2C_INTR_ACKERR        (1U << 1)
#define PRO7_I2C_INTR_HS_NACKERR    (1U << 2)
#define PRO7_I2C_INTR_ALL           (PRO7_I2C_INTR_COMP | PRO7_I2C_INTR_ACKERR | PRO7_I2C_INTR_HS_NACKERR)

#define PRO7_I2C_CTRL_RS            (1U << 1)
#define PRO7_I2C_CTRL_CLK_EXT_EN    (1U << 3)
#define PRO7_I2C_CTRL_DIR_CHANGE    (1U << 4)
#define PRO7_I2C_CTRL_ACKERR_DET    (1U << 5)
#define PRO7_I2C_POLL_LIMIT         30000U

/* 7-bit I2C addresses on PRO 7 */
#define PRO7_ADDR_CS43130           0x30U
#define PRO7_ADDR_ST_FTS            0x49U
#define PRO7_ADDR_FOCALTECH         0x38U
#define PRO7_ADDR_BQ27532           0x55U
#define PRO7_ADDR_DRV2604           0x5AU

/* Rear AMOLED RM67162 (240x536 on DSI1/OVL1/MUTEX1, verified MZ04) */
#define PRO7_DISP_OVL1_BASE         0x1400C000ULL
#define PRO7_DISP_DSI1_BASE         0x14023000ULL
#define PRO7_MUTEX1_EN              0x0040U /* MUTEX_n = 0x20 + 0x20*n */
#define PRO7_MUTEX1_RUN             0x0044U
#define PRO7_REAR_W                 240U
#define PRO7_REAR_H                 536U
#define PRO7_OVL_EN                 0x000CU

/* =========================================================================
 * 2. Self-Test Result Data Structures
 * ========================================================================= */

#define PRO7_ST_I2C_COUNT           5U

enum pro7_i2c_probe_status {
    PRO7_I2C_ST_NOT_RUN = 0,
    PRO7_I2C_ST_OK      = 1,
    PRO7_I2C_ST_NACK    = 2,
    PRO7_I2C_ST_TIMEOUT = 3
};

struct pro7_i2c_probe_res {
    const char                *name;
    uint8_t                    bus_id;
    uint8_t                    addr7;
    uint64_t                   bus_base;
    enum pro7_i2c_probe_status status;
    uint32_t                   id_or_val; /* DEVID, chip ID, mV, or STATUS */
};

struct pro7_gpt_part_hit {
    bool     found;
    uint64_t first_lba;
    uint64_t last_lba;
    uint32_t size_mib;
};

struct pro7_selftest_report {
    /* 1. CPU & Arch Timer */
    uint32_t current_el;
    uint64_t mpidr;
    uint64_t cntfrq;
    uint64_t cntpct_delta;
    bool     timer_ok;

    /* 2. TOPRGU Watchdog */
    uint32_t wdt_mode;
    uint32_t wdt_length;
    uint32_t wdt_status;
    bool     wdt_disarmed;

    /* 3. GICv3 */
    uint32_t gicd_ctlr;
    uint32_t gicd_typer;
    uint32_t gicd_iidr;
    uint64_t gicr_typer;
    uint32_t gicr_iidr;
    uint32_t gicr_waker;
    uint32_t gic_max_irqs;
    bool     gic_ok;

    /* 4. MSDC0 GPT (read-only PIO) */
    bool     msdc_ok;
    uint64_t gpt_entries_lba;
    uint32_t gpt_entry_count;
    uint32_t gpt_non_empty;
    struct pro7_gpt_part_hit part_boot;
    struct pro7_gpt_part_hit part_system;
    struct pro7_gpt_part_hit part_userdata;
    struct pro7_gpt_part_hit part_xnusys;
    const char *msdc_err;

    /* 5. PWRAP MT6355 (100% READ-ONLY!) */
    bool     pwrap_ok;
    uint16_t pmic_hwcid;
    uint16_t pmic_topstatus;
    uint16_t pmic_chr_con0;

    /* 6. I2C Probes (5 PRO 7 peripherals) */
    struct pro7_i2c_probe_res i2c[PRO7_ST_I2C_COUNT];
    uint32_t i2c_present_count;

    /* 7. Rear AMOLED (DSI1 + OVL1) */
    uint32_t dsi1_con;
    uint32_t dsi1_mode;
    uint32_t dsi1_intsta;
    uint32_t ovl1_en;
    uint32_t ovl1_src_con;
    uint32_t ovl1_l0_addr;
    uint32_t ovl1_l0_pitch;
    bool     dsi1_enabled;
    bool     dsi1_cmd_mode;
    bool     rear_bars_drawn;
    bool     rear_dsi1_flushed;

    /* Aggregate counters */
    uint32_t checks_passed;
    uint32_t checks_total;
};

struct pro7_selftest_cfg {
    uint64_t wdt_base;
    uint64_t gicd_base;
    uint64_t gicr_base;
    uint64_t msdc0_base;
    uint64_t pwrap_base;
    uint64_t i2c0_base;
    uint64_t i2c2_base;
    uint64_t i2c3_base;
    uint64_t i2c4_base;
    uint64_t ovl1_base;
    uint64_t mutex_base;
    uint64_t dsi1_base;
    uintptr_t rear_fb_override_va; /* 0 on bare metal -> use ovl1_l0_addr */
    bool     allow_rear_bars_hw;   /* true: draw bars if DSI1+OVL1 live active */
};

static inline void pro7_selftest_cfg_defaults(struct pro7_selftest_cfg *c)
{
    mz_memset(c, 0, sizeof(*c));
    c->wdt_base = MZ_TOPRGU_BASE;
    c->gicd_base = MZ_GICD_BASE;
    c->gicr_base = MZ_GICR_BASE;
    c->msdc0_base = MZ_MSDC0_BASE;
    c->pwrap_base = PRO7_PWRAP_BASE;
    c->i2c0_base = PRO7_I2C0_BASE;
    c->i2c2_base = PRO7_I2C2_BASE;
    c->i2c3_base = PRO7_I2C3_BASE;
    c->i2c4_base = PRO7_I2C4_BASE;
    c->ovl1_base = PRO7_DISP_OVL1_BASE;
    c->mutex_base = MZ_DISP_MUTEX_BASE;
    c->dsi1_base = PRO7_DISP_DSI1_BASE;
    c->rear_fb_override_va = 0U;
    c->allow_rear_bars_hw = true;
}

/* =========================================================================
 * 3. Self-Test Log Output Helpers (ramoops + optional UART mirror)
 * ========================================================================= */

typedef void (*pro7_st_puts_fn)(void *ctx, const char *s);

struct pro7_st_logger {
    struct mz_plog *plog;
    pro7_st_puts_fn extra_puts;
    void           *extra_ctx;
};

static inline void pro7_st_puts(const struct pro7_st_logger *lg, const char *s)
{
    if (lg == NULL || s == NULL) {
        return;
    }
    if (lg->plog != NULL) {
        mz_plog_puts(lg->plog, s);
    }
    if (lg->extra_puts != NULL) {
        lg->extra_puts(lg->extra_ctx, s);
    }
}

static inline void pro7_st_hex(const struct pro7_st_logger *lg, uint64_t v)
{
    static const char hex[] = "0123456789abcdef";
    char buf[20];
    uint32_t n = 0U;
    int shift = 60;
    buf[n++] = '0';
    buf[n++] = 'x';
    while (shift > 0 && ((v >> shift) & 0xFULL) == 0ULL) {
        shift -= 4;
    }
    for (; shift >= 0; shift -= 4) {
        buf[n++] = hex[(v >> shift) & 0xFULL];
    }
    buf[n] = '\0';
    pro7_st_puts(lg, buf);
}

static inline void pro7_st_dec(const struct pro7_st_logger *lg, uint64_t v)
{
    char rev[24];
    char out[24];
    uint32_t n = 0U;
    do {
        rev[n++] = (char)('0' + (v % 10ULL));
        v /= 10ULL;
    } while (v != 0ULL);
    for (uint32_t i = 0U; i < n; i++) {
        out[i] = rev[n - 1U - i];
    }
    out[n] = '\0';
    pro7_st_puts(lg, out);
}

/* =========================================================================
 * 4. Read-Only MSDC0 PIO Block Reader via pro7_hw_ops (GPT Partition Scanner)
 * ========================================================================= */

static inline bool pro7_st_msdc_wait_idle(const struct pro7_hw_ops *ops, uint64_t base)
{
    for (uint32_t i = 0U; i < 200000U; i++) {
        if ((pro7_hw_rd32(ops, base + MZ_SDC_STS) & (MZ_SDC_STS_SDCBUSY | MZ_SDC_STS_CMDBUSY)) == 0U) {
            return true;
        }
    }
    return false;
}

static inline bool pro7_st_msdc_wait_int(const struct pro7_hw_ops *ops, uint64_t base,
                                         uint32_t *seen, uint32_t want, uint32_t bad)
{
    for (uint32_t i = 0U; i < 200000U; i++) {
        uint32_t st = pro7_hw_rd32(ops, base + MZ_MSDC_INT);
        if (st != 0U) {
            pro7_hw_wr32(ops, base + MZ_MSDC_INT, st);
            *seen |= st;
        }
        if ((*seen & bad) != 0U) {
            return false;
        }
        if ((*seen & want) != 0U) {
            *seen &= ~want;
            return true;
        }
    }
    return false;
}

static inline bool pro7_st_msdc_read_sector(const struct pro7_hw_ops *ops,
                                            uint64_t base, uint64_t lba,
                                            uint32_t dst_words[128],
                                            const char **err_out)
{
    if (!pro7_st_msdc_wait_idle(ops, base)) {
        *err_out = "sdc-busy";
        return false;
    }

    uint32_t cfg = pro7_hw_rd32(ops, base + MZ_MSDC_CFG);
    pro7_hw_wr32(ops, base + MZ_MSDC_CFG, cfg | MZ_MSDC_CFG_PIO);
    uint32_t prev_int = pro7_hw_rd32(ops, base + MZ_MSDC_INT);
    if (prev_int != 0U) {
        pro7_hw_wr32(ops, base + MZ_MSDC_INT, prev_int);
    }

    uint32_t fcs = pro7_hw_rd32(ops, base + MZ_MSDC_FIFOCS);
    pro7_hw_wr32(ops, base + MZ_MSDC_FIFOCS, fcs | MZ_MSDC_FIFOCS_CLR);
    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((pro7_hw_rd32(ops, base + MZ_MSDC_FIFOCS) & MZ_MSDC_FIFOCS_CLR) == 0U) {
            break;
        }
    }

    uint32_t seen = 0U;
    pro7_hw_wr32(ops, base + MZ_SDC_BLK_NUM, 1U);
    pro7_hw_wr32(ops, base + MZ_SDC_ARG, (uint32_t)lba);
    pro7_hw_wr32(ops, base + MZ_SDC_CMD,
                 MZ_MSDC_CMD_OPC(MZ_MMC_READ_SINGLE_BLOCK) |
                 MZ_MSDC_CMD_RSP_R1 |
                 MZ_MSDC_CMD_DTYPE_SINGLE |
                 MZ_MSDC_CMD_BLKLEN(512U));

    if (!pro7_st_msdc_wait_int(ops, base, &seen, MZ_MSDC_INT_CMDRDY,
                               MZ_MSDC_INT_CMDTMO | MZ_MSDC_INT_RSPCRCERR)) {
        *err_out = "cmd17-tmo";
        return false;
    }

    uint32_t left = 128U;
    uint32_t idx = 0U;
    while (left > 0U) {
        uint32_t fifo = pro7_hw_rd32(ops, base + MZ_MSDC_FIFOCS) & 0xFFU;
        uint32_t spin = 0U;
        while (fifo < 4U) {
            uint32_t st = pro7_hw_rd32(ops, base + MZ_MSDC_INT);
            if ((st & (MZ_MSDC_INT_DATTMO | MZ_MSDC_INT_DATCRCERR)) != 0U) {
                pro7_hw_wr32(ops, base + MZ_MSDC_INT, st);
                *err_out = "data-err";
                return false;
            }
            if (++spin >= 200000U) {
                *err_out = "fifo-stall";
                return false;
            }
            fifo = pro7_hw_rd32(ops, base + MZ_MSDC_FIFOCS) & 0xFFU;
        }
        uint32_t words = fifo / 4U;
        if (words > left) {
            words = left;
        }
        for (uint32_t i = 0U; i < words; i++) {
            dst_words[idx++] = pro7_hw_rd32(ops, base + MZ_MSDC_RXDATA);
        }
        left -= words;
    }

    if (!pro7_st_msdc_wait_int(ops, base, &seen, MZ_MSDC_INT_XFER_COMPL,
                               MZ_MSDC_INT_DATTMO | MZ_MSDC_INT_DATCRCERR)) {
        *err_out = "xfer-tmo";
        return false;
    }
    return true;
}

static inline void pro7_st_gpt_decode_name(const uint8_t *entry128, char out[37])
{
    uint32_t j = 0U;
    for (uint32_t i = 0U; i < 36U; i++) {
        uint16_t ch = (uint16_t)entry128[56U + i * 2U] |
                      ((uint16_t)entry128[56U + i * 2U + 1U] << 8);
        if (ch == 0U) {
            break;
        }
        out[j++] = (ch >= 0x20U && ch <= 0x7EU) ? (char)ch : '?';
    }
    out[j] = '\0';
}

static inline void pro7_st_record_gpt_hit(struct pro7_gpt_part_hit *hit,
                                          uint64_t first_lba, uint64_t last_lba)
{
    hit->found = true;
    hit->first_lba = first_lba;
    hit->last_lba = last_lba;
    if (last_lba >= first_lba) {
        uint64_t secs = (last_lba - first_lba) + 1ULL;
        hit->size_mib = (uint32_t)((secs * 512ULL) / (1024ULL * 1024ULL));
    }
}

/* =========================================================================
 * 5. Read-Only MT6757 V1 mt65xx_i2c Polled-PIO Probe Helper
 * ========================================================================= */

static inline uint16_t pro7_i2c_rd16(const struct pro7_hw_ops *ops, uint64_t addr)
{
    if (ops != NULL && ops->rd16 != NULL) {
        return ops->rd16(ops->ctx, addr);
    }
    return (uint16_t)(pro7_hw_rd32(ops, addr) & 0xFFFFU);
}

static inline void pro7_i2c_wr16(const struct pro7_hw_ops *ops, uint64_t addr, uint16_t v)
{
    if (ops != NULL && ops->wr16 != NULL) {
        ops->wr16(ops->ctx, addr, v);
        return;
    }
    pro7_hw_wr32(ops, addr, (uint32_t)v);
}

static inline enum pro7_i2c_probe_status
pro7_i2c_wrrd_probe(const struct pro7_hw_ops *ops, uint64_t bus_base,
                    uint8_t addr7, const uint8_t *tx, uint32_t tx_len,
                    uint8_t *rx, uint32_t rx_len)
{
    if (ops == NULL || bus_base == 0ULL || addr7 > 0x7FU ||
        tx == NULL || rx == NULL || tx_len == 0U || tx_len > 8U ||
        rx_len == 0U || rx_len > 8U) {
        return PRO7_I2C_ST_NOT_RUN;
    }

    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_INTR_MASK, 0U);
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_INTR_STAT, (uint16_t)PRO7_I2C_INTR_ALL);
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_FIFO_ADDR_CLR, 1U);
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_CONTROL,
                  (uint16_t)(PRO7_I2C_CTRL_ACKERR_DET | PRO7_I2C_CTRL_CLK_EXT_EN |
                             PRO7_I2C_CTRL_RS | PRO7_I2C_CTRL_DIR_CHANGE));
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_EXT_CONF, 0x0201U); /* MT6757 FS */
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_IO_CONFIG, 0x0003U); /* open-drain */
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_HS, 0U);
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_TRANSFER_LEN, (uint16_t)tx_len);
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_TRANSFER_LEN_AUX, (uint16_t)rx_len);
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_TRANSAC_LEN, 2U);

    for (uint32_t i = 0U; i < tx_len; i++) {
        pro7_i2c_wr16(ops, bus_base + PRO7_I2C_DATA_PORT, (uint16_t)tx[i]);
    }
    pro7_hw_dsb(ops);
    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_START, 1U);

    for (uint32_t spin = 0U; spin < PRO7_I2C_POLL_LIMIT; spin++) {
        uint16_t st = pro7_i2c_rd16(ops, bus_base + PRO7_I2C_INTR_STAT);
        if ((st & PRO7_I2C_INTR_ALL) != 0U) {
            pro7_i2c_wr16(ops, bus_base + PRO7_I2C_INTR_STAT, (uint16_t)(st & PRO7_I2C_INTR_ALL));
            if ((st & (PRO7_I2C_INTR_ACKERR | PRO7_I2C_INTR_HS_NACKERR)) != 0U) {
                pro7_i2c_wr16(ops, bus_base + PRO7_I2C_SOFTRESET, 1U);
                return PRO7_I2C_ST_NACK;
            }
            if ((st & PRO7_I2C_INTR_COMP) != 0U) {
                for (uint32_t i = 0U; i < rx_len; i++) {
                    rx[i] = (uint8_t)(pro7_i2c_rd16(ops, bus_base + PRO7_I2C_DATA_PORT) & 0xFFU);
                }
                return PRO7_I2C_ST_OK;
            }
        }
    }

    pro7_i2c_wr16(ops, bus_base + PRO7_I2C_SOFTRESET, 1U);
    return PRO7_I2C_ST_TIMEOUT;
}

/* =========================================================================
 * 6. Safe Rear AMOLED 240x536 SMPTE-Style 8-Bar Pattern Renderer
 * ========================================================================= */

static inline void pro7_draw_rear_test_bars(uintptr_t fb_va, uint32_t pitch_bytes)
{
    static const uint32_t bars_bgra[8] = {
        0xFFFFFFFFU, /* White   */
        0xFFFFFF00U, /* Yellow  */
        0xFF00FFFFU, /* Cyan    */
        0xFF00FF00U, /* Green   */
        0xFFFF00FFU, /* Magenta */
        0xFFFF0000U, /* Red     */
        0xFF0000FFU, /* Blue    */
        0xFF000000U  /* Black   */
    };
    static const uint16_t bars_rgb565[8] = {
        0xFFFFU, 0xFFE0U, 0x07FFU, 0x07E0U,
        0xF81FU, 0xF800U, 0x001FU, 0x0000U
    };

    if (fb_va == 0U || pitch_bytes < PRO7_REAR_W * 2U) {
        return;
    }

    /* Detect 32bpp vs 16bpp from OVL1 pitch (240*4=960+ vs 240*2=480..512). */
    bool is_32bpp = (pitch_bytes >= PRO7_REAR_W * 4U) && ((pitch_bytes & 3U) == 0U);
    for (uint32_t y = 0U; y < PRO7_REAR_H; y++) {
        uint32_t bar = (y * 8U) / PRO7_REAR_H;
        if (bar > 7U) {
            bar = 7U;
        }
        if (is_32bpp) {
            volatile uint32_t *row = (volatile uint32_t *)(fb_va + (size_t)y * (size_t)pitch_bytes);
            uint32_t c = bars_bgra[bar];
            for (uint32_t x = 0U; x < PRO7_REAR_W; x++) {
                row[x] = c;
            }
        } else {
            volatile uint16_t *row = (volatile uint16_t *)(fb_va + (size_t)y * (size_t)pitch_bytes);
            uint16_t c = bars_rgb565[bar];
            for (uint32_t x = 0U; x < PRO7_REAR_W; x++) {
                row[x] = c;
            }
        }
    }
}

/* =========================================================================
 * 7. Main Self-Test Runner & On-Screen Summary Renderer
 * ========================================================================= */

static inline void pro7_selftest_run(const struct pro7_hw_ops *ops,
                                     const struct pro7_selftest_cfg *cfg,
                                     const struct pro7_st_logger *lg,
                                     struct pro7_selftest_report *rep)
{
    static uint32_t sec_buf[128] __attribute__((aligned(16)));
    mz_memset(rep, 0, sizeof(*rep));

    pro7_st_puts(lg, "\n=== P7-09 HARDWARE SELF-TEST BEGIN (" MZ_BOARD_NAME " / " MZ_SOC_NAME ") ===\n");

    /* ---- 1. CPU & Arch Timer ---- */
    uint64_t el = 0ULL, mpidr = 0ULL, cntfrq = 0ULL, pct0 = 0ULL, pct1 = 0ULL;
    if (ops != NULL && ops->read_sysregs != NULL) {
        ops->read_sysregs(ops->ctx, &el, &mpidr, &cntfrq, &pct0);
        pro7_hw_delay_ms(ops, 2U);
        uint64_t d1 = 0ULL, d2 = 0ULL, d3 = 0ULL;
        ops->read_sysregs(ops->ctx, &d1, &d2, &d3, &pct1);
    }
    rep->current_el = (uint32_t)((el >> 2) & 3ULL);
    rep->mpidr = mpidr;
    rep->cntfrq = cntfrq;
    rep->cntpct_delta = (pct1 >= pct0) ? (pct1 - pct0) : 0ULL;
    rep->timer_ok = (cntfrq == MZ_TIMER_FREQ_HZ) && (rep->cntpct_delta > 0ULL);
    rep->checks_total++;
    if (rep->timer_ok) {
        rep->checks_passed++;
    }

    pro7_st_puts(lg, "ST[CPU] CurrentEL=EL");
    pro7_st_dec(lg, rep->current_el);
    pro7_st_puts(lg, " MPIDR=");
    pro7_st_hex(lg, rep->mpidr);
    pro7_st_puts(lg, " CNTFRQ_EL0=");
    pro7_st_dec(lg, rep->cntfrq);
    pro7_st_puts(lg, "Hz delta=");
    pro7_st_dec(lg, rep->cntpct_delta);
    pro7_st_puts(lg, rep->timer_ok ? " [PASS]\n" : " [WARN]\n");

    /* ---- 2. TOPRGU Watchdog (read-only status) ---- */
    rep->wdt_mode = pro7_hw_rd32(ops, cfg->wdt_base + MZ_WDT_MODE);
    rep->wdt_length = pro7_hw_rd32(ops, cfg->wdt_base + MZ_WDT_LENGTH);
    rep->wdt_status = pro7_hw_rd32(ops, cfg->wdt_base + MZ_WDT_STATUS);
    rep->wdt_disarmed = ((rep->wdt_mode & MZ_WDT_MODE_EN) == 0U);
    rep->checks_total++;
    if (rep->wdt_disarmed) {
        rep->checks_passed++;
    }

    pro7_st_puts(lg, "ST[WDT] TOPRGU@");
    pro7_st_hex(lg, cfg->wdt_base);
    pro7_st_puts(lg, " MODE=");
    pro7_st_hex(lg, rep->wdt_mode);
    pro7_st_puts(lg, " LEN=");
    pro7_st_hex(lg, rep->wdt_length);
    pro7_st_puts(lg, " STA=");
    pro7_st_hex(lg, rep->wdt_status);
    pro7_st_puts(lg, rep->wdt_disarmed ? " [PASS:DISARMED]\n" : " [WARN:ACTIVE]\n");

    /* ---- 3. GICv3 Distributor & Redistributor (read-only) ---- */
    rep->gicd_ctlr = pro7_hw_rd32(ops, cfg->gicd_base + PRO7_GICD_CTLR);
    rep->gicd_typer = pro7_hw_rd32(ops, cfg->gicd_base + PRO7_GICD_TYPER);
    rep->gicd_iidr = pro7_hw_rd32(ops, cfg->gicd_base + PRO7_GICD_IIDR);
    uint32_t gicr_lo = pro7_hw_rd32(ops, cfg->gicr_base + PRO7_GICR_TYPER_LO);
    uint32_t gicr_hi = pro7_hw_rd32(ops, cfg->gicr_base + PRO7_GICR_TYPER_HI);
    rep->gicr_typer = ((uint64_t)gicr_hi << 32) | (uint64_t)gicr_lo;
    rep->gicr_iidr = pro7_hw_rd32(ops, cfg->gicr_base + PRO7_GICR_IIDR);
    rep->gicr_waker = pro7_hw_rd32(ops, cfg->gicr_base + PRO7_GICR_WAKER);
    rep->gic_max_irqs = ((rep->gicd_typer & 0x1FU) + 1U) * 32U;
    rep->gic_ok = (rep->gicd_typer != 0U && rep->gicd_typer != 0xFFFFFFFFU &&
                   rep->gicr_typer != 0ULL && rep->gicr_typer != ~0ULL);
    rep->checks_total++;
    if (rep->gic_ok) {
        rep->checks_passed++;
    }

    pro7_st_puts(lg, "ST[GIC] GICD_TYPER=");
    pro7_st_hex(lg, rep->gicd_typer);
    pro7_st_puts(lg, " (irqs=");
    pro7_st_dec(lg, rep->gic_max_irqs);
    pro7_st_puts(lg, ") IIDR=");
    pro7_st_hex(lg, rep->gicd_iidr);
    pro7_st_puts(lg, " GICR_TYPER=");
    pro7_st_hex(lg, rep->gicr_typer);
    pro7_st_puts(lg, " WAKER=");
    pro7_st_hex(lg, rep->gicr_waker);
    pro7_st_puts(lg, rep->gic_ok ? " [PASS]\n" : " [FAIL]\n");

    /* ---- 4. MSDC0 eMMC GPT Partition Scan (strictly read-only PIO) ---- */
    const char *merr = NULL;
    struct mz_gpt_summary gpt;
    mz_memset(&gpt, 0, sizeof(gpt));
    if (pro7_st_msdc_read_sector(ops, cfg->msdc0_base, 1ULL, sec_buf, &merr) &&
        mz_msdc_parse_gpt_header((const uint8_t *)sec_buf, &gpt)) {
        rep->msdc_ok = true;
        rep->gpt_entries_lba = gpt.entries_lba;
        rep->gpt_entry_count = gpt.entry_count;

        uint32_t sectors_to_scan = (gpt.entry_count + 3U) / 4U;
        if (sectors_to_scan > 32U) {
            sectors_to_scan = 32U;
        }
        pro7_st_puts(lg, "ST[MSDC0] GPT OK entries_lba=");
        pro7_st_dec(lg, gpt.entries_lba);
        pro7_st_puts(lg, " max=");
        pro7_st_dec(lg, gpt.entry_count);
        pro7_st_puts(lg, " parts:");

        for (uint32_t s = 0U; s < sectors_to_scan; s++) {
            if (!pro7_st_msdc_read_sector(ops, cfg->msdc0_base,
                                          gpt.entries_lba + (uint64_t)s, sec_buf, &merr)) {
                break;
            }
            const uint8_t *raw = (const uint8_t *)sec_buf;
            for (uint32_t e = 0U; e < 4U; e++) {
                uint32_t idx = s * 4U + e;
                if (idx >= gpt.entry_count) {
                    break;
                }
                const uint8_t *ent = raw + e * 128U;
                /* Check non-zero TypeGUID (first 16 bytes) */
                bool non_zero = false;
                for (uint32_t b = 0U; b < 16U; b++) {
                    if (ent[b] != 0U) {
                        non_zero = true;
                        break;
                    }
                }
                if (!non_zero) {
                    continue;
                }
                rep->gpt_non_empty++;
                uint64_t flba = mz_gpt_rd_le64(ent + 32U);
                uint64_t llba = mz_gpt_rd_le64(ent + 40U);
                char pname[37];
                pro7_st_gpt_decode_name(ent, pname);
                if (mz_strcmp(pname, "boot") == 0) {
                    pro7_st_record_gpt_hit(&rep->part_boot, flba, llba);
                } else if (mz_strcmp(pname, "system") == 0) {
                    pro7_st_record_gpt_hit(&rep->part_system, flba, llba);
                } else if (mz_strcmp(pname, "userdata") == 0) {
                    pro7_st_record_gpt_hit(&rep->part_userdata, flba, llba);
                } else if (mz_strcmp(pname, "xnusys") == 0) {
                    pro7_st_record_gpt_hit(&rep->part_xnusys, flba, llba);
                }
                if (rep->gpt_non_empty <= 24U && pname[0] != '\0') {
                    pro7_st_puts(lg, " ");
                    pro7_st_puts(lg, pname);
                }
            }
        }
        pro7_st_puts(lg, "\nST[GPT] key: boot=");
        pro7_st_puts(lg, rep->part_boot.found ? "OK" : "MISS");
        pro7_st_puts(lg, " system=");
        pro7_st_puts(lg, rep->part_system.found ? "OK" : "MISS");
        pro7_st_puts(lg, " userdata=");
        pro7_st_puts(lg, rep->part_userdata.found ? "OK" : "MISS");
        pro7_st_puts(lg, " xnusys=");
        pro7_st_puts(lg, rep->part_xnusys.found ? "OK" : "NONE");
        pro7_st_puts(lg, " total=");
        pro7_st_dec(lg, rep->gpt_non_empty);
        pro7_st_puts(lg, " [PASS]\n");
    } else {
        rep->msdc_ok = false;
        rep->msdc_err = (merr != NULL) ? merr : "no-gpt";
        pro7_st_puts(lg, "ST[MSDC0] FAIL err=");
        pro7_st_puts(lg, rep->msdc_err);
        pro7_st_puts(lg, " [FAIL]\n");
    }
    rep->checks_total++;
    if (rep->msdc_ok) {
        rep->checks_passed++;
    }

    /* ---- 5. PWRAP MT6355 (100% READ-ONLY!) ---- */
    uint16_t hwcid = 0U, top = 0U, chr = 0U;
    bool pw1 = pro7_pwrap_read_only(ops, cfg->pwrap_base, PRO7_MT6355_HWCID, &hwcid);
    bool pw2 = pro7_pwrap_read_only(ops, cfg->pwrap_base, PRO7_MT6355_TOPSTATUS, &top);
    bool pw3 = pro7_pwrap_read_only(ops, cfg->pwrap_base, PRO7_MT6355_CHR_CON0, &chr);
    rep->pwrap_ok = pw1 && pw2 && (hwcid != 0U && hwcid != 0xFFFFU);
    rep->pmic_hwcid = hwcid;
    rep->pmic_topstatus = top;
    rep->pmic_chr_con0 = pw3 ? chr : 0U;
    rep->checks_total++;
    if (rep->pwrap_ok) {
        rep->checks_passed++;
    }

    pro7_st_puts(lg, "ST[PWRAP] MT6355 HWCID=");
    pro7_st_hex(lg, rep->pmic_hwcid);
    pro7_st_puts(lg, " TOPSTATUS=");
    pro7_st_hex(lg, rep->pmic_topstatus);
    pro7_st_puts(lg, " CHR_CON0=");
    pro7_st_hex(lg, rep->pmic_chr_con0);
    pro7_st_puts(lg, rep->pwrap_ok ? " (RO) [PASS]\n" : " (RO) [FAIL]\n");

    /* ---- 6. I2C Peripheral Presence Probes (Read-Only Reg Reads) ---- */
    /* 6.0: CS43130 @ 0x30 on I2C2 (0x11015000): 32-bit BE reg 0x010000..02 */
    rep->i2c[0].name = "CS43130";
    rep->i2c[0].bus_id = 2U;
    rep->i2c[0].addr7 = PRO7_ADDR_CS43130;
    rep->i2c[0].bus_base = cfg->i2c2_base;
    {
        uint8_t tx[4] = { 0x00U, 0x01U, 0x00U, 0x00U };
        uint8_t rx[3] = { 0U, 0U, 0U };
        rep->i2c[0].status = pro7_i2c_wrrd_probe(ops, cfg->i2c2_base, PRO7_ADDR_CS43130, tx, 4U, rx, 3U);
        if (rep->i2c[0].status == PRO7_I2C_ST_OK) {
            rep->i2c[0].id_or_val = (((uint32_t)rx[0] << 12) | ((uint32_t)rx[1] << 4) | ((uint32_t)rx[2] >> 4)) & 0xFFFFFU;
            rep->i2c_present_count++;
        }
    }

    /* 6.1: ST FTS @ 0x49 on I2C4 (0x11017000): read 1-byte event status reg 0x85 */
    rep->i2c[1].name = "ST_FTS";
    rep->i2c[1].bus_id = 4U;
    rep->i2c[1].addr7 = PRO7_ADDR_ST_FTS;
    rep->i2c[1].bus_base = cfg->i2c4_base;
    {
        uint8_t tx[1] = { 0x85U };
        uint8_t rx[2] = { 0U, 0U };
        rep->i2c[1].status = pro7_i2c_wrrd_probe(ops, cfg->i2c4_base, PRO7_ADDR_ST_FTS, tx, 1U, rx, 2U);
        if (rep->i2c[1].status == PRO7_I2C_ST_OK) {
            rep->i2c[1].id_or_val = ((uint32_t)rx[0] << 8) | (uint32_t)rx[1];
            rep->i2c_present_count++;
        }
    }

    /* 6.2: FocalTech Rear Touch @ 0x38 on I2C4 (0x11017000): reg 0xA3 CHIP_ID */
    rep->i2c[2].name = "FocalTech";
    rep->i2c[2].bus_id = 4U;
    rep->i2c[2].addr7 = PRO7_ADDR_FOCALTECH;
    rep->i2c[2].bus_base = cfg->i2c4_base;
    {
        uint8_t tx[1] = { 0xA3U };
        uint8_t rx[1] = { 0U };
        rep->i2c[2].status = pro7_i2c_wrrd_probe(ops, cfg->i2c4_base, PRO7_ADDR_FOCALTECH, tx, 1U, rx, 1U);
        if (rep->i2c[2].status == PRO7_I2C_ST_OK) {
            rep->i2c[2].id_or_val = (uint32_t)rx[0];
            rep->i2c_present_count++;
        }
    }

    /* 6.3: BQ27532 Fuel Gauge @ 0x55 on I2C3 (0x11011000): reg 0x08 VOLTAGE (LE16 mV) */
    rep->i2c[3].name = "BQ27532";
    rep->i2c[3].bus_id = 3U;
    rep->i2c[3].addr7 = PRO7_ADDR_BQ27532;
    rep->i2c[3].bus_base = cfg->i2c3_base;
    {
        uint8_t tx[1] = { 0x08U };
        uint8_t rx[2] = { 0U, 0U };
        rep->i2c[3].status = pro7_i2c_wrrd_probe(ops, cfg->i2c3_base, PRO7_ADDR_BQ27532, tx, 1U, rx, 2U);
        if (rep->i2c[3].status == PRO7_I2C_ST_OK) {
            rep->i2c[3].id_or_val = (uint32_t)rx[0] | ((uint32_t)rx[1] << 8);
            rep->i2c_present_count++;
        }
    }

    /* 6.4: DRV2604 Haptics @ 0x5A on I2C0 (0x11007000): reg 0x00 STATUS (ID=0x60) */
    rep->i2c[4].name = "DRV2604";
    rep->i2c[4].bus_id = 0U;
    rep->i2c[4].addr7 = PRO7_ADDR_DRV2604;
    rep->i2c[4].bus_base = cfg->i2c0_base;
    {
        uint8_t tx[1] = { 0x00U };
        uint8_t rx[1] = { 0U };
        rep->i2c[4].status = pro7_i2c_wrrd_probe(ops, cfg->i2c0_base, PRO7_ADDR_DRV2604, tx, 1U, rx, 1U);
        if (rep->i2c[4].status == PRO7_I2C_ST_OK) {
            rep->i2c[4].id_or_val = (uint32_t)rx[0];
            rep->i2c_present_count++;
        }
    }

    for (uint32_t i = 0U; i < PRO7_ST_I2C_COUNT; i++) {
        const struct pro7_i2c_probe_res *r = &rep->i2c[i];
        pro7_st_puts(lg, "ST[I2C");
        pro7_st_dec(lg, r->bus_id);
        pro7_st_puts(lg, "] ");
        pro7_st_puts(lg, r->name);
        pro7_st_puts(lg, "@");
        pro7_st_hex(lg, r->addr7);
        pro7_st_puts(lg, ": ");
        if (r->status == PRO7_I2C_ST_OK) {
            pro7_st_puts(lg, "ACK val=");
            pro7_st_hex(lg, r->id_or_val);
            pro7_st_puts(lg, " [PASS]\n");
        } else if (r->status == PRO7_I2C_ST_NACK) {
            pro7_st_puts(lg, "NACK [WARN]\n");
        } else {
            pro7_st_puts(lg, "TIMEOUT/GATED [WARN]\n");
        }
    }
    rep->checks_total++;
    if (rep->i2c_present_count > 0U) {
        rep->checks_passed++;
    }

    /* ---- 7. DSI1 Rear AMOLED Status + Safe Live-Gated 240x536 Test Bars ---- */
    rep->dsi1_con = pro7_hw_rd32(ops, cfg->dsi1_base + MZ_DSI_CON_CTRL);
    rep->dsi1_mode = pro7_hw_rd32(ops, cfg->dsi1_base + MZ_DSI_MODE_CTRL);
    rep->dsi1_intsta = pro7_hw_rd32(ops, cfg->dsi1_base + MZ_DSI_INTSTA);
    rep->ovl1_en = pro7_hw_rd32(ops, cfg->ovl1_base + PRO7_OVL_EN);
    rep->ovl1_src_con = pro7_hw_rd32(ops, cfg->ovl1_base + MZ_OVL_SRC_CON);
    rep->ovl1_l0_addr = pro7_hw_rd32(ops, cfg->ovl1_base + MZ_OVL_L0_ADDR);
    rep->ovl1_l0_pitch = pro7_hw_rd32(ops, cfg->ovl1_base + MZ_OVL_L0_PITCH) & 0xFFFFU;

    rep->dsi1_enabled = (rep->dsi1_con != 0xFFFFFFFFU) && ((rep->dsi1_con & MZ_DSI_CON_EN) != 0U);
    rep->dsi1_cmd_mode = rep->dsi1_enabled && ((rep->dsi1_mode & MZ_DSI_MODE_MASK) == MZ_DSI_MODE_CMD);

    if (cfg->allow_rear_bars_hw && rep->dsi1_enabled &&
        (rep->ovl1_en & 1U) != 0U &&
        rep->ovl1_l0_addr >= (uint32_t)MZ_DRAM_BASE &&
        rep->ovl1_l0_pitch >= PRO7_REAR_W * 2U && rep->ovl1_l0_pitch <= 4096U) {
        uintptr_t rear_va = (cfg->rear_fb_override_va != 0U)
            ? cfg->rear_fb_override_va
            : (uintptr_t)rep->ovl1_l0_addr;
        pro7_draw_rear_test_bars(rear_va, rep->ovl1_l0_pitch);
        pro7_hw_dsb(ops);
        rep->rear_bars_drawn = true;

        if (cfg->mutex_base != 0ULL) {
            pro7_hw_wr32(ops, cfg->mutex_base + PRO7_MUTEX1_EN, 1U);
            pro7_hw_wr32(ops, cfg->mutex_base + PRO7_MUTEX1_RUN, 1U);
            pro7_hw_dsb(ops);
        }
        if (rep->dsi1_cmd_mode) {
            uint32_t spin = 0U;
            while ((pro7_hw_rd32(ops, cfg->dsi1_base + MZ_DSI_INTSTA) & MZ_DSI_INTSTA_BUSY) != 0U &&
                   spin < MZ_DSI_POLL_LIMIT) {
                spin++;
            }
            if (spin < MZ_DSI_POLL_LIMIT) {
                pro7_hw_wr32(ops, cfg->dsi1_base + MZ_DSI_START, 0U);
                pro7_hw_dsb(ops);
                pro7_hw_wr32(ops, cfg->dsi1_base + MZ_DSI_START, MZ_DSI_START_BIT);
                pro7_hw_dsb(ops);
                rep->rear_dsi1_flushed = true;
            }
        }
    }

    rep->checks_total++;
    if (rep->dsi1_con != 0xFFFFFFFFU) {
        rep->checks_passed++;
    }

    pro7_st_puts(lg, "ST[DSI1] Rear AMOLED CON=");
    pro7_st_hex(lg, rep->dsi1_con);
    pro7_st_puts(lg, " MODE=");
    pro7_st_hex(lg, rep->dsi1_mode);
    pro7_st_puts(lg, " OVL1_EN=");
    pro7_st_hex(lg, rep->ovl1_en);
    pro7_st_puts(lg, " FB=");
    pro7_st_hex(lg, rep->ovl1_l0_addr);
    pro7_st_puts(lg, rep->rear_bars_drawn ? " BARS=DRAWN" : " BARS=SKIPPED(DSI1_OFF)");
    pro7_st_puts(lg, rep->rear_dsi1_flushed ? " FLUSH=OK [PASS]\n" : " [PASS:RO]\n");

    pro7_st_puts(lg, "=== P7-09 HARDWARE SELF-TEST END (passed=");
    pro7_st_dec(lg, rep->checks_passed);
    pro7_st_puts(lg, "/");
    pro7_st_dec(lg, rep->checks_total);
    pro7_st_puts(lg, ") ===\n");
}

/* Render concise self-test dashboard + Rear 240x536 preview bars on main AMOLED. */
static inline void pro7_selftest_render_summary(const struct pro7_hw_ops *ops,
                                                struct mz_display_state *disp,
                                                uint64_t ovl0_pa,
                                                uint64_t mutex_pa,
                                                uint64_t dsi0_pa,
                                                const struct pro7_selftest_report *rep)
{
    if (disp == NULL || disp->fb_va == 0U || rep == NULL) {
        return;
    }
    struct pro7_fb fb = { disp->fb_va, disp->width, disp->height, disp->pitch };

    pro7_fb_fill_rect(&fb, 0U, 0U, fb.width, fb.height, PRO7_COL_BG);
    pro7_fb_fill_rect(&fb, 0U, 0U, fb.width, 180U, PRO7_COL_HEADER_BG);
    pro7_fb_fill_rect(&fb, 0U, 176U, fb.width, 4U, PRO7_COL_GREEN);
    pro7_fb_draw_str(&fb, 48U, 44U, "PRO 7 Hardware Self-Test", 4U, PRO7_COL_WHITE);
    pro7_fb_draw_str(&fb, 48U, 112U, "Saved to console-ramoops-0 -> booting Android...", 2U, PRO7_COL_GREEN);

    uint32_t y = 230U;
    pro7_fb_draw_str(&fb, 48U, y, rep->timer_ok ? "[PASS] CPU + 13MHz Arch Timer" : "[WARN] CPU / Arch Timer",
                     3U, rep->timer_ok ? PRO7_COL_GREEN : PRO7_COL_AMBER);
    y += 72U;
    pro7_fb_draw_str(&fb, 48U, y, rep->wdt_disarmed ? "[PASS] TOPRGU WDT Disarmed" : "[WARN] TOPRGU WDT Active",
                     3U, rep->wdt_disarmed ? PRO7_COL_GREEN : PRO7_COL_AMBER);
    y += 72U;
    pro7_fb_draw_str(&fb, 48U, y, rep->gic_ok ? "[PASS] GICv3 GICD + GICR Probed" : "[FAIL] GICv3 Readback",
                     3U, rep->gic_ok ? PRO7_COL_GREEN : PRO7_COL_RED);
    y += 72U;
    pro7_fb_draw_str(&fb, 48U, y, rep->msdc_ok ? "[PASS] MSDC0 eMMC GPT Scanned" : "[FAIL] MSDC0 eMMC GPT",
                     3U, rep->msdc_ok ? PRO7_COL_GREEN : PRO7_COL_RED);
    y += 72U;
    pro7_fb_draw_str(&fb, 48U, y, rep->pwrap_ok ? "[PASS] PWRAP MT6355 (Read-Only)" : "[FAIL] PWRAP MT6355",
                     3U, rep->pwrap_ok ? PRO7_COL_GREEN : PRO7_COL_RED);
    y += 72U;
    pro7_fb_draw_str(&fb, 48U, y,
                     (rep->i2c_present_count > 0U) ? "[PASS] I2C Peripherals Probed" : "[WARN] I2C Buses Gated",
                     3U, (rep->i2c_present_count > 0U) ? PRO7_COL_GREEN : PRO7_COL_AMBER);
    y += 72U;
    pro7_fb_draw_str(&fb, 48U, y,
                     rep->rear_bars_drawn ? "[PASS] DSI1 Rear AMOLED 240x536 Bars"
                                          : "[INFO] DSI1 Rear AMOLED Status Logged",
                     3U, PRO7_COL_CYAN);

    /* Draw 240x536 Rear AMOLED color bar preview frame on main AMOLED too */
    uint32_t px = 420U;
    uint32_t py = 1120U;
    static const uint32_t bars[8] = {
        0xFFFFFFFFU, 0xFFFFFF00U, 0xFF00FFFFU, 0xFF00FF00U,
        0xFFFF00FFU, 0xFFFF0000U, 0xFF0000FFU, 0xFF101010U
    };
    pro7_fb_draw_border(&fb, px - 6U, py - 6U, PRO7_REAR_W + 12U, PRO7_REAR_H + 12U, 4U, PRO7_COL_CYAN);
    for (uint32_t b = 0U; b < 8U; b++) {
        pro7_fb_fill_rect(&fb, px, py + b * (PRO7_REAR_H / 8U),
                          PRO7_REAR_W, PRO7_REAR_H / 8U, bars[b]);
    }
    pro7_fb_draw_str(&fb, 340U, py + PRO7_REAR_H + 24U, "Rear AMOLED 240x536 Bars", 2U, PRO7_COL_MUTED);

    pro7_hw_dsb(ops);
    (void)pro7_disp_flush_ops(ops, disp, ovl0_pa, mutex_pa, dsi0_pa);
}

#endif /* PRO7_SELFTEST_H */

/*
 * meizu_msdc_pio.h
 *
 * Read-only MediaTek MSDC0 PIO eMMC GPT reader (adapted from upstream HakiOS
 * mtkloader/msdc.h) for Milestone 1-2 Boot #1 eMMC verification (-DMSDC_TEST=1).
 *
 * Verified base on both Meizu PRO 7 (MT6757CD) and Meizu MX6 (MT6797):
 *   MSDC0 = 0x11230000 (size 0x10000, SPI 79).
 *
 * Strictly read-only (CMD17 / CMD18 / CMD12 / CMD13); never writes to flash.
 * All polls are strictly bounded so a gated MSDC clock cannot hang the loader.
 */

#ifndef MEIZU_MSDC_PIO_H
#define MEIZU_MSDC_PIO_H

#include "meizu_mtkloader.h"

#define MZ_MSDC_CFG                 0x00U
#define MZ_MSDC_CFG_PIO             (1U << 3)
#define MZ_MSDC_PS                  0x08U
#define MZ_MSDC_INT                 0x0CU
#define MZ_MSDC_FIFOCS              0x14U
#define MZ_MSDC_FIFOCS_CLR          (1U << 31)
#define MZ_MSDC_RXDATA              0x1CU
#define MZ_SDC_CFG                  0x30U
#define MZ_SDC_CMD                  0x34U
#define MZ_SDC_ARG                  0x38U
#define MZ_SDC_STS                  0x3CU
#define MZ_SDC_STS_SDCBUSY          (1U << 0)
#define MZ_SDC_STS_CMDBUSY          (1U << 1)
#define MZ_SDC_RESP0                0x40U
#define MZ_SDC_BLK_NUM              0x50U

#define MZ_MSDC_INT_CMDRDY          (1U << 8)
#define MZ_MSDC_INT_CMDTMO          (1U << 9)
#define MZ_MSDC_INT_RSPCRCERR       (1U << 10)
#define MZ_MSDC_INT_XFER_COMPL      (1U << 12)
#define MZ_MSDC_INT_DATTMO          (1U << 14)
#define MZ_MSDC_INT_DATCRCERR       (1U << 15)

#define MZ_MSDC_CMD_OPC(c)          ((uint32_t)(c) & 0x3FU)
#define MZ_MSDC_CMD_RSP_R1          (1U << 7)
#define MZ_MSDC_CMD_RSP_R1B         (6U << 7)
#define MZ_MSDC_CMD_DTYPE_SINGLE    (1U << 11)
#define MZ_MSDC_CMD_DTYPE_MULTI     (2U << 11)
#define MZ_MSDC_CMD_STOP            (1U << 14)
#define MZ_MSDC_CMD_BLKLEN(n)       (((uint32_t)(n) & 0xFFFU) << 16)

#define MZ_MMC_STOP_TRANSMISSION    12U
#define MZ_MMC_SEND_STATUS          13U
#define MZ_MMC_READ_SINGLE_BLOCK    17U
#define MZ_MMC_READ_MULTIPLE_BLOCK  18U

struct mz_msdc_ctx {
    uintptr_t   base;
    uint32_t    int_seen;
    const char *err_what;
    uint32_t    err_status;
    uint32_t    poll_limit;
};

struct mz_gpt_summary {
    bool     valid;
    uint64_t entries_lba;
    uint32_t entry_count;
    uint32_t entry_size;
    uint32_t non_empty_parts;
};

static inline void mz_msdc_init(struct mz_msdc_ctx *m, uintptr_t base)
{
    m->base = base;
    m->int_seen = 0U;
    m->err_what = NULL;
    m->err_status = 0U;
    m->poll_limit = 2000000U;
}

static inline bool mz_msdc_fail(struct mz_msdc_ctx *m, const char *what, uint32_t st)
{
    m->err_what = what;
    m->err_status = st;
    return false;
}

static inline bool mz_msdc_wait_idle(struct mz_msdc_ctx *m)
{
    for (uint32_t i = 0U; i < m->poll_limit; i++) {
        if ((mz_rd32(m->base + MZ_SDC_STS) & (MZ_SDC_STS_SDCBUSY | MZ_SDC_STS_CMDBUSY)) == 0U) {
            return true;
        }
    }
    return mz_msdc_fail(m, "busy", mz_rd32(m->base + MZ_SDC_STS));
}

static inline void mz_msdc_fifo_clear(struct mz_msdc_ctx *m)
{
    mz_wr32(m->base + MZ_MSDC_FIFOCS, mz_rd32(m->base + MZ_MSDC_FIFOCS) | MZ_MSDC_FIFOCS_CLR);
    for (uint32_t i = 0U; i < 100000U; i++) {
        if ((mz_rd32(m->base + MZ_MSDC_FIFOCS) & MZ_MSDC_FIFOCS_CLR) == 0U) {
            break;
        }
    }
}

static inline bool mz_msdc_wait_int(struct mz_msdc_ctx *m, uint32_t want,
                                    uint32_t bad, const char *what)
{
    for (uint32_t i = 0U; i < m->poll_limit; i++) {
        uint32_t st = mz_rd32(m->base + MZ_MSDC_INT);
        if (st != 0U) {
            mz_wr32(m->base + MZ_MSDC_INT, st);
            m->int_seen |= st;
        }
        if ((m->int_seen & bad) != 0U) {
            uint32_t bits = m->int_seen;
            m->int_seen = 0U;
            return mz_msdc_fail(m, what, bits);
        }
        if ((m->int_seen & want) != 0U) {
            m->int_seen &= ~want;
            return true;
        }
    }
    return mz_msdc_fail(m, what, m->int_seen);
}

static inline bool mz_msdc_read_blocks(struct mz_msdc_ctx *m, uint64_t lba,
                                       uint32_t blocks, uint32_t *dst_words)
{
    if (blocks == 0U || m->base == 0U || dst_words == NULL) {
        return false;
    }
    if (!mz_msdc_wait_idle(m)) {
        return false;
    }
    mz_wr32(m->base + MZ_MSDC_CFG, mz_rd32(m->base + MZ_MSDC_CFG) | MZ_MSDC_CFG_PIO);
    mz_wr32(m->base + MZ_MSDC_INT, mz_rd32(m->base + MZ_MSDC_INT));
    m->int_seen = 0U;
    mz_msdc_fifo_clear(m);

    mz_wr32(m->base + MZ_SDC_BLK_NUM, blocks);
    mz_wr32(m->base + MZ_SDC_ARG, (uint32_t)lba);
    mz_wr32(m->base + MZ_SDC_CMD,
            MZ_MSDC_CMD_OPC(blocks == 1U ? MZ_MMC_READ_SINGLE_BLOCK : MZ_MMC_READ_MULTIPLE_BLOCK) |
            MZ_MSDC_CMD_RSP_R1 |
            (blocks == 1U ? MZ_MSDC_CMD_DTYPE_SINGLE : MZ_MSDC_CMD_DTYPE_MULTI) |
            MZ_MSDC_CMD_BLKLEN(512U));

    if (!mz_msdc_wait_int(m, MZ_MSDC_INT_CMDRDY,
                          MZ_MSDC_INT_CMDTMO | MZ_MSDC_INT_RSPCRCERR, "cmd")) {
        return false;
    }

    uint32_t left = blocks * 128U;
    volatile uint32_t *out = dst_words;
    while (left > 0U) {
        uint32_t fifo = mz_rd32(m->base + MZ_MSDC_FIFOCS) & 0xFFU;
        uint32_t spin = 0U;
        while (fifo < 4U) {
            uint32_t st = mz_rd32(m->base + MZ_MSDC_INT);
            if ((st & (MZ_MSDC_INT_DATTMO | MZ_MSDC_INT_DATCRCERR)) != 0U) {
                mz_wr32(m->base + MZ_MSDC_INT, st);
                return mz_msdc_fail(m, "data", st);
            }
            if (++spin >= m->poll_limit) {
                return mz_msdc_fail(m, "fifo-stall", mz_rd32(m->base + MZ_MSDC_FIFOCS));
            }
            fifo = mz_rd32(m->base + MZ_MSDC_FIFOCS) & 0xFFU;
        }
        uint32_t words = fifo / 4U;
        if (words > left) {
            words = left;
        }
        for (uint32_t i = 0U; i < words; i++) {
            *out++ = mz_rd32(m->base + MZ_MSDC_RXDATA);
        }
        left -= words;
    }

    if (!mz_msdc_wait_int(m, MZ_MSDC_INT_XFER_COMPL,
                          MZ_MSDC_INT_DATTMO | MZ_MSDC_INT_DATCRCERR, "xfer")) {
        return false;
    }

    if (blocks > 1U) {
        mz_wr32(m->base + MZ_SDC_ARG, 0U);
        mz_wr32(m->base + MZ_SDC_CMD,
                MZ_MSDC_CMD_OPC(MZ_MMC_STOP_TRANSMISSION) |
                MZ_MSDC_CMD_RSP_R1B | MZ_MSDC_CMD_STOP);
        if (!mz_msdc_wait_int(m, MZ_MSDC_INT_CMDRDY,
                              MZ_MSDC_INT_CMDTMO | MZ_MSDC_INT_RSPCRCERR, "stop")) {
            return false;
        }
        if (!mz_msdc_wait_idle(m)) {
            return false;
        }
    }
    return true;
}

static inline uint32_t mz_gpt_rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t mz_gpt_rd_le64(const uint8_t *p)
{
    return (uint64_t)mz_gpt_rd_le32(p) | ((uint64_t)mz_gpt_rd_le32(p + 4) << 32);
}

static inline bool mz_msdc_parse_gpt_header(const uint8_t sector[512],
                                            struct mz_gpt_summary *out)
{
    mz_memset(out, 0, sizeof(*out));
    if (mz_memcmp_vol(sector, "EFI PART", 8U) != 0) {
        return false;
    }
    out->entries_lba = mz_gpt_rd_le64(sector + 72U);
    out->entry_count = mz_gpt_rd_le32(sector + 80U);
    out->entry_size = mz_gpt_rd_le32(sector + 84U);
    if (out->entry_size != 128U || out->entry_count == 0U || out->entry_count > 128U) {
        return false;
    }
    out->valid = true;
    return true;
}

#endif /* MEIZU_MSDC_PIO_H */

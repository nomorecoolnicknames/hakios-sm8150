/*
 * mtk_meizu_msdc_logic.h — MediaTek MSDC0 (0x11230000) eMMC 5.1 Storage Logic
 *
 * Pure freestanding C11 header (-DKERNEL and host -std=c11 -Wpedantic -Werror)
 * for Meizu PRO 7 (MT6757CD) & Meizu MX6 (MT6797), adapted from upstream
 * HakiOS redwood_emmc.c / mtkloader/msdc.h (MT6768) and verified against
 * real stock DTBs and vendor Linux MSDC drivers:
 *   - PRO 7  (MT6757CD): pro7s-kernel-lts44/drivers/mmc/host/mediatek/mt6757/{msdc_reg.h,mtk_sd.h,sd.c}
 *   - MX6    (MT6797):   meizu_mx6_m95/kernel/m685/drivers/mmc/host/mediatek/mt6797/{msdc_reg.h,mt_sd.h,sd.c}
 *   - X6826B (MT6768):   wt-upstream-main (remotes/upstream/mtk) bsd/dev/redwood_emmc.c, mtkloader/msdc.h
 *
 * SAFETY CONTRACT:
 *   - All hardware eMMC write paths are DISABLED by default (write_enabled = false).
 *   - Day-1 operation is Read-Only hardware + volatile DRAM RAM-COW overlay (meizu_emmc_ramcow).
 *   - Real eMMC writes require BOTH explicit opt-in (write_enabled = true) AND
 *     strict GPT partition-bounds + critical-partition denylist validation.
 */
#ifndef MTK_MEIZU_MSDC_LOGIC_H
#define MTK_MEIZU_MSDC_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* =========================================================================
 * 1. Error & Status Codes (Freestanding, zero POSIX <errno.h> dependency)
 * ========================================================================= */

#define MTK_MSDC_OK             0
#define MTK_MSDC_ERR_INVAL     (-1)
#define MTK_MSDC_ERR_BUSY      (-2)
#define MTK_MSDC_ERR_TIMEOUT   (-3)
#define MTK_MSDC_ERR_CRC       (-4)
#define MTK_MSDC_ERR_IO        (-5)
#define MTK_MSDC_ERR_RO        (-6)   /* Hardware writes disabled (default safe RO) */
#define MTK_MSDC_ERR_PROTECTED (-7)   /* Critical Android partition / GPT denylist */
#define MTK_MSDC_ERR_RANGE     (-8)   /* LBA or transfer out of partition bounds */
#define MTK_MSDC_ERR_PA_RANGE  (-9)   /* DMA physical address exceeds SoC cap */
#define MTK_MSDC_ERR_GPT       (-10)  /* Invalid protective MBR, GPT header, or CRC32 */
#define MTK_MSDC_ERR_NOENT     (-11)  /* Partition not found in GPT */
#define MTK_MSDC_ERR_NOMEM     (-12)  /* Allocator returned NULL */
#define MTK_MSDC_ERR_NOSPC     (-13)  /* RAM-COW DRAM budget exhausted */

/* =========================================================================
 * 2. SoC Profiles & Verified MSDC0 Register Map (0x11230000)
 *
 * Register audit summary (MT6768 vs MT6757CD vs MT6797):
 *   - Base PA: 0x11230000 (size 0x10000 in PRO7S/MX6 DTBs; 0x1000 covers all
 *     MSDC0 + eMMC5.0/5.1 + CMDQ registers).
 *   - IRQ: GIC SPI 0x4f (79 -> GIC INTID 111), active-low level (0x08) on both
 *     PRO 7 (pro7s-stock-boot-dtb.dts:30) and MX6 (mx6-stock-boot-dtb.dts:35).
 *   - Core offsets 0x00..0x60, 0x70..0x224: 100% IDENTICAL across all three SoCs.
 *   - Delta #1: 0x64 (SDC_CMD_STS) exists on MT6757CD (msdc_reg.h:41) but NOT on
 *     MT6797 (msdc_reg.h:51-52 jumps 0x60 -> 0x70).
 *   - Delta #2: 0x228 is EMMC50_BLOCK_LENGTH on MT6797 (msdc_reg.h:99, bits [8:0])
 *     vs expanded SDC_FIFO_CFG on MT6757CD (msdc_reg.h:89, adds bits [27:16]).
 *   - Delta #3: 0x234..0x264 and 0x500..0x514 (eMMC 5.1 HW CMDQ) exist on
 *     MT6757CD (msdc_reg.h:115-133) but NOT on MT6797.
 *   - Delta #4: MSDC_CFG[31:28] adds DVFS_HW(28), BW_SEL(29), RE_TRIG(31) on
 *     MT6757CD (MT6797 only has DVFS_EN(30)). Always RMW only MSDC_CFG_PIO!
 *   - Delta #5: SDC_CFG[14:2] adds WRDTOC on MT6757CD (absent on MT6797). Never
 *     overwrite SDC_CFG in zero-reinit mode; preserve LK's HS200/HS400 config.
 *   - Delta #6: SDC_CMD[9:7] R1b encoding is 7u << 7 on both MT6757CD (sd.c:138)
 *     and MT6797 (sd.c:233). Upstream redwood_emmc.c:64 used 6u << 7 (R6, works
 *     only for read-only CMD12 because wait_idle() follows). We use 7u << 7.
 *   - Delta #7: 36-bit DMA addressing (MSDC_DMA_SA_HIGH @ 0x8C, GPD/BD ptrh4 &
 *     nexth4). Both SoCs define 0x8C and descriptor high-4-bit fields, but
 *     MT6757CD sd.c actively programs 36-bit PA (lines 155, 2950, 3029, 5258),
 *     while MT6797 sd.c truncates to 32-bit PA (lines 250, 2747, 2825, 5250).
 *     We enforce 32-bit (<4 GiB) PA on MT6797 and 36-bit (<64 GiB) on MT6757CD/MT6768.
 * ========================================================================= */

#define MTK_MSDC0_PHYS          0x11230000ULL
#define MTK_MSDC0_REG_SIZE      0x10000u       /* DTB reg size = 64 KiB */
#define MTK_MSDC0_MAP_SIZE      0x1000u        /* Minimum MMIO mapping for all MSDC0 regs */
#define MTK_MSDC0_GIC_SPI       0x4fu          /* SPI 79 -> GIC IRQ 111 on MT6757CD & MT6797 */

#define MTK_MSDC_SECTOR_SIZE    512u
#define MTK_MSDC_FIFO_SZ        128u           /* 128 bytes (32 x u32) on MT6757CD & MT6797 */
#define MTK_MSDC_MAX_BLOCKS     256u           /* 128 KiB per command (matches redwood_emmc.c) */
#define MTK_MSDC_BD_MAX_LEN     0x00ffffffu    /* 24-bit buflen in MT6757CD/MT6797 GPD/BD */
#define MTK_MSDC_GPD_COUNT      2u             /* Mandatory 1 active GPD + 1 null terminator GPD */

typedef enum {
	MTK_MSDC_SOC_MT6757CD = 0, /* Meizu PRO 7: 36-bit DMA, SDC_CMD_STS, SDC_FIFO_CFG, CMDQ */
	MTK_MSDC_SOC_MT6797   = 1, /* Meizu MX6:   32-bit safe DMA cap, EMMC50_BLOCK_LENGTH */
	MTK_MSDC_SOC_MT6768   = 2  /* Upstream HakiOS X6826B reference: 36-bit DMA */
} mtk_msdc_soc_t;

/* Core MSDC / SDC / DMA Register Offsets (common to MT6768, MT6757CD, MT6797) */
#define MTK_MSDC_CFG            0x00u
#define MTK_MSDC_IOCON          0x04u
#define MTK_MSDC_PS             0x08u
#define MTK_MSDC_INT            0x0cu
#define MTK_MSDC_INTEN          0x10u
#define MTK_MSDC_FIFOCS         0x14u
#define MTK_MSDC_TXDATA         0x18u
#define MTK_MSDC_RXDATA         0x1cu

#define MTK_SDC_CFG             0x30u
#define MTK_SDC_CMD             0x34u
#define MTK_SDC_ARG             0x38u
#define MTK_SDC_STS             0x3cu
#define MTK_SDC_RESP0           0x40u
#define MTK_SDC_RESP1           0x44u
#define MTK_SDC_RESP2           0x48u
#define MTK_SDC_RESP3           0x4cu
#define MTK_SDC_BLK_NUM         0x50u
#define MTK_SDC_VOL_CHG         0x54u
#define MTK_SDC_CSTS            0x58u
#define MTK_SDC_CSTS_EN         0x5cu
#define MTK_SDC_DCRC_STS        0x60u
#define MTK_SDC_CMD_STS         0x64u /* MT6757CD only; reserved/absent on MT6797 */

#define MTK_EMMC_CFG0           0x70u
#define MTK_EMMC_CFG1           0x74u
#define MTK_EMMC_STS            0x78u
#define MTK_EMMC_IOCON          0x7cu
#define MTK_SDC_ACMD_RESP       0x80u
#define MTK_SDC_ACMD19_TRG      0x84u
#define MTK_SDC_ACMD19_STS      0x88u

#define MTK_MSDC_DMA_SA_HIGH    0x8cu /* High 4 bits [35:32] of DMA SA (active on MT6757CD) */
#define MTK_MSDC_DMA_SA         0x90u /* Low 32 bits [31:0] of DMA SA / GPD PA */
#define MTK_MSDC_DMA_CA         0x94u /* Current DMA address (RO) */
#define MTK_MSDC_DMA_CTRL       0x98u
#define MTK_MSDC_DMA_CFG        0x9cu
#define MTK_MSDC_DBG_SEL        0xa0u
#define MTK_MSDC_DBG_OUT        0xa4u
#define MTK_MSDC_DMA_LEN        0xa8u /* Basic DMA transfer length */

#define MTK_MSDC_PATCH_BIT0     0xb0u
#define MTK_MSDC_PATCH_BIT1     0xb4u
#define MTK_MSDC_PATCH_BIT2     0xb8u
#define MTK_MSDC_PAD_TUNE0      0xf0u
#define MTK_MSDC_PAD_TUNE1      0xf4u
#define MTK_MSDC_VERSION        0x114u
#define MTK_MSDC_ECO_VER        0x118u
#define MTK_EMMC51_CFG0         0x204u
#define MTK_EMMC50_CFG0         0x208u
#define MTK_EMMC50_CFG1         0x20cu
#define MTK_EMMC50_CFG2         0x21cu
#define MTK_EMMC50_CFG3         0x220u
#define MTK_EMMC50_CFG4         0x224u
#define MTK_SDC_FIFO_CFG        0x228u /* MT6757CD: SDC_FIFO_CFG; MT6797: EMMC50_BLOCK_LENGTH */

/* MSDC_CFG (0x00) bits */
#define MTK_MSDC_CFG_MODE       (1u << 0)
#define MTK_MSDC_CFG_CKPDN      (1u << 1)
#define MTK_MSDC_CFG_RST        (1u << 2)
#define MTK_MSDC_CFG_PIO        (1u << 3)
#define MTK_MSDC_CFG_CKSTB      (1u << 7)

/* MSDC_INT (0x0c) & MSDC_INTEN (0x10) W1C status bits */
#define MTK_MSDC_INT_ACMDRDY    (1u << 3)
#define MTK_MSDC_INT_ACMDTMO    (1u << 4)
#define MTK_MSDC_INT_ACMDCRCERR (1u << 5)
#define MTK_MSDC_INT_DMAQ_EMPTY (1u << 6)
#define MTK_MSDC_INT_CMDRDY     (1u << 8)
#define MTK_MSDC_INT_CMDTMO     (1u << 9)
#define MTK_MSDC_INT_RSPCRCERR  (1u << 10)
#define MTK_MSDC_INT_CSTA       (1u << 11)
#define MTK_MSDC_INT_XFER_COMPL (1u << 12)
#define MTK_MSDC_INT_DXFER_DONE (1u << 13)
#define MTK_MSDC_INT_DATTMO     (1u << 14)
#define MTK_MSDC_INT_DATCRCERR  (1u << 15)
#define MTK_MSDC_INT_BDCSERR    (1u << 17)
#define MTK_MSDC_INT_GPDCSERR   (1u << 18)
#define MTK_MSDC_INT_DMAPRO     (1u << 19)
#define MTK_MSDC_INT_AXI_ERR    (1u << 23)

#define MTK_MSDC_INT_CMD_ERR    (MTK_MSDC_INT_CMDTMO | MTK_MSDC_INT_RSPCRCERR)
#define MTK_MSDC_INT_DAT_ERR    (MTK_MSDC_INT_DATTMO | MTK_MSDC_INT_DATCRCERR)
#define MTK_MSDC_INT_DMA_ERR    (MTK_MSDC_INT_BDCSERR | MTK_MSDC_INT_GPDCSERR | \
                                 MTK_MSDC_INT_DMAPRO | MTK_MSDC_INT_AXI_ERR)

/* MSDC_FIFOCS (0x14) */
#define MTK_MSDC_FIFOCS_RXCNT(v) ((uint32_t)(v) & 0xffu)
#define MTK_MSDC_FIFOCS_TXCNT(v) (((uint32_t)(v) >> 16) & 0xffu)
#define MTK_MSDC_FIFOCS_CLR      (1u << 31)

/* SDC_CMD (0x34) */
#define MTK_MSDC_CMD_OPC(c)       ((uint32_t)(c) & 0x3fu)
#define MTK_MSDC_CMD_RSP_NONE     (0u << 7)
#define MTK_MSDC_CMD_RSP_R1       (1u << 7)
#define MTK_MSDC_CMD_RSP_R2       (2u << 7)
#define MTK_MSDC_CMD_RSP_R3       (3u << 7)
#define MTK_MSDC_CMD_RSP_R1B      (7u << 7) /* Verified MT6757CD sd.c:138 & MT6797 sd.c:233 */
#define MTK_MSDC_CMD_DTYPE_SINGLE (1u << 11)
#define MTK_MSDC_CMD_DTYPE_MULTI  (2u << 11)
#define MTK_MSDC_CMD_RW_WRITE     (1u << 13)
#define MTK_MSDC_CMD_STOP         (1u << 14)
#define MTK_MSDC_CMD_BLKLEN(n)    (((uint32_t)(n) & 0xfffu) << 16)
#define MTK_MSDC_CMD_AUTOCMD12    (1u << 28)

/* MMC opcodes */
#define MTK_MMC_CMD_STOP_XFER     12u
#define MTK_MMC_CMD_SEND_STATUS   13u
#define MTK_MMC_CMD_READ_SINGLE   17u
#define MTK_MMC_CMD_READ_MULTI    18u
#define MTK_MMC_CMD_WRITE_SINGLE  24u
#define MTK_MMC_CMD_WRITE_MULTI   25u

/* SDC_STS (0x3c) */
#define MTK_SDC_STS_SDCBUSY       (1u << 0)
#define MTK_SDC_STS_CMDBUSY       (1u << 1)
#define MTK_SDC_STS_BUSY          (MTK_SDC_STS_SDCBUSY | MTK_SDC_STS_CMDBUSY)
#define MTK_SDC_STS_CMD_WR_BUSY   (1u << 16)
#define MTK_SDC_STS_SWR_COMPL     (1u << 31)

/* MSDC_DMA_SA_HIGH (0x8c) */
#define MTK_MSDC_DMA_SA_HIGH_MASK 0x0fu

/* MSDC_DMA_CTRL (0x98) */
#define MTK_MSDC_DMA_CTRL_START     (1u << 0)
#define MTK_MSDC_DMA_CTRL_STOP      (1u << 1)
#define MTK_MSDC_DMA_CTRL_RESUME    (1u << 2)
#define MTK_MSDC_DMA_CTRL_MODE_DESC (1u << 8)  /* 0=basic DMA, 1=GPD/BD descriptor DMA */
#define MTK_MSDC_DMA_CTRL_LASTBUF   (1u << 10)
#define MTK_MSDC_DMA_CTRL_BURST_64B (6u << 12) /* 64-byte AXI burst (burstsz = 6) */
#define MTK_MSDC_DMA_CTRL_BURST_MASK (7u << 12)

/* MSDC_DMA_CFG (0x9c) */
#define MTK_MSDC_DMA_CFG_STS        (1u << 0)  /* 1 = DMA engine active */
#define MTK_MSDC_DMA_CFG_DECSEN     (1u << 1)  /* 1 = enable descriptor checksum check */
#define MTK_MSDC_DMA_CFG_CS12B      (1u << 16) /* 0 = 16-byte checksum (MT6757/MT6797), 1 = 12B */

/* MSDC_PATCH_BIT2 (0xb8) */
#define MTK_MSDC_PB2_ENHANCEGPD     (1u << 0)
#define MTK_MSDC_PB2_SUPPORT64G     (1u << 1)

/* =========================================================================
 * 3. Portable Little-Endian Helpers
 * ========================================================================= */

static inline uint16_t
mtk_le16_load(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
mtk_le32_load(const uint8_t *p)
{
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static inline uint64_t
mtk_le64_load(const uint8_t *p)
{
	return (uint64_t)mtk_le32_load(p) |
	       ((uint64_t)mtk_le32_load(p + 4) << 32);
}

static inline void
mtk_le32_store(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* =========================================================================
 * 4. MMIO Abstraction & Stage-1 Zero-Reinit Polled PIO Engine
 * ========================================================================= */

typedef struct {
	uint32_t (*rd32)(void *ctx, uint32_t offset);
	void (*wr32)(void *ctx, uint32_t offset, uint32_t value);
} mtk_msdc_mmio_ops_t;

typedef struct {
	mtk_msdc_mmio_ops_t ops;
	void *mmio_ctx;
	mtk_msdc_soc_t soc;

	/* Sticky W1C interrupt accumulator (prevents losing XFER_COMPL during CMDRDY wait) */
	uint32_t int_seen;

	/* Spin limits (register reads; host tests may use smaller bounds) */
	uint32_t idle_spin_limit;
	uint32_t int_spin_limit;
	uint32_t fifo_spin_limit;

	/* Hardware write gate: MUST remain false unless explicitly unlocked by caller */
	bool write_enabled;

	/* Last error diagnostics */
	int last_err;
	const char *last_what;
	uint32_t last_status;

	/* Telemetry counters */
	uint64_t reads;
	uint64_t read_blocks;
	uint64_t writes;
	uint64_t write_blocks;
	uint64_t errors;
	uint64_t retries;
} mtk_msdc_ctrl_t;

static inline void
mtk_msdc_ctrl_init(mtk_msdc_ctrl_t *c, mtk_msdc_soc_t soc,
                   mtk_msdc_mmio_ops_t ops, void *mmio_ctx)
{
	memset(c, 0, sizeof(*c));
	c->ops = ops;
	c->mmio_ctx = mmio_ctx;
	c->soc = soc;
	c->idle_spin_limit = 2000000u;
	c->int_spin_limit = 20000000u;
	c->fifo_spin_limit = 20000000u;
	c->write_enabled = false; /* SAFE DEFAULT: strictly read-only */
}

static inline uint32_t
mtk_msdc_rd32(const mtk_msdc_ctrl_t *c, uint32_t off)
{
	return c->ops.rd32(c->mmio_ctx, off);
}

static inline void
mtk_msdc_wr32(const mtk_msdc_ctrl_t *c, uint32_t off, uint32_t val)
{
	c->ops.wr32(c->mmio_ctx, off, val);
}

static inline int
mtk_msdc_fail(mtk_msdc_ctrl_t *c, int err, const char *what, uint32_t status)
{
	c->last_err = err;
	c->last_what = what;
	c->last_status = status;
	return err;
}

static inline int
mtk_msdc_wait_idle(mtk_msdc_ctrl_t *c)
{
	for (uint32_t i = 0; i < c->idle_spin_limit; i++) {
		if ((mtk_msdc_rd32(c, MTK_SDC_STS) & MTK_SDC_STS_BUSY) == 0u) {
			return MTK_MSDC_OK;
		}
	}
	return mtk_msdc_fail(c, MTK_MSDC_ERR_BUSY, "controller busy",
	                     mtk_msdc_rd32(c, MTK_SDC_STS));
}

static inline void
mtk_msdc_fifo_clear(mtk_msdc_ctrl_t *c)
{
	uint32_t v = mtk_msdc_rd32(c, MTK_MSDC_FIFOCS);
	mtk_msdc_wr32(c, MTK_MSDC_FIFOCS, v | MTK_MSDC_FIFOCS_CLR);
	for (uint32_t i = 0; i < 100000u; i++) {
		if ((mtk_msdc_rd32(c, MTK_MSDC_FIFOCS) & MTK_MSDC_FIFOCS_CLR) == 0u) {
			break;
		}
	}
}

/*
 * Zero-reinit PIO mode entry: preserves LK's HS200/HS400 clock, bus width,
 * and pad tuning; touches ONLY MSDC_CFG_PIO, clears stale W1C interrupts,
 * and flushes FIFO.
 */
static inline void
mtk_msdc_pio_prepare(mtk_msdc_ctrl_t *c)
{
	uint32_t cfg = mtk_msdc_rd32(c, MTK_MSDC_CFG);
	mtk_msdc_wr32(c, MTK_MSDC_CFG, cfg | MTK_MSDC_CFG_PIO);
	uint32_t stale = mtk_msdc_rd32(c, MTK_MSDC_INT);
	if (stale != 0u) {
		mtk_msdc_wr32(c, MTK_MSDC_INT, stale);
	}
	c->int_seen = 0u;
	mtk_msdc_fifo_clear(c);
}

static inline int
mtk_msdc_wait_int(mtk_msdc_ctrl_t *c, uint32_t want, uint32_t bad, const char *what)
{
	for (uint32_t i = 0; i < c->int_spin_limit; i++) {
		uint32_t st = mtk_msdc_rd32(c, MTK_MSDC_INT);
		if (st != 0u) {
			mtk_msdc_wr32(c, MTK_MSDC_INT, st);
			c->int_seen |= st;
		}
		if ((c->int_seen & bad) != 0u) {
			uint32_t bits = c->int_seen;
			c->int_seen = 0u;
			int err = ((bits & (MTK_MSDC_INT_RSPCRCERR | MTK_MSDC_INT_DATCRCERR)) != 0u)
			          ? MTK_MSDC_ERR_CRC
			          : ((bits & (MTK_MSDC_INT_CMDTMO | MTK_MSDC_INT_DATTMO)) != 0u)
			            ? MTK_MSDC_ERR_TIMEOUT
			            : MTK_MSDC_ERR_IO;
			return mtk_msdc_fail(c, err, what, bits);
		}
		if ((c->int_seen & want) != 0u) {
			c->int_seen &= ~want;
			return MTK_MSDC_OK;
		}
	}
	return mtk_msdc_fail(c, MTK_MSDC_ERR_TIMEOUT, what, c->int_seen);
}

static inline int
mtk_msdc_send_stop(mtk_msdc_ctrl_t *c)
{
	mtk_msdc_wr32(c, MTK_SDC_ARG, 0u);
	mtk_msdc_wr32(c, MTK_SDC_CMD,
	              MTK_MSDC_CMD_OPC(MTK_MMC_CMD_STOP_XFER) |
	              MTK_MSDC_CMD_RSP_R1B |
	              MTK_MSDC_CMD_STOP);
	int rc = mtk_msdc_wait_int(c, MTK_MSDC_INT_CMDRDY, MTK_MSDC_INT_CMD_ERR, "cmd12 stop");
	if (rc != MTK_MSDC_OK) {
		return rc;
	}
	return mtk_msdc_wait_idle(c);
}

static inline void
mtk_msdc_recover(mtk_msdc_ctrl_t *c)
{
	mtk_msdc_pio_prepare(c);
	(void)mtk_msdc_send_stop(c);
	mtk_msdc_fifo_clear(c);
}

/*
 * Stage-1 Polled PIO Read (CMD17 single / CMD18 multi + CMD12 stop).
 * Reads `blocks` 512-byte sectors starting at `lba` into `dst`.
 */
static inline int
mtk_msdc_pio_read_blocks(mtk_msdc_ctrl_t *c, uint64_t lba, uint32_t blocks, uint8_t *dst)
{
	if (c == NULL || dst == NULL || blocks == 0u || blocks > MTK_MSDC_MAX_BLOCKS) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (lba > 0xffffffffULL) {
		return MTK_MSDC_ERR_RANGE;
	}

	int rc = mtk_msdc_wait_idle(c);
	if (rc != MTK_MSDC_OK) {
		return rc;
	}

	mtk_msdc_pio_prepare(c);
	mtk_msdc_wr32(c, MTK_SDC_BLK_NUM, blocks);
	mtk_msdc_wr32(c, MTK_SDC_ARG, (uint32_t)lba);
	mtk_msdc_wr32(c, MTK_SDC_CMD,
	              MTK_MSDC_CMD_OPC(blocks == 1u ? MTK_MMC_CMD_READ_SINGLE : MTK_MMC_CMD_READ_MULTI) |
	              MTK_MSDC_CMD_RSP_R1 |
	              (blocks == 1u ? MTK_MSDC_CMD_DTYPE_SINGLE : MTK_MSDC_CMD_DTYPE_MULTI) |
	              MTK_MSDC_CMD_BLKLEN(MTK_MSDC_SECTOR_SIZE));

	rc = mtk_msdc_wait_int(c, MTK_MSDC_INT_CMDRDY, MTK_MSDC_INT_CMD_ERR, "read cmd");
	if (rc != MTK_MSDC_OK) {
		return rc;
	}

	uint32_t words_left = blocks * (MTK_MSDC_SECTOR_SIZE / 4u);
	uint8_t *out = dst;
	while (words_left > 0u) {
		uint32_t rxcnt = MTK_MSDC_FIFOCS_RXCNT(mtk_msdc_rd32(c, MTK_MSDC_FIFOCS));
		uint32_t spin = 0u;
		while (rxcnt < 4u) {
			uint32_t st = mtk_msdc_rd32(c, MTK_MSDC_INT);
			if (st != 0u) {
				mtk_msdc_wr32(c, MTK_MSDC_INT, st);
				c->int_seen |= st;
			}
			if ((c->int_seen & MTK_MSDC_INT_DAT_ERR) != 0u) {
				uint32_t bits = c->int_seen;
				c->int_seen = 0u;
				if (blocks > 1u) {
					(void)mtk_msdc_send_stop(c);
				}
				return mtk_msdc_fail(c,
				                     (bits & MTK_MSDC_INT_DATCRCERR) ? MTK_MSDC_ERR_CRC : MTK_MSDC_ERR_TIMEOUT,
				                     "read data", bits);
			}
			if (++spin > c->fifo_spin_limit) {
				if (blocks > 1u) {
					(void)mtk_msdc_send_stop(c);
				}
				return mtk_msdc_fail(c, MTK_MSDC_ERR_TIMEOUT, "read fifo stall",
				                     mtk_msdc_rd32(c, MTK_MSDC_FIFOCS));
			}
			rxcnt = MTK_MSDC_FIFOCS_RXCNT(mtk_msdc_rd32(c, MTK_MSDC_FIFOCS));
		}

		uint32_t words = rxcnt / 4u;
		if (words > words_left) {
			words = words_left;
		}
		for (uint32_t i = 0; i < words; i++) {
			uint32_t w = mtk_msdc_rd32(c, MTK_MSDC_RXDATA);
			mtk_le32_store(out, w);
			out += 4;
		}
		words_left -= words;
	}

	rc = mtk_msdc_wait_int(c, MTK_MSDC_INT_XFER_COMPL, MTK_MSDC_INT_DAT_ERR, "read xfer end");
	if (rc != MTK_MSDC_OK) {
		if (blocks > 1u) {
			(void)mtk_msdc_send_stop(c);
		}
		return rc;
	}

	if (blocks > 1u) {
		rc = mtk_msdc_send_stop(c);
		if (rc != MTK_MSDC_OK) {
			return rc;
		}
	}

	c->reads++;
	c->read_blocks += blocks;
	return MTK_MSDC_OK;
}

static inline int
mtk_msdc_pio_read_retrying(mtk_msdc_ctrl_t *c, uint64_t lba, uint32_t blocks, uint8_t *dst)
{
	int rc = mtk_msdc_pio_read_blocks(c, lba, blocks, dst);
	if (rc == MTK_MSDC_OK) {
		return MTK_MSDC_OK;
	}
	c->errors++;
	c->retries++;
	mtk_msdc_recover(c);
	rc = mtk_msdc_pio_read_blocks(c, lba, blocks, dst);
	if (rc != MTK_MSDC_OK) {
		c->errors++;
	}
	return rc;
}

/*
 * Stage-1 Polled PIO Write (CMD24 single / CMD25 multi + CMD12 stop).
 * HARD-GATED: refuses immediately with MTK_MSDC_ERR_RO unless c->write_enabled == true!
 * Caller MUST ALSO run mtk_gpt_check_write_allowed() before invoking this function.
 */
static inline int
mtk_msdc_pio_write_blocks(mtk_msdc_ctrl_t *c, uint64_t lba, uint32_t blocks, const uint8_t *src)
{
	if (c == NULL || src == NULL || blocks == 0u || blocks > MTK_MSDC_MAX_BLOCKS) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (!c->write_enabled) {
		return mtk_msdc_fail(c, MTK_MSDC_ERR_RO, "write refused (ro)", 0u);
	}
	if (lba > 0xffffffffULL) {
		return MTK_MSDC_ERR_RANGE;
	}

	int rc = mtk_msdc_wait_idle(c);
	if (rc != MTK_MSDC_OK) {
		return rc;
	}

	mtk_msdc_pio_prepare(c);
	mtk_msdc_wr32(c, MTK_SDC_BLK_NUM, blocks);
	mtk_msdc_wr32(c, MTK_SDC_ARG, (uint32_t)lba);
	mtk_msdc_wr32(c, MTK_SDC_CMD,
	              MTK_MSDC_CMD_OPC(blocks == 1u ? MTK_MMC_CMD_WRITE_SINGLE : MTK_MMC_CMD_WRITE_MULTI) |
	              MTK_MSDC_CMD_RSP_R1 |
	              (blocks == 1u ? MTK_MSDC_CMD_DTYPE_SINGLE : MTK_MSDC_CMD_DTYPE_MULTI) |
	              MTK_MSDC_CMD_RW_WRITE |
	              MTK_MSDC_CMD_BLKLEN(MTK_MSDC_SECTOR_SIZE));

	rc = mtk_msdc_wait_int(c, MTK_MSDC_INT_CMDRDY, MTK_MSDC_INT_CMD_ERR, "write cmd");
	if (rc != MTK_MSDC_OK) {
		return rc;
	}

	uint32_t words_left = blocks * (MTK_MSDC_SECTOR_SIZE / 4u);
	const uint8_t *in = src;
	while (words_left > 0u) {
		uint32_t txcnt = MTK_MSDC_FIFOCS_TXCNT(mtk_msdc_rd32(c, MTK_MSDC_FIFOCS));
		uint32_t avail = (txcnt <= MTK_MSDC_FIFO_SZ) ? (MTK_MSDC_FIFO_SZ - txcnt) : 0u;
		uint32_t spin = 0u;
		while (avail < 4u) {
			uint32_t st = mtk_msdc_rd32(c, MTK_MSDC_INT);
			if (st != 0u) {
				mtk_msdc_wr32(c, MTK_MSDC_INT, st);
				c->int_seen |= st;
			}
			if ((c->int_seen & MTK_MSDC_INT_DAT_ERR) != 0u) {
				uint32_t bits = c->int_seen;
				c->int_seen = 0u;
				if (blocks > 1u) {
					(void)mtk_msdc_send_stop(c);
				}
				return mtk_msdc_fail(c,
				                     (bits & MTK_MSDC_INT_DATCRCERR) ? MTK_MSDC_ERR_CRC : MTK_MSDC_ERR_TIMEOUT,
				                     "write data", bits);
			}
			if (++spin > c->fifo_spin_limit) {
				if (blocks > 1u) {
					(void)mtk_msdc_send_stop(c);
				}
				return mtk_msdc_fail(c, MTK_MSDC_ERR_TIMEOUT, "write fifo stall",
				                     mtk_msdc_rd32(c, MTK_MSDC_FIFOCS));
			}
			txcnt = MTK_MSDC_FIFOCS_TXCNT(mtk_msdc_rd32(c, MTK_MSDC_FIFOCS));
			avail = (txcnt <= MTK_MSDC_FIFO_SZ) ? (MTK_MSDC_FIFO_SZ - txcnt) : 0u;
		}

		uint32_t words = avail / 4u;
		if (words > words_left) {
			words = words_left;
		}
		for (uint32_t i = 0; i < words; i++) {
			mtk_msdc_wr32(c, MTK_MSDC_TXDATA, mtk_le32_load(in));
			in += 4;
		}
		words_left -= words;
	}

	/* Ensure TX FIFO drains to the card before finishing (matches mt6757/sd.c:3550) */
	for (uint32_t spin = 0u; spin < c->fifo_spin_limit; spin++) {
		if (MTK_MSDC_FIFOCS_TXCNT(mtk_msdc_rd32(c, MTK_MSDC_FIFOCS)) == 0u) {
			break;
		}
		uint32_t st = mtk_msdc_rd32(c, MTK_MSDC_INT);
		if (st != 0u) {
			mtk_msdc_wr32(c, MTK_MSDC_INT, st);
			c->int_seen |= st;
		}
		if ((c->int_seen & MTK_MSDC_INT_DAT_ERR) != 0u) {
			uint32_t bits = c->int_seen;
			c->int_seen = 0u;
			if (blocks > 1u) {
				(void)mtk_msdc_send_stop(c);
			}
			return mtk_msdc_fail(c, MTK_MSDC_ERR_CRC, "write flush", bits);
		}
	}

	rc = mtk_msdc_wait_int(c, MTK_MSDC_INT_XFER_COMPL, MTK_MSDC_INT_DAT_ERR, "write xfer end");
	if (rc != MTK_MSDC_OK) {
		if (blocks > 1u) {
			(void)mtk_msdc_send_stop(c);
		}
		return rc;
	}

	if (blocks > 1u) {
		rc = mtk_msdc_send_stop(c);
		if (rc != MTK_MSDC_OK) {
			return rc;
		}
	} else {
		rc = mtk_msdc_wait_idle(c);
		if (rc != MTK_MSDC_OK) {
			return rc;
		}
	}

	c->writes++;
	c->write_blocks += blocks;
	return MTK_MSDC_OK;
}

/* =========================================================================
 * 5. Stage-2 GPD / BD Descriptor DMA Builder & 36-bit PA Safety Validator
 *
 * Verified directly against MT6757CD (mtk_sd.h:238-270, sd.c:2916-3032, 5245-5277)
 * and MT6797 (mt_sd.h:297-325, sd.c:2712-2826, 5239-5264):
 *
 *   - Wire layout uses explicit uint32_t words (zero C bitfield ABI ambiguity).
 *   - GPD is 28 bytes (7 x u32); BD is 16 bytes (4 x u32).
 *   - 2-GPD linked-list quirk: hardware ALWAYS follows gpd[0].next after gpd[0]
 *     completes and halts only on seeing a null terminator gpd[1] with HWO=0.
 *   - 8-bit checksum covers bytes [0..15] (with CS12B=0, DECSEN=1):
 *       chksum = 0xFF - (uint8_t)sum(bytes[0..15] with chksum field == 0)
 *       => sum(all 16 bytes including chksum) & 0xFF == 0xFF.
 *   - Physical address cap:
 *       MT6797:          32-bit (< 4 GiB; vendor sd.c never programs DMA_SA_HIGH/ptrh4)
 *       MT6757CD/MT6768: 36-bit (< 64 GiB; DMA_SA_HIGH[3:0] + GPD/BD nexth4/ptrh4)
 * ========================================================================= */

typedef struct {
	uint32_t w0;     /* [0]:hwo [1]:bdp [15:8]:chksum [16]:intr [27:24]:nexth4 [31:28]:ptrh4 */
	uint32_t next;   /* Low 32 bits of next GPD PA */
	uint32_t ptr;    /* Low 32 bits of BD list (bdp=1) or data buffer (bdp=0) PA */
	uint32_t w3;     /* [23:0]:buflen [31:24]:extlen */
	uint32_t arg;    /* Enhanced GPD: SDC_ARG */
	uint32_t blknum; /* Enhanced GPD: SDC_BLK_NUM */
	uint32_t cmd;    /* Enhanced GPD: SDC_CMD */
} mtk_msdc_gpd_t;

typedef struct {
	uint32_t w0;     /* [0]:eol [15:8]:chksum [17]:blkpad [18]:dwpad [27:24]:nexth4 [31:28]:ptrh4 */
	uint32_t next;   /* Low 32 bits of next BD PA */
	uint32_t ptr;    /* Low 32 bits of data buffer PA */
	uint32_t w3;     /* [23:0]:buflen [31:24]:rsv */
} mtk_msdc_bd_t;

_Static_assert(sizeof(mtk_msdc_gpd_t) == 28u, "MTK GPD wire size must be 28 bytes");
_Static_assert(sizeof(mtk_msdc_bd_t) == 16u, "MTK BD wire size must be 16 bytes");

/* GPD word 0 fields */
#define MTK_GPD_HWO             (1u << 0)
#define MTK_GPD_BDP             (1u << 1)
#define MTK_GPD_CHKSUM_SHIFT    8u
#define MTK_GPD_CHKSUM_MASK     (0xffu << 8)
#define MTK_GPD_INTR            (1u << 16)
#define MTK_GPD_NEXTH4_SHIFT    24u
#define MTK_GPD_PTRH4_SHIFT     28u

/* BD word 0 fields */
#define MTK_BD_EOL              (1u << 0)
#define MTK_BD_CHKSUM_SHIFT     8u
#define MTK_BD_CHKSUM_MASK      (0xffu << 8)
#define MTK_BD_BLKPAD           (1u << 17)
#define MTK_BD_DWPAD            (1u << 18)
#define MTK_BD_NEXTH4_SHIFT     24u
#define MTK_BD_PTRH4_SHIFT      28u

typedef struct {
	uint64_t pa;
	uint32_t len;
} mtk_msdc_dma_seg_t;

typedef struct {
	uint32_t dma_sa_high;
	uint32_t dma_sa;
	uint32_t dma_ctrl;
	uint32_t dma_cfg;
	uint32_t total_bytes;
	uint32_t used_bds;
} mtk_msdc_dma_reg_cfg_t;

static inline uint32_t
mtk_msdc_soc_dma_addr_bits(mtk_msdc_soc_t soc)
{
	return (soc == MTK_MSDC_SOC_MT6797) ? 32u : 36u;
}

static inline bool
mtk_msdc_dma_pa_valid(mtk_msdc_soc_t soc, uint64_t pa, uint64_t len)
{
	if (len == 0u) {
		return false;
	}
	if (pa > UINT64_MAX - len) {
		return false;
	}
	uint64_t limit = 1ULL << mtk_msdc_soc_dma_addr_bits(soc);
	return (pa + len) <= limit;
}

static inline uint8_t
mtk_msdc_dma_checksum16(const void *desc16)
{
	const uint8_t *b = (const uint8_t *)desc16;
	uint32_t sum = 0u;
	for (uint32_t i = 0; i < 16u; i++) {
		sum += b[i];
	}
	return (uint8_t)(0xffu - (sum & 0xffu));
}

static inline bool
mtk_msdc_dma_verify_checksum16(const void *desc16)
{
	const uint8_t *b = (const uint8_t *)desc16;
	uint32_t sum = 0u;
	for (uint32_t i = 0; i < 16u; i++) {
		sum += b[i];
	}
	return (sum & 0xffu) == 0xffu;
}

/*
 * Build a verified 2-GPD + N-BD scatter-gather descriptor chain.
 * gpds MUST point to 2 contiguous descriptors (gpds[0]=active, gpds[1]=null).
 */
static inline int
mtk_msdc_dma_build_chain(mtk_msdc_soc_t soc,
                         mtk_msdc_gpd_t gpds[MTK_MSDC_GPD_COUNT],
                         uint64_t gpd_pa,
                         mtk_msdc_bd_t *bds,
                         uint64_t bd_pa,
                         uint32_t max_bds,
                         const mtk_msdc_dma_seg_t *segs,
                         uint32_t seg_count,
                         bool enable_checksum,
                         mtk_msdc_dma_reg_cfg_t *out_cfg)
{
	if (gpds == NULL || bds == NULL || segs == NULL || out_cfg == NULL) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (seg_count == 0u || seg_count > max_bds) {
		return MTK_MSDC_ERR_INVAL;
	}
	if ((gpd_pa & 3ULL) != 0ULL || (bd_pa & 3ULL) != 0ULL) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (!mtk_msdc_dma_pa_valid(soc, gpd_pa, sizeof(mtk_msdc_gpd_t) * MTK_MSDC_GPD_COUNT)) {
		return MTK_MSDC_ERR_PA_RANGE;
	}
	if (!mtk_msdc_dma_pa_valid(soc, bd_pa, (uint64_t)sizeof(mtk_msdc_bd_t) * seg_count)) {
		return MTK_MSDC_ERR_PA_RANGE;
	}

	/* Zero both GPDs so gpds[1] is a clean null terminator (HWO=0) */
	memset(gpds, 0, sizeof(mtk_msdc_gpd_t) * MTK_MSDC_GPD_COUNT);

	uint64_t total_bytes = 0u;
	for (uint32_t i = 0; i < seg_count; i++) {
		if (segs[i].len == 0u || segs[i].len > MTK_MSDC_BD_MAX_LEN) {
			return MTK_MSDC_ERR_INVAL;
		}
		if (!mtk_msdc_dma_pa_valid(soc, segs[i].pa, segs[i].len)) {
			return MTK_MSDC_ERR_PA_RANGE;
		}
		total_bytes += segs[i].len;
		if (total_bytes > 0xffffffffULL) {
			return MTK_MSDC_ERR_RANGE;
		}
	}

	/* Populate BD linked list */
	for (uint32_t i = 0; i < seg_count; i++) {
		mtk_msdc_bd_t *bd = &bds[i];
		memset(bd, 0, sizeof(*bd));
		uint64_t next_bd_pa = (i + 1u < seg_count)
		                      ? (bd_pa + (uint64_t)(i + 1u) * sizeof(mtk_msdc_bd_t))
		                      : 0ULL;
		uint32_t nexth4 = (uint32_t)((next_bd_pa >> 32) & 0x0fu);
		uint32_t ptrh4 = (uint32_t)((segs[i].pa >> 32) & 0x0fu);

		bd->w0 = ((i + 1u == seg_count) ? MTK_BD_EOL : 0u) |
		         (nexth4 << MTK_BD_NEXTH4_SHIFT) |
		         (ptrh4 << MTK_BD_PTRH4_SHIFT);
		bd->next = (uint32_t)(next_bd_pa & 0xffffffffULL);
		bd->ptr = (uint32_t)(segs[i].pa & 0xffffffffULL);
		bd->w3 = segs[i].len & MTK_MSDC_BD_MAX_LEN;

		if (enable_checksum) {
			uint8_t cs = mtk_msdc_dma_checksum16(bd);
			bd->w0 |= ((uint32_t)cs << MTK_BD_CHKSUM_SHIFT);
		}
	}

	/* Populate GPD[0] pointing to GPD[1] (null) and BD[0] */
	uint64_t gpd1_pa = gpd_pa + sizeof(mtk_msdc_gpd_t);
	uint32_t gpd_nexth4 = (uint32_t)((gpd1_pa >> 32) & 0x0fu);
	uint32_t gpd_ptrh4 = (uint32_t)((bd_pa >> 32) & 0x0fu);

	gpds[0].w0 = MTK_GPD_HWO | MTK_GPD_BDP |
	             (gpd_nexth4 << MTK_GPD_NEXTH4_SHIFT) |
	             (gpd_ptrh4 << MTK_GPD_PTRH4_SHIFT);
	gpds[0].next = (uint32_t)(gpd1_pa & 0xffffffffULL);
	gpds[0].ptr = (uint32_t)(bd_pa & 0xffffffffULL);
	gpds[0].w3 = 0u; /* buflen=0 when bdp=1 */

	if (enable_checksum) {
		uint8_t cs = mtk_msdc_dma_checksum16(&gpds[0]);
		gpds[0].w0 |= ((uint32_t)cs << MTK_GPD_CHKSUM_SHIFT);
	}

	out_cfg->dma_sa_high = (uint32_t)((gpd_pa >> 32) & MTK_MSDC_DMA_SA_HIGH_MASK);
	out_cfg->dma_sa = (uint32_t)(gpd_pa & 0xffffffffULL);
	out_cfg->dma_ctrl = MTK_MSDC_DMA_CTRL_MODE_DESC | MTK_MSDC_DMA_CTRL_BURST_64B;
	/* CS12B = 0 (16-byte checksum), DECSEN = enable_checksum */
	out_cfg->dma_cfg = enable_checksum ? MTK_MSDC_DMA_CFG_DECSEN : 0u;
	out_cfg->total_bytes = (uint32_t)total_bytes;
	out_cfg->used_bds = seg_count;
	return MTK_MSDC_OK;
}

static inline int
mtk_msdc_dma_stop_engine(mtk_msdc_ctrl_t *c)
{
	uint32_t ctrl = mtk_msdc_rd32(c, MTK_MSDC_DMA_CTRL);
	mtk_msdc_wr32(c, MTK_MSDC_DMA_CTRL, ctrl | MTK_MSDC_DMA_CTRL_STOP);
	for (uint32_t i = 0; i < c->idle_spin_limit; i++) {
		if ((mtk_msdc_rd32(c, MTK_MSDC_DMA_CFG) & MTK_MSDC_DMA_CFG_STS) == 0u) {
			return MTK_MSDC_OK;
		}
	}
	return mtk_msdc_fail(c, MTK_MSDC_ERR_TIMEOUT, "dma stop",
	                     mtk_msdc_rd32(c, MTK_MSDC_DMA_CFG));
}

/*
 * Stage-2 Polled GPD/BD Descriptor DMA Transfer (read or write-gated).
 * Follows verified vendor sequence (mt6757/sd.c:3181-3214):
 *   1. Clear MSDC_CFG_PIO (DMA mode on) & stale interrupts.
 *   2. Program SDC_BLK_NUM, SDC_ARG, SDC_CMD, wait INT_CMDRDY.
 *   3. Program DMA_CFG (DECSEN, CS12B=0), DMA_CTRL (MODE=1, BURST=64B),
 *      DMA_SA_HIGH (36-bit SoCs), DMA_SA, then assert DMA_CTRL_START.
 *   4. Wait INT_XFER_COMPL (failing on DAT/DMA checksum/AXI errors).
 *   5. Stop DMA engine, issue CMD12 for multi-block, wait SDC_STS idle.
 */
static inline int
mtk_msdc_dma_xfer_blocks(mtk_msdc_ctrl_t *c,
                         uint64_t lba,
                         uint32_t blocks,
                         bool is_write,
                         const mtk_msdc_dma_reg_cfg_t *cfg)
{
	if (c == NULL || cfg == NULL || blocks == 0u || blocks > MTK_MSDC_MAX_BLOCKS) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (is_write && !c->write_enabled) {
		return mtk_msdc_fail(c, MTK_MSDC_ERR_RO, "dma write refused (ro)", 0u);
	}
	if (lba > 0xffffffffULL) {
		return MTK_MSDC_ERR_RANGE;
	}
	if (cfg->total_bytes != blocks * MTK_MSDC_SECTOR_SIZE) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (mtk_msdc_soc_dma_addr_bits(c->soc) == 32u && cfg->dma_sa_high != 0u) {
		return MTK_MSDC_ERR_PA_RANGE;
	}

	int rc = mtk_msdc_wait_idle(c);
	if (rc != MTK_MSDC_OK) {
		return rc;
	}

	/* Enter DMA mode (clear PIO bit, clear stale W1C interrupts, clear FIFO) */
	uint32_t mcfg = mtk_msdc_rd32(c, MTK_MSDC_CFG);
	mtk_msdc_wr32(c, MTK_MSDC_CFG, mcfg & ~MTK_MSDC_CFG_PIO);
	uint32_t stale = mtk_msdc_rd32(c, MTK_MSDC_INT);
	if (stale != 0u) {
		mtk_msdc_wr32(c, MTK_MSDC_INT, stale);
	}
	c->int_seen = 0u;
	mtk_msdc_fifo_clear(c);

	uint32_t opcode = is_write
	                  ? (blocks == 1u ? MTK_MMC_CMD_WRITE_SINGLE : MTK_MMC_CMD_WRITE_MULTI)
	                  : (blocks == 1u ? MTK_MMC_CMD_READ_SINGLE : MTK_MMC_CMD_READ_MULTI);
	uint32_t rawcmd = MTK_MSDC_CMD_OPC(opcode) |
	                  MTK_MSDC_CMD_RSP_R1 |
	                  (blocks == 1u ? MTK_MSDC_CMD_DTYPE_SINGLE : MTK_MSDC_CMD_DTYPE_MULTI) |
	                  (is_write ? MTK_MSDC_CMD_RW_WRITE : 0u) |
	                  MTK_MSDC_CMD_BLKLEN(MTK_MSDC_SECTOR_SIZE);

	mtk_msdc_wr32(c, MTK_SDC_BLK_NUM, blocks);
	mtk_msdc_wr32(c, MTK_SDC_ARG, (uint32_t)lba);
	mtk_msdc_wr32(c, MTK_SDC_CMD, rawcmd);

	rc = mtk_msdc_wait_int(c, MTK_MSDC_INT_CMDRDY, MTK_MSDC_INT_CMD_ERR, "dma cmd");
	if (rc != MTK_MSDC_OK) {
		return rc;
	}

	/* Program DMA registers (preserving unrelated DMA_CFG bits, clearing CS12B) */
	uint32_t dcfg = mtk_msdc_rd32(c, MTK_MSDC_DMA_CFG);
	dcfg &= ~(MTK_MSDC_DMA_CFG_DECSEN | MTK_MSDC_DMA_CFG_CS12B);
	dcfg |= (cfg->dma_cfg & MTK_MSDC_DMA_CFG_DECSEN);
	mtk_msdc_wr32(c, MTK_MSDC_DMA_CFG, dcfg);

	mtk_msdc_wr32(c, MTK_MSDC_DMA_CTRL, cfg->dma_ctrl);
	if (mtk_msdc_soc_dma_addr_bits(c->soc) >= 36u) {
		mtk_msdc_wr32(c, MTK_MSDC_DMA_SA_HIGH, cfg->dma_sa_high & MTK_MSDC_DMA_SA_HIGH_MASK);
	}
	mtk_msdc_wr32(c, MTK_MSDC_DMA_SA, cfg->dma_sa);

	/* Start DMA */
	mtk_msdc_wr32(c, MTK_MSDC_DMA_CTRL, cfg->dma_ctrl | MTK_MSDC_DMA_CTRL_START);

	rc = mtk_msdc_wait_int(c, MTK_MSDC_INT_XFER_COMPL,
	                       MTK_MSDC_INT_DAT_ERR | MTK_MSDC_INT_DMA_ERR,
	                       "dma xfer");
	int stop_rc = mtk_msdc_dma_stop_engine(c);
	if (rc != MTK_MSDC_OK) {
		if (blocks > 1u) {
			(void)mtk_msdc_send_stop(c);
		}
		mtk_msdc_fifo_clear(c);
		return rc;
	}
	if (stop_rc != MTK_MSDC_OK) {
		return stop_rc;
	}

	if (blocks > 1u) {
		rc = mtk_msdc_send_stop(c);
		if (rc != MTK_MSDC_OK) {
			return rc;
		}
	} else if (is_write) {
		rc = mtk_msdc_wait_idle(c);
		if (rc != MTK_MSDC_OK) {
			return rc;
		}
	}

	if (is_write) {
		c->writes++;
		c->write_blocks += blocks;
	} else {
		c->reads++;
		c->read_blocks += blocks;
	}
	return MTK_MSDC_OK;
}

/* =========================================================================
 * 6. Full 512-Byte Sector GPT Parser + Critical Partition Write-Protection
 * ========================================================================= */

#define MTK_GPT_MAX_ENTRIES     128u
#define MTK_GPT_ENTRY_SIZE      128u
#define MTK_GPT_NAME_MAX        37u     /* 36 UTF-16LE code units + NUL */
#define MTK_GPT_SIG_LO          0x20494645u /* "EFI " */
#define MTK_GPT_SIG_HI          0x54524150u /* "PART" */
#define MTK_GPT_REVISION_1_0    0x00010000u

typedef struct {
	uint8_t  type_guid[16];
	uint8_t  unique_guid[16];
	uint64_t first_lba;
	uint64_t last_lba;
	uint64_t attrs;
	char     name[MTK_GPT_NAME_MAX];
	bool     is_protected;
} mtk_gpt_part_t;

typedef struct {
	uint64_t my_lba;
	uint64_t alternate_lba;
	uint64_t first_usable_lba;
	uint64_t last_usable_lba;
	uint64_t entries_lba;
	uint32_t num_entries_raw;
	uint32_t entry_size;
	uint32_t header_crc32;
	uint32_t entries_crc32;
	uint32_t part_count;
	mtk_gpt_part_t parts[MTK_GPT_MAX_ENTRIES];
} mtk_gpt_table_t;

/* Standard IEEE 802.3 CRC32 (bit-by-bit, zero static lookup table footprint) */
static inline uint32_t
mtk_gpt_crc32_update(uint32_t crc, const uint8_t *buf, size_t len)
{
	crc = ~crc;
	for (size_t i = 0; i < len; i++) {
		crc ^= (uint32_t)buf[i];
		for (int b = 0; b < 8; b++) {
			uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
			crc = (crc >> 1) ^ (0xedb88320u & mask);
		}
	}
	return ~crc;
}

static inline uint32_t
mtk_gpt_crc32(const uint8_t *buf, size_t len)
{
	return mtk_gpt_crc32_update(0u, buf, len);
}

static inline char
mtk_ascii_tolower(char ch)
{
	return (ch >= 'A' && ch <= 'Z') ? (char)(ch + ('a' - 'A')) : ch;
}

static inline bool
mtk_ascii_streq_ci(const char *a, const char *b)
{
	while (*a != '\0' && *b != '\0') {
		if (mtk_ascii_tolower(*a) != mtk_ascii_tolower(*b)) {
			return false;
		}
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

/*
 * Hardcoded Android / MediaTek critical-partition write-protection denylist.
 * Matches exact name (case-insensitive) AND A/B slot suffixed variants (_a/_b).
 * Blocks writes to bootloaders, secure config, baseband/NVRAM, factory info,
 * and partition tables even if meizu_emmc_rw=1 is explicitly passed!
 */
static inline bool
mtk_gpt_is_protected_name(const char *name)
{
	static const char *const k_denylist[] = {
		"preloader",
		"pgpt",
		"sgpt",
		"lk",
		"lk2",
		"seccfg",
		"sec1",
		"boot",
		"recovery",
		"tee1",
		"tee2",
		"nvram",
		"nvdata",
		"nvcfg",
		"proinfo",
		"protect1",
		"protect2",
		"efuse",
		"frp",
		"persist",
		"vbmeta",
		"dtbo",
		"md1img",
		"md1dsp",
		"md1arm7",
		"md3img",
		"scp1",
		"scp2",
		"spmfw",
		"mcupmfw",
		"para",
		"misc"
	};

	if (name == NULL || name[0] == '\0') {
		return true; /* Unnamed / invalid partition is never writable */
	}

	/* Strip optional A/B slot suffix ("_a" or "_b") into a normalized stack copy */
	char norm[MTK_GPT_NAME_MAX];
	size_t n = 0;
	while (n < MTK_GPT_NAME_MAX - 1u && name[n] != '\0') {
		norm[n] = mtk_ascii_tolower(name[n]);
		n++;
	}
	norm[n] = '\0';

	char base[MTK_GPT_NAME_MAX];
	memcpy(base, norm, n + 1u);
	if (n > 2u && base[n - 2u] == '_' && (base[n - 1u] == 'a' || base[n - 1u] == 'b')) {
		base[n - 2u] = '\0';
	}

	for (size_t i = 0; i < sizeof(k_denylist) / sizeof(k_denylist[0]); i++) {
		if (mtk_ascii_streq_ci(norm, k_denylist[i]) ||
		    mtk_ascii_streq_ci(base, k_denylist[i])) {
			return true;
		}
	}
	return false;
}

static inline bool
mtk_gpt_guid_is_zero(const uint8_t guid[16])
{
	uint8_t acc = 0u;
	for (size_t i = 0; i < 16u; i++) {
		acc |= guid[i];
	}
	return acc == 0u;
}

/*
 * Validate Protective MBR (LBA 0): 0x55AA signature + at least one 0xEE record.
 */
static inline bool
mtk_gpt_validate_pmbr(const uint8_t lba0[MTK_MSDC_SECTOR_SIZE])
{
	if (lba0[510] != 0x55u || lba0[511] != 0xaau) {
		return false;
	}
	for (uint32_t i = 0; i < 4u; i++) {
		uint8_t os_type = lba0[446u + i * 16u + 4u];
		if (os_type == 0xeeu) {
			return true;
		}
	}
	return false;
}

typedef int (*mtk_sector_read_fn)(void *ctx, uint64_t lba, uint32_t blocks, uint8_t *dst);

/*
 * Parse and cryptographically validate (CRC32) a 512-byte-sector GPT.
 * Caller provides a sector reader callback and a scratch buffer of at least
 * MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE (16384 bytes) to stay stack-light.
 */
static inline int
mtk_gpt_parse(mtk_sector_read_fn read_fn,
              void *read_ctx,
              uint8_t *entries_scratch,
              size_t entries_scratch_bytes,
              mtk_gpt_table_t *out)
{
	if (read_fn == NULL || entries_scratch == NULL || out == NULL) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (entries_scratch_bytes < (size_t)MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE) {
		return MTK_MSDC_ERR_INVAL;
	}

	memset(out, 0, sizeof(*out));
	uint8_t sec[MTK_MSDC_SECTOR_SIZE];

	/* 1. Validate LBA 0 Protective MBR */
	int rc = read_fn(read_ctx, 0u, 1u, sec);
	if (rc != MTK_MSDC_OK) {
		return rc;
	}
	if (!mtk_gpt_validate_pmbr(sec)) {
		return MTK_MSDC_ERR_GPT;
	}

	/* 2. Read & validate LBA 1 GPT Header */
	rc = read_fn(read_ctx, 1u, 1u, sec);
	if (rc != MTK_MSDC_OK) {
		return rc;
	}
	if (mtk_le32_load(sec + 0) != MTK_GPT_SIG_LO ||
	    mtk_le32_load(sec + 4) != MTK_GPT_SIG_HI) {
		return MTK_MSDC_ERR_GPT;
	}
	uint32_t rev = mtk_le32_load(sec + 8);
	uint32_t hdr_size = mtk_le32_load(sec + 12);
	uint32_t hdr_crc = mtk_le32_load(sec + 16);
	uint32_t reserved = mtk_le32_load(sec + 20);
	if (rev != MTK_GPT_REVISION_1_0 || hdr_size < 92u || hdr_size > MTK_MSDC_SECTOR_SIZE || reserved != 0u) {
		return MTK_MSDC_ERR_GPT;
	}

	/* Verify GPT Header CRC32 with header CRC32 field [16..19] zeroed */
	uint8_t hdr_copy[MTK_MSDC_SECTOR_SIZE];
	memcpy(hdr_copy, sec, hdr_size);
	memset(hdr_copy + 16, 0, 4u);
	if (mtk_gpt_crc32(hdr_copy, hdr_size) != hdr_crc) {
		return MTK_MSDC_ERR_GPT;
	}

	uint64_t my_lba = mtk_le64_load(sec + 24);
	uint64_t alt_lba = mtk_le64_load(sec + 32);
	uint64_t first_usable = mtk_le64_load(sec + 40);
	uint64_t last_usable = mtk_le64_load(sec + 48);
	uint64_t entries_lba = mtk_le64_load(sec + 72);
	uint32_t num_entries = mtk_le32_load(sec + 80);
	uint32_t entry_size = mtk_le32_load(sec + 84);
	uint32_t entries_crc = mtk_le32_load(sec + 88);

	if (my_lba != 1u || first_usable < 2u || last_usable < first_usable) {
		return MTK_MSDC_ERR_GPT;
	}
	if (num_entries == 0u || num_entries > MTK_GPT_MAX_ENTRIES || entry_size != MTK_GPT_ENTRY_SIZE) {
		return MTK_MSDC_ERR_GPT;
	}
	if (entries_lba < 2u || entries_lba >= first_usable) {
		return MTK_MSDC_ERR_GPT;
	}

	uint32_t array_bytes = num_entries * entry_size;
	uint32_t array_blocks = (array_bytes + MTK_MSDC_SECTOR_SIZE - 1u) / MTK_MSDC_SECTOR_SIZE;
	if (array_blocks == 0u || array_blocks > MTK_MSDC_MAX_BLOCKS) {
		return MTK_MSDC_ERR_GPT;
	}
	if (entries_lba + array_blocks > first_usable) {
		return MTK_MSDC_ERR_GPT;
	}

	/* 3. Read & verify Partition Entry Array CRC32 */
	rc = read_fn(read_ctx, entries_lba, array_blocks, entries_scratch);
	if (rc != MTK_MSDC_OK) {
		return rc;
	}
	if (mtk_gpt_crc32(entries_scratch, array_bytes) != entries_crc) {
		return MTK_MSDC_ERR_GPT;
	}

	out->my_lba = my_lba;
	out->alternate_lba = alt_lba;
	out->first_usable_lba = first_usable;
	out->last_usable_lba = last_usable;
	out->entries_lba = entries_lba;
	out->num_entries_raw = num_entries;
	out->entry_size = entry_size;
	out->header_crc32 = hdr_crc;
	out->entries_crc32 = entries_crc;

	/* 4. Decode populated entries (UTF-16LE -> ASCII) & tag denylisted partitions */
	for (uint32_t i = 0; i < num_entries; i++) {
		const uint8_t *e = entries_scratch + (size_t)i * entry_size;
		if (mtk_gpt_guid_is_zero(e)) {
			continue;
		}
		uint64_t p_first = mtk_le64_load(e + 32);
		uint64_t p_last = mtk_le64_load(e + 40);
		if (p_first < first_usable || p_last < p_first || p_last > last_usable) {
			return MTK_MSDC_ERR_GPT;
		}

		mtk_gpt_part_t *p = &out->parts[out->part_count++];
		memcpy(p->type_guid, e + 0, 16u);
		memcpy(p->unique_guid, e + 16, 16u);
		p->first_lba = p_first;
		p->last_lba = p_last;
		p->attrs = mtk_le64_load(e + 48);

		size_t k = 0;
		for (; k < 36u; k++) {
			uint16_t u = mtk_le16_load(e + 56u + 2u * k);
			if (u == 0u) {
				break;
			}
			p->name[k] = (u < 0x80u) ? (char)u : '?';
		}
		p->name[k] = '\0';
		p->is_protected = mtk_gpt_is_protected_name(p->name);
	}

	return MTK_MSDC_OK;
}

static inline const mtk_gpt_part_t *
mtk_gpt_find_partition(const mtk_gpt_table_t *table, const char *name)
{
	if (table == NULL || name == NULL || name[0] == '\0') {
		return NULL;
	}
	for (uint32_t i = 0; i < table->part_count; i++) {
		if (strcmp(table->parts[i].name, name) == 0) {
			return &table->parts[i];
		}
	}
	return NULL;
}

/*
 * Strict write-gate verification: MUST pass before ANY hardware CMD24/CMD25.
 *   1. Requires rw_enabled == true.
 *   2. Rejects LBA overflow, MBR/primary GPT, and backup GPT regions.
 *   3. Rejects any target partition whose name hits the critical denylist.
 *   4. Enforces [abs_lba, abs_lba + blocks - 1] strictly inside target_part.
 *   5. Cross-checks EVERY protected partition in the GPT for any LBA overlap
 *      (protects against malicious/overlapping GPT layouts!).
 */
static inline int
mtk_gpt_check_write_allowed(const mtk_gpt_table_t *table,
                            const mtk_gpt_part_t *target_part,
                            uint64_t abs_lba,
                            uint32_t blocks,
                            bool rw_enabled)
{
	if (!rw_enabled) {
		return MTK_MSDC_ERR_RO;
	}
	if (table == NULL || target_part == NULL || blocks == 0u) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (abs_lba > UINT64_MAX - (uint64_t)blocks) {
		return MTK_MSDC_ERR_RANGE;
	}
	uint64_t end_lba = abs_lba + (uint64_t)blocks - 1u;

	/* Never allow writing MBR, Primary GPT, or Backup GPT */
	if (abs_lba < table->first_usable_lba || end_lba > table->last_usable_lba) {
		return MTK_MSDC_ERR_PROTECTED;
	}
	/* Target partition itself must not be protected */
	if (target_part->is_protected || mtk_gpt_is_protected_name(target_part->name)) {
		return MTK_MSDC_ERR_PROTECTED;
	}
	/* Write must stay strictly within target_part bounds */
	if (abs_lba < target_part->first_lba || end_lba > target_part->last_lba) {
		return MTK_MSDC_ERR_RANGE;
	}
	/* Belt-and-suspenders: reject overlap with ANY protected partition in GPT */
	for (uint32_t i = 0; i < table->part_count; i++) {
		const mtk_gpt_part_t *p = &table->parts[i];
		if (!p->is_protected && !mtk_gpt_is_protected_name(p->name)) {
			continue;
		}
		if (abs_lba <= p->last_lba && end_lba >= p->first_lba) {
			return MTK_MSDC_ERR_PROTECTED;
		}
	}
	return MTK_MSDC_OK;
}

/*
 * Measure back-to-back APFS containers ("NXSB" = 0x4253584e at offset 32),
 * matching upstream redwood_emmc.c:236-252. Returns total container blocks
 * (0 if no valid NXSB superblock at partition start).
 */
static inline uint64_t
mtk_apfs_measure_containers(mtk_sector_read_fn read_fn,
                            void *read_ctx,
                            uint64_t part_first_lba,
                            uint64_t part_blocks)
{
	uint8_t sec[MTK_MSDC_SECTOR_SIZE];
	uint64_t part_bytes = part_blocks * MTK_MSDC_SECTOR_SIZE;
	uint64_t at = 0u;

	while (at < part_bytes) {
		if (read_fn(read_ctx, part_first_lba + at / MTK_MSDC_SECTOR_SIZE, 1u, sec) != MTK_MSDC_OK) {
			break;
		}
		uint32_t magic = mtk_le32_load(sec + 32);
		uint32_t block_size = mtk_le32_load(sec + 36);
		uint64_t block_count = mtk_le64_load(sec + 40);
		if (magic != 0x4253584eu) { /* "NXSB" */
			break;
		}
		if (block_size < MTK_MSDC_SECTOR_SIZE || block_size > 65536u ||
		    (block_size & (block_size - 1u)) != 0u || block_count == 0u) {
			break;
		}
		if (block_count > (part_bytes - at) / block_size) {
			break;
		}
		at += block_count * block_size;
	}
	return at / MTK_MSDC_SECTOR_SIZE;
}

/* =========================================================================
 * 7. Safe RAM-COW Volatile DRAM Overlay (meizu_emmc_ramcow)
 *
 * Adapted cleanly from proven vayu_ufs_ramcow.h:
 *   - 16 KiB COW pages, bitmap + page pointer table.
 *   - Backend has ONLY a read_base callback (zero hardware write path!).
 *   - Clean-page reads are coalesced into single multi-block base reads.
 *   - Multi-page writes allocate & populate all new pages BEFORE mutating any
 *     existing page or bitmap bit (atomic rollback on NOMEM/NOSPC/IO error).
 * ========================================================================= */

#define MEIZU_EMMC_COW_PAGE 16384u

typedef struct {
	uint64_t size;
	uint64_t limit;
	uint64_t used;
	uint64_t pages;
	uint64_t dirty_pages;
	size_t   map_bytes;
	size_t   index_bytes;
	uint8_t  *map;
	uint8_t  **data;
	void     *context;
	void     *(*alloc)(void *ctx, size_t bytes);
	void     (*release)(void *ctx, void *ptr, size_t bytes);
	int      (*read_base)(void *ctx, uint64_t offset, void *dst, size_t len);
} meizu_emmc_ramcow_t;

static inline bool
meizu_emmc_ramcow_present(const meizu_emmc_ramcow_t *c, uint64_t page)
{
	return ((c->map[page / 8u] >> (page % 8u)) & 1u) != 0u;
}

static inline void
meizu_emmc_ramcow_destroy(meizu_emmc_ramcow_t *c)
{
	if (c == NULL) {
		return;
	}
	if (c->data != NULL) {
		for (uint64_t i = 0; i < c->pages; i++) {
			if (c->data[i] != NULL) {
				c->release(c->context, c->data[i], MEIZU_EMMC_COW_PAGE);
			}
		}
		c->release(c->context, c->data, c->index_bytes);
	}
	if (c->map != NULL) {
		c->release(c->context, c->map, c->map_bytes);
	}
	c->data = NULL;
	c->map = NULL;
	c->used = 0u;
	c->dirty_pages = 0u;
}

static inline int
meizu_emmc_ramcow_init(meizu_emmc_ramcow_t *c, uint64_t size, uint64_t limit)
{
	if (c == NULL || c->alloc == NULL || c->release == NULL || c->read_base == NULL) {
		return MTK_MSDC_ERR_INVAL;
	}
	uint64_t pages = size / MEIZU_EMMC_COW_PAGE + (size % MEIZU_EMMC_COW_PAGE != 0u ? 1u : 0u);
	if (size == 0u || pages > (SIZE_MAX - MEIZU_EMMC_COW_PAGE) / sizeof(*c->data)) {
		return MTK_MSDC_ERR_INVAL;
	}

	c->size = size;
	c->limit = limit;
	c->pages = pages;
	c->dirty_pages = 0u;
	c->index_bytes = ((size_t)pages * sizeof(*c->data) + MEIZU_EMMC_COW_PAGE - 1u) &
	                 ~(size_t)(MEIZU_EMMC_COW_PAGE - 1u);
	c->map_bytes = ((size_t)((pages + 7u) / 8u) + MEIZU_EMMC_COW_PAGE - 1u) &
	               ~(size_t)(MEIZU_EMMC_COW_PAGE - 1u);
	c->used = (uint64_t)c->index_bytes + (uint64_t)c->map_bytes;
	if (c->used > limit || (limit - c->used) < MEIZU_EMMC_COW_PAGE) {
		c->used = 0u;
		return MTK_MSDC_ERR_NOSPC;
	}

	c->map = (uint8_t *)c->alloc(c->context, c->map_bytes);
	if (c->map == NULL) {
		c->used = 0u;
		return MTK_MSDC_ERR_NOMEM;
	}
	memset(c->map, 0, c->map_bytes);

	c->data = (uint8_t **)c->alloc(c->context, c->index_bytes);
	if (c->data == NULL) {
		meizu_emmc_ramcow_destroy(c);
		return MTK_MSDC_ERR_NOMEM;
	}
	memset(c->data, 0, c->index_bytes);
	return MTK_MSDC_OK;
}

static inline int
meizu_emmc_ramcow_read(meizu_emmc_ramcow_t *c, uint64_t offset, void *dst, size_t len)
{
	if (c == NULL || (len > 0u && dst == NULL)) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (offset > c->size || len > c->size - offset) {
		return MTK_MSDC_ERR_RANGE;
	}
	uint8_t *out = (uint8_t *)dst;
	while (len > 0u) {
		uint64_t page = offset / MEIZU_EMMC_COW_PAGE;
		size_t skip = (size_t)(offset % MEIZU_EMMC_COW_PAGE);
		size_t take = MEIZU_EMMC_COW_PAGE - skip;
		if (take > len) {
			take = len;
		}
		if (meizu_emmc_ramcow_present(c, page)) {
			memcpy(out, c->data[page] + skip, take);
		} else {
			/* Coalesce contiguous clean pages so base reads stay wide */
			while (take < len &&
			       !meizu_emmc_ramcow_present(c, (offset + take) / MEIZU_EMMC_COW_PAGE)) {
				size_t next = len - take;
				if (next > MEIZU_EMMC_COW_PAGE) {
					next = MEIZU_EMMC_COW_PAGE;
				}
				take += next;
			}
			int rc = c->read_base(c->context, offset, out, take);
			if (rc != MTK_MSDC_OK) {
				return rc;
			}
		}
		offset += take;
		out += take;
		len -= take;
	}
	return MTK_MSDC_OK;
}

static inline int
meizu_emmc_ramcow_write(meizu_emmc_ramcow_t *c, uint64_t offset, const void *src, size_t len)
{
	if (c == NULL || (len > 0u && src == NULL)) {
		return MTK_MSDC_ERR_INVAL;
	}
	if (offset > c->size || len > c->size - offset) {
		return MTK_MSDC_ERR_RANGE;
	}
	if (len == 0u) {
		return MTK_MSDC_OK;
	}

	uint64_t first = offset / MEIZU_EMMC_COW_PAGE;
	uint64_t last = (offset + len - 1u) / MEIZU_EMMC_COW_PAGE;
	uint64_t needed = 0u;
	for (uint64_t i = first; i <= last; i++) {
		if (!meizu_emmc_ramcow_present(c, i)) {
			needed++;
		}
	}
	if (needed > (c->limit - c->used) / MEIZU_EMMC_COW_PAGE) {
		return MTK_MSDC_ERR_NOSPC;
	}

	/* Prepare all new pages first; rollback cleanly if any allocation or base read fails */
	int rc = MTK_MSDC_OK;
	for (uint64_t i = first; i <= last; i++) {
		if (meizu_emmc_ramcow_present(c, i)) {
			continue;
		}
		uint64_t at = i * MEIZU_EMMC_COW_PAGE;
		size_t bytes = (c->size - at < MEIZU_EMMC_COW_PAGE)
		               ? (size_t)(c->size - at)
		               : MEIZU_EMMC_COW_PAGE;
		c->data[i] = (uint8_t *)c->alloc(c->context, MEIZU_EMMC_COW_PAGE);
		if (c->data[i] == NULL) {
			rc = MTK_MSDC_ERR_NOMEM;
			break;
		}
		if (bytes < MEIZU_EMMC_COW_PAGE) {
			memset(c->data[i] + bytes, 0, MEIZU_EMMC_COW_PAGE - bytes);
		}
		if (offset > at || offset + len < at + bytes) {
			rc = c->read_base(c->context, at, c->data[i], bytes);
			if (rc != MTK_MSDC_OK) {
				break;
			}
		}
	}
	if (rc != MTK_MSDC_OK) {
		for (uint64_t i = first; i <= last; i++) {
			if (!meizu_emmc_ramcow_present(c, i) && c->data[i] != NULL) {
				c->release(c->context, c->data[i], MEIZU_EMMC_COW_PAGE);
				c->data[i] = NULL;
			}
		}
		return rc;
	}

	c->used += needed * MEIZU_EMMC_COW_PAGE;
	c->dirty_pages += needed;
	const uint8_t *in = (const uint8_t *)src;
	while (len > 0u) {
		uint64_t page = offset / MEIZU_EMMC_COW_PAGE;
		size_t skip = (size_t)(offset % MEIZU_EMMC_COW_PAGE);
		size_t take = MEIZU_EMMC_COW_PAGE - skip;
		if (take > len) {
			take = len;
		}
		memcpy(c->data[page] + skip, in, take);
		c->map[page / 8u] |= (uint8_t)(1u << (page % 8u));
		offset += take;
		in += take;
		len -= take;
	}
	return MTK_MSDC_OK;
}

#endif /* MTK_MEIZU_MSDC_LOGIC_H */

/*
 * test_mz06_emmc.c — Host C11 ASan+UBSan Verification Suite for MZ06 MSDC0 eMMC Driver
 *
 * Tests mtk_meizu_msdc_logic.h against a cycle-accurate simulated MediaTek MSDC0
 * register bank + 128B RX/TX FIFO + GPD/BD DMA walker + synthetic 512B-sector GPT
 * disk image.
 *
 * Build & run (GCC & Clang):
 *   gcc   -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 test_mz06_emmc.c -o test_gcc && ./test_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 test_mz06_emmc.c -o test_clang && ./test_clang
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_meizu_msdc_logic.h"

/* =========================================================================
 * Test Harness Counters
 * ========================================================================= */

static int g_tests_run = 0;
static int g_tests_passed = 0;
static int g_tests_failed = 0;

#define ASSERT_TRUE(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "  FAIL [%s:%d]: %s\n", __func__, __LINE__, #cond); \
		return 1; \
	} \
} while (0)

#define ASSERT_EQ_U64(a, b) do { \
	uint64_t _a = (uint64_t)(a), _b = (uint64_t)(b); \
	if (_a != _b) { \
		fprintf(stderr, "  FAIL [%s:%d]: %s (%llu) != %s (%llu)\n", \
		        __func__, __LINE__, #a, (unsigned long long)_a, #b, (unsigned long long)_b); \
		return 1; \
	} \
} while (0)

#define ASSERT_EQ_INT(a, b) do { \
	int _a = (int)(a), _b = (int)(b); \
	if (_a != _b) { \
		fprintf(stderr, "  FAIL [%s:%d]: %s (%d) != %s (%d)\n", \
		        __func__, __LINE__, #a, _a, #b, _b); \
		return 1; \
	} \
} while (0)

#define RUN_TEST(fn) do { \
	g_tests_run++; \
	if ((fn)() == 0) { \
		g_tests_passed++; \
		printf("  [PASS] %s\n", #fn); \
	} else { \
		g_tests_failed++; \
		printf("  [FAIL] %s\n", #fn); \
	} \
} while (0)

/* =========================================================================
 * Simulated MediaTek MSDC0 Hardware + Virtual Physical Memory for DMA
 * ========================================================================= */

#define SIM_DISK_SECTORS 4096u
#define SIM_DISK_BYTES   (SIM_DISK_SECTORS * MTK_MSDC_SECTOR_SIZE)

/* Small PA-to-host-pointer translation table for simulated DMA tests */
typedef struct {
	uint64_t pa;
	uint8_t *host_ptr;
	size_t   len;
} sim_pa_map_t;

typedef struct {
	uint8_t *disk;
	uint32_t disk_sectors;

	/* Simulated hardware registers */
	uint32_t msdc_cfg;
	uint32_t msdc_int;
	uint32_t msdc_fifocs;
	uint32_t sdc_cfg;
	uint32_t sdc_cmd;
	uint32_t sdc_arg;
	uint32_t sdc_sts;
	uint32_t sdc_blk_num;
	uint32_t dma_sa_high;
	uint32_t dma_sa;
	uint32_t dma_ctrl;
	uint32_t dma_cfg;

	/* Active PIO transfer state */
	bool     pio_active;
	bool     pio_is_write;
	uint64_t xfer_lba;
	uint32_t xfer_blocks;
	uint32_t xfer_byte_pos;
	uint32_t xfer_total_bytes;

	/* 128-byte hardware RX/TX FIFO */
	uint8_t  fifo[MTK_MSDC_FIFO_SZ];
	uint32_t fifo_pos;
	uint32_t fifo_len;

	/* DMA pending command state */
	bool     dma_cmd_armed;
	bool     dma_is_write;

	/* Virtual PA map for simulated DMA engine */
	sim_pa_map_t pa_map[8];
	uint32_t pa_map_count;
	mtk_msdc_soc_t soc;

	/* Fault injection knobs */
	uint32_t inject_datcrc_once;
	uint32_t inject_dattmo_once;
	uint32_t inject_busy_polls;
	bool     inject_combine_cmdrdy_xfer;

	/* Observability counters */
	uint32_t cmd12_count;
	uint32_t cmd17_count;
	uint32_t cmd18_count;
	uint32_t cmd24_count;
	uint32_t cmd25_count;
	uint32_t hw_write_cmds;
	uint32_t dma_runs;
} sim_msdc_t;

static void
sim_msdc_init(sim_msdc_t *s, uint8_t *disk, uint32_t sectors, mtk_msdc_soc_t soc)
{
	memset(s, 0, sizeof(*s));
	s->disk = disk;
	s->disk_sectors = sectors;
	s->soc = soc;
	/* Emulate LK's already-initialized HS400 8-bit configuration */
	s->msdc_cfg = MTK_MSDC_CFG_MODE | MTK_MSDC_CFG_CKSTB | (1u << 22) | (0x01u << 8);
	s->sdc_cfg = (2u << 16) | (0x50u << 24); /* 8-bit bus + DTOC */
}

static uint8_t *
sim_pa_to_ptr(sim_msdc_t *s, uint64_t pa, size_t len)
{
	for (uint32_t i = 0; i < s->pa_map_count; i++) {
		if (pa >= s->pa_map[i].pa &&
		    pa + len <= s->pa_map[i].pa + s->pa_map[i].len) {
			return s->pa_map[i].host_ptr + (pa - s->pa_map[i].pa);
		}
	}
	return NULL;
}

static void
sim_fifo_refill_rx(sim_msdc_t *s)
{
	if (!s->pio_active || s->pio_is_write) {
		return;
	}
	if (s->fifo_pos < s->fifo_len) {
		return;
	}
	if (s->xfer_byte_pos >= s->xfer_total_bytes) {
		return;
	}
	/* Mid-transfer fault injection */
	if (s->inject_datcrc_once > 0u && s->xfer_byte_pos >= 128u) {
		s->inject_datcrc_once--;
		s->msdc_int |= MTK_MSDC_INT_DATCRCERR;
		s->pio_active = false;
		return;
	}
	if (s->inject_dattmo_once > 0u) {
		s->inject_dattmo_once--;
		s->msdc_int |= MTK_MSDC_INT_DATTMO;
		s->pio_active = false;
		return;
	}

	uint32_t rem = s->xfer_total_bytes - s->xfer_byte_pos;
	uint32_t chunk = rem < MTK_MSDC_FIFO_SZ ? rem : MTK_MSDC_FIFO_SZ;
	uint64_t disk_off = s->xfer_lba * MTK_MSDC_SECTOR_SIZE + s->xfer_byte_pos;
	memcpy(s->fifo, s->disk + disk_off, chunk);
	s->fifo_pos = 0u;
	s->fifo_len = chunk;
}

static void
sim_fifo_drain_tx(sim_msdc_t *s)
{
	if (!s->pio_active || !s->pio_is_write || s->fifo_len == 0u) {
		return;
	}
	uint64_t disk_off = s->xfer_lba * MTK_MSDC_SECTOR_SIZE + s->xfer_byte_pos;
	memcpy(s->disk + disk_off, s->fifo, s->fifo_len);
	s->xfer_byte_pos += s->fifo_len;
	s->fifo_len = 0u;
	s->fifo_pos = 0u;
	if (s->xfer_byte_pos >= s->xfer_total_bytes) {
		s->pio_active = false;
		s->msdc_int |= MTK_MSDC_INT_XFER_COMPL;
	}
}

static void
sim_dma_execute(sim_msdc_t *s)
{
	s->dma_runs++;
	s->dma_cfg |= MTK_MSDC_DMA_CFG_STS;

	/* Verify CS12B == 0 (16-byte checksum mode) */
	bool check_cs = (s->dma_cfg & MTK_MSDC_DMA_CFG_DECSEN) != 0u;
	uint64_t gpd_pa = (uint64_t)s->dma_sa;
	if (mtk_msdc_soc_dma_addr_bits(s->soc) >= 36u) {
		gpd_pa |= ((uint64_t)(s->dma_sa_high & 0x0fu) << 32);
	}

	uint8_t *gpd_mem = sim_pa_to_ptr(s, gpd_pa, sizeof(mtk_msdc_gpd_t));
	if (gpd_mem == NULL) {
		s->msdc_int |= MTK_MSDC_INT_AXI_ERR;
		return;
	}
	mtk_msdc_gpd_t gpd0;
	memcpy(&gpd0, gpd_mem, sizeof(gpd0));

	if ((gpd0.w0 & MTK_GPD_HWO) == 0u || (gpd0.w0 & MTK_GPD_BDP) == 0u) {
		s->msdc_int |= MTK_MSDC_INT_DMAPRO;
		return;
	}
	if (check_cs && !mtk_msdc_dma_verify_checksum16(&gpd0)) {
		s->msdc_int |= MTK_MSDC_INT_GPDCSERR;
		return;
	}

	/* Verify 2-GPD null terminator quirk: next GPD MUST have HWO=0 */
	uint64_t next_gpd_pa = (uint64_t)gpd0.next;
	if (mtk_msdc_soc_dma_addr_bits(s->soc) >= 36u) {
		next_gpd_pa |= ((uint64_t)((gpd0.w0 >> MTK_GPD_NEXTH4_SHIFT) & 0x0fu) << 32);
	}
	uint8_t *gpd1_mem = sim_pa_to_ptr(s, next_gpd_pa, sizeof(mtk_msdc_gpd_t));
	if (gpd1_mem == NULL) {
		s->msdc_int |= MTK_MSDC_INT_AXI_ERR;
		return;
	}
	mtk_msdc_gpd_t gpd1;
	memcpy(&gpd1, gpd1_mem, sizeof(gpd1));
	if ((gpd1.w0 & MTK_GPD_HWO) != 0u) {
		s->msdc_int |= MTK_MSDC_INT_DMAPRO;
		return;
	}

	/* Walk BD chain */
	uint64_t cur_bd_pa = (uint64_t)gpd0.ptr;
	if (mtk_msdc_soc_dma_addr_bits(s->soc) >= 36u) {
		cur_bd_pa |= ((uint64_t)((gpd0.w0 >> MTK_GPD_PTRH4_SHIFT) & 0x0fu) << 32);
	}
	uint32_t xfer_off = 0u;
	uint64_t disk_base = s->xfer_lba * MTK_MSDC_SECTOR_SIZE;

	for (uint32_t guard = 0; guard < 1024u; guard++) {
		uint8_t *bd_mem = sim_pa_to_ptr(s, cur_bd_pa, sizeof(mtk_msdc_bd_t));
		if (bd_mem == NULL) {
			s->msdc_int |= MTK_MSDC_INT_AXI_ERR;
			return;
		}
		mtk_msdc_bd_t bd;
		memcpy(&bd, bd_mem, sizeof(bd));
		if (check_cs && !mtk_msdc_dma_verify_checksum16(&bd)) {
			s->msdc_int |= MTK_MSDC_INT_BDCSERR;
			return;
		}
		uint64_t buf_pa = (uint64_t)bd.ptr;
		if (mtk_msdc_soc_dma_addr_bits(s->soc) >= 36u) {
			buf_pa |= ((uint64_t)((bd.w0 >> MTK_BD_PTRH4_SHIFT) & 0x0fu) << 32);
		}
		uint32_t blen = bd.w3 & MTK_MSDC_BD_MAX_LEN;
		uint8_t *buf_ptr = sim_pa_to_ptr(s, buf_pa, blen);
		if (buf_ptr == NULL || xfer_off + blen > s->xfer_total_bytes) {
			s->msdc_int |= MTK_MSDC_INT_AXI_ERR;
			return;
		}
		if (s->dma_is_write) {
			memcpy(s->disk + disk_base + xfer_off, buf_ptr, blen);
		} else {
			memcpy(buf_ptr, s->disk + disk_base + xfer_off, blen);
		}
		xfer_off += blen;
		if ((bd.w0 & MTK_BD_EOL) != 0u) {
			break;
		}
		cur_bd_pa = (uint64_t)bd.next;
		if (mtk_msdc_soc_dma_addr_bits(s->soc) >= 36u) {
			cur_bd_pa |= ((uint64_t)((bd.w0 >> MTK_BD_NEXTH4_SHIFT) & 0x0fu) << 32);
		}
	}

	/* Hardware clears HWO on completion */
	gpd0.w0 &= ~MTK_GPD_HWO;
	memcpy(gpd_mem, &gpd0, sizeof(gpd0));

	if (xfer_off == s->xfer_total_bytes) {
		s->msdc_int |= MTK_MSDC_INT_XFER_COMPL;
	} else {
		s->msdc_int |= MTK_MSDC_INT_DATTMO;
	}
	s->dma_cmd_armed = false;
}

static uint32_t
sim_mmio_rd32(void *ctx, uint32_t off)
{
	sim_msdc_t *s = (sim_msdc_t *)ctx;
	switch (off) {
	case MTK_MSDC_CFG:         return s->msdc_cfg;
	case MTK_MSDC_INT:         return s->msdc_int;
	case MTK_MSDC_FIFOCS:
		if (s->pio_active && !s->pio_is_write) {
			sim_fifo_refill_rx(s);
			return (s->fifo_len - s->fifo_pos) & 0xffu;
		}
		if (s->pio_active && s->pio_is_write) {
			/* Drain TX FIFO smoothly on poll */
			sim_fifo_drain_tx(s);
			return (s->fifo_len & 0xffu) << 16;
		}
		return 0u;
	case MTK_MSDC_RXDATA: {
		if (!s->pio_active || s->pio_is_write) {
			return 0xdeadbeefu;
		}
		sim_fifo_refill_rx(s);
		if (s->fifo_len - s->fifo_pos < 4u) {
			return 0u;
		}
		uint32_t w = mtk_le32_load(s->fifo + s->fifo_pos);
		s->fifo_pos += 4u;
		s->xfer_byte_pos += 4u;
		if (s->xfer_byte_pos >= s->xfer_total_bytes) {
			s->pio_active = false;
			s->msdc_int |= MTK_MSDC_INT_XFER_COMPL;
		}
		return w;
	}
	case MTK_SDC_CFG:          return s->sdc_cfg;
	case MTK_SDC_STS:
		if (s->inject_busy_polls > 0u) {
			s->inject_busy_polls--;
			return MTK_SDC_STS_SDCBUSY;
		}
		return s->sdc_sts;
	case MTK_SDC_BLK_NUM:      return s->sdc_blk_num;
	case MTK_MSDC_DMA_SA_HIGH: return s->dma_sa_high;
	case MTK_MSDC_DMA_SA:      return s->dma_sa;
	case MTK_MSDC_DMA_CTRL:    return s->dma_ctrl;
	case MTK_MSDC_DMA_CFG:     return s->dma_cfg;
	default:                   return 0u;
	}
}

static void
sim_mmio_wr32(void *ctx, uint32_t off, uint32_t val)
{
	sim_msdc_t *s = (sim_msdc_t *)ctx;
	switch (off) {
	case MTK_MSDC_CFG:
		s->msdc_cfg = val;
		break;
	case MTK_MSDC_INT:
		/* W1C: clear bits written as 1 */
		s->msdc_int &= ~val;
		break;
	case MTK_MSDC_FIFOCS:
		if ((val & MTK_MSDC_FIFOCS_CLR) != 0u) {
			s->fifo_pos = 0u;
			s->fifo_len = 0u;
			s->pio_active = false;
		}
		break;
	case MTK_MSDC_TXDATA:
		if (s->pio_active && s->pio_is_write && s->fifo_len + 4u <= MTK_MSDC_FIFO_SZ) {
			mtk_le32_store(s->fifo + s->fifo_len, val);
			s->fifo_len += 4u;
			if (s->fifo_len == MTK_MSDC_FIFO_SZ ||
			    s->xfer_byte_pos + s->fifo_len >= s->xfer_total_bytes) {
				sim_fifo_drain_tx(s);
			}
		}
		break;
	case MTK_SDC_BLK_NUM:
		s->sdc_blk_num = val;
		break;
	case MTK_SDC_ARG:
		s->sdc_arg = val;
		break;
	case MTK_SDC_CMD: {
		s->sdc_cmd = val;
		uint32_t opc = val & 0x3fu;
		uint32_t rsptyp = (val >> 7) & 0x7u;
		bool is_pio = (s->msdc_cfg & MTK_MSDC_CFG_PIO) != 0u;

		if (opc == MTK_MMC_CMD_STOP_XFER) {
			s->cmd12_count++;
			/* Verify R1B = 7 per MT6757CD/MT6797 vendor drivers */
			if (rsptyp == 7u && (val & MTK_MSDC_CMD_STOP) != 0u) {
				s->msdc_int |= MTK_MSDC_INT_CMDRDY;
			} else {
				s->msdc_int |= MTK_MSDC_INT_RSPCRCERR;
			}
			break;
		}

		if (opc == MTK_MMC_CMD_READ_SINGLE || opc == MTK_MMC_CMD_READ_MULTI ||
		    opc == MTK_MMC_CMD_WRITE_SINGLE || opc == MTK_MMC_CMD_WRITE_MULTI) {
			bool is_wr = (opc == MTK_MMC_CMD_WRITE_SINGLE || opc == MTK_MMC_CMD_WRITE_MULTI);
			if (opc == MTK_MMC_CMD_READ_SINGLE)  s->cmd17_count++;
			if (opc == MTK_MMC_CMD_READ_MULTI)   s->cmd18_count++;
			if (opc == MTK_MMC_CMD_WRITE_SINGLE) s->cmd24_count++;
			if (opc == MTK_MMC_CMD_WRITE_MULTI)  s->cmd25_count++;
			if (is_wr) s->hw_write_cmds++;

			uint32_t blk = s->sdc_blk_num;
			if (s->sdc_arg + blk > s->disk_sectors) {
				s->msdc_int |= MTK_MSDC_INT_CMDTMO;
				break;
			}
			s->xfer_lba = s->sdc_arg;
			s->xfer_blocks = blk;
			s->xfer_byte_pos = 0u;
			s->xfer_total_bytes = blk * MTK_MSDC_SECTOR_SIZE;
			s->fifo_pos = 0u;
			s->fifo_len = 0u;

			if (is_pio) {
				s->pio_active = true;
				s->pio_is_write = is_wr;
				s->msdc_int |= MTK_MSDC_INT_CMDRDY;
				if (s->inject_combine_cmdrdy_xfer && !is_wr) {
					/* Simulate early XFER_COMPL coalesced with CMDRDY */
					s->inject_combine_cmdrdy_xfer = false;
					s->msdc_int |= MTK_MSDC_INT_XFER_COMPL;
				}
			} else {
				s->dma_cmd_armed = true;
				s->dma_is_write = is_wr;
				s->msdc_int |= MTK_MSDC_INT_CMDRDY;
			}
		}
		break;
	}
	case MTK_MSDC_DMA_SA_HIGH:
		s->dma_sa_high = val & 0x0fu;
		break;
	case MTK_MSDC_DMA_SA:
		s->dma_sa = val;
		break;
	case MTK_MSDC_DMA_CFG:
		/* Preserve STS (RO bit 0), update RW bits */
		s->dma_cfg = (s->dma_cfg & MTK_MSDC_DMA_CFG_STS) | (val & ~MTK_MSDC_DMA_CFG_STS);
		break;
	case MTK_MSDC_DMA_CTRL:
		s->dma_ctrl = val;
		if ((val & MTK_MSDC_DMA_CTRL_START) != 0u && s->dma_cmd_armed) {
			sim_dma_execute(s);
		}
		if ((val & MTK_MSDC_DMA_CTRL_STOP) != 0u) {
			s->dma_cfg &= ~MTK_MSDC_DMA_CFG_STS;
		}
		break;
	default:
		break;
	}
}

/* =========================================================================
 * Synthetic 512B-Sector GPT + APFS Disk Builder
 * ========================================================================= */

typedef struct {
	const char *name;
	uint64_t    first_lba;
	uint64_t    last_lba;
} synth_part_spec_t;

static void
put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void
put_le64(uint8_t *p, uint64_t v)
{
	mtk_le32_store(p, (uint32_t)(v & 0xffffffffULL));
	mtk_le32_store(p + 4, (uint32_t)(v >> 32));
}

static void
build_synthetic_gpt_disk(uint8_t *disk, uint32_t total_sectors,
                         const synth_part_spec_t *specs, size_t spec_count)
{
	memset(disk, 0, (size_t)total_sectors * MTK_MSDC_SECTOR_SIZE);

	/* Fill user area with deterministic pattern so reads can be verified */
	for (uint32_t s = 34u; s < total_sectors - 33u; s++) {
		uint8_t *sec = disk + (size_t)s * MTK_MSDC_SECTOR_SIZE;
		for (uint32_t b = 0; b < MTK_MSDC_SECTOR_SIZE; b++) {
			sec[b] = (uint8_t)((s * 31u + b * 7u) ^ 0x5au);
		}
	}

	/* LBA 0: Protective MBR */
	uint8_t *mbr = disk;
	mbr[446 + 4] = 0xeeu; /* GPT protective partition type */
	mtk_le32_store(mbr + 446 + 8, 1u);
	mtk_le32_store(mbr + 446 + 12, total_sectors - 1u);
	mbr[510] = 0x55u;
	mbr[511] = 0xaau;

	/* LBA 2..33: 128 x 128-byte GPT partition entries */
	uint8_t *entries = disk + 2u * MTK_MSDC_SECTOR_SIZE;
	for (size_t i = 0; i < spec_count; i++) {
		uint8_t *e = entries + i * MTK_GPT_ENTRY_SIZE;
		/* Non-zero Type GUID & Unique GUID */
		e[0] = 0xa2u; e[1] = 0xa0u; e[2] = (uint8_t)(i + 1u);
		e[16] = 0x10u; e[17] = (uint8_t)(i + 1u);
		put_le64(e + 32, specs[i].first_lba);
		put_le64(e + 40, specs[i].last_lba);
		const char *nm = specs[i].name;
		for (size_t k = 0; nm[k] != '\0' && k < 36u; k++) {
			put_le16(e + 56u + 2u * k, (uint16_t)(uint8_t)nm[k]);
		}
	}
	uint32_t entries_crc = mtk_gpt_crc32(entries, MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE);

	/* LBA 1: Primary GPT Header */
	uint8_t *hdr = disk + 1u * MTK_MSDC_SECTOR_SIZE;
	memcpy(hdr + 0, "EFI PART", 8u);
	mtk_le32_store(hdr + 8, MTK_GPT_REVISION_1_0);
	mtk_le32_store(hdr + 12, 92u);
	mtk_le32_store(hdr + 16, 0u); /* CRC32 placeholder */
	mtk_le32_store(hdr + 20, 0u);
	put_le64(hdr + 24, 1u);
	put_le64(hdr + 32, total_sectors - 1u);
	put_le64(hdr + 40, 34u);
	put_le64(hdr + 48, total_sectors - 34u);
	hdr[56] = 0x77u; /* Disk GUID */
	put_le64(hdr + 72, 2u);
	mtk_le32_store(hdr + 80, MTK_GPT_MAX_ENTRIES);
	mtk_le32_store(hdr + 84, MTK_GPT_ENTRY_SIZE);
	mtk_le32_store(hdr + 88, entries_crc);
	uint32_t hdr_crc = mtk_gpt_crc32(hdr, 92u);
	mtk_le32_store(hdr + 16, hdr_crc);
}

static const synth_part_spec_t k_meizu_parts[] = {
	{ "preloader", 34,   63   },
	{ "proinfo",   64,   95   },
	{ "nvram",     96,   127  },
	{ "nvdata",    128,  159  },
	{ "protect1",  160,  191  },
	{ "protect2",  192,  223  },
	{ "seccfg",    224,  255  },
	{ "efuse",     256,  271  },
	{ "lk",        272,  303  },
	{ "lk2",       304,  335  },
	{ "boot",      336,  399  },
	{ "recovery",  400,  463  },
	{ "tee1",      464,  495  },
	{ "tee2",      496,  527  },
	{ "boot_a",    528,  559  },
	{ "lk_b",      560,  591  },
	{ "system",    600,  999  },
	{ "xnusys",    1000, 1999 },
	{ "userdata",  2000, 3999 }
};

static int
sim_ctrl_sector_read(void *ctx, uint64_t lba, uint32_t blocks, uint8_t *dst)
{
	return mtk_msdc_pio_read_retrying((mtk_msdc_ctrl_t *)ctx, lba, blocks, dst);
}

/* =========================================================================
 * Test 1: Stage-1 Zero-Reinit Polled PIO Single/Multi-Block Read & LK Preserve
 * ========================================================================= */

static int
test_pio_single_and_multi_read(void)
{
	uint8_t *disk = (uint8_t *)malloc(SIM_DISK_BYTES);
	ASSERT_TRUE(disk != NULL);
	build_synthetic_gpt_disk(disk, SIM_DISK_SECTORS, k_meizu_parts,
	                         sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));

	sim_msdc_t sim;
	sim_msdc_init(&sim, disk, SIM_DISK_SECTORS, MTK_MSDC_SOC_MT6757CD);
	uint32_t orig_cfg_nonpio = sim.msdc_cfg & ~MTK_MSDC_CFG_PIO;
	uint32_t orig_sdc_cfg = sim.sdc_cfg;

	mtk_msdc_ctrl_t ctrl;
	mtk_msdc_mmio_ops_t ops = { sim_mmio_rd32, sim_mmio_wr32 };
	mtk_msdc_ctrl_init(&ctrl, MTK_MSDC_SOC_MT6757CD, ops, &sim);
	ctrl.idle_spin_limit = 1000u;
	ctrl.int_spin_limit = 1000u;
	ctrl.fifo_spin_limit = 1000u;

	/* Single-block CMD17 read with initial SDC_STS busy wait */
	sim.inject_busy_polls = 5u;
	uint8_t sec1[MTK_MSDC_SECTOR_SIZE];
	ASSERT_EQ_INT(mtk_msdc_pio_read_blocks(&ctrl, 1000u, 1u, sec1), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(sec1, disk + 1000u * MTK_MSDC_SECTOR_SIZE, MTK_MSDC_SECTOR_SIZE) == 0);
	ASSERT_EQ_U64(sim.cmd17_count, 1u);
	ASSERT_EQ_U64(sim.cmd12_count, 0u);

	/* Multi-block CMD18 + CMD12 read (16 sectors = 8 KiB across 64 FIFO refills) */
	uint8_t buf8k[16u * MTK_MSDC_SECTOR_SIZE];
	ASSERT_EQ_INT(mtk_msdc_pio_read_blocks(&ctrl, 1050u, 16u, buf8k), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(buf8k, disk + 1050u * MTK_MSDC_SECTOR_SIZE, sizeof(buf8k)) == 0);
	ASSERT_EQ_U64(sim.cmd18_count, 1u);
	ASSERT_EQ_U64(sim.cmd12_count, 1u);

	/* Early XFER_COMPL coalesced with CMDRDY must not be lost */
	sim.inject_combine_cmdrdy_xfer = true;
	ASSERT_EQ_INT(mtk_msdc_pio_read_blocks(&ctrl, 1100u, 1u, sec1), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(sec1, disk + 1100u * MTK_MSDC_SECTOR_SIZE, MTK_MSDC_SECTOR_SIZE) == 0);

	/* LK's clock/HS400/bus-width bits MUST be preserved untouched */
	ASSERT_EQ_U64(sim.msdc_cfg & ~MTK_MSDC_CFG_PIO, orig_cfg_nonpio);
	ASSERT_EQ_U64(sim.sdc_cfg, orig_sdc_cfg);
	ASSERT_EQ_U64(ctrl.reads, 3u);
	ASSERT_EQ_U64(ctrl.read_blocks, 18u);

	free(disk);
	return 0;
}

/* =========================================================================
 * Test 2: CRC & Timeout Error Recovery (Retry Once + CMD12 + FIFO Clear)
 * ========================================================================= */

static int
test_pio_crc_and_timeout_recovery(void)
{
	uint8_t *disk = (uint8_t *)malloc(SIM_DISK_BYTES);
	ASSERT_TRUE(disk != NULL);
	build_synthetic_gpt_disk(disk, SIM_DISK_SECTORS, k_meizu_parts,
	                         sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));

	sim_msdc_t sim;
	sim_msdc_init(&sim, disk, SIM_DISK_SECTORS, MTK_MSDC_SOC_MT6797);

	mtk_msdc_ctrl_t ctrl;
	mtk_msdc_mmio_ops_t ops = { sim_mmio_rd32, sim_mmio_wr32 };
	mtk_msdc_ctrl_init(&ctrl, MTK_MSDC_SOC_MT6797, ops, &sim);
	ctrl.idle_spin_limit = 1000u;
	ctrl.int_spin_limit = 1000u;
	ctrl.fifo_spin_limit = 1000u;

	/* Inject transient DATCRCERR on attempt 1 of multi-block read */
	uint8_t buf[4u * MTK_MSDC_SECTOR_SIZE];
	sim.inject_datcrc_once = 1u;
	ASSERT_EQ_INT(mtk_msdc_pio_read_retrying(&ctrl, 1200u, 4u, buf), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(buf, disk + 1200u * MTK_MSDC_SECTOR_SIZE, sizeof(buf)) == 0);
	ASSERT_EQ_U64(ctrl.errors, 1u);
	ASSERT_EQ_U64(ctrl.retries, 1u);
	ASSERT_TRUE(sim.cmd12_count >= 2u); /* stop on CRC fail + recover + final CMD18 stop */

	/* Inject transient DATTMO on attempt 1 */
	sim.inject_dattmo_once = 1u;
	ASSERT_EQ_INT(mtk_msdc_pio_read_retrying(&ctrl, 1210u, 2u, buf), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(buf, disk + 1210u * MTK_MSDC_SECTOR_SIZE, 2u * MTK_MSDC_SECTOR_SIZE) == 0);
	ASSERT_EQ_U64(ctrl.errors, 2u);
	ASSERT_EQ_U64(ctrl.retries, 2u);

	/* Persistent CRC error (2 failures in a row) must return MTK_MSDC_ERR_CRC */
	sim.inject_datcrc_once = 2u;
	ASSERT_EQ_INT(mtk_msdc_pio_read_retrying(&ctrl, 1220u, 2u, buf), MTK_MSDC_ERR_CRC);
	ASSERT_EQ_U64(ctrl.errors, 4u);

	free(disk);
	return 0;
}

/* =========================================================================
 * Test 3: PIO Write Safety Gate (RO by default; guarded CMD24/CMD25 when RW)
 * ========================================================================= */

static int
test_pio_write_gating(void)
{
	uint8_t *disk = (uint8_t *)malloc(SIM_DISK_BYTES);
	ASSERT_TRUE(disk != NULL);
	build_synthetic_gpt_disk(disk, SIM_DISK_SECTORS, k_meizu_parts,
	                         sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));

	sim_msdc_t sim;
	sim_msdc_init(&sim, disk, SIM_DISK_SECTORS, MTK_MSDC_SOC_MT6757CD);

	mtk_msdc_ctrl_t ctrl;
	mtk_msdc_mmio_ops_t ops = { sim_mmio_rd32, sim_mmio_wr32 };
	mtk_msdc_ctrl_init(&ctrl, MTK_MSDC_SOC_MT6757CD, ops, &sim);

	/* Default MUST be strictly read-only */
	ASSERT_TRUE(!ctrl.write_enabled);
	uint8_t payload[2u * MTK_MSDC_SECTOR_SIZE];
	memset(payload, 0xaa, sizeof(payload));
	uint8_t orig[2u * MTK_MSDC_SECTOR_SIZE];
	memcpy(orig, disk + 1500u * MTK_MSDC_SECTOR_SIZE, sizeof(orig));

	ASSERT_EQ_INT(mtk_msdc_pio_write_blocks(&ctrl, 1500u, 1u, payload), MTK_MSDC_ERR_RO);
	ASSERT_EQ_INT(mtk_msdc_pio_write_blocks(&ctrl, 1500u, 2u, payload), MTK_MSDC_ERR_RO);
	ASSERT_EQ_U64(sim.hw_write_cmds, 0u);
	ASSERT_TRUE(memcmp(disk + 1500u * MTK_MSDC_SECTOR_SIZE, orig, sizeof(orig)) == 0);

	/* Unlock explicitly -> CMD24 and CMD25 succeed and persist */
	ctrl.write_enabled = true;
	ASSERT_EQ_INT(mtk_msdc_pio_write_blocks(&ctrl, 1500u, 1u, payload), MTK_MSDC_OK);
	ASSERT_EQ_U64(sim.cmd24_count, 1u);
	memset(payload, 0x55, sizeof(payload));
	ASSERT_EQ_INT(mtk_msdc_pio_write_blocks(&ctrl, 1501u, 2u, payload), MTK_MSDC_OK);
	ASSERT_EQ_U64(sim.cmd25_count, 1u);
	ASSERT_EQ_U64(sim.cmd12_count, 1u);

	uint8_t readback[2u * MTK_MSDC_SECTOR_SIZE];
	ASSERT_EQ_INT(mtk_msdc_pio_read_blocks(&ctrl, 1501u, 2u, readback), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(readback, payload, sizeof(payload)) == 0);

	free(disk);
	return 0;
}

/* =========================================================================
 * Test 4: Stage-2 GPD 2-Descriptor Checksum Math + 4 GiB / 36-bit PA Cap
 * ========================================================================= */

static int
test_dma_gpd_bd_checksum_and_pa_caps(void)
{
	mtk_msdc_gpd_t gpds[MTK_MSDC_GPD_COUNT];
	mtk_msdc_bd_t bds[4];
	mtk_msdc_dma_reg_cfg_t cfg;

	/* 1. Multi-segment scatter-gather on MT6757CD (PRO 7, 36-bit PA > 4 GiB!) */
	uint64_t gpd_pa_hi = 0x180000100ULL; /* 6 GiB + 0x100 */
	uint64_t bd_pa_hi  = 0x240000200ULL; /* 9 GiB + 0x200 */
	mtk_msdc_dma_seg_t segs_hi[3] = {
		{ 0x100001000ULL, 512u  },
		{ 0x380002000ULL, 1024u },
		{ 0xf00003000ULL, 512u  }
	};
	ASSERT_EQ_INT(mtk_msdc_dma_build_chain(MTK_MSDC_SOC_MT6757CD, gpds, gpd_pa_hi,
	                                       bds, bd_pa_hi, 4u, segs_hi, 3u, true, &cfg),
	              MTK_MSDC_OK);

	/* Verify 2-GPD linked-list quirk */
	ASSERT_TRUE((gpds[0].w0 & MTK_GPD_HWO) != 0u);
	ASSERT_TRUE((gpds[0].w0 & MTK_GPD_BDP) != 0u);
	ASSERT_EQ_U64(gpds[0].next, (uint32_t)(gpd_pa_hi + 28u));
	ASSERT_EQ_U64((gpds[0].w0 >> MTK_GPD_NEXTH4_SHIFT) & 0x0fu, 0x1u);
	ASSERT_EQ_U64(gpds[0].ptr, (uint32_t)bd_pa_hi);
	ASSERT_EQ_U64((gpds[0].w0 >> MTK_GPD_PTRH4_SHIFT) & 0x0fu, 0x2u);
	ASSERT_EQ_U64(gpds[1].w0, 0u);
	ASSERT_EQ_U64(gpds[1].next, 0u);
	ASSERT_EQ_U64(gpds[1].ptr, 0u);

	/* Verify 16-byte 8-bit checksum on GPD[0] and all 3 BDs */
	ASSERT_TRUE(mtk_msdc_dma_verify_checksum16(&gpds[0]));
	for (uint32_t i = 0; i < 3u; i++) {
		ASSERT_TRUE(mtk_msdc_dma_verify_checksum16(&bds[i]));
		ASSERT_EQ_U64((bds[i].w0 & MTK_BD_EOL) != 0u, (i == 2u) ? 1u : 0u);
		ASSERT_EQ_U64((bds[i].w0 >> MTK_BD_PTRH4_SHIFT) & 0x0fu, (segs_hi[i].pa >> 32) & 0x0fu);
	}
	ASSERT_EQ_U64(cfg.dma_sa_high, 0x1u);
	ASSERT_EQ_U64(cfg.dma_sa, 0x80000100u);
	ASSERT_EQ_U64(cfg.total_bytes, 2048u);
	ASSERT_TRUE((cfg.dma_cfg & MTK_MSDC_DMA_CFG_DECSEN) != 0u);
	ASSERT_TRUE((cfg.dma_cfg & MTK_MSDC_DMA_CFG_CS12B) == 0u);

	/* 2. MT6757CD MUST reject PA >= 64 GiB (36-bit cap) */
	mtk_msdc_dma_seg_t seg_64g = { 0x1000000000ULL, 512u };
	ASSERT_EQ_INT(mtk_msdc_dma_build_chain(MTK_MSDC_SOC_MT6757CD, gpds, gpd_pa_hi,
	                                       bds, bd_pa_hi, 4u, &seg_64g, 1u, true, &cfg),
	              MTK_MSDC_ERR_PA_RANGE);

	/* 3. MT6797 (MX6, 32-bit safe cap) MUST reject ANY PA >= 4 GiB */
	mtk_msdc_dma_seg_t seg_4g = { 0x100000000ULL, 512u };
	ASSERT_EQ_INT(mtk_msdc_dma_build_chain(MTK_MSDC_SOC_MT6797, gpds, 0x80000100ULL,
	                                       bds, 0x80000200ULL, 4u, &seg_4g, 1u, true, &cfg),
	              MTK_MSDC_ERR_PA_RANGE);
	ASSERT_EQ_INT(mtk_msdc_dma_build_chain(MTK_MSDC_SOC_MT6797, gpds, 0x100000100ULL,
	                                       bds, 0x80000200ULL, 4u, &(mtk_msdc_dma_seg_t){ 0x80010000ULL, 512u },
	                                       1u, true, &cfg),
	              MTK_MSDC_ERR_PA_RANGE);

	/* 4. End-to-end simulated DMA transfer (read + checksum tamper detection + RO gate) */
	uint8_t *disk = (uint8_t *)malloc(SIM_DISK_BYTES);
	ASSERT_TRUE(disk != NULL);
	build_synthetic_gpt_disk(disk, SIM_DISK_SECTORS, k_meizu_parts,
	                         sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));

	sim_msdc_t sim;
	sim_msdc_init(&sim, disk, SIM_DISK_SECTORS, MTK_MSDC_SOC_MT6757CD);
	uint8_t dma_buf0[1024], dma_buf1[1024];
	memset(dma_buf0, 0, sizeof(dma_buf0));
	memset(dma_buf1, 0, sizeof(dma_buf1));

	/* Map descriptors and buffers above 4 GiB to prove 36-bit DMA_SA_HIGH + ptrh4 works */
	sim.pa_map[0] = (sim_pa_map_t){ 0x180000000ULL, (uint8_t *)gpds, sizeof(gpds) };
	sim.pa_map[1] = (sim_pa_map_t){ 0x240000000ULL, (uint8_t *)bds, sizeof(bds) };
	sim.pa_map[2] = (sim_pa_map_t){ 0x300001000ULL, dma_buf0, sizeof(dma_buf0) };
	sim.pa_map[3] = (sim_pa_map_t){ 0x300008000ULL, dma_buf1, sizeof(dma_buf1) };
	sim.pa_map_count = 4u;

	mtk_msdc_dma_seg_t sg[2] = {
		{ 0x300001000ULL, 1024u },
		{ 0x300008000ULL, 1024u }
	};
	ASSERT_EQ_INT(mtk_msdc_dma_build_chain(MTK_MSDC_SOC_MT6757CD, gpds, 0x180000000ULL,
	                                       bds, 0x240000000ULL, 4u, sg, 2u, true, &cfg),
	              MTK_MSDC_OK);

	mtk_msdc_ctrl_t ctrl;
	mtk_msdc_mmio_ops_t ops = { sim_mmio_rd32, sim_mmio_wr32 };
	mtk_msdc_ctrl_init(&ctrl, MTK_MSDC_SOC_MT6757CD, ops, &sim);

	ASSERT_EQ_INT(mtk_msdc_dma_xfer_blocks(&ctrl, 1020u, 4u, false, &cfg), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(dma_buf0, disk + 1020u * MTK_MSDC_SECTOR_SIZE, 1024u) == 0);
	ASSERT_TRUE(memcmp(dma_buf1, disk + 1022u * MTK_MSDC_SECTOR_SIZE, 1024u) == 0);
	ASSERT_EQ_U64(sim.dma_runs, 1u);
	ASSERT_EQ_U64(sim.cmd12_count, 1u);

	/* DMA write MUST be refused when write_enabled == false */
	ASSERT_EQ_INT(mtk_msdc_dma_xfer_blocks(&ctrl, 1020u, 4u, true, &cfg), MTK_MSDC_ERR_RO);

	/* Tamper with GPD checksum -> simulated hardware must raise GPDCSERR */
	ASSERT_EQ_INT(mtk_msdc_dma_build_chain(MTK_MSDC_SOC_MT6757CD, gpds, 0x180000000ULL,
	                                       bds, 0x240000000ULL, 4u, sg, 2u, true, &cfg),
	              MTK_MSDC_OK);
	gpds[0].w0 ^= (1u << 8);
	ASSERT_EQ_INT(mtk_msdc_dma_xfer_blocks(&ctrl, 1020u, 4u, false, &cfg), MTK_MSDC_ERR_IO);
	ASSERT_TRUE((ctrl.last_status & MTK_MSDC_INT_GPDCSERR) != 0u);

	free(disk);
	return 0;
}

/* =========================================================================
 * Test 5: Full GPT CRC32 Parser, UTF-16LE Lookup, APFS NXSB Measurement
 * ========================================================================= */

static int
test_gpt_parse_and_corruption_checks(void)
{
	uint8_t *disk = (uint8_t *)malloc(SIM_DISK_BYTES);
	uint8_t *scratch = (uint8_t *)malloc(MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE);
	ASSERT_TRUE(disk != NULL && scratch != NULL);

	build_synthetic_gpt_disk(disk, SIM_DISK_SECTORS, k_meizu_parts,
	                         sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));

	/* Place a valid 256-KiB APFS container ("NXSB") at start of xnusys (LBA 1000) */
	uint8_t *nxsb = disk + 1000u * MTK_MSDC_SECTOR_SIZE;
	mtk_le32_store(nxsb + 32, 0x4253584eu); /* "NXSB" */
	mtk_le32_store(nxsb + 36, 4096u);       /* 4 KiB block size */
	put_le64(nxsb + 40, 64u);               /* 64 * 4 KiB = 256 KiB = 512 sectors */

	sim_msdc_t sim;
	sim_msdc_init(&sim, disk, SIM_DISK_SECTORS, MTK_MSDC_SOC_MT6757CD);
	mtk_msdc_ctrl_t ctrl;
	mtk_msdc_mmio_ops_t ops = { sim_mmio_rd32, sim_mmio_wr32 };
	mtk_msdc_ctrl_init(&ctrl, MTK_MSDC_SOC_MT6757CD, ops, &sim);

	mtk_gpt_table_t gpt;
	ASSERT_EQ_INT(mtk_gpt_parse(sim_ctrl_sector_read, &ctrl, scratch,
	                            MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE, &gpt),
	              MTK_MSDC_OK);
	ASSERT_EQ_U64(gpt.part_count, sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));

	const mtk_gpt_part_t *xnusys = mtk_gpt_find_partition(&gpt, "xnusys");
	const mtk_gpt_part_t *userdata = mtk_gpt_find_partition(&gpt, "userdata");
	const mtk_gpt_part_t *system_p = mtk_gpt_find_partition(&gpt, "system");
	ASSERT_TRUE(xnusys != NULL && userdata != NULL && system_p != NULL);
	ASSERT_EQ_U64(xnusys->first_lba, 1000u);
	ASSERT_EQ_U64(xnusys->last_lba, 1999u);
	ASSERT_EQ_U64(userdata->first_lba, 2000u);
	ASSERT_TRUE(mtk_gpt_find_partition(&gpt, "nonexistent") == NULL);

	/* Measure APFS container inside xnusys -> 512 sectors */
	uint64_t apfs_blks = mtk_apfs_measure_containers(sim_ctrl_sector_read, &ctrl,
	                                                 xnusys->first_lba,
	                                                 xnusys->last_lba - xnusys->first_lba + 1u);
	ASSERT_EQ_U64(apfs_blks, 512u);

	/* Corruption test A: flip 1 bit in GPT header -> CRC32 MUST reject */
	disk[1u * MTK_MSDC_SECTOR_SIZE + 56u] ^= 0x01u;
	ASSERT_EQ_INT(mtk_gpt_parse(sim_ctrl_sector_read, &ctrl, scratch,
	                            MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE, &gpt),
	              MTK_MSDC_ERR_GPT);
	disk[1u * MTK_MSDC_SECTOR_SIZE + 56u] ^= 0x01u;

	/* Corruption test B: flip 1 bit in Partition Entry Array -> CRC32 MUST reject */
	disk[2u * MTK_MSDC_SECTOR_SIZE + 60u] ^= 0x01u;
	ASSERT_EQ_INT(mtk_gpt_parse(sim_ctrl_sector_read, &ctrl, scratch,
	                            MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE, &gpt),
	              MTK_MSDC_ERR_GPT);
	disk[2u * MTK_MSDC_SECTOR_SIZE + 60u] ^= 0x01u;

	/* Corruption test C: bad Protective MBR boot signature -> MUST reject */
	disk[510] = 0x00u;
	ASSERT_EQ_INT(mtk_gpt_parse(sim_ctrl_sector_read, &ctrl, scratch,
	                            MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE, &gpt),
	              MTK_MSDC_ERR_GPT);

	free(scratch);
	free(disk);
	return 0;
}

/* =========================================================================
 * Test 6: 100% Critical-Partition Write-Denylist & Overlap Protection
 * ========================================================================= */

static int
test_critical_partition_denylist_enforcement(void)
{
	uint8_t *disk = (uint8_t *)malloc(SIM_DISK_BYTES);
	uint8_t *scratch = (uint8_t *)malloc(MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE);
	ASSERT_TRUE(disk != NULL && scratch != NULL);

	build_synthetic_gpt_disk(disk, SIM_DISK_SECTORS, k_meizu_parts,
	                         sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));

	sim_msdc_t sim;
	sim_msdc_init(&sim, disk, SIM_DISK_SECTORS, MTK_MSDC_SOC_MT6757CD);
	mtk_msdc_ctrl_t ctrl;
	mtk_msdc_mmio_ops_t ops = { sim_mmio_rd32, sim_mmio_wr32 };
	mtk_msdc_ctrl_init(&ctrl, MTK_MSDC_SOC_MT6757CD, ops, &sim);

	mtk_gpt_table_t gpt;
	ASSERT_EQ_INT(mtk_gpt_parse(sim_ctrl_sector_read, &ctrl, scratch,
	                            MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE, &gpt),
	              MTK_MSDC_OK);

	/* EVERY critical Android/MTK partition MUST be rejected even with rw_enabled = true! */
	static const char *const k_must_block[] = {
		"preloader", "lk", "lk2", "seccfg", "boot", "recovery",
		"tee1", "tee2", "nvram", "nvdata", "proinfo",
		"protect1", "protect2", "efuse", "boot_a", "lk_b"
	};
	for (size_t i = 0; i < sizeof(k_must_block) / sizeof(k_must_block[0]); i++) {
		const mtk_gpt_part_t *p = mtk_gpt_find_partition(&gpt, k_must_block[i]);
		ASSERT_TRUE(p != NULL);
		ASSERT_TRUE(p->is_protected);
		ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, p, p->first_lba, 1u, true),
		              MTK_MSDC_ERR_PROTECTED);
	}

	/* Case-insensitive & slot-suffix checks */
	ASSERT_TRUE(mtk_gpt_is_protected_name("BOOT"));
	ASSERT_TRUE(mtk_gpt_is_protected_name("NvRam"));
	ASSERT_TRUE(mtk_gpt_is_protected_name("seccfg_a"));
	ASSERT_TRUE(mtk_gpt_is_protected_name("preloader_b"));
	ASSERT_TRUE(mtk_gpt_is_protected_name(""));
	ASSERT_TRUE(!mtk_gpt_is_protected_name("xnusys"));
	ASSERT_TRUE(!mtk_gpt_is_protected_name("userdata"));

	/* Valid writable partition xnusys */
	const mtk_gpt_part_t *xnusys = mtk_gpt_find_partition(&gpt, "xnusys");
	ASSERT_TRUE(xnusys != NULL && !xnusys->is_protected);

	/* RO default rejects even valid xnusys */
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, xnusys->first_lba, 1u, false),
	              MTK_MSDC_ERR_RO);

	/* rw=1 allows strictly in-bounds write to xnusys */
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, xnusys->first_lba, 8u, true),
	              MTK_MSDC_OK);
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, xnusys->last_lba, 1u, true),
	              MTK_MSDC_OK);

	/* Out-of-bounds writes on xnusys MUST be rejected */
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, xnusys->first_lba - 1u, 1u, true),
	              MTK_MSDC_ERR_RANGE);
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, xnusys->last_lba, 2u, true),
	              MTK_MSDC_ERR_RANGE);
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, UINT64_MAX - 1u, 4u, true),
	              MTK_MSDC_ERR_RANGE);

	/* MBR (LBA 0), Primary GPT (LBA 1..33), Backup GPT (> last_usable) MUST be rejected */
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, 0u, 1u, true), MTK_MSDC_ERR_PROTECTED);
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, 1u, 1u, true), MTK_MSDC_ERR_PROTECTED);
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, xnusys, gpt.last_usable_lba + 1u, 1u, true),
	              MTK_MSDC_ERR_PROTECTED);

	/* Adversarial overlapping GPT entry pointing into seccfg LBA range MUST be blocked */
	mtk_gpt_part_t evil = *xnusys;
	strcpy(evil.name, "evil_alias");
	evil.is_protected = false;
	evil.first_lba = 200u; /* overlaps protect2(192..223) and seccfg(224..255) */
	evil.last_lba = 260u;
	ASSERT_EQ_INT(mtk_gpt_check_write_allowed(&gpt, &evil, 224u, 4u, true),
	              MTK_MSDC_ERR_PROTECTED);

	free(scratch);
	free(disk);
	return 0;
}

/* =========================================================================
 * Test 7: RAM-COW Read-After-Write Overlay + Coalescing + Atomic ENOSPC
 * ========================================================================= */

typedef struct {
	mtk_msdc_ctrl_t *ctrl;
	uint64_t         part_lba;
	uint32_t         base_read_calls;
	uint32_t         fail_alloc_after;
	uint32_t         alloc_calls;
} cow_test_ctx_t;

static void *
cow_test_alloc(void *ctx, size_t bytes)
{
	cow_test_ctx_t *tc = (cow_test_ctx_t *)ctx;
	tc->alloc_calls++;
	if (tc->fail_alloc_after > 0u && tc->alloc_calls > tc->fail_alloc_after) {
		return NULL;
	}
	return malloc(bytes);
}

static void
cow_test_release(void *ctx, void *ptr, size_t bytes)
{
	(void)ctx;
	(void)bytes;
	free(ptr);
}

static int
cow_test_read_base(void *ctx, uint64_t offset, void *dst, size_t len)
{
	cow_test_ctx_t *tc = (cow_test_ctx_t *)ctx;
	tc->base_read_calls++;
	uint64_t lba = tc->part_lba + (offset / MTK_MSDC_SECTOR_SIZE);
	uint32_t blocks = (uint32_t)(len / MTK_MSDC_SECTOR_SIZE);
	return mtk_msdc_pio_read_retrying(tc->ctrl, lba, blocks, (uint8_t *)dst);
}

static int
test_ramcow_overlay_and_budget(void)
{
	uint8_t *disk = (uint8_t *)malloc(SIM_DISK_BYTES);
	uint8_t *disk_orig = (uint8_t *)malloc(SIM_DISK_BYTES);
	ASSERT_TRUE(disk != NULL && disk_orig != NULL);

	build_synthetic_gpt_disk(disk, SIM_DISK_SECTORS, k_meizu_parts,
	                         sizeof(k_meizu_parts) / sizeof(k_meizu_parts[0]));
	memcpy(disk_orig, disk, SIM_DISK_BYTES);

	sim_msdc_t sim;
	sim_msdc_init(&sim, disk, SIM_DISK_SECTORS, MTK_MSDC_SOC_MT6757CD);
	mtk_msdc_ctrl_t ctrl;
	mtk_msdc_mmio_ops_t ops = { sim_mmio_rd32, sim_mmio_wr32 };
	mtk_msdc_ctrl_init(&ctrl, MTK_MSDC_SOC_MT6757CD, ops, &sim);
	/* Hardware strictly RO! */
	ASSERT_TRUE(!ctrl.write_enabled);

	cow_test_ctx_t ctx = { &ctrl, 1000u, 0u, 0u, 0u };
	meizu_emmc_ramcow_t cow;
	memset(&cow, 0, sizeof(cow));
	cow.context = &ctx;
	cow.alloc = cow_test_alloc;
	cow.release = cow_test_release;
	cow.read_base = cow_test_read_base;

	/* 512 KiB partition (1000 sectors = 512000 B -> 32 COW pages), budget = 32K metadata + 3*16K = 80K */
	uint64_t part_bytes = 1000u * MTK_MSDC_SECTOR_SIZE;
	ASSERT_EQ_INT(meizu_emmc_ramcow_init(&cow, part_bytes, 5u * MEIZU_EMMC_COW_PAGE), MTK_MSDC_OK);

	/* 1. Coalesced clean read of 48 KiB (3 pages) should issue ONE single read_base call */
	uint8_t rd48k[3u * MEIZU_EMMC_COW_PAGE];
	ASSERT_EQ_INT(meizu_emmc_ramcow_read(&cow, 0u, rd48k, sizeof(rd48k)), MTK_MSDC_OK);
	ASSERT_EQ_U64(ctx.base_read_calls, 1u);
	ASSERT_TRUE(memcmp(rd48k, disk_orig + 1000u * MTK_MSDC_SECTOR_SIZE, sizeof(rd48k)) == 0);

	/* 2. Cross-page unaligned write spanning page 0 and page 1 (offsets 15000..18000) */
	uint8_t wr3k[3000];
	for (size_t i = 0; i < sizeof(wr3k); i++) {
		wr3k[i] = (uint8_t)(0xc0u ^ (i & 0xffu));
	}
	ASSERT_EQ_INT(meizu_emmc_ramcow_write(&cow, 15000u, wr3k, sizeof(wr3k)), MTK_MSDC_OK);
	ASSERT_EQ_U64(cow.dirty_pages, 2u);

	/* Read back 48 KiB: modified slice returns new bytes, untouched neighbors match original flash */
	uint8_t verify48k[3u * MEIZU_EMMC_COW_PAGE];
	ASSERT_EQ_INT(meizu_emmc_ramcow_read(&cow, 0u, verify48k, sizeof(verify48k)), MTK_MSDC_OK);
	ASSERT_TRUE(memcmp(verify48k, rd48k, 15000u) == 0);
	ASSERT_TRUE(memcmp(verify48k + 15000u, wr3k, sizeof(wr3k)) == 0);
	ASSERT_TRUE(memcmp(verify48k + 18000u, rd48k + 18000u, sizeof(verify48k) - 18000u) == 0);

	/* 3. Budget exhaustion: 1 free page left (budget allows 3 dirty pages total).
	 *    Attempting a write touching 2 NEW pages (page 5 and page 6) MUST fail with
	 *    MTK_MSDC_ERR_NOSPC and leave page 0/1/5/6 unchanged! */
	uint8_t wr2pages[2u * MEIZU_EMMC_COW_PAGE];
	memset(wr2pages, 0xee, sizeof(wr2pages));
	ASSERT_EQ_INT(meizu_emmc_ramcow_write(&cow, 5u * MEIZU_EMMC_COW_PAGE, wr2pages, sizeof(wr2pages)),
	              MTK_MSDC_ERR_NOSPC);
	ASSERT_EQ_U64(cow.dirty_pages, 2u);

	/* Re-writing already-dirty page 0 consumes 0 additional budget and succeeds */
	uint8_t patch[64];
	memset(patch, 0x77, sizeof(patch));
	ASSERT_EQ_INT(meizu_emmc_ramcow_write(&cow, 100u, patch, sizeof(patch)), MTK_MSDC_OK);
	ASSERT_EQ_U64(cow.dirty_pages, 2u);

	/* 4. Underlying eMMC hardware MUST have ZERO writes and remain bit-identical! */
	ASSERT_EQ_U64(sim.hw_write_cmds, 0u);
	ASSERT_EQ_U64(ctrl.writes, 0u);
	ASSERT_TRUE(memcmp(disk, disk_orig, SIM_DISK_BYTES) == 0);

	meizu_emmc_ramcow_destroy(&cow);
	free(disk_orig);
	free(disk);
	return 0;
}

int
main(void)
{
	printf("=== MZ06 MediaTek MSDC0 eMMC Host Test Suite ===\n");
	RUN_TEST(test_pio_single_and_multi_read);
	RUN_TEST(test_pio_crc_and_timeout_recovery);
	RUN_TEST(test_pio_write_gating);
	RUN_TEST(test_dma_gpd_bd_checksum_and_pa_caps);
	RUN_TEST(test_gpt_parse_and_corruption_checks);
	RUN_TEST(test_critical_partition_denylist_enforcement);
	RUN_TEST(test_ramcow_overlay_and_budget);
	printf("=== Results: %d/%d passed (%d failed) ===\n",
	       g_tests_passed, g_tests_run, g_tests_failed);
	return g_tests_failed == 0 ? 0 : 1;
}

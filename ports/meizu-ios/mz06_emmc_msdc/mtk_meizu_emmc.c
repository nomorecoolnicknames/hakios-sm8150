/*
 * mtk_meizu_emmc.c — MediaTek MSDC0 (0x11230000) eMMC 5.1 Block Driver for XNU-8796
 *                    on Meizu PRO 7 (MT6757CD) & Meizu MX6 (MT6797)
 *
 * Adapted directly from upstream HakiOS bsd/dev/redwood_emmc.c (MT6768) and
 * bsd/sys/vayu_ufs_ramcow.h, backed by freestanding mtk_meizu_msdc_logic.h.
 *
 * Boot-args (all safe-by-default):
 *   meizu_emmc=0|1|2       0 = off (default); 1 = attach /dev/emmc0,/dev/remmc0;
 *                          2 = attach AND provide BSD root (meizu_emmc_root).
 *   meizu_emmc_part=<name> Target GPT partition (default "xnusys"; e.g. "userdata").
 *   meizu_emmc_dma=0|1     0 = Stage-1 Polled PIO (default); 1 = Stage-2 GPD/BD DMA
 *                          (with automatic safe fallback to PIO if PA out of cap).
 *   meizu_emmc_rw=0|1      0 = hardware Read-Only + volatile DRAM RAM-COW (default);
 *                          1 = real eMMC writes allowed ONLY on non-denylisted
 *                              partition with strict GPT bounds verification.
 *   meizu_emmc_ro=0|1      Explicit meizu_emmc_ro=1 ALWAYS overrides meizu_emmc_rw=1
 *                          and keeps hardware strictly read-only.
 *   meizu_emmc_cow_mb=<N>  RAM-COW DRAM overlay limit in MiB (default 64; 0 = pure EROFS).
 *   meizu_emmc_soc=0|1|2   0 = MT6757CD (PRO 7, default), 1 = MT6797 (MX6), 2 = MT6768.
 *   meizu_emmc_raw=0|1     0 = clamp to APFS NXSB containers if present (default);
 *                          1 = expose entire target GPT partition.
 *
 * SAFETY:
 *   - Hardware writes are DISABLED by default (ctrl.write_enabled = false).
 *   - Even when meizu_emmc_rw=1 is explicitly passed, EVERY hardware write passes
 *     mtk_gpt_check_write_allowed(), rejecting preloader, lk, lk2, seccfg, boot,
 *     recovery, tee1, tee2, nvram, nvdata, proinfo, protect1, protect2, efuse,
 *     MBR/GPT sectors, and any out-of-bounds or overlapping LBA range.
 */

#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_meizu_msdc_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);

/* Public XNU hooks (mirrors redwood_emmc_root / redwood_emmc_devfs) */
int  meizu_emmc_root(dev_t *root);
void meizu_emmc_devfs(void);

#define MEIZU_EMMC_DEFAULT_PART    "xnusys"
#define MEIZU_EMMC_DEFAULT_COW_MB  64u
#define MEIZU_EMMC_MAX_COW_MB      512u
#define MEIZU_EMMC_DMA_PAGE_BYTES  16384u /* Single ARM64 16K physical page = 32 sectors */
#define MEIZU_EMMC_DMA_MAX_BLOCKS  (MEIZU_EMMC_DMA_PAGE_BYTES / MTK_MSDC_SECTOR_SIZE)

/* =========================================================================
 * Driver State (serialized under meizu_emmc_lock)
 * ========================================================================= */

static vm_offset_t         emmc_mmio;
static mtk_msdc_ctrl_t     emmc_ctrl;
static mtk_gpt_table_t     emmc_gpt;
static mtk_gpt_part_t      emmc_target;
static bool                emmc_target_valid;

static uint64_t            emmc_part_lba;
static uint64_t            emmc_dev_blocks;
static uint32_t            emmc_mode;       /* 0=off, 1=dev, 2=root */
static uint32_t            emmc_dma_req;    /* boot-arg meizu_emmc_dma */
static bool                emmc_dma_active;
static bool                emmc_hw_rw;      /* true ONLY if rw=1 && !ro_forced && !protected */
static bool                emmc_cow_active;
static meizu_emmc_ramcow_t emmc_cow;
static uint64_t            emmc_cow_limit_bytes;
static char                emmc_part_name[MTK_GPT_NAME_MAX];

static int                 emmc_bmajor = -1;
static int                 emmc_cmajor = -1;

/* Bounce / descriptor buffers (allocated at attach) */
static uint8_t             emmc_sector_buf[MTK_MSDC_SECTOR_SIZE] __attribute__((aligned(16)));
static uint8_t            *emmc_dma_page;       /* 16 KiB physically-contiguous bounce page */
static uint64_t            emmc_dma_page_pa;
static uint8_t            *emmc_dma_desc_page;  /* 16 KiB page holding GPD[2] + BD[1] */
static uint64_t            emmc_dma_desc_pa;

static LCK_GRP_DECLARE(meizu_emmc_lck_grp, "meizu-emmc");
static LCK_MTX_DECLARE(meizu_emmc_lock, &meizu_emmc_lck_grp);

/* =========================================================================
 * ARM64 MMIO & Cache Maintenance Helpers
 * ========================================================================= */

static uint32_t
emmc_mmio_rd32(void *ctx, uint32_t offset)
{
	vm_offset_t base = *(vm_offset_t *)ctx;
	uint32_t val = *(volatile uint32_t *)(base + offset);
#if defined(__aarch64__) || defined(__arm64__)
	__asm__ volatile ("dsb ld" ::: "memory");
#endif
	return val;
}

static void
emmc_mmio_wr32(void *ctx, uint32_t offset, uint32_t value)
{
	vm_offset_t base = *(vm_offset_t *)ctx;
#if defined(__aarch64__) || defined(__arm64__)
	__asm__ volatile ("dsb st" ::: "memory");
#endif
	*(volatile uint32_t *)(base + offset) = value;
}

static void
emmc_dcache_clean_inv(const void *addr, size_t len)
{
#if defined(__aarch64__) || defined(__arm64__)
	uintptr_t start = (uintptr_t)addr & ~(uintptr_t)63u;
	uintptr_t end = ((uintptr_t)addr + len + 63u) & ~(uintptr_t)63u;
	for (uintptr_t p = start; p < end; p += 64u) {
		__asm__ volatile ("dc civac, %0" :: "r"(p) : "memory");
	}
	__asm__ volatile ("dsb sy" ::: "memory");
#else
	(void)addr;
	(void)len;
#endif
}

static int
emmc_status_to_errno(int rc)
{
	switch (rc) {
	case MTK_MSDC_OK:            return 0;
	case MTK_MSDC_ERR_RO:
	case MTK_MSDC_ERR_PROTECTED: return EROFS;
	case MTK_MSDC_ERR_INVAL:
	case MTK_MSDC_ERR_RANGE:
	case MTK_MSDC_ERR_PA_RANGE:  return EINVAL;
	case MTK_MSDC_ERR_NOMEM:     return ENOMEM;
	case MTK_MSDC_ERR_NOSPC:     return ENOSPC;
	case MTK_MSDC_ERR_NOENT:     return ENXIO;
	default:                     return EIO;
	}
}

/* =========================================================================
 * Stage-1 PIO / Stage-2 DMA Block Transport
 * ========================================================================= */

static bool
emmc_page_is_phys_contig(void *va, size_t bytes, uint64_t *out_pa)
{
	if (va == NULL || bytes == 0u || ((uintptr_t)va & (bytes - 1u)) != 0u) {
		return false;
	}
	uint64_t pa0 = kvtophys((vm_offset_t)va);
	uint64_t pa1 = kvtophys((vm_offset_t)va + (vm_offset_t)(bytes - 1u));
	if (pa0 == 0ULL || pa1 != pa0 + (bytes - 1u)) {
		return false;
	}
	*out_pa = pa0;
	return true;
}

static void
emmc_dma_pool_init(void)
{
	if (!emmc_dma_req) {
		return;
	}
	emmc_dma_page = kalloc_data(MEIZU_EMMC_DMA_PAGE_BYTES, Z_WAITOK);
	emmc_dma_desc_page = kalloc_data(MEIZU_EMMC_DMA_PAGE_BYTES, Z_WAITOK);
	if (emmc_dma_page == NULL || emmc_dma_desc_page == NULL) {
		goto fail;
	}
	if (!emmc_page_is_phys_contig(emmc_dma_page, MEIZU_EMMC_DMA_PAGE_BYTES, &emmc_dma_page_pa) ||
	    !emmc_page_is_phys_contig(emmc_dma_desc_page, MEIZU_EMMC_DMA_PAGE_BYTES, &emmc_dma_desc_pa)) {
		printf("meizu-emmc: DMA bounce pages not physically contiguous; falling back to PIO\n");
		goto fail;
	}
	if (!mtk_msdc_dma_pa_valid(emmc_ctrl.soc, emmc_dma_page_pa, MEIZU_EMMC_DMA_PAGE_BYTES) ||
	    !mtk_msdc_dma_pa_valid(emmc_ctrl.soc, emmc_dma_desc_pa, MEIZU_EMMC_DMA_PAGE_BYTES)) {
		printf("meizu-emmc: DMA PA (%#llx / %#llx) exceeds %u-bit SoC cap; falling back to PIO\n",
		       (unsigned long long)emmc_dma_page_pa,
		       (unsigned long long)emmc_dma_desc_pa,
		       mtk_msdc_soc_dma_addr_bits(emmc_ctrl.soc));
		goto fail;
	}
	emmc_dma_active = true;
	printf("meizu-emmc: Stage-2 GPD/BD DMA armed (data_pa=%#llx desc_pa=%#llx %u-bit)\n",
	       (unsigned long long)emmc_dma_page_pa,
	       (unsigned long long)emmc_dma_desc_pa,
	       mtk_msdc_soc_dma_addr_bits(emmc_ctrl.soc));
	return;

fail:
	if (emmc_dma_page != NULL) {
		kfree_data(emmc_dma_page, MEIZU_EMMC_DMA_PAGE_BYTES);
		emmc_dma_page = NULL;
	}
	if (emmc_dma_desc_page != NULL) {
		kfree_data(emmc_dma_desc_page, MEIZU_EMMC_DMA_PAGE_BYTES);
		emmc_dma_desc_page = NULL;
	}
	emmc_dma_active = false;
}

static int
emmc_hw_read_sectors(uint64_t abs_lba, uint32_t blocks, uint8_t *dst)
{
	if (emmc_dma_active && blocks <= MEIZU_EMMC_DMA_MAX_BLOCKS) {
		mtk_msdc_gpd_t *gpds = (mtk_msdc_gpd_t *)(void *)emmc_dma_desc_page;
		mtk_msdc_bd_t *bds = (mtk_msdc_bd_t *)(void *)(emmc_dma_desc_page + 128u);
		uint64_t bd_pa = emmc_dma_desc_pa + 128u;
		mtk_msdc_dma_seg_t seg = {
			.pa = emmc_dma_page_pa,
			.len = blocks * MTK_MSDC_SECTOR_SIZE
		};
		mtk_msdc_dma_reg_cfg_t cfg;
		int rc = mtk_msdc_dma_build_chain(emmc_ctrl.soc, gpds, emmc_dma_desc_pa,
		                                  bds, bd_pa, 1u, &seg, 1u, true, &cfg);
		if (rc == MTK_MSDC_OK) {
			emmc_dcache_clean_inv(emmc_dma_desc_page, 256u);
			emmc_dcache_clean_inv(emmc_dma_page, seg.len);
			rc = mtk_msdc_dma_xfer_blocks(&emmc_ctrl, abs_lba, blocks, false, &cfg);
			if (rc == MTK_MSDC_OK) {
				emmc_dcache_clean_inv(emmc_dma_page, seg.len);
				memcpy(dst, emmc_dma_page, seg.len);
				return MTK_MSDC_OK;
			}
			/* Fallback to PIO on DMA error and recover controller */
			emmc_ctrl.errors++;
			emmc_ctrl.retries++;
			mtk_msdc_recover(&emmc_ctrl);
		}
	}
	return mtk_msdc_pio_read_retrying(&emmc_ctrl, abs_lba, blocks, dst);
}

static int
emmc_hw_write_sectors(uint64_t abs_lba, uint32_t blocks, const uint8_t *src)
{
	/* Mandatory belt-and-suspenders safety gate before touching hardware */
	if (!emmc_hw_rw || !emmc_target_valid) {
		return MTK_MSDC_ERR_RO;
	}
	int gate = mtk_gpt_check_write_allowed(&emmc_gpt, &emmc_target, abs_lba, blocks, emmc_hw_rw);
	if (gate != MTK_MSDC_OK) {
		printf("meizu-emmc: BLOCKED hw write lba=%llu blocks=%u (rc=%d)\n",
		       (unsigned long long)abs_lba, blocks, gate);
		return gate;
	}

	if (emmc_dma_active && blocks <= MEIZU_EMMC_DMA_MAX_BLOCKS) {
		mtk_msdc_gpd_t *gpds = (mtk_msdc_gpd_t *)(void *)emmc_dma_desc_page;
		mtk_msdc_bd_t *bds = (mtk_msdc_bd_t *)(void *)(emmc_dma_desc_page + 128u);
		uint64_t bd_pa = emmc_dma_desc_pa + 128u;
		mtk_msdc_dma_seg_t seg = {
			.pa = emmc_dma_page_pa,
			.len = blocks * MTK_MSDC_SECTOR_SIZE
		};
		mtk_msdc_dma_reg_cfg_t cfg;
		int rc = mtk_msdc_dma_build_chain(emmc_ctrl.soc, gpds, emmc_dma_desc_pa,
		                                  bds, bd_pa, 1u, &seg, 1u, true, &cfg);
		if (rc == MTK_MSDC_OK) {
			memcpy(emmc_dma_page, src, seg.len);
			emmc_dcache_clean_inv(emmc_dma_desc_page, 256u);
			emmc_dcache_clean_inv(emmc_dma_page, seg.len);
			rc = mtk_msdc_dma_xfer_blocks(&emmc_ctrl, abs_lba, blocks, true, &cfg);
			if (rc == MTK_MSDC_OK) {
				return MTK_MSDC_OK;
			}
			emmc_ctrl.errors++;
			mtk_msdc_recover(&emmc_ctrl);
		}
	}
	return mtk_msdc_pio_write_blocks(&emmc_ctrl, abs_lba, blocks, src);
}

static int
emmc_gpt_sector_reader(void *ctx, uint64_t lba, uint32_t blocks, uint8_t *dst)
{
	(void)ctx;
	uint32_t done = 0u;
	while (done < blocks) {
		uint32_t chunk = blocks - done;
		if (chunk > MTK_MSDC_MAX_BLOCKS) {
			chunk = MTK_MSDC_MAX_BLOCKS;
		}
		int rc = mtk_msdc_pio_read_retrying(&emmc_ctrl, lba + done, chunk,
		                                    dst + (size_t)done * MTK_MSDC_SECTOR_SIZE);
		if (rc != MTK_MSDC_OK) {
			return rc;
		}
		done += chunk;
	}
	return MTK_MSDC_OK;
}

/* =========================================================================
 * RAM-COW Callbacks (Zero hardware write path!)
 * ========================================================================= */

static void *
emmc_cow_alloc(void *ctx, size_t bytes)
{
	(void)ctx;
	return kalloc_data(bytes, Z_WAITOK);
}

static void
emmc_cow_release(void *ctx, void *ptr, size_t bytes)
{
	(void)ctx;
	kfree_data(ptr, bytes);
}

static int
emmc_cow_read_base(void *ctx, uint64_t offset, void *dst, size_t len)
{
	(void)ctx;
	uint8_t *out = (uint8_t *)dst;
	size_t done = 0u;

	while (done < len) {
		uint64_t cur_off = offset + done;
		uint64_t rel_lba = cur_off / MTK_MSDC_SECTOR_SIZE;
		size_t sec_off = (size_t)(cur_off % MTK_MSDC_SECTOR_SIZE);
		size_t rem = len - done;

		if (sec_off != 0u || rem < MTK_MSDC_SECTOR_SIZE) {
			size_t take = MTK_MSDC_SECTOR_SIZE - sec_off;
			if (take > rem) {
				take = rem;
			}
			int rc = emmc_hw_read_sectors(emmc_part_lba + rel_lba, 1u, emmc_sector_buf);
			if (rc != MTK_MSDC_OK) {
				return rc;
			}
			memcpy(out + done, emmc_sector_buf + sec_off, take);
			done += take;
			continue;
		}

		uint32_t max_blk = emmc_dma_active ? MEIZU_EMMC_DMA_MAX_BLOCKS : MTK_MSDC_MAX_BLOCKS;
		uint32_t blocks = (uint32_t)(rem / MTK_MSDC_SECTOR_SIZE);
		if (blocks > max_blk) {
			blocks = max_blk;
		}
		int rc = emmc_hw_read_sectors(emmc_part_lba + rel_lba, blocks, out + done);
		if (rc != MTK_MSDC_OK) {
			return rc;
		}
		done += (size_t)blocks * MTK_MSDC_SECTOR_SIZE;
	}
	return MTK_MSDC_OK;
}

/* =========================================================================
 * BSD Block & Character Device Operations
 * ========================================================================= */

static int
emmc_open(__unused dev_t dev, int flags, __unused int devtype, __unused proc_t p)
{
	if ((flags & FWRITE) && !emmc_cow_active && !emmc_hw_rw) {
		return EROFS;
	}
	return 0;
}

static int
emmc_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	return 0;
}

static void
emmc_strategy(buf_t bp)
{
	uint64_t block = (uint64_t)buf_blkno(bp);
	uint32_t count = buf_count(bp);
	uint8_t *data = (uint8_t *)buf_dataptr(bp);
	bool is_read = (buf_flags(bp) & B_READ) != 0;
	uint32_t done = 0u;
	int error = 0;

	if (!is_read && !emmc_cow_active && !emmc_hw_rw) {
		error = EROFS;
		goto out;
	}
	if (block >= emmc_dev_blocks) {
		buf_setresid(bp, count);
		error = (block == emmc_dev_blocks) ? 0 : EINVAL;
		goto out;
	}
	if ((uint64_t)count > (emmc_dev_blocks - block) * MTK_MSDC_SECTOR_SIZE) {
		count = (uint32_t)((emmc_dev_blocks - block) * MTK_MSDC_SECTOR_SIZE);
	}

	lck_mtx_lock(&meizu_emmc_lock);
	if (emmc_cow_active) {
		uint64_t byte_off = block * MTK_MSDC_SECTOR_SIZE;
		int rc = is_read
		         ? meizu_emmc_ramcow_read(&emmc_cow, byte_off, data, count)
		         : meizu_emmc_ramcow_write(&emmc_cow, byte_off, data, count);
		if (rc == MTK_MSDC_OK) {
			done = count;
		} else {
			error = emmc_status_to_errno(rc);
		}
	} else {
		uint32_t max_blk = emmc_dma_active ? MEIZU_EMMC_DMA_MAX_BLOCKS : MTK_MSDC_MAX_BLOCKS;
		while (done < count && error == 0) {
			uint32_t blocks = (count - done) / MTK_MSDC_SECTOR_SIZE;
			uint64_t abs_lba = emmc_part_lba + block + (done / MTK_MSDC_SECTOR_SIZE);

			if (blocks == 0u) {
				uint32_t n = count - done;
				if (is_read) {
					int rc = emmc_hw_read_sectors(abs_lba, 1u, emmc_sector_buf);
					if (rc != MTK_MSDC_OK) {
						error = emmc_status_to_errno(rc);
						break;
					}
					memcpy(data + done, emmc_sector_buf, n);
				} else {
					/* Partial-sector direct write: RMW through sector buffer */
					int rc = emmc_hw_read_sectors(abs_lba, 1u, emmc_sector_buf);
					if (rc != MTK_MSDC_OK) {
						error = emmc_status_to_errno(rc);
						break;
					}
					memcpy(emmc_sector_buf, data + done, n);
					rc = emmc_hw_write_sectors(abs_lba, 1u, emmc_sector_buf);
					if (rc != MTK_MSDC_OK) {
						error = emmc_status_to_errno(rc);
						break;
					}
				}
				done += n;
				continue;
			}
			if (blocks > max_blk) {
				blocks = max_blk;
			}
			int rc = is_read
			         ? emmc_hw_read_sectors(abs_lba, blocks, data + done)
			         : emmc_hw_write_sectors(abs_lba, blocks, data + done);
			if (rc != MTK_MSDC_OK) {
				error = emmc_status_to_errno(rc);
				break;
			}
			done += blocks * MTK_MSDC_SECTOR_SIZE;
		}
	}
	lck_mtx_unlock(&meizu_emmc_lock);

	buf_setresid(bp, buf_count(bp) - done);
	if (error != 0) {
		printf("meizu-emmc: %s block %llu, %u bytes failed: err=%d (%s %#x)\n",
		       is_read ? "read" : "write",
		       (unsigned long long)block, count, error,
		       emmc_ctrl.last_what ? emmc_ctrl.last_what : "none",
		       emmc_ctrl.last_status);
	}
out:
	if (error != 0) {
		buf_seterror(bp, error);
	}
	buf_biodone(bp);
}

static int
emmc_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag, __unused proc_t p)
{
	switch (cmd) {
	case DKIOCGETBLOCKSIZE:
		*(uint32_t *)data = MTK_MSDC_SECTOR_SIZE;
		return 0;
	case DKIOCSETBLOCKSIZE:
		return *(uint32_t *)data == MTK_MSDC_SECTOR_SIZE ? 0 : EINVAL;
	case DKIOCGETBLOCKCOUNT:
		*(uint64_t *)data = emmc_dev_blocks;
		return 0;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = (emmc_cow_active || emmc_hw_rw) ? 1u : 0u;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*(uint64_t *)data = emmc_dma_active ? MEIZU_EMMC_DMA_MAX_BLOCKS : MTK_MSDC_MAX_BLOCKS;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTWRITE:
		*(uint64_t *)data = (emmc_cow_active || emmc_hw_rw)
		                    ? (emmc_dma_active ? MEIZU_EMMC_DMA_MAX_BLOCKS : MTK_MSDC_MAX_BLOCKS)
		                    : 0u;
		return 0;
	case DKIOCSYNCHRONIZECACHE:
		return 0; /* Volatile RAM-COW or synchronous polled write */
	default:
		return ENOTTY;
	}
}

static int
emmc_size(__unused dev_t dev)
{
	return (int)MTK_MSDC_SECTOR_SIZE;
}

static int
emmc_read(dev_t dev, struct uio *uio, __unused int ioflag)
{
	return physio(emmc_strategy, NULL, dev, B_READ, (u_int (*)(buf_t))emmc_size, uio,
	              MTK_MSDC_SECTOR_SIZE);
}

static int
emmc_write(dev_t dev, struct uio *uio, __unused int ioflag)
{
	if (!emmc_cow_active && !emmc_hw_rw) {
		return EROFS;
	}
	return physio(emmc_strategy, NULL, dev, B_WRITE, (u_int (*)(buf_t))emmc_size, uio,
	              MTK_MSDC_SECTOR_SIZE);
}

static const struct bdevsw meizu_emmc_bdevsw = {
	.d_open     = emmc_open,
	.d_close    = emmc_close,
	.d_strategy = emmc_strategy,
	.d_ioctl    = emmc_ioctl,
	.d_dump     = eno_dump,
	.d_psize    = emmc_size,
	.d_type     = D_DISK,
};

static const struct cdevsw meizu_emmc_cdevsw = {
	.d_open       = emmc_open,
	.d_close      = emmc_close,
	.d_read       = emmc_read,
	.d_write      = emmc_write,
	.d_ioctl      = emmc_ioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = D_DISK,
};

/* =========================================================================
 * Attach & Boot-Arg Parsing
 * ========================================================================= */

static int
meizu_emmc_attach(void)
{
	uint32_t soc_arg = 0u, rw_arg = 0u, ro_arg = 1u, raw_arg = 0u;
	uint32_t cow_mb = MEIZU_EMMC_DEFAULT_COW_MB;
	bool ro_explicit = false;
	uint8_t *entries_scratch = NULL;
	int rc;

	if (emmc_bmajor >= 0) {
		return 0;
	}

	emmc_mode = 0u;
	(void)PE_parse_boot_argn("meizu_emmc", &emmc_mode, sizeof(emmc_mode));
	if (emmc_mode == 0u) {
		return ENXIO;
	}

	(void)PE_parse_boot_argn("meizu_emmc_soc", &soc_arg, sizeof(soc_arg));
	(void)PE_parse_boot_argn("meizu_emmc_dma", &emmc_dma_req, sizeof(emmc_dma_req));
	(void)PE_parse_boot_argn("meizu_emmc_rw", &rw_arg, sizeof(rw_arg));
	(void)PE_parse_boot_argn("meizu_emmc_raw", &raw_arg, sizeof(raw_arg));
	(void)PE_parse_boot_argn("meizu_emmc_cow_mb", &cow_mb, sizeof(cow_mb));
	if (PE_parse_boot_argn("meizu_emmc_ro", &ro_arg, sizeof(ro_arg))) {
		ro_explicit = true;
	}

	strlcpy(emmc_part_name, MEIZU_EMMC_DEFAULT_PART, sizeof(emmc_part_name));
	(void)PE_parse_boot_argn("meizu_emmc_part", emmc_part_name, sizeof(emmc_part_name));
	emmc_part_name[sizeof(emmc_part_name) - 1u] = '\0';

	mtk_msdc_soc_t soc = (soc_arg == 1u) ? MTK_MSDC_SOC_MT6797
	                     : (soc_arg == 2u) ? MTK_MSDC_SOC_MT6768
	                     : MTK_MSDC_SOC_MT6757CD;

	emmc_mmio = ml_io_map((vm_offset_t)MTK_MSDC0_PHYS, MTK_MSDC0_MAP_SIZE);
	if (emmc_mmio == 0) {
		printf("meizu-emmc: ml_io_map(0x11230000) failed\n");
		return ENXIO;
	}

	mtk_msdc_mmio_ops_t ops = {
		.rd32 = emmc_mmio_rd32,
		.wr32 = emmc_mmio_wr32
	};
	mtk_msdc_ctrl_init(&emmc_ctrl, soc, ops, &emmc_mmio);

	entries_scratch = kalloc_data((size_t)MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE, Z_WAITOK);
	if (entries_scratch == NULL) {
		return ENOMEM;
	}

	rc = mtk_gpt_parse(emmc_gpt_sector_reader, NULL, entries_scratch,
	                   (size_t)MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE, &emmc_gpt);
	kfree_data(entries_scratch, (size_t)MTK_GPT_MAX_ENTRIES * MTK_GPT_ENTRY_SIZE);
	if (rc != MTK_MSDC_OK) {
		printf("meizu-emmc: GPT parse/CRC32 failed (rc=%d, last=%s %#x)\n",
		       rc, emmc_ctrl.last_what ? emmc_ctrl.last_what : "none",
		       emmc_ctrl.last_status);
		return ENXIO;
	}

	const mtk_gpt_part_t *found = mtk_gpt_find_partition(&emmc_gpt, emmc_part_name);
	if (found == NULL) {
		printf("meizu-emmc: partition '%s' not found among %u GPT entries\n",
		       emmc_part_name, emmc_gpt.part_count);
		return ENXIO;
	}

	emmc_target = *found;
	emmc_target_valid = true;
	emmc_part_lba = found->first_lba;
	uint64_t part_blocks = found->last_lba - found->first_lba + 1u;

	if (raw_arg == 0u) {
		uint64_t apfs_blocks = mtk_apfs_measure_containers(emmc_gpt_sector_reader, NULL,
		                                                   emmc_part_lba, part_blocks);
		emmc_dev_blocks = (apfs_blocks > 0u) ? apfs_blocks : part_blocks;
	} else {
		emmc_dev_blocks = part_blocks;
	}

	/*
	 * Enforce hardware write-protection policy:
	 *   - Default is strictly RO hardware + volatile DRAM RAM-COW overlay.
	 *   - Real HW writes require meizu_emmc_rw=1, NOT meizu_emmc_ro=1, AND
	 *     target partition MUST NOT be on the critical denylist!
	 */
	bool want_hw_rw = (rw_arg == 1u) && !(ro_explicit && ro_arg == 1u);
	if (want_hw_rw) {
		if (emmc_target.is_protected || mtk_gpt_is_protected_name(emmc_target.name)) {
			printf("meizu-emmc: REFUSED meizu_emmc_rw=1 on protected partition '%s' (forcing RO)\n",
			       emmc_target.name);
			want_hw_rw = false;
		}
	}
	emmc_hw_rw = want_hw_rw;
	emmc_ctrl.write_enabled = emmc_hw_rw;

	/* Optional Stage-2 DMA pool setup (safe fallback to PIO) */
	emmc_dma_pool_init();

	/* Initialize volatile RAM-COW overlay whenever HW is RO and cow_mb > 0 */
	if (!emmc_hw_rw && cow_mb > 0u) {
		if (cow_mb > MEIZU_EMMC_MAX_COW_MB) {
			cow_mb = MEIZU_EMMC_MAX_COW_MB;
		}
		emmc_cow_limit_bytes = (uint64_t)cow_mb * 1024ULL * 1024ULL;
		memset(&emmc_cow, 0, sizeof(emmc_cow));
		emmc_cow.alloc = emmc_cow_alloc;
		emmc_cow.release = emmc_cow_release;
		emmc_cow.read_base = emmc_cow_read_base;
		rc = meizu_emmc_ramcow_init(&emmc_cow, emmc_dev_blocks * MTK_MSDC_SECTOR_SIZE,
		                            emmc_cow_limit_bytes);
		if (rc == MTK_MSDC_OK) {
			emmc_cow_active = true;
		} else {
			printf("meizu-emmc: RAM-COW init (%u MiB) failed (rc=%d); pure EROFS mode\n",
			       cow_mb, rc);
		}
	}

	emmc_bmajor = bdevsw_add(-1, &meizu_emmc_bdevsw);
	if (emmc_bmajor < 0 ||
	    (emmc_cmajor = cdevsw_add_with_bdev(-1, &meizu_emmc_cdevsw, emmc_bmajor)) < 0) {
		printf("meizu-emmc: bdevsw/cdevsw registration failed (%d, %d)\n",
		       emmc_bmajor, emmc_cmajor);
		if (emmc_cow_active) {
			meizu_emmc_ramcow_destroy(&emmc_cow);
			emmc_cow_active = false;
		}
		return ENXIO;
	}

	printf("meizu-emmc: attached '%s' lba=%llu blocks=%llu (%llu MiB) mode=%s xfer=%s soc=%u\n",
	       emmc_target.name,
	       (unsigned long long)emmc_part_lba,
	       (unsigned long long)emmc_dev_blocks,
	       (unsigned long long)((emmc_dev_blocks * MTK_MSDC_SECTOR_SIZE) >> 20),
	       emmc_hw_rw ? "HW-RW(GUARDED)" : (emmc_cow_active ? "RO+RAMCOW" : "PURE-RO"),
	       emmc_dma_active ? "DMA-GPD" : "PIO",
	       (unsigned)soc);
	return 0;
}

int
meizu_emmc_root(dev_t *root)
{
	int err = meizu_emmc_attach();
	if (err != 0) {
		return err;
	}
	if (emmc_mode < 2u) {
		return ENXIO; /* meizu_emmc=1 attaches /dev nodes only; =2 selects root */
	}
	*root = makedev(emmc_bmajor, 0);
	return 0;
}

void
meizu_emmc_devfs(void)
{
	if (emmc_bmajor < 0) {
		(void)meizu_emmc_attach();
	}
	if (emmc_bmajor < 0 || emmc_cmajor < 0) {
		return;
	}
	if (devfs_make_node(makedev(emmc_bmajor, 0), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR,
	                    0640, "emmc0") == NULL ||
	    devfs_make_node(makedev(emmc_cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR,
	                    0640, "remmc0") == NULL) {
		printf("meizu-emmc: devfs_make_node failed\n");
	}
}

/* =========================================================================
 * Sysctl Telemetry: kern.meizu.emmc
 * ========================================================================= */

static int
meizu_emmc_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char line[256];
	snprintf(line, sizeof(line),
	         "meizu-emmc: part=%s mode=%s xfer=%s rd=%llu(%lluMB) wr=%llu(%lluMB) cow_dirty=%llu err=%llu retry=%llu",
	         emmc_target_valid ? emmc_target.name : "none",
	         emmc_hw_rw ? "rw-guarded" : (emmc_cow_active ? "ro+ramcow" : "ro"),
	         emmc_dma_active ? "dma" : "pio",
	         (unsigned long long)emmc_ctrl.reads,
	         (unsigned long long)(emmc_ctrl.read_blocks >> 11),
	         (unsigned long long)emmc_ctrl.writes,
	         (unsigned long long)(emmc_ctrl.write_blocks >> 11),
	         (unsigned long long)(emmc_cow_active ? emmc_cow.dirty_pages : 0u),
	         (unsigned long long)emmc_ctrl.errors,
	         (unsigned long long)emmc_ctrl.retries);
	return SYSCTL_OUT(req, line, strlen(line) + 1u);
}

SYSCTL_NODE(_kern, OID_AUTO, meizu, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "Meizu MTK platform drivers");
SYSCTL_PROC(_kern_meizu, OID_AUTO, emmc, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, meizu_emmc_sysctl, "A", "Meizu MSDC0 eMMC status and counters");

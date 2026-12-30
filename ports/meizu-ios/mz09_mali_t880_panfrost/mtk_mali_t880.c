/*
 * mtk_mali_t880.c — XNU-8796 Hardware GPU Driver for ARM Mali-T880 (Midgard v5)
 * on MediaTek MT6757CD (Meizu PRO 7 Standard, MP2) and MT6797 (Meizu MX6, MP4).
 *
 * Adapted directly from upstream HakiOS xnu/files/bsd/dev/redwood_mali.c
 * (Infinix Hot 20 MT6768 Mali-G52 Bifrost v7) for Midgard v5 Mali-T880:
 *   - Hardware logic & register maps live in mtk_mali_t880_logic.h
 *   - MediaTek SCPSYS/MTCMOS sequences verified against real lab-host vendor trees
 *     (clk-mt6757-pg.c & clk-mt6797-pg.c)
 *   - 4-level ARM_MALI_LPAE page tables (48-bit VA; leaf ATE=0x1, RD=1<<6,
 *     WR=1<<7, AS_TRANSTAB_LPAE_ADRMODE_TABLE; AS_TRANSCFG NEVER touched)
 *   - Job Manager JS0 (fragment), JS1 (vertex/tiler), JS2 (compute)
 *   - Synchronous fence completion ON by default (meizu_mali_sync=1, matching
 *     the rwm_async=0 rwm_finish=1 anti-tearing invariant of docs/metal-x6826b-plan.md)
 *
 * SAFETY GATE (STRICT):
 *   Disabled by default (meizu_mali=0). No TOPCKGEN/INFRACFG/SPM/MFGCFG/Mali
 *   MMIO register is mapped or written unless boot-arg meizu_mali=1 or =2 is set.
 *     meizu_mali=0 : off (default, zero MMIO touches)
 *     meizu_mali=1 : power + reset + cores + identity & 4-level LPAE self-test
 *     meizu_mali=2 : full bringup + register RedwoodMali IOKit user client
 *     meizu_mali_sync=1 : synchronous completion fence (default 1)
 *     meizu_mali_soc=0|1|2 : 0=auto/MT6757, 1=MT6757CD (PRO 7 MP2), 2=MT6797 (MX6 MP4)
 */

#ifdef MEIZU_MALI_KERNEL_SHIM
/* Minimal XNU symbol declarations for standalone -DKERNEL cross-compile checks */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uintptr_t vm_offset_t;
typedef size_t vm_size_t;
typedef void *thread_t;
typedef int kern_return_t;
typedef int wait_result_t;
typedef void *event_t;
typedef char *caddr_t;
typedef struct { uint32_t opaque; } lck_mtx_t;
typedef struct { uint32_t opaque; } lck_grp_t;
#define KERN_SUCCESS 0
#define PAGE_SIZE 4096u
#define KMA_KOBJECT 0x01u
#define KMA_ZERO    0x02u
#define KMA_DATA    0x04u
#define VM_KERN_MEMORY_IOKIT 0
#define LCK_SLEEP_DEFAULT 0
#define THREAD_UNINT 0
#define NSEC_PER_SEC  1000000000ULL
#define NSEC_PER_MSEC 1000000ULL
#define NSEC_PER_USEC 1000ULL
#define __unused __attribute__((unused))
#define LCK_GRP_DECLARE(name, str) lck_grp_t name __attribute__((unused))
#define LCK_MTX_DECLARE(name, grp) lck_mtx_t name
#define SYSCTL_DECL(x) extern int meizu_sysctl_decl_##x
#define SYSCTL_UINT(parent, nbr, name, access, ptr, val, descr) \
	extern int meizu_sysctl_uint_##name
extern void *kernel_map;
extern int printf(const char *fmt, ...);
extern void bzero(void *s, size_t n);
extern void delay(int usec);
extern uint64_t mach_absolute_time(void);
extern void clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *result);
extern void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *result);
extern void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *result);
extern kern_return_t kmem_alloc(void *map, vm_offset_t *addrp, vm_size_t size, uint32_t flags, int tag);
extern void kmem_free(void *map, vm_offset_t addr, vm_size_t size);
extern kern_return_t kernel_thread_start(void (*cont)(void *, wait_result_t), void *param, thread_t *new_thread);
extern void thread_set_thread_name(thread_t th, const char *name);
extern void thread_deallocate(thread_t th);
extern void lck_mtx_lock(lck_mtx_t *lck);
extern void lck_mtx_unlock(lck_mtx_t *lck);
extern wait_result_t lck_mtx_sleep(lck_mtx_t *lck, int action, event_t ev, int intr);
extern wait_result_t lck_mtx_sleep_deadline(lck_mtx_t *lck, int action, event_t ev, int intr, uint64_t dl);
extern void wakeup(caddr_t chan);
extern bool PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);
#else
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#endif

#include "mtk_mali_t880_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern vm_offset_t phystokv(uint64_t pa);
extern void RedwoodMaliStart(void);
extern uint32_t gMaliClients, gMaliBuffers, gMaliSubmits, gMaliFailed, gMaliShown;

SYSCTL_DECL(_kern_redwood);

/* =========================================================================
 * Driver State & Sysctl Diagnostics
 * ========================================================================= */

typedef struct {
	vm_offset_t topckgen;
	vm_offset_t infracfg;
	vm_offset_t spm;
	vm_offset_t mfgcfg;
	vm_offset_t mali;
} meizu_mali_mmio_map_t;

static meizu_mali_mmio_map_t g_mmio;
static meizu_mali_dev_t g_dev;
static uint32_t g_reached;
static uint32_t g_gpu_id;
static uint32_t g_soc_id;
static uint32_t g_sync_mode = 1u;
static uint32_t g_fault_count;

SYSCTL_UINT(_kern_redwood, OID_AUTO, mali, CTLFLAG_RD | CTLFLAG_LOCKED, &g_reached, 0,
    "Meizu Mali-T880 bringup stage (0..6; 6 = 4-level ARM_MALI_LPAE job ran)");
SYSCTL_UINT(_kern_redwood, OID_AUTO, mali_id, CTLFLAG_RD | CTLFLAG_LOCKED, &g_gpu_id, 0,
    "Meizu Mali-T880 GPU_ID register");
SYSCTL_UINT(_kern_redwood, OID_AUTO, mali_soc, CTLFLAG_RD | CTLFLAG_LOCKED, &g_soc_id, 0,
    "Meizu Mali SoC profile (1=MT6757CD MP2, 2=MT6797 MP4)");
SYSCTL_UINT(_kern_redwood, OID_AUTO, mali_sync, CTLFLAG_RD | CTLFLAG_LOCKED, &g_sync_mode, 0,
    "Meizu Mali synchronous fence mode (default 1 = anti-tearing sync)");
SYSCTL_UINT(_kern_redwood, OID_AUTO, mali_faults, CTLFLAG_RD | CTLFLAG_LOCKED, &g_fault_count, 0,
    "Meizu Mali-T880 fault / reset recovery counter");

static LCK_GRP_DECLARE(g_mali_lock_group, "meizu-mali-t880");
static LCK_MTX_DECLARE(g_mali_lock, &g_mali_lock_group);
static LCK_MTX_DECLARE(g_mali_job_lock, &g_mali_lock_group);

/* Recent buffer tracker for 4-level LPAE fault diagnosis (mirrors redwood_mali.c) */
#define MEIZU_MALI_RECENT 1024u
static struct {
	uint64_t address;
	uint64_t size;
	uint32_t freed;
	uint32_t kind;
	uint32_t width, height, row_bytes, format, offset;
} g_recent[MEIZU_MALI_RECENT];
static uint32_t g_recent_next;

/* =========================================================================
 * XNU MMIO & Page-Table Callbacks for mtk_mali_t880_logic.h
 * ========================================================================= */

static inline vm_offset_t
xnu_region_base(const meizu_mali_mmio_map_t *m, meizu_mali_mmio_region_t reg)
{
	switch (reg) {
	case MEIZU_MMIO_TOPCKGEN: return m->topckgen;
	case MEIZU_MMIO_INFRACFG: return m->infracfg;
	case MEIZU_MMIO_SPM:      return m->spm;
	case MEIZU_MMIO_MFGCFG:   return m->mfgcfg;
	case MEIZU_MMIO_MALI:     return m->mali;
	default:                  return 0;
	}
}

static uint32_t
xnu_rd32(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off)
{
	const meizu_mali_mmio_map_t *m = (const meizu_mali_mmio_map_t *)ctx;
	vm_offset_t base = xnu_region_base(m, reg);
	if (base == 0) {
		return 0u;
	}
	return *(volatile uint32_t *)(base + off);
}

static void
xnu_wr32(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off, uint32_t val)
{
	const meizu_mali_mmio_map_t *m = (const meizu_mali_mmio_map_t *)ctx;
	vm_offset_t base = xnu_region_base(m, reg);
	if (base == 0) {
		return;
	}
	*(volatile uint32_t *)(base + off) = val;
#if defined(__aarch64__)
	__asm__ volatile ("dsb sy" ::: "memory");
#endif
}

static void
xnu_delay_us(void *ctx, uint32_t us)
{
	(void)ctx;
	delay((int)us);
}

static uint64_t *
xnu_alloc_pt_page(void *ctx, uint64_t *out_phys)
{
	vm_offset_t page = 0;
	(void)ctx;
	if (kmem_alloc(kernel_map, &page, PAGE_SIZE,
	               KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return NULL;
	}
	*out_phys = kvtophys(page);
	FlushPoC_DcacheRegion(page, PAGE_SIZE);
	return (uint64_t *)page;
}

static void
xnu_free_pt_page(void *ctx, uint64_t *va, uint64_t phys)
{
	(void)ctx;
	(void)phys;
	if (va != NULL) {
		kmem_free(kernel_map, (vm_offset_t)va, PAGE_SIZE);
	}
}

static uint64_t *
xnu_phys_to_virt(void *ctx, uint64_t phys)
{
	(void)ctx;
	return (uint64_t *)phystokv(phys);
}

static void
xnu_flush_dcache(void *ctx, void *va, size_t len)
{
	(void)ctx;
	FlushPoC_DcacheRegion((vm_offset_t)va, len);
}

/* =========================================================================
 * Bringup Self-Test: Write-Value Job in Identity Mode & 4-Level LPAE Mode
 * ========================================================================= */

#define MEIZU_FIRST_JOB_IOVA  0x0000000000100000ULL
#define MEIZU_TEST_MAGIC      0xC0FFEE80u

static bool
run_self_test_job(vm_offset_t page, uint64_t gpu_va, const char *label)
{
	volatile uint32_t *job = (volatile uint32_t *)page;
	volatile uint32_t *target = (volatile uint32_t *)(page + 0x800u);
	uint32_t js_status = 0u;
	uint64_t seq = 0ULL;
	meizu_mali_err_t err;
	bool ok;

	bzero((void *)page, PAGE_SIZE);
	/* Midgard v5 WRITE_VALUE (type=2) 64-bit descriptor: writes immediate 32-bit value */
	job[4] = (2u << 1) | 1u | (1u << 16);
	job[8] = (uint32_t)(gpu_va + 0x800ULL);
	job[9] = (uint32_t)((gpu_va + 0x800ULL) >> 32);
	job[10] = 6u; /* immediate 32-bit value */
	job[12] = MEIZU_TEST_MAGIC;
	FlushPoC_DcacheRegion(page, PAGE_SIZE);

	err = meizu_mali_submit_job(&g_dev, gpu_va, 0u /* JS1 */, 100000u, &seq, &js_status);
	FlushPoC_DcacheRegion(page, PAGE_SIZE);

	ok = (err == MEIZU_MALI_OK) && (*target == MEIZU_TEST_MAGIC);
	printf("meizu_mali: %s: err=%d js_status=%#x(%s) word=%#x%s\n",
	       label, (int)err, js_status, meizu_mali_js_status_str(js_status),
	       *target, ok ? " [OK]" : " [FAIL]");
	return ok;
}

static unsigned
meizu_mali_first_jobs(void)
{
	vm_offset_t page = 0;
	uint64_t phys;
	unsigned passed = 0u;

	if (kmem_alloc(kernel_map, &page, PAGE_SIZE,
	               KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("meizu_mali: failed to allocate self-test page\n");
		return 0u;
	}
	phys = kvtophys(page);

	/* Step 5: Identity mode (AS_TRANSTAB = ADRMODE_IDENTITY, AS_TRANSCFG untouched) */
	if (meizu_mali_as0_enable_identity(&g_dev) == MEIZU_MALI_OK &&
	    run_self_test_job(page, phys, "self-test 1 (Midgard LPAE identity)")) {
		passed = 1u;
		/* Step 6: 4-level ARM_MALI_LPAE table mode */
		if (meizu_mali_lpae_map_page(&g_dev, MEIZU_FIRST_JOB_IOVA, phys,
		                             MEIZU_MAP_F_READ | MEIZU_MAP_F_WRITE) == MEIZU_MALI_OK &&
		    meizu_mali_as0_enable_lpae(&g_dev) == MEIZU_MALI_OK &&
		    run_self_test_job(page, MEIZU_FIRST_JOB_IOVA, "self-test 2 (4-level ARM_MALI_LPAE)")) {
			passed = 2u;
			(void)meizu_mali_lpae_unmap_range(&g_dev, MEIZU_FIRST_JOB_IOVA,
			                                  MALI_LPAE_PAGE_SIZE, true);
		}
	}

	kmem_free(kernel_map, page, PAGE_SIZE);
	return passed;
}

static void
meizu_mali_bringup(void)
{
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&g_dev.boot)) {
		return;
	}

	g_mmio.topckgen = ml_io_map((vm_offset_t)g_dev.soc.topckgen_phys, 0x1000u);
	g_mmio.infracfg = ml_io_map((vm_offset_t)g_dev.soc.infracfg_phys, 0x1000u);
	g_mmio.spm      = ml_io_map((vm_offset_t)g_dev.soc.spm_phys,      0x1000u);

	/* Steps 1-3: TOPCKGEN mux + SCPSYS MTCMOS domains + MFGCFG BG3D + bus-prot */
	g_mmio.mfgcfg = ml_io_map((vm_offset_t)g_dev.soc.mfgcfg_phys, 0x1000u);
	g_mmio.mali   = ml_io_map((vm_offset_t)g_dev.soc.mali_phys,   (vm_size_t)MTK_MALI_SIZE);

	err = meizu_mali_mfg_power_on(&g_dev);
	g_reached = g_dev.reached_step;
	if (err != MEIZU_MALI_OK) {
		printf("meizu_mali: %s MFG power-on failed at step %u (err=%d)\n",
		       g_dev.soc.soc_name, g_reached, (int)err);
		return;
	}

	/* Step 4: GPU_ID check, soft-reset, T880 r2p0 quirk, L2->Shader->Tiler power-on */
	err = meizu_mali_gpu_reset_and_power_cores(&g_dev);
	g_gpu_id = g_dev.gpu_id;
	g_reached = g_dev.reached_step;
	if (err != MEIZU_MALI_OK) {
		printf("meizu_mali: %s GPU reset/core power failed (GPU_ID=%#x, err=%d)\n",
		       g_dev.soc.soc_name, g_gpu_id, (int)err);
		return;
	}

	printf("meizu_mali: %s (%s) GPU_ID=%#x (prod=%#x r%up%u) shader=%#llx tiler=%#llx l2=%#llx\n",
	       g_dev.soc.soc_name, g_dev.soc.device_name, g_gpu_id,
	       (unsigned)meizu_mali_gpu_prod_id(g_gpu_id),
	       (unsigned)((g_gpu_id >> 12) & 0xFu),
	       (unsigned)((g_gpu_id >> 4) & 0xFFu),
	       (unsigned long long)g_dev.shader_present,
	       (unsigned long long)g_dev.tiler_present,
	       (unsigned long long)g_dev.l2_present);

	/* Steps 5-6: identity & 4-level ARM_MALI_LPAE self-tests */
	switch (meizu_mali_first_jobs()) {
	case 2u:
		g_dev.reached_step = 6u;
		g_dev.ready = true;
		break;
	case 1u:
		g_dev.reached_step = 5u;
		break;
	default:
		break;
	}
	g_reached = g_dev.reached_step;
}

/* =========================================================================
 * Upstream RedwoodMali.cpp Compatible Kernel API
 * ========================================================================= */

bool redwood_mali_ready(void);
bool redwood_mali_parameter(uint32_t which, uint64_t *value);
uint64_t redwood_mali_address(uint64_t size);
bool redwood_mali_map(uint64_t gpu, uint64_t phys);
void redwood_mali_mapped(void);
void redwood_mali_unmap(uint64_t gpu, uint64_t size);
void redwood_mali_tag(uint64_t address, uint32_t kind, uint32_t width, uint32_t height,
                      uint32_t row_bytes, uint32_t format, uint32_t offset);
uint32_t redwood_mali_submit_req(uint64_t chain, uint32_t requirements);
uint32_t redwood_mali_submit(uint64_t chain, bool fragment);
uint64_t redwood_mali_enqueue(uint64_t chain, bool fragment);
bool redwood_mali_wait(uint64_t seq, uint64_t timeout_ns);
void meizu_mali_init(void);

bool
redwood_mali_ready(void)
{
	return g_dev.ready;
}

bool
redwood_mali_parameter(uint32_t which, uint64_t *value)
{
	return meizu_mali_get_param(&g_dev, which, value) == MEIZU_MALI_OK;
}

uint64_t
redwood_mali_address(uint64_t size)
{
	uint64_t addr;

	lck_mtx_lock(&g_mali_lock);
	addr = meizu_mali_alloc_iova(&g_dev, size);
	if (addr != 0ULL) {
		uint32_t idx = g_recent_next % MEIZU_MALI_RECENT;
		g_recent[idx].address = addr;
		g_recent[idx].size = size;
		g_recent[idx].freed = 0u;
		g_recent[idx].kind = 0u;
		g_recent_next++;
	}
	lck_mtx_unlock(&g_mali_lock);
	return addr;
}

bool
redwood_mali_map(uint64_t gpu, uint64_t phys)
{
	bool ok;

	lck_mtx_lock(&g_mali_lock);
	ok = (meizu_mali_lpae_map_page(&g_dev, gpu, phys,
	                               MEIZU_MAP_F_READ | MEIZU_MAP_F_WRITE) == MEIZU_MALI_OK);
	lck_mtx_unlock(&g_mali_lock);
	return ok;
}

void
redwood_mali_mapped(void)
{
	/* Midgard has no Bifrost TRANSCFG_WALK_NC; issue AS_COMMAND_UPDATE to ensure TLB coherence */
	lck_mtx_lock(&g_mali_job_lock);
	lck_mtx_lock(&g_mali_lock);
	(void)meizu_mali_as0_enable_lpae(&g_dev);
	lck_mtx_unlock(&g_mali_lock);
	lck_mtx_unlock(&g_mali_job_lock);
}

void
redwood_mali_unmap(uint64_t gpu, uint64_t size)
{
	uint32_t i;

	lck_mtx_lock(&g_mali_job_lock);
	lck_mtx_lock(&g_mali_lock);
	for (i = 0u; i < MEIZU_MALI_RECENT; i++) {
		if (g_recent[i].address == gpu && g_recent[i].size != 0ULL) {
			g_recent[i].freed = 1u;
		}
	}
	(void)meizu_mali_lpae_unmap_range(&g_dev, gpu, size, true);
	lck_mtx_unlock(&g_mali_lock);
	lck_mtx_unlock(&g_mali_job_lock);
}

void
redwood_mali_tag(uint64_t address, uint32_t kind, uint32_t width, uint32_t height,
                 uint32_t row_bytes, uint32_t format, uint32_t offset)
{
	uint32_t i;

	lck_mtx_lock(&g_mali_lock);
	for (i = 0u; i < MEIZU_MALI_RECENT; i++) {
		if (g_recent[i].address == address && g_recent[i].size != 0ULL) {
			g_recent[i].kind = kind;
			g_recent[i].width = width;
			g_recent[i].height = height;
			g_recent[i].row_bytes = row_bytes;
			g_recent[i].format = format;
			g_recent[i].offset = offset;
		}
	}
	lck_mtx_unlock(&g_mali_lock);
}

uint32_t
redwood_mali_submit_req(uint64_t chain, uint32_t requirements)
{
	uint32_t js_status = 0u;
	uint64_t seq = 0ULL;
	meizu_mali_err_t err;

	lck_mtx_lock(&g_mali_job_lock);
	lck_mtx_lock(&g_mali_lock);
	err = meizu_mali_submit_job(&g_dev, chain, requirements, 1000000u, &seq, &js_status);
	if (err != MEIZU_MALI_OK) {
		meizu_mali_pt_walk_t w = meizu_mali_lpae_walk(&g_dev, g_dev.last_fault.as0_fault.fault_addr);
		g_fault_count = g_dev.fault_count;
		printf("meizu_mali: fault #%u slot=%u err=%d js=%#x(%s) mmu=%#x(%s %s @ %#llx) walk=[%#llx,%#llx,%#llx,%#llx]\n",
		       g_dev.fault_count,
		       meizu_mali_select_job_slot(requirements),
		       (int)err,
		       js_status, meizu_mali_js_status_str(js_status),
		       g_dev.last_fault.as0_fault.raw_status,
		       meizu_mali_as_fault_exception_str(g_dev.last_fault.as0_fault.exception_code),
		       meizu_mali_as_fault_access_str(g_dev.last_fault.as0_fault.access_type),
		       (unsigned long long)g_dev.last_fault.as0_fault.fault_addr,
		       (unsigned long long)w.entries[0],
		       (unsigned long long)w.entries[1],
		       (unsigned long long)w.entries[2],
		       (unsigned long long)w.entries[3]);
	}
	lck_mtx_unlock(&g_mali_lock);
	lck_mtx_unlock(&g_mali_job_lock);
	return (err == MEIZU_MALI_OK) ? 0u : (js_status != 0u ? js_status : 0xFFu);
}

uint32_t
redwood_mali_submit(uint64_t chain, bool fragment)
{
	return redwood_mali_submit_req(chain, fragment ? MEIZU_PANFROST_JD_REQ_FS : 0u);
}

/* Synchronous-default enqueue: with meizu_mali_sync=1 (default, anti-tearing invariant),
 * runs the job synchronously before returning its completed sequence number.
 */
uint64_t
redwood_mali_enqueue(uint64_t chain, bool fragment)
{
	uint32_t st = redwood_mali_submit(chain, fragment);
	if (st != 0u) {
		gMaliFailed++;
	}
	return g_dev.submit_seq;
}

bool
redwood_mali_wait(uint64_t seq, uint64_t timeout_ns)
{
	(void)timeout_ns;
	return g_dev.completed_seq >= seq;
}

/* =========================================================================
 * Bringup Thread & Boot-Arg Entry Point
 * ========================================================================= */

static void
meizu_mali_thread(__unused void *parameter, __unused wait_result_t result)
{
	meizu_mali_bringup();
	printf("meizu_mali: bringup reached step %u/6 (mode=%u sync=%u)\n",
	       g_reached, g_dev.boot.mode, g_dev.boot.sync_fence);
	if (g_dev.ready && g_dev.boot.mode == MEIZU_MALI_MODE_FULL) {
		RedwoodMaliStart();
	}
}

void
meizu_mali_init(void)
{
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	thread_t th = NULL;

	(void)PE_parse_boot_argn("meizu_mali", &boot.mode, (int)sizeof(boot.mode));
	(void)PE_parse_boot_argn("meizu_mali_sync", &boot.sync_fence, (int)sizeof(boot.sync_fence));
	(void)PE_parse_boot_argn("meizu_mali_soc", &boot.soc, (int)sizeof(boot.soc));
	(void)PE_parse_boot_argn("meizu_mali_trace", &boot.trace, (int)sizeof(boot.trace));

	/* STRICT OPT-IN SAFETY GATE: meizu_mali=0 does ZERO MMIO map/write */
	if (!meizu_mali_hw_allowed(&boot)) {
		return;
	}

	g_sync_mode = boot.sync_fence;
	ops.ctx = &g_mmio;
	ops.rd32 = xnu_rd32;
	ops.wr32 = xnu_wr32;
	ops.delay_us = xnu_delay_us;
	ops.alloc_pt_page = xnu_alloc_pt_page;
	ops.free_pt_page = xnu_free_pt_page;
	ops.phys_to_virt = xnu_phys_to_virt;
	ops.flush_dcache = xnu_flush_dcache;

	if (meizu_mali_dev_init(&g_dev, &boot, (meizu_mali_soc_t)boot.soc, &ops) != MEIZU_MALI_OK) {
		return;
	}
	g_soc_id = (uint32_t)g_dev.soc.soc;

	if (kernel_thread_start(meizu_mali_thread, NULL, &th) == KERN_SUCCESS) {
		thread_set_thread_name(th, "meizu_mali_t880");
		thread_deallocate(th);
	}
}

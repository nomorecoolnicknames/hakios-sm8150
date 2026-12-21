/*
 * bsd/dev/mtk_meizu_core.c
 *
 * Meizu PRO 7 (MT6757CD) & Meizu MX6 (MT6797) MediaTek core platform wrapper
 * for XNU-8796 (ARMv8.0-A):
 *   - Opt-in boot-arg gate (`meizu_mtk=0|1|2`, default 0; explicit `=0` ALWAYS wins)
 *   - TOPRGU (`0x10007000`) watchdog status preservation, disarm, pet, clean swrst
 *   - 2-bank `mtk_sysirq` polarity inverter (PRO 7 `0x10200620`/`0x10200690`,
 *     MX6 `0x10220620`/`0x10220690`)
 *   - Safe warm-return hook (`mtk_meizu_loader_return_quiesce`) coordinating
 *     TOPRGU quiesce and `loader_return` state transitions
 *
 * SAFETY:
 *   When `meizu_mtk=0` (or absent), this module performs ZERO `ml_io_map()`
 *   calls and ZERO hardware MMIO reads/writes, leaving QEMU and Qualcomm `vayu`
 *   100% untouched.
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/startup.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_meizu_xnu_core_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static mtk_meizu_boot_args_t     g_mtk_args;
static mtk_meizu_board_profile_t g_mtk_profile;
static bool                      g_mtk_profile_valid;
static mtk_wdt_ctx_t             g_mtk_wdt;
static mtk_sysirq_ctx_t          g_mtk_sysirq;
static mtk_loader_return_sm_t    g_mtk_lr_sm;
static bool                      g_mtk_core_initialized;

/* Telemetry exported via read-only sysctls */
static int      g_sysctl_board;
static uint32_t g_sysctl_wdt_status;
static uint32_t g_sysctl_sysirq_writes;
static int      g_sysctl_lr_state;

SYSCTL_INT(_kern, OID_AUTO, meizu_mtk_board, CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_sysctl_board, 0, "Active Meizu MediaTek board (0=off, 1=PRO7, 2=MX6)");
SYSCTL_UINT(_kern, OID_AUTO, meizu_mtk_wdt_status, CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_sysctl_wdt_status, 0, "Latched TOPRGU WDT_STATUS before first WDT_MODE write");
SYSCTL_UINT(_kern, OID_AUTO, meizu_mtk_sysirq_writes, CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_sysctl_sysirq_writes, 0, "Count of 2-bank mtk_sysirq polarity writes");
SYSCTL_INT(_kern, OID_AUTO, meizu_mtk_lr_state, CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_sysctl_lr_state, 0, "Meizu MediaTek loader_return state machine state");

static uint32_t
mtk_kern_mmio_read32(void *ctx __unused, uintptr_t addr)
{
	return *(volatile uint32_t *)addr;
}

static void
mtk_kern_mmio_write32(void *ctx __unused, uintptr_t addr, uint32_t val)
{
	*(volatile uint32_t *)addr = val;
}

static void
mtk_kern_mmio_dsb(void *ctx __unused)
{
#if defined(__aarch64__) || defined(__arm64__)
	__asm__ volatile ("dsb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

static const mtk_mmio_ops_t g_mtk_kern_mmio = {
	.read32  = mtk_kern_mmio_read32,
	.write32 = mtk_kern_mmio_write32,
	.dsb     = mtk_kern_mmio_dsb,
	.ctx     = NULL
};

/* Exported kernel entry points */
void mtk_meizu_core_init(void);
bool mtk_meizu_sysirq_is_active(void);
bool mtk_meizu_sysirq_set_type(uint32_t gic_intid, uint32_t irq_type);
bool mtk_meizu_wdt_pet_now(void);
void mtk_meizu_loader_return_quiesce(void);
const mtk_meizu_boot_args_t *mtk_meizu_get_boot_args(void);
const mtk_meizu_board_profile_t *mtk_meizu_active_board_profile(void);

const mtk_meizu_boot_args_t *
mtk_meizu_get_boot_args(void)
{
	return &g_mtk_args;
}

const mtk_meizu_board_profile_t *
mtk_meizu_active_board_profile(void)
{
	return g_mtk_profile_valid ? &g_mtk_profile : NULL;
}

bool
mtk_meizu_sysirq_is_active(void)
{
	return g_mtk_sysirq.initialized;
}

bool
mtk_meizu_sysirq_set_type(uint32_t gic_intid, uint32_t irq_type)
{
	bool ok;

	if (!g_mtk_sysirq.initialized) {
		return false;
	}
	ok = mtk_sysirq_set_type(&g_mtk_sysirq, gic_intid, irq_type);
	if (ok) {
		g_sysctl_sysirq_writes = (uint32_t)g_mtk_sysirq.writes;
	}
	return ok;
}

bool
mtk_meizu_wdt_pet_now(void)
{
	if (!g_mtk_wdt.initialized) {
		return false;
	}
	return mtk_wdt_pet(&g_mtk_wdt);
}

/*
 * Safe warm-return hook invoked before returning to mtkloader / LK.
 * Completely a no-op when `meizu_mtk=0` (QEMU / vayu).
 */
void
mtk_meizu_loader_return_quiesce(void)
{
	uint64_t tcr_el1 = 0ULL;
	mtk_lr_state_t st;

	if (!g_mtk_core_initialized || g_mtk_args.board == MTK_MEIZU_BOARD_NONE) {
		return;
	}
#if defined(__aarch64__) || defined(__arm64__)
	__asm__ volatile ("mrs %0, tcr_el1" : "=r" (tcr_el1));
#endif
	st = mtk_loader_return_prepare(&g_mtk_lr_sm, MTK_LOADER_REASON_ORDERLY, 0ULL,
	    tcr_el1, g_mtk_wdt.initialized ? &g_mtk_wdt : NULL,
	    NULL, NULL, 0u, g_mtk_args.wdt_swrst_on_halt);
	g_sysctl_lr_state = (int)st;
}

__startup_func
void
mtk_meizu_core_init(void)
{
	const char *cmdline;

	if (g_mtk_core_initialized) {
		return;
	}
	g_mtk_core_initialized = true;

	cmdline = PE_boot_args();
	mtk_meizu_parse_boot_args(cmdline, &g_mtk_args);
	g_sysctl_board = (int)g_mtk_args.board;

	/* Default path on QEMU and Qualcomm vayu: zero MMIO maps, zero writes. */
	if (g_mtk_args.board == MTK_MEIZU_BOARD_NONE) {
		return;
	}

	g_mtk_profile_valid = mtk_meizu_get_board_profile(g_mtk_args.board, &g_mtk_profile);
	if (!g_mtk_profile_valid) {
		return;
	}

	mtk_loader_return_sm_init(&g_mtk_lr_sm, 0ULL, 0ULL, g_mtk_args.loader_return_after);
	g_sysctl_lr_state = (int)g_mtk_lr_sm.state;

	printf("meizu-mtk: board=%s (%s) cpus=%u clusters=%u timer=%uHz vtimer_ppi=%u "
	    "wdt_dis=%u sysirq=%u eoimode_fix=%u psci_smc32=%u uart=%u lra=%u\n",
	    g_mtk_profile.name, g_mtk_profile.soc,
	    g_mtk_profile.max_cpus, g_mtk_profile.max_clusters,
	    g_mtk_profile.timer_freq_hz, g_mtk_profile.vtimer_ppi_intid,
	    g_mtk_args.wdt_dis ? 1u : 0u,
	    g_mtk_args.sysirq ? 1u : 0u,
	    g_mtk_args.eoimode_fix ? 1u : 0u,
	    g_mtk_args.psci_smc32 ? 1u : 0u,
	    g_mtk_args.uart_enable ? 1u : 0u,
	    g_mtk_args.loader_return_after);

	/* Opt-in TOPRGU watchdog mapping & disarm */
	if (g_mtk_args.wdt_dis) {
		vm_offset_t wdt_va = ml_io_map((vm_offset_t)g_mtk_profile.toprgu_paddr,
		    (vm_size_t)g_mtk_profile.toprgu_size);
		if (wdt_va != 0u && mtk_wdt_init(&g_mtk_wdt, (uintptr_t)wdt_va, g_mtk_kern_mmio)) {
			(void)mtk_wdt_disarm(&g_mtk_wdt);
			g_sysctl_wdt_status = g_mtk_wdt.saved_status;
			printf("meizu-mtk: TOPRGU@0x%llx disarmed (saved WDT_STATUS=0x%08x)\n",
			    (unsigned long long)g_mtk_profile.toprgu_paddr,
			    g_mtk_wdt.saved_status);
		} else {
			printf("meizu-mtk: WARNING failed to map TOPRGU@0x%llx\n",
			    (unsigned long long)g_mtk_profile.toprgu_paddr);
		}
	}

	/* Opt-in 2-bank mtk_sysirq polarity inverter mapping */
	if (g_mtk_args.sysirq) {
		vm_offset_t b0_va = ml_io_map((vm_offset_t)g_mtk_profile.sysirq_bank0_paddr,
		    (vm_size_t)g_mtk_profile.sysirq_bank0_size);
		vm_offset_t b1_va = ml_io_map((vm_offset_t)g_mtk_profile.sysirq_bank1_paddr,
		    (vm_size_t)g_mtk_profile.sysirq_bank1_size);
		if (b0_va != 0u && b1_va != 0u &&
		    mtk_sysirq_init(&g_mtk_sysirq,
		    (uintptr_t)b0_va, g_mtk_profile.sysirq_bank0_words,
		    (uintptr_t)b1_va, g_mtk_profile.sysirq_bank1_words,
		    g_mtk_kern_mmio)) {
			printf("meizu-mtk: sysirq 2-bank ready bank0=0x%llx (%uw) bank1=0x%llx (%uw)\n",
			    (unsigned long long)g_mtk_profile.sysirq_bank0_paddr,
			    g_mtk_profile.sysirq_bank0_words,
			    (unsigned long long)g_mtk_profile.sysirq_bank1_paddr,
			    g_mtk_profile.sysirq_bank1_words);
		} else {
			printf("meizu-mtk: WARNING failed to map sysirq banks (0x%llx / 0x%llx)\n",
			    (unsigned long long)g_mtk_profile.sysirq_bank0_paddr,
			    (unsigned long long)g_mtk_profile.sysirq_bank1_paddr);
		}
	}
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, mtk_meizu_core_init);

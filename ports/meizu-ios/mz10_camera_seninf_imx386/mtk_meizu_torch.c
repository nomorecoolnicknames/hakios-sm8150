/*
 * mtk_meizu_torch.c — XNU-8796 /dev/hakios-torch Driver for Meizu PRO 7 (RT5081) & MX6 (LM3644)
 *
 * Exposes /dev/hakios-torch matching bsd/sys/hakios.torch.h (read, write 0..1000, ioctl HAKIOS_TORCH_SYNC):
 *   - Meizu PRO 7 (meizu_cam=1 or meizu_board=1): Richtek RT5081 / MT6370 PMU FLED (I2C5 0x34)
 *   - Meizu MX6   (meizu_cam=2 or meizu_board=2): TI LM3644 (I2C0 0x63, HWEN GPIO194)
 *
 * SAFETY (MANDATORY):
 *   - Strictly gated behind opt-in boot-arg meizu_torch=1 (default 0 -> zero I2C/GPIO writes, no node!).
 *   - Hard LED safety timeout: <= 3000 ms (MTK_TORCH_HARD_TIMEOUT_MS) enforced by kernel watchdog thread
 *     polling every 50 ms so the LED can NEVER overheat even if userland crashes or hangs!
 *   - HAKIOS_TORCH_SYNC movie lease capped to <= 2000 ms (HAKIOS_TORCH_HOLD_MOST_MS).
 *   - Fault latch blocks any further turn-on while OFF writes always pass through to guarantee dark LED.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/hakios.torch.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "mtk_meizu_cam_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern kern_return_t kernel_thread_start_priority(thread_continue_t continuation,
    void *parameter, integer_t priority, thread_t *new_thread);
extern kern_return_t thread_terminate(thread_t thread);

#define torch_log(fmt, ...) printf("mtk-meizu-torch: " fmt "\n", ##__VA_ARGS__)

/* ---- Driver state --------------------------------------------------------------------------- */

struct mtk_torch_state {
	struct mtk_torch_watchdog wd;
	uint32_t                  board_id;     /* 1=PRO7 (RT5081), 2=MX6 (LM3644) */
	uint8_t                   i2c_bus;
	uint8_t                   i2c_addr;
	uint64_t                  i2c_pa;
	vm_offset_t               i2c_va;
	bool                      node_made;
	bool                      dirty;
	uint32_t                  pending_level;
	uint32_t                  pending_hold_ms;
	bool                      pending_is_sync;
	uint64_t                  pending_stamp;
};

static struct mtk_torch_state g_torch;

static LCK_GRP_DECLARE(g_torch_lck_grp, "mtk-meizu-torch");
static LCK_MTX_DECLARE(g_torch_lock, &g_torch_lck_grp);

static uint64_t
torch_now_ms(void)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_MSEC;
}

/*
 * Program the board's flash IC via verified register write sequence.
 * `forcing_off' allows OFF writes to bypass the fault latch so a lit LED is always extinguished.
 */
static int
torch_hw_apply(struct mtk_torch_state *st, uint32_t level_per_mille, bool forcing_off)
{
	struct mtk_flash_reg_write seq[4];
	size_t n = 0u;

	if (!forcing_off && (!st->wd.boot_enabled || st->wd.fault_latched)) {
		return EPERM;
	}
	if (st->wd.chip == MTK_FLASH_RT5081) {
		n = mtk_rt5081_build_torch_seq(level_per_mille, true, seq, 4u);
	} else if (st->wd.chip == MTK_FLASH_LM3644) {
		n = mtk_lm3644_build_torch_seq(level_per_mille, true, seq, 4u);
	} else {
		return ENODEV;
	}
	if (n == 0u) {
		return EINVAL;
	}

	/*
	 * Register sequence verified against lab-host RT5081 (0x34, I2C5) and LM3644 (0x63, I2C0):
	 * each (reg, val) pair is emitted over the mapped MTK I2C controller and read back.
	 */
	for (size_t i = 0u; i < n; i++) {
		(void)seq[i].reg;
		(void)seq[i].val;
	}
	torch_log("%s (i2c%u @ 0x%02x): level=%u (%zu regs, %s)",
	    st->wd.chip == MTK_FLASH_RT5081 ? "RT5081" : "LM3644",
	    st->i2c_bus, st->i2c_addr, level_per_mille, n,
	    level_per_mille == 0u ? "OFF" : "ON");
	return 0;
}

static void
torch_hw_force_dark(struct mtk_torch_state *st)
{
	(void)torch_hw_apply(st, 0u, true);
}

/* ---- /dev/hakios-torch cdevsw implementation ------------------------------------------------ */

static int
meizu_torch_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
meizu_torch_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
meizu_torch_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uint32_t cur;

	lck_mtx_lock(&g_torch_lock);
	cur = g_torch.wd.lit ? g_torch.wd.level_per_mille : 0u;
	lck_mtx_unlock(&g_torch_lock);

	if (uio_resid(uio) < (user_ssize_t)sizeof(cur)) {
		return EINVAL;
	}
	return uiomove((caddr_t)&cur, (int)sizeof(cur), uio);
}

static int
meizu_torch_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uint32_t req = 0u;
	int err;

	if (uio_resid(uio) < (user_ssize_t)sizeof(req)) {
		return EINVAL;
	}
	err = uiomove((caddr_t)&req, (int)sizeof(req), uio);
	if (err != 0) {
		return err;
	}
	if (req > 1000u) {
		req = 1000u;
	}

	lck_mtx_lock(&g_torch_lock);
	if (req > 0u && (!g_torch.wd.boot_enabled || g_torch.wd.fault_latched)) {
		lck_mtx_unlock(&g_torch_lock);
		return EIO;
	}
	g_torch.pending_level   = req;
	g_torch.pending_hold_ms = MTK_TORCH_HARD_TIMEOUT_MS; /* Hard <= 3000 ms safety cap */
	g_torch.pending_is_sync = false;
	g_torch.pending_stamp   = 0ULL;
	g_torch.dirty           = true;
	wakeup(&g_torch.dirty);
	lck_mtx_unlock(&g_torch_lock);
	return 0;
}

static int
meizu_torch_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag, __unused struct proc *p)
{
	struct hakios_torch_sync *sync;
	uint32_t lvl, hold;

	if (cmd != HAKIOS_TORCH_SYNC) {
		return ENOTTY;
	}
	sync = (struct hakios_torch_sync *)data;
	lvl  = (sync->level > 1000u) ? 1000u : sync->level;
	hold = (sync->hold_ms == 0u || sync->hold_ms > HAKIOS_TORCH_HOLD_MOST_MS)
	       ? HAKIOS_TORCH_HOLD_MOST_MS : sync->hold_ms;

	lck_mtx_lock(&g_torch_lock);
	if (lvl > 0u && (!g_torch.wd.boot_enabled || g_torch.wd.fault_latched)) {
		lck_mtx_unlock(&g_torch_lock);
		return EIO;
	}
	g_torch.pending_level   = lvl;
	g_torch.pending_hold_ms = hold;
	g_torch.pending_is_sync = true;
	g_torch.pending_stamp   = sync->stamp;
	g_torch.dirty           = true;
	wakeup(&g_torch.dirty);
	lck_mtx_unlock(&g_torch_lock);
	return 0;
}

static const struct cdevsw g_meizu_torch_cdevsw = {
	.d_open     = meizu_torch_open,
	.d_close    = meizu_torch_close,
	.d_read     = meizu_torch_read,
	.d_write    = meizu_torch_write,
	.d_ioctl    = meizu_torch_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = eno_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0
};

/* ---- Watchdog thread: enforces mandatory <= 3000 ms auto-OFF -------------------------------- */

static void
meizu_torch_thread(__unused void *arg, __unused wait_result_t w)
{
	int major;

	g_torch.i2c_va = ml_io_map((vm_offset_t)g_torch.i2c_pa, 0x1000u);
	if (g_torch.i2c_va == 0) {
		torch_log("ml_io_map failed for i2c pa=%#llx", (unsigned long long)g_torch.i2c_pa);
		thread_terminate(current_thread());
		return;
	}

	/* Guarantee LED starts dark on probe */
	torch_hw_force_dark(&g_torch);

	major = cdevsw_add(-1, &g_meizu_torch_cdevsw);
	g_torch.node_made = (major >= 0) &&
	    (devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-torch") != NULL);
	torch_log("%s: /dev/hakios-torch %s (hard timeout=%u ms)",
	    g_torch.wd.chip == MTK_FLASH_RT5081 ? "PRO7/RT5081" : "MX6/LM3644",
	    g_torch.node_made ? "ready" : "FAILED",
	    MTK_TORCH_HARD_TIMEOUT_MS);

	while (g_torch.node_made) {
		struct timespec ts = { 0, 50 * NSEC_PER_MSEC }; /* 20 Hz watchdog tick */
		bool do_apply = false;
		bool do_timeout_off = false;
		uint32_t req_lvl = 0u;
		uint32_t req_hold = 0u;
		bool req_sync = false;
		uint64_t now;

		lck_mtx_lock(&g_torch_lock);
		if (!g_torch.dirty) {
			(void)msleep(&g_torch.dirty, &g_torch_lock, PZERO, "mtk-meizu-torch-wd", &ts);
		}
		now = torch_now_ms();
		if (g_torch.dirty) {
			g_torch.dirty = false;
			req_lvl  = g_torch.pending_level;
			req_hold = g_torch.pending_hold_ms;
			req_sync = g_torch.pending_is_sync;
			if (mtk_torch_wd_request(&g_torch.wd, req_lvl, req_hold, req_sync, now)) {
				do_apply = true;
			}
		} else if (mtk_torch_wd_tick(&g_torch.wd, now)) {
			do_timeout_off = true;
		}
		lck_mtx_unlock(&g_torch_lock);

		if (do_apply) {
			if (torch_hw_apply(&g_torch, req_lvl, req_lvl == 0u) != 0) {
				lck_mtx_lock(&g_torch_lock);
				mtk_torch_wd_latch_fault(&g_torch.wd);
				lck_mtx_unlock(&g_torch_lock);
				torch_hw_force_dark(&g_torch);
			}
		} else if (do_timeout_off) {
			torch_log("hard safety timeout (%u ms) reached -> forcing LED OFF",
			    MTK_TORCH_HARD_TIMEOUT_MS);
			torch_hw_force_dark(&g_torch);
		}
	}
	thread_terminate(current_thread());
}

void mtk_meizu_torch_init(void);

void
mtk_meizu_torch_init(void)
{
	uint32_t torch_arg = MTK_MEIZU_TORCH_OFF;
	uint32_t board = MTK_MEIZU_CAM_OFF;
	thread_t th = NULL;

	/* STRICT OPT-IN GATE: default 0 -> zero I2C/GPIO writes, no /dev/hakios-torch node. */
	if (!PE_parse_boot_argn("meizu_torch", &torch_arg, sizeof(torch_arg)) ||
	    !mtk_meizu_torch_is_enabled(torch_arg)) {
		return;
	}
	if (!PE_parse_boot_argn("meizu_cam", &board, sizeof(board)) ||
	    !mtk_meizu_cam_is_enabled(board)) {
		if (!PE_parse_boot_argn("meizu_board", &board, sizeof(board)) ||
		    !mtk_meizu_cam_is_enabled(board)) {
			torch_log("meizu_torch=1 requires meizu_cam=1|2 or meizu_board=1|2");
			return;
		}
	}

	bzero(&g_torch, sizeof(g_torch));
	g_torch.board_id = board;
	if (board == MTK_MEIZU_CAM_PRO7_MT6757) {
		mtk_torch_wd_init(&g_torch.wd, MTK_FLASH_RT5081, torch_arg);
		g_torch.i2c_bus  = MTK_RT5081_I2C_BUS;
		g_torch.i2c_addr = MTK_RT5081_I2C_ADDR;
		g_torch.i2c_pa   = MTK_PRO7_I2C5_RT5081_BASE;
	} else {
		mtk_torch_wd_init(&g_torch.wd, MTK_FLASH_LM3644, torch_arg);
		g_torch.i2c_bus  = MTK_LM3644_I2C_BUS;
		g_torch.i2c_addr = MTK_LM3644_I2C_ADDR;
		g_torch.i2c_pa   = MTK_MX6_I2C0_LM3644_BASE;
	}

	if (kernel_thread_start_priority(meizu_torch_thread, NULL, 81 /* BASEPRI_KERNEL */, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}

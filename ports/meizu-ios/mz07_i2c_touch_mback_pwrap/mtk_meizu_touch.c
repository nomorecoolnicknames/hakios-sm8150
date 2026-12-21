/*
 * mtk_meizu_touch.c — XNU-8796 (bsd/dev/) Multi-Touch Driver for Meizu PRO 7S
 * (Main ST FTS @ I2C4 0x49 + Rear FocalTech sub_fts @ I2C4 0x38 ->
 * /dev/meizu-rear-touch + double-tap wake) and Meizu MX6 (FT8716 @ I2C4 0x38
 * or Synaptics DSX RMI4 F12 @ I2C4 0x20).
 *
 * Boot-arg gating (strictly OFF by default):
 *   meizu_touch=0  disabled (default)
 *   meizu_touch=1  PRO 7S: ST FTS main (1080x1920 -> hakios_touch_post) +
 *                  FocalTech rear (240x536 -> /dev/meizu-rear-touch)
 *   meizu_touch=2  MX6: FT8716 (0x38) / Synaptics DSX (0x20) (1080x1920 ->
 *                  hakios_touch_post)
 *   meizu_touch_poll_us=N  optional polling interval in us (default 8000 = 125 Hz)
 *   meizu_rear_doze=1      poll FocalTech 0xD3 gesture register for rear double-tap wake
 *
 * Verified register layouts:
 *   - pro7s-kernel-lts44/drivers/input/touchscreen/meizu_stm_fts/meizu_stm_fts.c
 *   - pro7s-kernel-lts44/drivers/input/touchscreen/meizu_sub_fts/meizu_sub_fts.c
 *   - meizu_mx6_m95/kernel/m685/drivers/input/touchscreen/mediatek/Mz_ft8716/focaltech_core.c
 *   - meizu_mx6_m95/kernel/m685/drivers/input/touchscreen/synaptics_dsx/synaptics_dsx_core.c
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/proc.h>
#include <sys/redwood_input.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "mtk_meizu_i2c_pwrap_logic.h"

#ifndef hakios_touch_post
#define hakios_touch_post redwood_touch_post
#endif

#define MEIZU_REAR_DEV_NAME "meizu-rear-touch"
#define MEIZU_REAR_QUEUE    256u

static lck_grp_t               *rear_lck_grp;
static lck_mtx_t                rear_lock;
static mz07_rear_touch_event_t  rear_queue[MEIZU_REAR_QUEUE];
static uint32_t                 rear_head;
static uint32_t                 rear_tail;
static bool                     rear_cdev_ready;

static uint32_t                 touch_mode;
static uint32_t                 touch_poll_us = 8000u;
static uint32_t                 rear_doze_mode;

/* ---- /dev/meizu-rear-touch character device ----------------------------- */

static void
rear_touch_enqueue(uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	mz07_rear_touch_event_t *ev;

	if (!rear_cdev_ready) {
		return;
	}
	lck_mtx_lock(&rear_lock);
	if (rear_tail - rear_head == MEIZU_REAR_QUEUE) {
		rear_head++;
	}
	ev         = &rear_queue[rear_tail++ % MEIZU_REAR_QUEUE];
	ev->time   = mach_absolute_time();
	ev->type   = type;
	ev->finger = finger;
	ev->x      = x;
	ev->y      = y;
	lck_mtx_unlock(&rear_lock);
	wakeup(&rear_queue);
}

static int
rear_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
rear_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
rear_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	mz07_rear_touch_event_t ev;
	int err = 0, moved = 0;

	if (uio_resid(uio) < (user_ssize_t)sizeof(ev)) {
		return EINVAL;
	}
	lck_mtx_lock(&rear_lock);
	while (rear_head == rear_tail) {
		err = msleep(&rear_queue, &rear_lock, PCATCH, "meizu_rear", NULL);
		if (err != 0) {
			lck_mtx_unlock(&rear_lock);
			return err;
		}
	}
	while (rear_head != rear_tail && uio_resid(uio) >= (user_ssize_t)sizeof(ev)) {
		ev = rear_queue[rear_head++ % MEIZU_REAR_QUEUE];
		lck_mtx_unlock(&rear_lock);
		err = uiomove((caddr_t)&ev, (int)sizeof(ev), uio);
		if (err != 0) {
			return err;
		}
		moved = 1;
		lck_mtx_lock(&rear_lock);
	}
	lck_mtx_unlock(&rear_lock);
	return moved ? 0 : err;
}

static const struct cdevsw rear_cdevsw = {
	.d_open     = rear_open,
	.d_close    = rear_close,
	.d_read     = rear_read,
	.d_write    = eno_rdwrt,
	.d_ioctl    = eno_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = eno_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

static void
rear_cdev_register(void)
{
	int major;

	rear_lck_grp = lck_grp_alloc_init("meizu_rear_touch", LCK_GRP_ATTR_NULL);
	if (rear_lck_grp == NULL) {
		return;
	}
	lck_mtx_init(&rear_lock, rear_lck_grp, LCK_ATTR_NULL);
	major = cdevsw_add(-1, &rear_cdevsw);
	if (major < 0) {
		printf("meizu_touch: cdevsw_add failed for /dev/%s\n", MEIZU_REAR_DEV_NAME);
		return;
	}
	if (devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
	    0660, MEIZU_REAR_DEV_NAME) == NULL) {
		printf("meizu_touch: devfs_make_node failed for /dev/%s\n", MEIZU_REAR_DEV_NAME);
		return;
	}
	rear_cdev_ready = true;
	printf("meizu_touch: registered /dev/%s (240x536 FocalTech rear panel)\n", MEIZU_REAR_DEV_NAME);
}

/* ---- Adapter callbacks for logic header --------------------------------- */

static void
post_main_touch(void *ctx, uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	(void)ctx;
	hakios_touch_post(type, finger, x, y);
}

static void
post_rear_touch(void *ctx, uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	(void)ctx;
	rear_touch_enqueue(type, finger, x, y);
}

/* ---- PRO 7S Main (ST FTS @ I2C4 0x49) + Rear (FocalTech @ I2C4 0x38) ---- */

static bool
pro7s_probe_st_fts(void)
{
	uint8_t cmd[3] = { MZ07_ST_FTS_CMD_HW_REG_R, 0x00u, 0x07u };
	uint8_t rx[8];
	uint16_t chip_id;

	if (meizu_i2c_wrrd(4u, MZ07_I2C_ADDR_ST_FTS, cmd, 3u, rx, 8u) != MZ07_OK) {
		return false;
	}
	chip_id = (uint16_t)(((uint16_t)rx[1] << 8) | rx[2]);
	printf("meizu_touch: PRO 7S ST FTS chip_id=0x%04x (expected 0x%04x)\n",
	    chip_id, MZ07_ST_FTS_CHIP_ID);
	return chip_id == MZ07_ST_FTS_CHIP_ID;
}

static void
pro7s_poll_st_fts(mz07_touch_tracker_t *tr)
{
	uint8_t evt0[MZ07_ST_FTS_EVENT_SIZE];
	uint8_t cmd = MZ07_ST_FTS_CMD_READ_ONE;
	uint8_t left;

	if (meizu_i2c_wrrd(4u, MZ07_I2C_ADDR_ST_FTS, &cmd, 1u,
	    evt0, MZ07_ST_FTS_EVENT_SIZE) != MZ07_OK) {
		return;
	}
	if (evt0[0] == MZ07_ST_FTS_EVT_NO_EVENT) {
		return;
	}
	(void)mz07_st_fts_parse_event(tr, evt0, post_main_touch, NULL);

	left = mz07_st_fts_left_events(evt0);
	if (left > 0u) {
		uint8_t fifo[MZ07_ST_FTS_EVENT_SIZE * MZ07_ST_FTS_FIFO_MAX];
		size_t bytes = (size_t)left * MZ07_ST_FTS_EVENT_SIZE;

		/* Read remaining events in bounded 8-byte PIO chunks via 0x86 */
		if (meizu_i2c_read_seq(4u, MZ07_I2C_ADDR_ST_FTS,
		    MZ07_ST_FTS_CMD_READ_ALL, fifo, bytes, false) == MZ07_OK) {
			(void)mz07_st_fts_parse_fifo(tr, fifo, bytes, post_main_touch, NULL);
		}
	}
}

static void
pro7s_poll_rear_focaltech(mz07_touch_tracker_t *rear_tr)
{
	if (rear_doze_mode != 0u) {
		uint8_t hdr[8];
		uint32_t gest;

		if (meizu_i2c_read_seq(4u, MZ07_I2C_ADDR_SUB_FTS,
		    MZ07_FT_REG_GESTURE_DATA, hdr, sizeof(hdr), true) == MZ07_OK) {
			gest = mz07_focaltech_parse_gesture(hdr);
			if (gest != 0u) {
				rear_touch_enqueue(gest, hdr[0], 0u, 0u);
				if (gest == MZ07_REAR_EVT_DOUBLE_TAP) {
					printf("meizu_touch: rear AMOLED double-tap wake (0x%02x)\n", hdr[0]);
				}
			}
		}
		return;
	}

	uint8_t td_buf[1u + MZ07_MAX_FINGERS * MZ07_FT_POINT_SIZE];
	if (meizu_i2c_read_seq(4u, MZ07_I2C_ADDR_SUB_FTS,
	    MZ07_FT_REG_TD_STATUS, td_buf, sizeof(td_buf), true) == MZ07_OK) {
		(void)mz07_focaltech_parse_td_frame(rear_tr, td_buf, sizeof(td_buf),
		    post_rear_touch, NULL);
	}
}

/* ---- MX6 Touch: FocalTech FT8716 (0x38) or Synaptics DSX (0x20) --------- */

static void
mx6_poll_ft8716(mz07_touch_tracker_t *tr)
{
	uint8_t td_buf[1u + MZ07_MAX_FINGERS * MZ07_FT_POINT_SIZE];

	if (meizu_i2c_read_seq(4u, MZ07_I2C_ADDR_FT8716,
	    MZ07_FT_REG_TD_STATUS, td_buf, sizeof(td_buf), true) == MZ07_OK) {
		(void)mz07_focaltech_parse_td_frame(tr, td_buf, sizeof(td_buf),
		    post_main_touch, NULL);
	}
}

static void
mx6_poll_synaptics_f12(mz07_touch_tracker_t *tr, uint8_t f12_data_base)
{
	uint8_t f12_buf[MZ07_MAX_FINGERS * MZ07_SYNAPTICS_F12_OBJ_SIZE];

	if (meizu_i2c_read_seq(4u, MZ07_I2C_ADDR_SYNAPTICS,
	    f12_data_base, f12_buf, sizeof(f12_buf), true) == MZ07_OK) {
		(void)mz07_synaptics_f12_parse(tr, f12_buf, sizeof(f12_buf),
		    MZ07_MAX_FINGERS, post_main_touch, NULL);
	}
}

static void
meizu_touch_thread(__unused void *param, __unused wait_result_t res)
{
	mz07_touch_tracker_t main_tr;
	mz07_touch_tracker_t rear_tr;
	bool main_ok = false;
	bool rear_ok = false;
	bool mx6_is_synaptics = false;

	if (touch_mode == 1u) {
		(void)meizu_i2c_init_platform(MZ07_PLATFORM_PRO7S);
		mz07_touch_tracker_init(&main_tr, MZ07_PRO7S_MAIN_MAX_X, MZ07_PRO7S_MAIN_MAX_Y);
		mz07_touch_tracker_init(&rear_tr, MZ07_PRO7S_REAR_MAX_X, MZ07_PRO7S_REAR_MAX_Y);
		main_ok = pro7s_probe_st_fts();
		{
			uint8_t reg = MZ07_FT_REG_CHIP_ID, id = 0u;
			if (meizu_i2c_wrrd(4u, MZ07_I2C_ADDR_SUB_FTS, &reg, 1u, &id, 1u) == MZ07_OK &&
			    id != 0u && id != 0xFFu) {
				rear_ok = true;
				rear_cdev_register();
				printf("meizu_touch: PRO 7S rear FocalTech chip_id=0x%02x\n", id);
			}
		}
	} else if (touch_mode == 2u) {
		uint8_t reg = MZ07_FT_REG_CHIP_ID, id = 0u;

		(void)meizu_i2c_init_platform(MZ07_PLATFORM_MX6);
		mz07_touch_tracker_init(&main_tr, MZ07_MX6_MAIN_MAX_X, MZ07_MX6_MAIN_MAX_Y);
		if (meizu_i2c_wrrd(4u, MZ07_I2C_ADDR_FT8716, &reg, 1u, &id, 1u) == MZ07_OK &&
		    id != 0u && id != 0xFFu) {
			main_ok = true;
			printf("meizu_touch: MX6 FocalTech FT8716 online (id=0x%02x)\n", id);
		} else {
			uint8_t page_reg = 0xFFu, page = 0u;
			if (meizu_i2c_wrrd(4u, MZ07_I2C_ADDR_SYNAPTICS, &page_reg, 1u, &page, 1u) == MZ07_OK) {
				main_ok = true;
				mx6_is_synaptics = true;
				printf("meizu_touch: MX6 Synaptics DSX online @ 0x20\n");
			}
		}
	}

	if (!main_ok && !rear_ok) {
		printf("meizu_touch: no touch controller responded (mode=%u); thread exiting\n",
		    touch_mode);
		return;
	}

	for (;;) {
		if (touch_mode == 1u) {
			if (main_ok) {
				pro7s_poll_st_fts(&main_tr);
			}
			if (rear_ok) {
				pro7s_poll_rear_focaltech(&rear_tr);
			}
		} else if (touch_mode == 2u) {
			if (mx6_is_synaptics) {
				mx6_poll_synaptics_f12(&main_tr, 0x08u);
			} else {
				mx6_poll_ft8716(&main_tr);
			}
		}
		delay_for_interval(touch_poll_us, NSEC_PER_USEC);
	}
}

void
mtk_meizu_touch_init(void)
{
	thread_t th;

	if (!PE_parse_boot_argn("meizu_touch", &touch_mode, sizeof(touch_mode)) ||
	    (touch_mode != 1u && touch_mode != 2u)) {
		return;
	}
	PE_parse_boot_argn("meizu_touch_poll_us", &touch_poll_us, sizeof(touch_poll_us));
	if (touch_poll_us < 2000u || touch_poll_us > 100000u) {
		touch_poll_us = 8000u;
	}
	PE_parse_boot_argn("meizu_rear_doze", &rear_doze_mode, sizeof(rear_doze_mode));

	if (kernel_thread_start(meizu_touch_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	} else {
		printf("meizu_touch: failed to start polling thread\n");
	}
}

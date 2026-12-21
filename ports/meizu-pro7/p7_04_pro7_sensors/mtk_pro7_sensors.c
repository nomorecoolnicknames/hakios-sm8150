/*
 * mtk_pro7_sensors.c
 *
 * XNU-8796 (bsd/dev/) Physical Sensors Driver & Face-Down Rear-AMOLED Auto-Wake
 * Trigger for Meizu PRO 7 Standard (M1792L, MediaTek MT6757CD / Helio P25).
 *
 * Verified physical sensor ICs on Vlad's Meizu PRO 7 (M1792L):
 *   - ICM-20608-D 6-axis IMU (Accel + Gyro) : I2C2 @ 0x68 (0x11015000), WHO_AM_I=0xAE, EINT 1
 *     (second-source fallback: ST LSM6DS3 @ 0x6A, WHO_AM_I=0x69)
 *   - BH1745NUC RGB+Clear ALS               : I2C1 @ 0x38 (0x11014000), MANUF=0xE0, PART=0x0B
 *   - STK3311-SR Proximity (+ fallback ALS) : I2C1 @ 0x48 (0x11014000), PDT_ID=0x15, EINT 3
 *     (second-source fallback: Broadcom APDS-9922 @ 0x53, PART_ID=0xB3)
 *   - MMC3530X 3-axis Magnetometer          : I2C1 @ 0x30 (0x11014000), ID=0x09
 *     (second-source fallback: AKM AK09911C @ 0x0C, WIA1/2=0x48/0x05)
 *   - BU52013HFV Hall Magnetic Cover Switch : GPIO 13 DIN0 bit 13 (0x10005000+0x200), EINT 13
 *
 * STRICT SAFETY GATES (ALL OFF BY DEFAULT):
 *   - meizu_sensors=0|1   (default 0): ZERO I2C/GPIO MMIO mappings or writes when 0!
 *   - meizu_flip_wake=0|1 (default 0): enables rear RM67162 AMOLED wake/sleep trigger hook
 *   - meizu_sensors_hz=N  (default 50, clamped 10..200): polling frequency in Hz
 *
 * Interfaces:
 *   - Character devices: /dev/meizu-sensors and /dev/hakios-sensors (mode 0666)
 *       read()   : if len == sizeof(meizu_sensors_snapshot_t), returns latest snapshot;
 *                  otherwise drains 1..N meizu_sensor_event_t records from ring buffer.
 *       ioctl()  : MEIZU_SENSOR_IOC_{GET_CAPS,GET_SNAPSHOT,SET_CONFIG,GET_FLIP_STATE,
 *                  FLUSH_RING,SET_CALL_MODE}
 *       select() : poll()/select() readiness on ring buffer events (FREAD)
 *   - Sysctl: kern.meizu.sensors (read-only live status summary)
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
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include "mtk_pro7_sensors_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern kern_return_t thread_terminate(thread_t thread);

/* Optional cross-driver hook for Rear 1.91" AMOLED RM67162 wake/sleep (MZ04 / P7-05) */
typedef void (*meizu_flip_wake_cb_t)(meizu_flip_event_t event, bool rear_wake, bool front_dim);

static meizu_flip_wake_cb_t g_flip_wake_cb;

void
mtk_pro7_sensors_register_flip_cb(meizu_flip_wake_cb_t cb)
{
	g_flip_wake_cb = cb;
}

/* =========================================================================
 * Driver State
 * ========================================================================= */

struct mtk_pro7_sensors_dev {
	uint32_t             boot_enable;     /* meizu_sensors=0|1 (default 0!) */
	uint32_t             boot_flip_wake;  /* meizu_flip_wake=0|1 (default 0!) */
	uint32_t             boot_hz;         /* meizu_sensors_hz (default 50) */

	bool                 initialized;
	bool                 hw_online;
	volatile bool        quiescing;

	vm_offset_t          va_i2c1;
	vm_offset_t          va_i2c2;
	vm_offset_t          va_gpio;

	pro7_mt65xx_i2c_t    i2c1;
	pro7_mt65xx_i2c_t    i2c2;
	pro7_sensor_bus_ops_t bus_ops;
	pro7_sensors_hub_t   hub;

	lck_grp_t           *lck_grp;
	lck_mtx_t            i2c1_lock;
	lck_mtx_t            i2c2_lock;
	lck_mtx_t            state_lock;
	struct selinfo       rsel;

	int                  cdev_major;
	void                *devfs_meizu;
	void                *devfs_hakios;
	thread_t             poll_thread;
};

static struct mtk_pro7_sensors_dev g_sens;

/* =========================================================================
 * MMIO & Polled mt65xx_i2c Glue (MZ07 V1 MT6757 Register Layout)
 * ========================================================================= */

static uint16_t
pro7_xnu_rd16(void *ctx, uint32_t offset)
{
	vm_offset_t base = (vm_offset_t)(uintptr_t)ctx;
	return *(volatile uint16_t *)(base + offset);
}

static void
pro7_xnu_wr16(void *ctx, uint32_t offset, uint16_t val)
{
	vm_offset_t base = (vm_offset_t)(uintptr_t)ctx;
	*(volatile uint16_t *)(base + offset) = val;
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

static uint32_t
pro7_xnu_rd32(vm_offset_t base, uint32_t offset)
{
	return *(volatile uint32_t *)(base + offset);
}

static void
pro7_xnu_udelay(void *ctx, uint32_t us)
{
	(void)ctx;
	delay_for_interval(us, NSEC_PER_USEC);
}

static void
pro7_xnu_mdelay(void *ctx, uint32_t ms)
{
	(void)ctx;
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static uint64_t
pro7_xnu_now_ns(void)
{
	uint64_t now_abs = mach_absolute_time();
	uint64_t now_ns  = 0ULL;
	absolutetime_to_nanoseconds(now_abs, &now_ns);
	return now_ns;
}

static int
pro7_xnu_bus_read_reg(void *ctx, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t *buf, size_t len)
{
	struct mtk_pro7_sensors_dev *d = (struct mtk_pro7_sensors_dev *)ctx;
	int rc;

	if (d == NULL || d->boot_enable == 0u) {
		return PRO7_SENS_ERR_PERM;
	}
	if (bus_id == PRO7_I2C1_BUS_ID && d->va_i2c1 != 0) {
		lck_mtx_lock(&d->i2c1_lock);
		rc = pro7_mt65xx_i2c_read_reg(&d->i2c1, addr7, reg, buf, len);
		lck_mtx_unlock(&d->i2c1_lock);
		return rc;
	}
	if (bus_id == PRO7_I2C2_BUS_ID && d->va_i2c2 != 0) {
		lck_mtx_lock(&d->i2c2_lock);
		rc = pro7_mt65xx_i2c_read_reg(&d->i2c2, addr7, reg, buf, len);
		lck_mtx_unlock(&d->i2c2_lock);
		return rc;
	}
	return PRO7_SENS_ERR_NODEV;
}

static int
pro7_xnu_bus_write_reg(void *ctx, uint32_t bus_id, uint8_t addr7,
    uint8_t reg, uint8_t val)
{
	struct mtk_pro7_sensors_dev *d = (struct mtk_pro7_sensors_dev *)ctx;
	int rc;

	if (d == NULL || d->boot_enable == 0u) {
		return PRO7_SENS_ERR_PERM;
	}
	if (bus_id == PRO7_I2C1_BUS_ID && d->va_i2c1 != 0) {
		lck_mtx_lock(&d->i2c1_lock);
		rc = pro7_mt65xx_i2c_write_reg(&d->i2c1, addr7, reg, val);
		lck_mtx_unlock(&d->i2c1_lock);
		return rc;
	}
	if (bus_id == PRO7_I2C2_BUS_ID && d->va_i2c2 != 0) {
		lck_mtx_lock(&d->i2c2_lock);
		rc = pro7_mt65xx_i2c_write_reg(&d->i2c2, addr7, reg, val);
		lck_mtx_unlock(&d->i2c2_lock);
		return rc;
	}
	return PRO7_SENS_ERR_NODEV;
}

/* =========================================================================
 * Character Device Operations (/dev/meizu-sensors, /dev/hakios-sensors)
 * ========================================================================= */

static int
pro7_sensors_open(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;
	return 0;
}

static int
pro7_sensors_close(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;
	return 0;
}

static int
pro7_sensors_read(dev_t dev, struct uio *uio, int ioflag)
{
	user_ssize_t resid = uio_resid(uio);
	(void)dev;

	if (resid < (user_ssize_t)sizeof(meizu_sensor_event_t)) {
		return EINVAL;
	}

	/* Snapshot mode: exact request for sizeof(meizu_sensors_snapshot_t) */
	if ((size_t)resid == sizeof(meizu_sensors_snapshot_t)) {
		meizu_sensors_snapshot_t snap;
		lck_mtx_lock(&g_sens.state_lock);
		snap = g_sens.hub.snap;
		lck_mtx_unlock(&g_sens.state_lock);
		return uiomove((caddr_t)&snap, (int)sizeof(snap), uio);
	}

	/* Event stream mode: drain ring buffer records */
	{
		meizu_sensor_event_t batch[8];
		size_t max_ev = (size_t)resid / sizeof(meizu_sensor_event_t);
		size_t got = 0u;

		if (max_ev > 8u) {
			max_ev = 8u;
		}
		lck_mtx_lock(&g_sens.state_lock);
		while (got < max_ev && meizu_sensor_ring_pop(&g_sens.hub.ring, &batch[got])) {
			got++;
		}
		lck_mtx_unlock(&g_sens.state_lock);

		if (got == 0u) {
			return ((ioflag & IO_NDELAY) != 0) ? EAGAIN : 0;
		}
		return uiomove((caddr_t)batch, (int)(got * sizeof(meizu_sensor_event_t)), uio);
	}
}

static int
pro7_sensors_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag, struct proc *p)
{
	(void)dev;
	(void)fflag;
	(void)p;

	switch (cmd) {
	case MEIZU_SENSOR_IOC_GET_CAPS: {
		meizu_sensors_caps_t *c = (meizu_sensors_caps_t *)(void *)data;
		lck_mtx_lock(&g_sens.state_lock);
		pro7_sensors_hub_fill_caps(&g_sens.hub, c);
		lck_mtx_unlock(&g_sens.state_lock);
		return 0;
	}
	case MEIZU_SENSOR_IOC_GET_SNAPSHOT: {
		meizu_sensors_snapshot_t *s = (meizu_sensors_snapshot_t *)(void *)data;
		lck_mtx_lock(&g_sens.state_lock);
		*s = g_sens.hub.snap;
		lck_mtx_unlock(&g_sens.state_lock);
		return 0;
	}
	case MEIZU_SENSOR_IOC_SET_CONFIG: {
		const meizu_sensors_config_t *cfg = (const meizu_sensors_config_t *)(const void *)data;
		lck_mtx_lock(&g_sens.state_lock);
		if (cfg->poll_hz >= 10u && cfg->poll_hz <= 200u) {
			g_sens.hub.poll_hz = cfg->poll_hz;
		}
		g_sens.hub.flip_wake_enabled  = (cfg->flip_wake_enable != 0u);
		g_sens.hub.voice_call_active  = (cfg->voice_call_active != 0u);
		g_sens.hub.rear_camera_active = (cfg->rear_camera_active != 0u);
		if (cfg->ps_thd_h > cfg->ps_thd_l && cfg->ps_thd_h > 0u) {
			g_sens.hub.prox.ps_thd_h = cfg->ps_thd_h;
			g_sens.hub.prox.ps_thd_l = cfg->ps_thd_l;
		}
		lck_mtx_unlock(&g_sens.state_lock);
		return 0;
	}
	case MEIZU_SENSOR_IOC_GET_FLIP_STATE: {
		meizu_sensors_flip_status_t *fs = (meizu_sensors_flip_status_t *)(void *)data;
		lck_mtx_lock(&g_sens.state_lock);
		pro7_sensors_hub_fill_flip_status(&g_sens.hub, fs);
		lck_mtx_unlock(&g_sens.state_lock);
		return 0;
	}
	case MEIZU_SENSOR_IOC_FLUSH_RING:
		lck_mtx_lock(&g_sens.state_lock);
		meizu_sensor_ring_flush(&g_sens.hub.ring);
		lck_mtx_unlock(&g_sens.state_lock);
		return 0;
	case MEIZU_SENSOR_IOC_SET_CALL_MODE: {
		const uint32_t *call_en = (const uint32_t *)(const void *)data;
		lck_mtx_lock(&g_sens.state_lock);
		g_sens.hub.voice_call_active = (*call_en != 0u);
		lck_mtx_unlock(&g_sens.state_lock);
		return 0;
	}
	default:
		return ENOTTY;
	}
}

static int
pro7_sensors_select(dev_t dev, int which, void *wql, struct proc *p)
{
	int ready = 0;
	(void)dev;

	if (which != FREAD) {
		return 0;
	}
	lck_mtx_lock(&g_sens.state_lock);
	if (meizu_sensor_ring_readable(&g_sens.hub.ring)) {
		ready = 1;
	} else {
		selrecord(p, &g_sens.rsel, wql);
	}
	lck_mtx_unlock(&g_sens.state_lock);
	return ready;
}

static const struct cdevsw pro7_sensors_cdevsw = {
	.d_open     = pro7_sensors_open,
	.d_close    = pro7_sensors_close,
	.d_read     = pro7_sensors_read,
	.d_write    = eno_rdwrt,
	.d_ioctl    = pro7_sensors_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_ttys     = NULL,
	.d_select   = pro7_sensors_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type     = 0
};

/* =========================================================================
 * Sysctl: kern.meizu.sensors
 * ========================================================================= */

SYSCTL_NODE(_kern, OID_AUTO, meizu, CTLFLAG_RD | CTLFLAG_LOCKED, 0,
    "Meizu PRO 7 hardware drivers");

static int
sysctl_meizu_sensors SYSCTL_HANDLER_ARGS
{
	char buf[256];
	meizu_sensors_snapshot_t snap;
	meizu_sensors_caps_t caps;
	uint32_t boot_en, flip_en, hz;
	int n;
	(void)oidp;
	(void)arg1;
	(void)arg2;

	if (!g_sens.initialized) {
		n = snprintf(buf, sizeof(buf), "enabled=0 status=uninitialized");
		return SYSCTL_OUT(req, buf, (size_t)n + 1u);
	}

	lck_mtx_lock(&g_sens.state_lock);
	snap    = g_sens.hub.snap;
	pro7_sensors_hub_fill_caps(&g_sens.hub, &caps);
	boot_en = g_sens.boot_enable;
	flip_en = g_sens.boot_flip_wake;
	hz      = g_sens.hub.poll_hz;
	lck_mtx_unlock(&g_sens.state_lock);

	n = snprintf(buf, sizeof(buf),
	    "en=%u flip_wake=%u hz=%u caps=0x%x imu=%u(0x%02x) als=0x%02x "
	    "prox=%u(0x%02x) mag=%u(0x%02x) a=%d,%d,%d g=%d,%d,%d lux=%d "
	    "ps=%d hall=%u orient=%u flip=%u rear_wake=%u seq=%u",
	    boot_en, flip_en, hz, caps.caps_mask,
	    caps.imu_kind, caps.imu_chip_id, caps.als_chip_id,
	    caps.prox_kind, caps.prox_chip_id, caps.mag_kind, caps.mag_chip_id,
	    snap.accel_mm_s2[0], snap.accel_mm_s2[1], snap.accel_mm_s2[2],
	    snap.gyro_mrad_s[0], snap.gyro_mrad_s[1], snap.gyro_mrad_s[2],
	    snap.lux_milli, snap.prox_near, snap.hall_closed,
	    snap.orientation, snap.flip_state, snap.rear_should_wake, snap.seq);
	if (n < 0) {
		n = 0;
	}
	if ((size_t)n >= sizeof(buf)) {
		n = (int)sizeof(buf) - 1;
	}
	return SYSCTL_OUT(req, buf, (size_t)n + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, sensors,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, sysctl_meizu_sensors, "A",
    "Meizu PRO 7 physical sensors telemetry and flip state");

/* =========================================================================
 * Polling Thread & Lifecycle
 * ========================================================================= */

static void
pro7_sensors_poll_loop(void *param, wait_result_t wr)
{
	(void)param;
	(void)wr;

	while (!g_sens.quiescing) {
		uint32_t gpio_din0 = PRO7_HALL_GPIO_BIT; /* default high = cover open */
		bool hall_valid    = (g_sens.va_gpio != 0);
		uint64_t now_ns    = pro7_xnu_now_ns();
		meizu_flip_event_t fevt;
		bool rear_wake = false;
		bool front_dim = false;
		bool notify_poll = false;
		uint32_t period_ms;

		if (hall_valid) {
			gpio_din0 = pro7_xnu_rd32(g_sens.va_gpio, PRO7_GPIO_DIN0_OFF);
		}

		lck_mtx_lock(&g_sens.state_lock);
		fevt = pro7_sensors_hub_poll_step(&g_sens.hub, &g_sens.bus_ops,
		    gpio_din0, hall_valid, now_ns);
		rear_wake   = g_sens.hub.flip.rear_should_wake;
		front_dim   = g_sens.hub.flip.front_should_dim;
		notify_poll = meizu_sensor_ring_readable(&g_sens.hub.ring);
		period_ms   = (g_sens.hub.poll_hz > 0u) ? (1000u / g_sens.hub.poll_hz) : 20u;
		lck_mtx_unlock(&g_sens.state_lock);

		if (notify_poll) {
			selwakeup(&g_sens.rsel);
		}

		if (fevt != MEIZU_FLIP_NONE) {
			printf("meizu_sensors: flip event=%u rear_wake=%u front_dim=%u\n",
			    (unsigned)fevt, (unsigned)rear_wake, (unsigned)front_dim);
			if (g_sens.boot_flip_wake != 0u && g_flip_wake_cb != NULL) {
				g_flip_wake_cb(fevt, rear_wake, front_dim);
			}
		}

		if (period_ms < 5u) {
			period_ms = 5u;
		}
		delay_for_interval(period_ms, NSEC_PER_MSEC);
	}

	(void)thread_terminate(current_thread());
}

void
mtk_pro7_sensors_quiesce(void)
{
	g_sens.quiescing = true;
}

int
mtk_pro7_sensors_init(void)
{
	uint32_t en = 0u, flip_wake = 0u, hz = 50u;
	int rc;

	if (g_sens.initialized) {
		return 0;
	}

	(void)PE_parse_boot_argn("meizu_sensors", &en, sizeof(en));
	(void)PE_parse_boot_argn("meizu_flip_wake", &flip_wake, sizeof(flip_wake));
	(void)PE_parse_boot_argn("meizu_sensors_hz", &hz, sizeof(hz));

	g_sens.boot_enable    = (en != 0u) ? 1u : 0u;
	g_sens.boot_flip_wake = (flip_wake != 0u) ? 1u : 0u;
	g_sens.boot_hz        = (hz >= 10u && hz <= 200u) ? hz : 50u;
	g_sens.quiescing      = false;

	g_sens.lck_grp = lck_grp_alloc_init("meizu_sensors", LCK_GRP_ATTR_NULL);
	if (g_sens.lck_grp == NULL) {
		return ENOMEM;
	}
	lck_mtx_init(&g_sens.i2c1_lock, g_sens.lck_grp, LCK_ATTR_NULL);
	lck_mtx_init(&g_sens.i2c2_lock, g_sens.lck_grp, LCK_ATTR_NULL);
	lck_mtx_init(&g_sens.state_lock, g_sens.lck_grp, LCK_ATTR_NULL);

	pro7_sensors_hub_init(&g_sens.hub, g_sens.boot_hz, g_sens.boot_flip_wake != 0u);
	g_sens.bus_ops.ctx             = &g_sens;
	g_sens.bus_ops.read_reg        = pro7_xnu_bus_read_reg;
	g_sens.bus_ops.write_reg       = pro7_xnu_bus_write_reg;
	g_sens.bus_ops.mdelay          = pro7_xnu_mdelay;
	g_sens.bus_ops.allow_hw_writes = (g_sens.boot_enable != 0u);

	/* Register /dev/meizu-sensors and /dev/hakios-sensors (safe even when meizu_sensors=0) */
	g_sens.cdev_major = cdevsw_add(-1, &pro7_sensors_cdevsw);
	if (g_sens.cdev_major >= 0) {
		g_sens.devfs_meizu = devfs_make_node(makedev(g_sens.cdev_major, 0),
		    DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "meizu-sensors");
		g_sens.devfs_hakios = devfs_make_node(makedev(g_sens.cdev_major, 1),
		    DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-sensors");
	}

	g_sens.initialized = true;

	/* STRICT SAFETY GATE: default meizu_sensors=0 -> ZERO MMIO mappings or I2C writes! */
	if (g_sens.boot_enable == 0u) {
		printf("meizu_sensors: inactive (meizu_sensors=0; zero I2C/GPIO bus writes)\n");
		return 0;
	}

	/* Map I2C1 (0x11014000), I2C2 (0x11015000), and read-only GPIO (0x10005000) */
	g_sens.va_i2c1 = ml_io_map((vm_offset_t)PRO7_I2C1_PHYS, PRO7_I2C_MMIO_SIZE);
	g_sens.va_i2c2 = ml_io_map((vm_offset_t)PRO7_I2C2_PHYS, PRO7_I2C_MMIO_SIZE);
	g_sens.va_gpio = ml_io_map((vm_offset_t)PRO7_GPIO_PHYS, PRO7_GPIO_MMIO_SIZE);

	if (g_sens.va_i2c1 != 0) {
		g_sens.i2c1.ctx             = (void *)(uintptr_t)g_sens.va_i2c1;
		g_sens.i2c1.rd16            = pro7_xnu_rd16;
		g_sens.i2c1.wr16            = pro7_xnu_wr16;
		g_sens.i2c1.udelay          = pro7_xnu_udelay;
		g_sens.i2c1.bus_id          = PRO7_I2C1_BUS_ID;
		g_sens.i2c1.phys_base       = PRO7_I2C1_PHYS;
		g_sens.i2c1.speed_hz        = PRO7_I2C1_FREQ_HZ;
		g_sens.i2c1.timing_reg      = 0u; /* Preserve LK timing */
		g_sens.i2c1.ext_conf        = PRO7_I2C_MT6757_EXT_CONF;
		g_sens.i2c1.poll_limit      = 50000u;
		g_sens.i2c1.allow_hw_writes = true;
	}
	if (g_sens.va_i2c2 != 0) {
		g_sens.i2c2.ctx             = (void *)(uintptr_t)g_sens.va_i2c2;
		g_sens.i2c2.rd16            = pro7_xnu_rd16;
		g_sens.i2c2.wr16            = pro7_xnu_wr16;
		g_sens.i2c2.udelay          = pro7_xnu_udelay;
		g_sens.i2c2.bus_id          = PRO7_I2C2_BUS_ID;
		g_sens.i2c2.phys_base       = PRO7_I2C2_PHYS;
		g_sens.i2c2.speed_hz        = PRO7_I2C2_FREQ_HZ;
		g_sens.i2c2.timing_reg      = 0u; /* Preserve LK timing */
		g_sens.i2c2.ext_conf        = PRO7_I2C_MT6757_EXT_CONF;
		g_sens.i2c2.poll_limit      = 50000u;
		g_sens.i2c2.allow_hw_writes = true;
	}

	lck_mtx_lock(&g_sens.state_lock);
	rc = pro7_sensors_hub_probe(&g_sens.hub, &g_sens.bus_ops, g_sens.va_gpio != 0);
	lck_mtx_unlock(&g_sens.state_lock);

	printf("meizu_sensors: probe rc=%d caps=0x%x imu=%u(0x%02x) als=%u(0x%02x) "
	    "prox=%u(0x%02x) mag=%u(0x%02x) hall=%u\n",
	    rc, g_sens.hub.caps_mask,
	    (unsigned)g_sens.hub.imu.kind, g_sens.hub.imu.chip_id,
	    (unsigned)g_sens.hub.als.present, g_sens.hub.als.manuf_id,
	    (unsigned)g_sens.hub.prox.kind, g_sens.hub.prox.pid,
	    (unsigned)g_sens.hub.mag.kind, g_sens.hub.mag.chip_id,
	    (unsigned)(g_sens.va_gpio != 0));

	if (rc == PRO7_SENS_OK) {
		kern_return_t kr = kernel_thread_start(pro7_sensors_poll_loop,
		    NULL, &g_sens.poll_thread);
		if (kr == KERN_SUCCESS) {
			g_sens.hw_online = true;
			thread_deallocate(g_sens.poll_thread);
		} else {
			printf("meizu_sensors: failed to start poll thread (kr=%d)\n", kr);
			return EIO;
		}
	}
	return 0;
}

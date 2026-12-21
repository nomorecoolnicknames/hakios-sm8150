/*
 * mtk_meizu_i2c.c — XNU-8796 (bsd/dev/) MediaTek mt65xx_i2c Polled-PIO Master
 * & TI DRV2604/DRV2605 LRA Haptics Driver for Meizu PRO 7S & MX6.
 *
 * Verified register layouts:
 *   - PRO 7S (MT6757CD): pro7s-kernel-lts44/drivers/i2c/busses/i2c-mtk.h:144-169,
 *     pro7s-stock-boot-dtb.dts (I2C0=0x11007000, I2C3=0x11011000 [node 1100f000],
 *     I2C4=0x11017000, I2C5=0x1100F000 [node 11011000]).
 *   - MX6 (MT6797): meizu_mx6_m95/kernel/m685/drivers/i2c/busses/i2c-mtk.h:140-164,
 *     mx6-stock-boot-dtb.dts (I2C0=0x11007000, I2C4=0x11011000, I2C5=0x1101C000).
 *   - DRV2604/DRV2605: pro7s-kernel-lts44/drivers/input/misc/drv260x.c:33-123, 465-487.
 *
 * Every peripheral write is strictly boot-arg gated:
 *   - I2C controllers are only mapped when meizu_touch, meizu_batt, or
 *     meizu_haptic is non-zero.
 *   - DRV2604/DRV2605 haptics are OFF by default (meizu_haptic=0).
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

#include "mtk_meizu_i2c_pwrap_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define MEIZU_I2C_MAX_BUSES 6u

struct meizu_i2c_slot {
	bool             valid;
	vm_offset_t      va;
	mz07_i2c_bus_t   bus;
	lck_mtx_t        lock;
};

static lck_grp_t            *i2c_lck_grp;
static struct meizu_i2c_slot i2c_slots[MEIZU_I2C_MAX_BUSES];
static mz07_platform_t       i2c_active_plat = MZ07_PLATFORM_NONE;
static bool                  i2c_initialized;

/* Haptics state (strictly opt-in via meizu_haptic=1) */
static uint32_t              haptic_enabled;
static uint32_t              haptic_bus_id;
static uint8_t               haptic_chip_id;
static bool                  haptic_ready;

static uint16_t
mmio_rd16(void *ctx, uint32_t offset)
{
	vm_offset_t base = (vm_offset_t)(uintptr_t)ctx;
	return *(volatile uint16_t *)(base + offset);
}

static void
mmio_wr16(void *ctx, uint32_t offset, uint16_t val)
{
	vm_offset_t base = (vm_offset_t)(uintptr_t)ctx;
	*(volatile uint16_t *)(base + offset) = val;
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

static void
mmio_udelay(void *ctx, uint32_t us)
{
	(void)ctx;
	delay_for_interval(us, NSEC_PER_USEC);
}

static int
map_bus_slot(uint32_t bus_id, uint64_t phys, const mz07_i2c_regs_t *regs,
    uint32_t speed_hz, uint16_t ext_conf_fs)
{
	struct meizu_i2c_slot *s;
	vm_offset_t va;

	if (bus_id >= MEIZU_I2C_MAX_BUSES) {
		return MZ07_ERR_INVAL;
	}
	s = &i2c_slots[bus_id];
	if (s->valid) {
		return MZ07_OK;
	}
	va = ml_io_map((vm_offset_t)phys, MZ07_I2C_MMIO_SIZE);
	if (va == 0) {
		printf("meizu_i2c: failed to map bus %u @ %#llx\n",
		    bus_id, (unsigned long long)phys);
		return MZ07_ERR_IO;
	}
	lck_mtx_init(&s->lock, i2c_lck_grp, LCK_ATTR_NULL);
	s->va = va;
	s->bus.regs          = regs;
	s->bus.ctx           = (void *)(uintptr_t)va;
	s->bus.rd16          = mmio_rd16;
	s->bus.wr16          = mmio_wr16;
	s->bus.udelay        = mmio_udelay;
	s->bus.speed_hz      = speed_hz;
	/* Preserve bootloader/LK timing register rather than blindly overwriting */
	s->bus.timing_reg    = 0u;
	s->bus.ext_conf_fs   = ext_conf_fs;
	s->bus.use_push_pull = false; /* Stock DTBs specify mediatek,use-open-drain */
	s->bus.poll_limit    = 50000u;
	s->valid             = true;
	return MZ07_OK;
}

int
meizu_i2c_init_platform(mz07_platform_t plat)
{
	int rc = MZ07_OK;

	if (plat != MZ07_PLATFORM_PRO7S && plat != MZ07_PLATFORM_MX6) {
		return MZ07_ERR_INVAL;
	}
	if (i2c_initialized) {
		return (i2c_active_plat == plat) ? MZ07_OK : MZ07_ERR_BUSY;
	}

	i2c_lck_grp = lck_grp_alloc_init("meizu_i2c", LCK_GRP_ATTR_NULL);
	if (i2c_lck_grp == NULL) {
		return MZ07_ERR_IO;
	}

	if (plat == MZ07_PLATFORM_PRO7S) {
		rc |= map_bus_slot(0u, MZ07_PRO7S_I2C0_PHYS, &MZ07_I2C_REGS_V1_MT6757,
		    400000u, MZ07_I2C_MT6757_EXT_CONF);
		rc |= map_bus_slot(3u, MZ07_PRO7S_I2C3_PHYS, &MZ07_I2C_REGS_V1_MT6757,
		    100000u, MZ07_I2C_MT6757_EXT_CONF);
		rc |= map_bus_slot(4u, MZ07_PRO7S_I2C4_PHYS, &MZ07_I2C_REGS_V1_MT6757,
		    400000u, MZ07_I2C_MT6757_EXT_CONF);
		haptic_bus_id = 0u;
	} else {
		rc |= map_bus_slot(0u, MZ07_MX6_I2C0_PHYS, &MZ07_I2C_REGS_V1_MT6797,
		    100000u, MZ07_I2C_FS_START_CON);
		rc |= map_bus_slot(4u, MZ07_MX6_I2C4_PHYS, &MZ07_I2C_REGS_V1_MT6797,
		    400000u, MZ07_I2C_FS_START_CON);
		rc |= map_bus_slot(5u, MZ07_MX6_I2C5_PHYS, &MZ07_I2C_REGS_V1_MT6797,
		    400000u, MZ07_I2C_FS_START_CON);
		haptic_bus_id = 5u;
	}

	i2c_active_plat = plat;
	i2c_initialized = true;
	printf("meizu_i2c: initialized platform=%u (rc=%d)\n", (unsigned)plat, rc);

	/* Opt-in DRV2604/DRV2605 haptics probe (meizu_haptic=1) */
	PE_parse_boot_argn("meizu_haptic", &haptic_enabled, sizeof(haptic_enabled));
	if (haptic_enabled == 1u && i2c_slots[haptic_bus_id].valid) {
		uint8_t id = 0u;
		lck_mtx_lock(&i2c_slots[haptic_bus_id].lock);
		if (mz07_drv260x_probe(&i2c_slots[haptic_bus_id].bus, &id) == MZ07_OK) {
			haptic_chip_id = id;
			haptic_ready   = true;
			printf("meizu_i2c: DRV260x haptics online on I2C%u @ 0x%02x (id=0x%02x)\n",
			    haptic_bus_id, MZ07_I2C_ADDR_DRV260X, id);
		} else {
			printf("meizu_i2c: DRV260x probe failed on I2C%u\n", haptic_bus_id);
		}
		lck_mtx_unlock(&i2c_slots[haptic_bus_id].lock);
	}
	return rc;
}

int
meizu_i2c_write(uint32_t bus_id, uint8_t addr7, const uint8_t *tx, size_t len)
{
	int rc;

	if (bus_id >= MEIZU_I2C_MAX_BUSES || !i2c_slots[bus_id].valid) {
		return MZ07_ERR_NODEV;
	}
	lck_mtx_lock(&i2c_slots[bus_id].lock);
	rc = mz07_i2c_write(&i2c_slots[bus_id].bus, addr7, tx, len);
	lck_mtx_unlock(&i2c_slots[bus_id].lock);
	return rc;
}

int
meizu_i2c_read(uint32_t bus_id, uint8_t addr7, uint8_t *rx, size_t len)
{
	int rc;

	if (bus_id >= MEIZU_I2C_MAX_BUSES || !i2c_slots[bus_id].valid) {
		return MZ07_ERR_NODEV;
	}
	lck_mtx_lock(&i2c_slots[bus_id].lock);
	rc = mz07_i2c_read(&i2c_slots[bus_id].bus, addr7, rx, len);
	lck_mtx_unlock(&i2c_slots[bus_id].lock);
	return rc;
}

int
meizu_i2c_wrrd(uint32_t bus_id, uint8_t addr7,
    const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len)
{
	int rc;

	if (bus_id >= MEIZU_I2C_MAX_BUSES || !i2c_slots[bus_id].valid) {
		return MZ07_ERR_NODEV;
	}
	lck_mtx_lock(&i2c_slots[bus_id].lock);
	rc = mz07_i2c_wrrd(&i2c_slots[bus_id].bus, addr7, tx, tx_len, rx, rx_len);
	lck_mtx_unlock(&i2c_slots[bus_id].lock);
	return rc;
}

int
meizu_i2c_read_seq(uint32_t bus_id, uint8_t addr7,
    uint8_t start_reg, uint8_t *rx, size_t rx_len, bool auto_inc)
{
	int rc;

	if (bus_id >= MEIZU_I2C_MAX_BUSES || !i2c_slots[bus_id].valid) {
		return MZ07_ERR_NODEV;
	}
	lck_mtx_lock(&i2c_slots[bus_id].lock);
	rc = mz07_i2c_read_reg_seq(&i2c_slots[bus_id].bus, addr7,
	    start_reg, rx, rx_len, auto_inc);
	lck_mtx_unlock(&i2c_slots[bus_id].lock);
	return rc;
}

void
meizu_haptic_click(void)
{
	if (haptic_enabled != 1u || !haptic_ready || !i2c_slots[haptic_bus_id].valid) {
		return;
	}
	lck_mtx_lock(&i2c_slots[haptic_bus_id].lock);
	(void)mz07_drv260x_trigger_click(&i2c_slots[haptic_bus_id].bus,
	    true, haptic_chip_id, 0x60u, 12000u);
	lck_mtx_unlock(&i2c_slots[haptic_bus_id].lock);
}

void
mtk_meizu_i2c_init(void)
{
	uint32_t touch = 0, batt = 0, keys = 0;

	PE_parse_boot_argn("meizu_touch", &touch, sizeof(touch));
	PE_parse_boot_argn("meizu_batt", &batt, sizeof(batt));
	PE_parse_boot_argn("meizu_keys", &keys, sizeof(keys));

	if (touch == 1u || batt == 1u || keys == 1u) {
		(void)meizu_i2c_init_platform(MZ07_PLATFORM_PRO7S);
	} else if (touch == 2u || batt == 2u || keys == 2u) {
		(void)meizu_i2c_init_platform(MZ07_PLATFORM_MX6);
	}
}

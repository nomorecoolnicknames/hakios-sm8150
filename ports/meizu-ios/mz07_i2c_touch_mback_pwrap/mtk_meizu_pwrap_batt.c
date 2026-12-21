/*
 * mtk_meizu_pwrap_batt.c — XNU-8796 (bsd/dev/) MediaTek PWRAP WACS2
 * (READ-ONLY by default!) + Physical mBack Home Button (HAKIOS_BUTTON_HOME,
 * 0 TEE!) + Power/Volume Keys + BQ27532/BQ25892/PMIC Battery Monitor.
 *
 * CRITICAL PMIC SAFETY INVARIANTS:
 *   1. PWRAP WACS2 is strictly READ-ONLY by default (meizu_pwrap_write=0).
 *   2. Every PWRAP WACS2 access holds the shared meizu_pwrap_lock() mutex
 *      (matching remotes/upstream/mtk:docs/mtk-porting.md).
 *   3. Even when meizu_pwrap_write=1 is explicitly passed, the allowlist in
 *      mz07_pwrap_reg_write_allowed() permits ONLY AUXADC_RQST0 conversion
 *      requests — zero PMIC regulator/buck/LDO voltage register writes!
 *
 * Boot-args (ALL OFF by default):
 *   meizu_keys=0|1|2        0=off, 1=PRO 7S (MT6757CD+MT6355), 2=MX6 (MT6797+MT6351)
 *   meizu_batt=0|1|2        0=off, 1=PRO 7S (BQ27532+MT6355), 2=MX6 (BQ27532+BQ25892+MT6351)
 *   meizu_pwrap_write=0|1   0=READ-ONLY (default!), 1=allow AUXADC_RQST0 trigger only
 *   meizu_keylog=0|1        log button transitions
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/redwood_input.h>
#include <sys/systm.h>

#include "mtk_meizu_i2c_pwrap_logic.h"

#ifndef hakios_touch_post
#define hakios_touch_post redwood_touch_post
#endif

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

/* ---- Shared PWRAP WACS2 Lock (matches redwood_pwrap_lock in redwood_input.c) ---- */
static LCK_GRP_DECLARE(meizu_pwrap_grp, "meizu-pwrap");
static LCK_MTX_DECLARE(meizu_pwrap_mtx, &meizu_pwrap_grp);

static vm_offset_t   pwrap_va;
static vm_offset_t   kpd_va;
static mz07_pwrap_t  pwrap_dev;
static bool          pwrap_dev_ready;

static uint32_t      keys_mode;
static uint32_t      batt_mode;
static uint32_t      pwrap_write_arg; /* default 0 = READ-ONLY */

void
meizu_pwrap_lock(void)
{
	lck_mtx_lock(&meizu_pwrap_mtx);
}

void
meizu_pwrap_unlock(void)
{
	lck_mtx_unlock(&meizu_pwrap_mtx);
}

static void
pwrap_cb_lock(void *ctx)
{
	(void)ctx;
	meizu_pwrap_lock();
}

static void
pwrap_cb_unlock(void *ctx)
{
	(void)ctx;
	meizu_pwrap_unlock();
}

static uint32_t
pwrap_rd32(void *ctx, uint32_t offset)
{
	vm_offset_t base = (vm_offset_t)(uintptr_t)ctx;
	return *(volatile uint32_t *)(base + offset);
}

static void
pwrap_wr32(void *ctx, uint32_t offset, uint32_t val)
{
	vm_offset_t base = (vm_offset_t)(uintptr_t)ctx;
	*(volatile uint32_t *)(base + offset) = val;
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

static bool
pwrap_init_platform(mz07_platform_t plat)
{
	if (pwrap_dev_ready) {
		return true;
	}
	pwrap_va = ml_io_map((vm_offset_t)MZ07_PWRAP_PHYS, MZ07_PWRAP_SIZE);
	if (pwrap_va == 0) {
		printf("meizu_pwrap: failed to map PWRAP @ %#llx\n",
		    (unsigned long long)MZ07_PWRAP_PHYS);
		return false;
	}

	PE_parse_boot_argn("meizu_pwrap_write", &pwrap_write_arg, sizeof(pwrap_write_arg));

	pwrap_dev.regs               = (plat == MZ07_PLATFORM_PRO7S)
	    ? &MZ07_PWRAP_REGS_MT6757 : &MZ07_PWRAP_REGS_MT6797;
	pwrap_dev.pmic               = (plat == MZ07_PLATFORM_PRO7S)
	    ? &MZ07_PMIC_MT6355 : &MZ07_PMIC_MT6351;
	pwrap_dev.ctx                = (void *)(uintptr_t)pwrap_va;
	pwrap_dev.rd32               = pwrap_rd32;
	pwrap_dev.wr32               = pwrap_wr32;
	pwrap_dev.lock               = pwrap_cb_lock;
	pwrap_dev.unlock             = pwrap_cb_unlock;
	pwrap_dev.poll_limit         = 200000u;
	pwrap_dev.allow_write        = (pwrap_write_arg == 1u);
	pwrap_dev.write_denied_count = 0u;
	pwrap_dev_ready              = true;

	{
		uint16_t hwcid = 0u;
		int rc = mz07_pwrap_read(&pwrap_dev, pwrap_dev.pmic->hwcid, &hwcid);
		printf("meizu_pwrap: plat=%u ready=%d hwcid=%#x (rc=%d) write_mode=%s\n",
		    (unsigned)plat, mz07_pwrap_is_ready(&pwrap_dev) ? 1 : 0,
		    hwcid, rc, pwrap_dev.allow_write ? "ALLOWLIST(AUXADC_ONLY)" : "READ-ONLY");
	}
	return true;
}

int
meizu_pwrap_read_reg(uint16_t pmic_reg, uint16_t *out_val)
{
	if (!pwrap_dev_ready) {
		return MZ07_ERR_NODEV;
	}
	return mz07_pwrap_read(&pwrap_dev, pmic_reg, out_val);
}

int
meizu_pwrap_write_reg(uint16_t pmic_reg, uint16_t val)
{
	if (!pwrap_dev_ready) {
		return MZ07_ERR_NODEV;
	}
	return mz07_pwrap_write(&pwrap_dev, pmic_reg, val);
}

/* ---- Keys + Physical mBack Home Button (0 TEE!) Thread ------------------ */

static void
keys_post_cb(void *ctx, uint32_t type, uint32_t button, uint32_t x, uint32_t y)
{
	(void)ctx;
	hakios_touch_post(type, button, x, y);
}

static void
keys_haptic_cb(void *ctx)
{
	(void)ctx;
	meizu_haptic_click();
}

static void
meizu_keys_thread(__unused void *param, __unused wait_result_t res)
{
	mz07_platform_t plat = (keys_mode == 1u) ? MZ07_PLATFORM_PRO7S : MZ07_PLATFORM_MX6;
	mz07_keys_state_t ks;
	uint32_t keylog = 0u;

	PE_parse_boot_argn("meizu_keylog", &keylog, sizeof(keylog));
	if (!pwrap_init_platform(plat)) {
		return;
	}
	kpd_va = ml_io_map((vm_offset_t)MZ07_KPD_PHYS, MZ07_KPD_SIZE);
	if (kpd_va == 0) {
		printf("meizu_keys: failed to map KPD @ %#llx\n",
		    (unsigned long long)MZ07_KPD_PHYS);
		return;
	}

	mz07_keys_init(&ks);
	printf("meizu_keys: polling KPD(0x10010000) + PMIC TOPSTATUS(%#x) every 20 ms (mBack HOME=0 TEE)\n",
	    pwrap_dev.pmic->topstatus);

	for (;;) {
		uint16_t mem1 = (uint16_t)(*(volatile uint32_t *)(kpd_va + MZ07_KPD_MEM1) & 0xFFFFu);
		uint16_t top  = (uint16_t)((1u << pwrap_dev.pmic->pwrkey_deb_shift) |
		    (1u << pwrap_dev.pmic->homekey_deb_shift));
		uint32_t changed;

		(void)mz07_pwrap_read(&pwrap_dev, pwrap_dev.pmic->topstatus, &top);
		changed = mz07_keys_poll_step(&ks, pwrap_dev.pmic, mem1, top, false,
		    keys_post_cb, NULL, keys_haptic_cb, NULL);

		if (keylog && changed != 0u) {
			printf("meizu_keys: changed=%#x mem1=%#x top=%#x (vdn=%d vup=%d pwr=%d home=%d)\n",
			    changed, mem1, top,
			    ks.keys[MZ07_KEY_IDX_VOL_DOWN].down,
			    ks.keys[MZ07_KEY_IDX_VOL_UP].down,
			    ks.keys[MZ07_KEY_IDX_POWER].down,
			    ks.keys[MZ07_KEY_IDX_MBACK].down);
		}
		delay_for_interval(20, NSEC_PER_MSEC);
	}
}

/* ---- Battery Monitor Thread (BQ27532 + BQ25892 + PMIC CHRDET/AUXADC) ---- */

static bool
read_bq27532_sample(uint32_t bus_id, mz07_bq27532_raw_t *out)
{
	uint16_t w = 0u;

	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_VOLTAGE }, 1u, (uint8_t *)&w, 2u) != MZ07_OK) {
		return false;
	}
	out->raw_volt_mv = w;

	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_SOC }, 1u, (uint8_t *)&w, 2u) == MZ07_OK) {
		out->raw_soc = w;
	} else {
		out->raw_soc = 50u;
	}
	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_CURRENT }, 1u, (uint8_t *)&w, 2u) == MZ07_OK) {
		out->raw_curr_ma = (int16_t)w;
	} else {
		out->raw_curr_ma = 0;
	}
	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_TEMP }, 1u, (uint8_t *)&w, 2u) == MZ07_OK) {
		out->raw_temp_dk = w;
	} else {
		out->raw_temp_dk = 2982u; /* 25.05 C */
	}
	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_FLAGS }, 1u, (uint8_t *)&w, 2u) == MZ07_OK) {
		out->raw_flags = w;
	}
	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_REM_CAP }, 1u, (uint8_t *)&w, 2u) == MZ07_OK) {
		out->raw_rem_mah = w;
	}
	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_FULL_CAP }, 1u, (uint8_t *)&w, 2u) == MZ07_OK) {
		out->raw_full_mah = w;
	}
	if (meizu_i2c_wrrd(bus_id, MZ07_I2C_ADDR_BQ27532,
	    (const uint8_t[]){ MZ07_BQ27532_REG_CYCLES }, 1u, (uint8_t *)&w, 2u) == MZ07_OK) {
		out->raw_cycles = w;
	}
	return true;
}

static void
meizu_batt_thread(__unused void *param, __unused wait_result_t res)
{
	mz07_platform_t plat = (batt_mode == 1u) ? MZ07_PLATFORM_PRO7S : MZ07_PLATFORM_MX6;
	uint32_t gauge_bus   = (plat == MZ07_PLATFORM_PRO7S) ? 3u : 0u;
	int32_t design_uah   = (plat == MZ07_PLATFORM_PRO7S) ? 3000000 : 3060000;

	(void)meizu_i2c_init_platform(plat);
	if (!pwrap_init_platform(plat)) {
		return;
	}

	printf("meizu_batt: started for plat=%u (gauge I2C%u @ 0x55, PMIC CHRDET=%#x)\n",
	    (unsigned)plat, gauge_bus, pwrap_dev.pmic->chr_con0);

	for (;;) {
		mz07_bq27532_raw_t raw;
		mz07_battery_state_t st;
		struct redwood_battery_state rb;
		uint16_t chr_con0 = 0u;
		bool ext = false;

		bzero(&raw, sizeof(raw));
		bzero(&st, sizeof(st));

		if (mz07_pwrap_read(&pwrap_dev, pwrap_dev.pmic->chr_con0, &chr_con0) == MZ07_OK) {
			ext = mz07_pmic_chrdet_present(pwrap_dev.pmic, chr_con0);
		}

		if (read_bq27532_sample(gauge_bus, &raw)) {
			mz07_bq27532_decode(&raw, ext, design_uah, &st);
		} else {
			/* Fallback: read-only PMIC AUXADC BATADC (or opt-in rqst0) */
			uint16_t adc0 = 0u;
			if (pwrap_dev.allow_write) {
				(void)mz07_pwrap_write(&pwrap_dev, pwrap_dev.pmic->auxadc_rqst0, 1u);
				delay_for_interval(3, NSEC_PER_MSEC);
			}
			(void)mz07_pwrap_read(&pwrap_dev, pwrap_dev.pmic->auxadc_adc0, &adc0);
			st.size                   = (uint32_t)sizeof(st);
			st.voltage_uv             = (int32_t)mz07_pmic_batadc_to_uv(pwrap_dev.pmic, adc0);
			st.percent_hundredths     = mz07_ocv_mv_to_hundredths((uint32_t)(st.voltage_uv / 1000));
			st.temperature_hundredths = 2500;
			st.present                = 1;
			st.external               = ext ? 1 : 0;
			st.status                 = ext ? 1 : 2;
			st.design_uah             = design_uah;
		}

		/* MX6: enrich charger info from BQ25892 @ I2C0 0x6B (read-only) */
		if (plat == MZ07_PLATFORM_MX6) {
			uint8_t r0b = 0, r0e = 0, r11 = 0, r12 = 0;
			uint8_t a0b = MZ07_BQ25892_REG_0B_STATUS;
			uint8_t a0e = MZ07_BQ25892_REG_0E_BATV;
			uint8_t a11 = MZ07_BQ25892_REG_11_VBUSV;
			uint8_t a12 = MZ07_BQ25892_REG_12_ICHGR;

			if (meizu_i2c_wrrd(0u, MZ07_I2C_ADDR_BQ25892, &a0b, 1u, &r0b, 1u) == MZ07_OK &&
			    meizu_i2c_wrrd(0u, MZ07_I2C_ADDR_BQ25892, &a0e, 1u, &r0e, 1u) == MZ07_OK &&
			    meizu_i2c_wrrd(0u, MZ07_I2C_ADDR_BQ25892, &a11, 1u, &r11, 1u) == MZ07_OK &&
			    meizu_i2c_wrrd(0u, MZ07_I2C_ADDR_BQ25892, &a12, 1u, &r12, 1u) == MZ07_OK) {
				mz07_bq25892_info_t chg;
				mz07_bq25892_decode(r0b, r0e, r11, r12, &chg);
				if (chg.pg_good) {
					st.external       = 1;
					st.usb_voltage_uv = (int32_t)chg.vbus_mv * 1000;
					st.usb_current_ua = (int32_t)chg.ichg_ma * 1000;
					if (chg.chrg_stat == 1u || chg.chrg_stat == 2u) {
						st.status = 1;
					} else if (chg.chrg_stat == 3u) {
						st.status = 4;
					}
				}
			}
		}

		/* ABI-safe field copy into struct redwood_battery_state */
		bzero(&rb, sizeof(rb));
		rb.size                   = (uint32_t)sizeof(rb);
		rb.percent_hundredths     = st.percent_hundredths;
		rb.voltage_uv             = st.voltage_uv;
		rb.current_ua             = st.current_ua;
		rb.temperature_hundredths = st.temperature_hundredths;
		rb.present                = st.present;
		rb.external               = st.external;
		rb.status                 = st.status;
		rb.charge_uah             = st.charge_uah;
		rb.full_uah               = st.full_uah;
		rb.design_uah             = st.design_uah;
		rb.cycles                 = st.cycles;
		rb.usb_type               = st.usb_type;
		rb.usb_voltage_uv         = st.usb_voltage_uv;
		rb.usb_current_ua         = st.usb_current_ua;
		redwood_battery_report(&rb);

		delay_for_interval(10, NSEC_PER_SEC);
	}
}

void
mtk_meizu_keys_init(void)
{
	thread_t th;

	if (!PE_parse_boot_argn("meizu_keys", &keys_mode, sizeof(keys_mode)) ||
	    (keys_mode != 1u && keys_mode != 2u)) {
		return;
	}
	if (kernel_thread_start(meizu_keys_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}

void
mtk_meizu_pwrap_batt_init(void)
{
	thread_t th;

	if (!PE_parse_boot_argn("meizu_batt", &batt_mode, sizeof(batt_mode)) ||
	    (batt_mode != 1u && batt_mode != 2u)) {
		return;
	}
	if (kernel_thread_start(meizu_batt_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}

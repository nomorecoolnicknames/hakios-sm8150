/*
 * mtk_pro7_cpufreq_thermal.c
 *
 * XNU-8796 bsd/dev/ kernel module for Meizu PRO 7 (MT6757CD / Helio P25):
 *   - ARMPLL_LL (Cluster 0, 4x A53 up to 1.638 GHz), ARMPLL_L (Cluster 1, 4x A53
 *     up to 2.340 GHz), CCIPLL (up to 0.988-1.014 GHz)
 *   - Mali-T880 MP2 GPU PLL (MMPLL_CON1 @ APMIXEDSYS+0x244, up to 900/1000 MHz)
 *   - MT6355 PMIC VPROC11 / VSRAM_PROC / VGPU via PWRAP WACS2 (0x1000D000)
 *   - Hardware thermal sensor THERM_CTRL (0x1100B000) + eFuse calibration
 *     (0x10206180..0x10206188) feeding HakiosThermalReport()
 *
 * Boot-args (safety-first defaults):
 *   meizu_cpufreq=0|1|2          (default 0: strictly READ-ONLY probe, 0 writes)
 *                                 1: SAFE voltage-unchanged PLL scaling <= boot Vproc/Vgpu
 *                                 2: full OPP + VSRAM/VPROC ramp + thermal throttle
 *   meizu_mali_mhz=N             (default 0: leave Mali PLL unchanged)
 *   meizu_thermal=0|1            (default 0: passive read-only of current bank;
 *                                 1: multi-bank PTPCORESEL polling + HakiosThermalReport)
 *   meizu_cpufreq_turbo=0|1      (default 0: keep PRO 7 DT 1638/2340 MHz cap on FY3)
 *   meizu_cpufreq_busy_floor=N   (default 55: busy % threshold for instant 2.34 GHz burst)
 *   meizu_cpufreq_gov_ms=N       (default 100: governor/thermal polling period in ms)
 *
 * Sysctls:
 *   kern.meizu.cpu_ll_mhz
 *   kern.meizu.cpu_l_mhz
 *   kern.meizu.cci_mhz
 *   kern.meizu.mali_mhz
 *   kern.meizu.temp_mc
 *   kern.meizu.gpu_temp_mc
 *   kern.meizu.thermal_level
 *   kern.meizu.vproc_mv
 *   kern.meizu.mode
 */

#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_cpufreq_thermal_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);
extern void HakiosThermalReport(int hottest_c, int cpu_c, int gpu_c, int level, int valid) __attribute__((weak));

#define MEIZU_MAX_CPUS          8U
#define MEIZU_PWRAP_TIMEOUT     100000U

/* =========================================================================
 * Sysctl Tree: kern.meizu.*
 * ========================================================================= */

static int sysctl_cpu_ll_mhz;
static int sysctl_cpu_l_mhz;
static int sysctl_cci_mhz;
static int sysctl_mali_mhz;
static int sysctl_temp_mc;
static int sysctl_gpu_temp_mc;
static int sysctl_thermal_level;
static int sysctl_vproc_mv;
static int sysctl_mode;

SYSCTL_NODE(_kern, OID_AUTO, meizu, CTLFLAG_RW | CTLFLAG_LOCKED, 0,
    "Meizu PRO 7 MT6757CD CPUFreq & Thermal");
SYSCTL_INT(_kern_meizu, OID_AUTO, cpu_ll_mhz, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_cpu_ll_mhz, 0, "Cluster 0 (LL, 4x A53) current frequency in MHz");
SYSCTL_INT(_kern_meizu, OID_AUTO, cpu_l_mhz, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_cpu_l_mhz, 0, "Cluster 1 (L, 4x A53) current frequency in MHz");
SYSCTL_INT(_kern_meizu, OID_AUTO, cci_mhz, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_cci_mhz, 0, "CCI coherent interconnect current frequency in MHz");
SYSCTL_INT(_kern_meizu, OID_AUTO, mali_mhz, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_mali_mhz, 0, "Mali-T880 MP2 current frequency in MHz");
SYSCTL_INT(_kern_meizu, OID_AUTO, temp_mc, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_temp_mc, 0, "Hottest SoC die temperature in millidegrees Celsius");
SYSCTL_INT(_kern_meizu, OID_AUTO, gpu_temp_mc, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_gpu_temp_mc, 0, "GPU bank (Bank 3) temperature in millidegrees Celsius");
SYSCTL_INT(_kern_meizu, OID_AUTO, thermal_level, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_thermal_level, 0, "Thermal throttle stage (0=normal, 1=warm, 2=hot, 3=emergency)");
SYSCTL_INT(_kern_meizu, OID_AUTO, vproc_mv, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_vproc_mv, 0, "Current MT6355 VPROC11 rail voltage in mV");
SYSCTL_INT(_kern_meizu, OID_AUTO, mode, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_mode, 0, "Active meizu_cpufreq mode (0=ro, 1=safe-no-pmic, 2=full-dvfs)");

/* =========================================================================
 * MMIO & PWRAP WACS2 Helpers (ARMv8.0 Cortex-A53 safe)
 * ========================================================================= */

typedef struct {
	vm_offset_t topckgen;
	vm_offset_t infracfg;
	vm_offset_t apmixed;
	vm_offset_t pwrap;
	vm_offset_t efusec;
	vm_offset_t therm_ctrl;
	bool        mapped;
	bool        pwrap_ready;
	uint32_t    thermal_active;   /* meizu_thermal=1 */
	uint32_t    want_mali_mhz;    /* meizu_mali_mhz=N */
	uint32_t    poll_ms;          /* meizu_cpufreq_gov_ms=N */
	bool        quiescing;
	mtk_pro7_dvfs_state_t dvfs;
	mtk_pro7_therm_cal_t  tcal;
	mtk_pro7_gov_cfg_t    gcfg;
	mtk_pro7_gov_state_t  gst;
	uint32_t    boot_cpu_idx[MTK_PRO7_DOM_CPU_COUNT];
	uint32_t    boot_gpu_idx;
	uint64_t    prev_time_ticks;
	uint64_t    prev_idle[MEIZU_MAX_CPUS];
	int         last_reported_c;
	int         last_reported_ios_level;
} meizu_pro7_ctx_t;

static meizu_pro7_ctx_t g_pro7;

static inline uint32_t
mmio_rd32(vm_offset_t base, uint32_t off)
{
	uint32_t v = *(volatile uint32_t *)(base + off);
	__asm__ volatile ("dsb ld" ::: "memory");
	return v;
}

static inline void
mmio_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
	__asm__ volatile ("dsb st" ::: "memory");
	*(volatile uint32_t *)(base + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static int
pwrap_wait_fsm(vm_offset_t pwrap, uint32_t want_fsm, uint32_t *out_rdata)
{
	for (uint32_t i = 0U; i < MEIZU_PWRAP_TIMEOUT; i++) {
		uint32_t v = mmio_rd32(pwrap, MT6757_PWRAP_WACS2_RDATA);
		if (((v >> MT6757_PWRAP_FSM_SHIFT) & MT6757_PWRAP_FSM_MASK) == want_fsm) {
			if (out_rdata != NULL) {
				*out_rdata = v;
			}
			return 0;
		}
	}
	return -1;
}

static int
pwrap_wacs2_read(vm_offset_t pwrap, uint16_t pmic_adr, uint16_t *out_val)
{
	uint32_t rdata = 0U;

	if (pwrap == 0 || mmio_rd32(pwrap, MT6757_PWRAP_INIT_DONE2) == 0U) {
		return -2;
	}
	rdata = mmio_rd32(pwrap, MT6757_PWRAP_WACS2_RDATA);
	if (((rdata >> MT6757_PWRAP_FSM_SHIFT) & MT6757_PWRAP_FSM_MASK) == MT6757_PWRAP_FSM_WFVLDCLR) {
		mmio_wr32(pwrap, MT6757_PWRAP_WACS2_VLDCLR, 1U);
	}
	if (pwrap_wait_fsm(pwrap, MT6757_PWRAP_FSM_IDLE, NULL) != 0) {
		return -1;
	}
	mmio_wr32(pwrap, MT6757_PWRAP_WACS2_CMD, mtk_pro7_pwrap_encode_cmd(false, pmic_adr, 0U));
	if (pwrap_wait_fsm(pwrap, MT6757_PWRAP_FSM_WFVLDCLR, &rdata) != 0) {
		return -1;
	}
	if (out_val != NULL) {
		*out_val = (uint16_t)(rdata & 0xFFFFU);
	}
	mmio_wr32(pwrap, MT6757_PWRAP_WACS2_VLDCLR, 1U);
	return 0;
}

static int
pwrap_wacs2_write(vm_offset_t pwrap, uint16_t pmic_adr, uint16_t wdata)
{
	uint32_t rdata = 0U;

	if (pwrap == 0 || mmio_rd32(pwrap, MT6757_PWRAP_INIT_DONE2) == 0U) {
		return -2;
	}
	rdata = mmio_rd32(pwrap, MT6757_PWRAP_WACS2_RDATA);
	if (((rdata >> MT6757_PWRAP_FSM_SHIFT) & MT6757_PWRAP_FSM_MASK) == MT6757_PWRAP_FSM_WFVLDCLR) {
		mmio_wr32(pwrap, MT6757_PWRAP_WACS2_VLDCLR, 1U);
	}
	if (pwrap_wait_fsm(pwrap, MT6757_PWRAP_FSM_IDLE, NULL) != 0) {
		return -1;
	}
	mmio_wr32(pwrap, MT6757_PWRAP_WACS2_CMD, mtk_pro7_pwrap_encode_cmd(true, pmic_adr, wdata));
	return 0;
}

static int
mt6355_update_vosel(meizu_pro7_ctx_t *c, uint16_t reg_addr, uint32_t vosel)
{
	uint16_t cur = 0U;
	uint16_t next;
	int rc;

	if (c->dvfs.mode != MTK_PRO7_MODE_FULL_DVFS) {
		return -1; /* Hard interlock: ZERO PMIC writes in mode 0/1 */
	}
	rc = pwrap_wacs2_read(c->pwrap, reg_addr, &cur);
	if (rc != 0) {
		return rc;
	}
	next = (uint16_t)((cur & ~MT6355_VOSEL_MASK) | (vosel & MT6355_VOSEL_MASK));
	return pwrap_wacs2_write(c->pwrap, reg_addr, next);
}

/* =========================================================================
 * Hardware Callbacks for mtk_pro7_hw_ops_t
 * ========================================================================= */

static int
hw_set_vsram_10uv(void *ctx, uint32_t volt_10uv)
{
	meizu_pro7_ctx_t *c = (meizu_pro7_ctx_t *)ctx;
	return mt6355_update_vosel(c, MT6355_REG_LDO_VSRAM_PROC_CON1,
	    mtk_pro7_vsram_to_pmic_val(volt_10uv));
}

static int
hw_set_vproc_10uv(void *ctx, uint32_t volt_10uv)
{
	meizu_pro7_ctx_t *c = (meizu_pro7_ctx_t *)ctx;
	return mt6355_update_vosel(c, MT6355_REG_BUCK_VPROC11_CON1,
	    mtk_pro7_vproc_to_pmic_val(volt_10uv));
}

static int
hw_set_vgpu_10uv(void *ctx, uint32_t volt_10uv)
{
	meizu_pro7_ctx_t *c = (meizu_pro7_ctx_t *)ctx;
	return mt6355_update_vosel(c, MT6355_REG_BUCK_VGPU_CON1,
	    mtk_pro7_vgpu_to_pmic_val(volt_10uv));
}

static int
hw_write_cpu_pll(void *ctx, mtk_pro7_cpu_domain_t dom, uint32_t con1)
{
	meizu_pro7_ctx_t *c = (meizu_pro7_ctx_t *)ctx;
	uint32_t off;

	if (c->dvfs.mode == MTK_PRO7_MODE_READONLY) {
		return -1;
	}
	if (dom == MTK_PRO7_DOM_LL)      off = MT6757_ARMPLL_LL_CON1;
	else if (dom == MTK_PRO7_DOM_L)  off = MT6757_ARMPLL_L_CON1;
	else                             off = MT6757_CCIPLL_CON1;

	mmio_wr32(c->apmixed, off, con1);
	return 0;
}

static int
hw_write_cpu_ckdiv1(void *ctx, mtk_pro7_cpu_domain_t dom, uint32_t ckdiv1)
{
	meizu_pro7_ctx_t *c = (meizu_pro7_ctx_t *)ctx;
	uint32_t off, cur;

	if (c->dvfs.mode == MTK_PRO7_MODE_READONLY) {
		return -1;
	}
	if (dom == MTK_PRO7_DOM_LL)      off = MT6757_CKDIV1_SML;
	else if (dom == MTK_PRO7_DOM_L)  off = MT6757_CKDIV1_BIG;
	else                             off = MT6757_CKDIV1_BUS;

	cur = mmio_rd32(c->infracfg, off);
	cur = (cur & ~MT6757_CKDIV1_MASK) | (ckdiv1 & MT6757_CKDIV1_MASK);
	mmio_wr32(c->infracfg, off, cur);
	return 0;
}

static int
hw_write_gpu_pll(void *ctx, uint32_t con1, bool switch_univpll)
{
	meizu_pro7_ctx_t *c = (meizu_pro7_ctx_t *)ctx;

	if (c->dvfs.mode == MTK_PRO7_MODE_READONLY) {
		return -1;
	}
	if (switch_univpll && c->topckgen != 0) {
		uint32_t cfg1 = mmio_rd32(c->topckgen, MT6757_CLK_CFG_1);
		mmio_wr32(c->topckgen, MT6757_CLK_CFG_1,
		    (cfg1 & ~MT6757_MFG_MUX_MASK) | MT6757_MFG_MUX_UNIVPLL_D3);
		mmio_wr32(c->topckgen, MT6757_CLK_CFG_UPDATE, MT6757_MFG_CK_UPDATE_BIT);
		mmio_wr32(c->apmixed, MT6757_MMPLL_CON1, con1);
		delay(1);
		mmio_wr32(c->topckgen, MT6757_CLK_CFG_1,
		    (cfg1 & ~MT6757_MFG_MUX_MASK) | MT6757_MFG_MUX_MMPLL);
		mmio_wr32(c->topckgen, MT6757_CLK_CFG_UPDATE, MT6757_MFG_CK_UPDATE_BIT);
		mmio_wr32(c->apmixed, MT6757_MMPLL_CON1, con1 | MT6757_PLL_CHG_BIT);
	} else {
		mmio_wr32(c->apmixed, MT6757_MMPLL_CON1, con1);
	}
	return 0;
}

static void
hw_delay_us(void *ctx __unused, uint32_t us)
{
	if (us > 0U) {
		delay((int)us);
	}
}

static const mtk_pro7_hw_ops_t g_hw_ops = {
	.set_vsram_10uv   = hw_set_vsram_10uv,
	.set_vproc_10uv   = hw_set_vproc_10uv,
	.set_vgpu_10uv    = hw_set_vgpu_10uv,
	.write_cpu_pll    = hw_write_cpu_pll,
	.write_cpu_ckdiv1 = hw_write_cpu_ckdiv1,
	.write_gpu_pll    = hw_write_gpu_pll,
	.delay_us         = hw_delay_us
};

/* =========================================================================
 * Thermal Sensor Polling (THERM_CTRL @ 0x1100B000)
 * ========================================================================= */

static void
therm_switch_bank(vm_offset_t therm_ctrl, mtk_pro7_therm_bank_t bank)
{
	uint32_t v = mmio_rd32(therm_ctrl, MT6757_THERM_PTPCORESEL);
	v = (v & ~0xFU) | 0x000F0000U | ((uint32_t)bank & 0x3U);
	mmio_wr32(therm_ctrl, MT6757_THERM_PTPCORESEL, v);
}

static void
pro7_sample_thermal(meizu_pro7_ctx_t *c, mtk_pro7_therm_sample_t *out)
{
	uint32_t b0_0 = 0U, b1_0 = 0U, b2_0 = 0U, b2_1 = 0U;
	uint32_t b3_0 = 0U, b3_1 = 0U, b3_2 = 0U;

	if (c->therm_ctrl == 0) {
		bzero(out, sizeof(*out));
		return;
	}

	if (c->thermal_active == 0U) {
		/* Passive read-only: read currently selected bank without writing PTPCORESEL */
		uint32_t cur_bank = mmio_rd32(c->therm_ctrl, MT6757_THERM_PTPCORESEL) & 0x3U;
		uint32_t m0 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR0);
		uint32_t m1 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR1);
		uint32_t m2 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR2);
		if (cur_bank == 0U) { b0_0 = m0; }
		else if (cur_bank == 1U) { b1_0 = m0; }
		else if (cur_bank == 2U) { b2_0 = m0; b2_1 = m1; }
		else { b3_0 = m0; b3_1 = m1; b3_2 = m2; }
	} else {
		/* Multi-bank read across all 4 MT6757 banks (mtk_tc.c:83-96,1083-1115) */
		therm_switch_bank(c->therm_ctrl, MTK_PRO7_THERM_BANK0_LL);
		b0_0 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR0);

		therm_switch_bank(c->therm_ctrl, MTK_PRO7_THERM_BANK1_L);
		b1_0 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR0);

		therm_switch_bank(c->therm_ctrl, MTK_PRO7_THERM_BANK2_CCI);
		b2_0 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR0);
		b2_1 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR1);

		therm_switch_bank(c->therm_ctrl, MTK_PRO7_THERM_BANK3_GPU);
		b3_0 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR0);
		b3_1 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR1);
		b3_2 = mmio_rd32(c->therm_ctrl, MT6757_THERM_MSR2);

		therm_switch_bank(c->therm_ctrl, MTK_PRO7_THERM_BANK0_LL);
	}

	mtk_pro7_therm_aggregate(&c->tcal, b0_0, b1_0, b2_0, b2_1, b3_0, b3_1, b3_2, out);
}

static void
pro7_refresh_sysctls(meizu_pro7_ctx_t *c, const mtk_pro7_therm_sample_t *ts)
{
	uint32_t ll_khz  = mtk_pro7_decode_cpu_khz(
	    mmio_rd32(c->apmixed, MT6757_ARMPLL_LL_CON1),
	    mmio_rd32(c->infracfg, MT6757_CKDIV1_SML));
	uint32_t l_khz   = mtk_pro7_decode_cpu_khz(
	    mmio_rd32(c->apmixed, MT6757_ARMPLL_L_CON1),
	    mmio_rd32(c->infracfg, MT6757_CKDIV1_BIG));
	uint32_t cci_khz = mtk_pro7_decode_cpu_khz(
	    mmio_rd32(c->apmixed, MT6757_CCIPLL_CON1),
	    mmio_rd32(c->infracfg, MT6757_CKDIV1_BUS));
	uint32_t gpu_khz = mtk_pro7_decode_gpu_khz(
	    mmio_rd32(c->apmixed, MT6757_MMPLL_CON1));

	sysctl_cpu_ll_mhz    = (int)(ll_khz / 1000U);
	sysctl_cpu_l_mhz     = (int)(l_khz / 1000U);
	sysctl_cci_mhz       = (int)(cci_khz / 1000U);
	sysctl_mali_mhz      = (int)(gpu_khz / 1000U);
	sysctl_vproc_mv      = (int)(c->dvfs.cur_vproc_10uv / 100U);
	sysctl_thermal_level = (int)c->dvfs.thermal_stage;
	sysctl_mode          = (int)c->dvfs.mode;
	if (ts != NULL) {
		sysctl_temp_mc     = ts->hottest_mc;
		sysctl_gpu_temp_mc = ts->gpu_mc;
	}
}

/* =========================================================================
 * Governor + Thermal Worker Thread
 * ========================================================================= */

static uint64_t
pro7_now_ms(void)
{
	uint64_t ns = 0ULL;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000ULL;
}

static void
pro7_sample_cluster_busy(meizu_pro7_ctx_t *c, uint32_t *out_ll_pct, uint32_t *out_l_pct)
{
	uint64_t now = mach_absolute_time();
	uint64_t dt;
	uint32_t ll_max = 0U, l_max = 0U;

	if (c->prev_time_ticks == 0ULL) {
		for (uint32_t cpu = 0U; cpu < MEIZU_MAX_CPUS; cpu++) {
			uint64_t idle = 0ULL;
			if (ml_cpu_idle_time((int)cpu, &idle)) {
				c->prev_idle[cpu] = idle;
			}
		}
		c->prev_time_ticks = now;
		*out_ll_pct = 0U;
		*out_l_pct  = 0U;
		return;
	}

	dt = now - c->prev_time_ticks;
	c->prev_time_ticks = now;
	if (dt == 0ULL) {
		*out_ll_pct = 0U;
		*out_l_pct  = 0U;
		return;
	}

	for (uint32_t cpu = 0U; cpu < MEIZU_MAX_CPUS; cpu++) {
		uint64_t idle = 0ULL;
		uint64_t didle;
		uint32_t busy;

		if (!ml_cpu_idle_time((int)cpu, &idle)) {
			continue;
		}
		didle = (idle >= c->prev_idle[cpu]) ? (idle - c->prev_idle[cpu]) : 0ULL;
		c->prev_idle[cpu] = idle;
		if (didle > dt) {
			didle = dt;
		}
		busy = (uint32_t)(((dt - didle) * 100ULL) / dt);
		if (cpu < 4U) {
			if (busy > ll_max) ll_max = busy;
		} else {
			if (busy > l_max) l_max = busy;
		}
	}

	*out_ll_pct = ll_max;
	*out_l_pct  = l_max;
}

static void
pro7_worker_thread(void *arg, wait_result_t wr __unused)
{
	meizu_pro7_ctx_t *c = (meizu_pro7_ctx_t *)arg;

	while (!c->quiescing) {
		mtk_pro7_therm_sample_t ts;
		uint32_t ll_busy = 0U, l_busy = 0U;
		uint64_t now_ms = pro7_now_ms();

		pro7_sample_thermal(c, &ts);
		if (ts.valid_mask != 0U) {
			c->dvfs.thermal_stage = mtk_pro7_thermal_step_stage(
			    c->dvfs.thermal_stage, ts.hottest_mc);

			if (c->thermal_active != 0U && HakiosThermalReport != NULL) {
				int hottest_c = ts.hottest_mc / 1000;
				int cpu_c     = ts.cpu_mc / 1000;
				int gpu_c     = ts.gpu_mc / 1000;
				int ios_lv    = mtk_pro7_thermal_ios_level(c->dvfs.thermal_stage);
				int valid_n   = (int)((ts.valid_mask & 1U) + ((ts.valid_mask >> 1) & 1U) +
				                      ((ts.valid_mask >> 2) & 1U) + ((ts.valid_mask >> 3) & 1U));
				if (ios_lv != c->last_reported_ios_level || hottest_c != c->last_reported_c) {
					c->last_reported_ios_level = ios_lv;
					c->last_reported_c = hottest_c;
					HakiosThermalReport(hottest_c, cpu_c, gpu_c, ios_lv, valid_n);
				}
			}
		}

		if (c->dvfs.mode != MTK_PRO7_MODE_READONLY) {
			uint32_t min_ll, min_l, min_cci;
			uint32_t want_ll, want_l, want_cci;

			pro7_sample_cluster_busy(c, &ll_busy, &l_busy);
			min_ll  = mtk_pro7_effective_cpu_min_idx(&c->dvfs, MTK_PRO7_DOM_LL);
			min_l   = mtk_pro7_effective_cpu_min_idx(&c->dvfs, MTK_PRO7_DOM_L);
			min_cci = mtk_pro7_effective_cpu_min_idx(&c->dvfs, MTK_PRO7_DOM_CCI);

			want_ll = mtk_pro7_gov_step_cluster(&c->gcfg, &c->gst, c->dvfs.segment,
			    MTK_PRO7_DOM_LL, ll_busy, now_ms, min_ll);
			want_l  = mtk_pro7_gov_step_cluster(&c->gcfg, &c->gst, c->dvfs.segment,
			    MTK_PRO7_DOM_L, l_busy, now_ms, min_l);
			want_cci = mtk_pro7_gov_cci_idx(want_ll, want_l, min_cci);

			(void)mtk_pro7_set_cpu_opps(&c->dvfs, &g_hw_ops, c, want_ll, want_l, want_cci);

			if (c->want_mali_mhz > 0U) {
				uint32_t want_gpu = mtk_pro7_gpu_min_idx_for_khz(
				    c->dvfs.segment, c->want_mali_mhz * 1000U);
				(void)mtk_pro7_set_gpu_opp(&c->dvfs, &g_hw_ops, c, want_gpu);
			}
		}

		pro7_refresh_sysctls(c, &ts);
		delay_for_interval(c->poll_ms, NSEC_PER_MSEC);
	}
}

/* =========================================================================
 * External Hooks: Touch/App Boost, Screen Off, Init, Quiesce
 * ========================================================================= */

void
meizu_pro7_cpufreq_boost(uint32_t duration_ms)
{
	uint64_t deadline = pro7_now_ms() + (uint64_t)duration_ms;
	if (deadline > g_pro7.gst.boost_until_ms) {
		g_pro7.gst.boost_until_ms = deadline;
	}
}

void
meizu_pro7_cpufreq_set_display_off(bool off)
{
	g_pro7.gst.display_off = off;
}

void
meizu_pro7_cpufreq_quiesce(void)
{
	g_pro7.quiescing = true;
	if (!g_pro7.mapped || g_pro7.dvfs.mode == MTK_PRO7_MODE_READONLY) {
		return;
	}
	/* Restore LK boot OPPs cleanly on shutdown/reboot */
	(void)mtk_pro7_set_cpu_opps(&g_pro7.dvfs, &g_hw_ops, &g_pro7,
	    g_pro7.boot_cpu_idx[MTK_PRO7_DOM_LL],
	    g_pro7.boot_cpu_idx[MTK_PRO7_DOM_L],
	    g_pro7.boot_cpu_idx[MTK_PRO7_DOM_CCI]);
	if (g_pro7.want_mali_mhz > 0U) {
		(void)mtk_pro7_set_gpu_opp(&g_pro7.dvfs, &g_hw_ops, &g_pro7, g_pro7.boot_gpu_idx);
	}
}

void
meizu_pro7_cpufreq_init(void)
{
	uint32_t mode_arg = 0U, mali_arg = 0U, therm_arg = 0U;
	uint32_t turbo_arg = 0U, busy_arg = 55U, gov_ms = 100U;
	uint32_t efuse_w0 = 0U, efuse_w1 = 0U, efuse_w2 = 0U;
	uint32_t ll_khz, l_khz, cci_khz, gpu_khz;
	uint16_t raw_vproc = 0U, raw_vsram = 0U, raw_vgpu = 0U;
	mtk_pro7_therm_sample_t ts;
	thread_t th = THREAD_NULL;

	bzero(&g_pro7, sizeof(g_pro7));

	/* Safety-first defaults: meizu_cpufreq=0 (read-only), meizu_thermal=0 */
	(void)PE_parse_boot_argn("meizu_cpufreq", &mode_arg, sizeof(mode_arg));
	(void)PE_parse_boot_argn("meizu_mali_mhz", &mali_arg, sizeof(mali_arg));
	(void)PE_parse_boot_argn("meizu_thermal", &therm_arg, sizeof(therm_arg));
	(void)PE_parse_boot_argn("meizu_cpufreq_turbo", &turbo_arg, sizeof(turbo_arg));
	(void)PE_parse_boot_argn("meizu_cpufreq_busy_floor", &busy_arg, sizeof(busy_arg));
	(void)PE_parse_boot_argn("meizu_cpufreq_gov_ms", &gov_ms, sizeof(gov_ms));

	if (mode_arg > (uint32_t)MTK_PRO7_MODE_FULL_DVFS) {
		mode_arg = (uint32_t)MTK_PRO7_MODE_READONLY;
	}
	if (gov_ms < 20U)   gov_ms = 20U;
	if (gov_ms > 1000U) gov_ms = 1000U;
	if (busy_arg < 20U) busy_arg = 20U;
	if (busy_arg > 95U) busy_arg = 95U;

	g_pro7.dvfs.mode = (mtk_pro7_cpufreq_mode_t)mode_arg;
	g_pro7.dvfs.allow_fy3_turbo = (turbo_arg != 0U);
	g_pro7.want_mali_mhz = mali_arg;
	g_pro7.thermal_active = (therm_arg != 0U) ? 1U : 0U;
	g_pro7.poll_ms = gov_ms;
	g_pro7.last_reported_c = -1000;
	g_pro7.last_reported_ios_level = -1;

	/* Map MT6757CD hardware MMIO windows */
	g_pro7.topckgen   = ml_io_map(MT6757_TOPCKGEN_PHYS, MT6757_MMIO_PAGE_SIZE);
	g_pro7.infracfg   = ml_io_map(MT6757_INFRACFG_AO_PHYS, MT6757_MMIO_PAGE_SIZE);
	g_pro7.apmixed    = ml_io_map(MT6757_APMIXED_PHYS, MT6757_MMIO_PAGE_SIZE);
	g_pro7.pwrap      = ml_io_map(MT6757_PWRAP_PHYS, MT6757_MMIO_PAGE_SIZE);
	g_pro7.efusec     = ml_io_map(MT6757_EFUSEC_PHYS, MT6757_MMIO_PAGE_SIZE);
	g_pro7.therm_ctrl = ml_io_map(MT6757_THERM_CTRL_PHYS, MT6757_MMIO_PAGE_SIZE);

	if (g_pro7.apmixed == 0 || g_pro7.infracfg == 0) {
		printf("meizu_cpufreq: failed to map APMIXEDSYS/INFRACFG_AO; staying disabled\n");
		g_pro7.dvfs.mode = MTK_PRO7_MODE_READONLY;
		return;
	}
	g_pro7.mapped = true;

	/* Read eFuse thermal calibration words (read-only) */
	if (g_pro7.efusec != 0) {
		efuse_w1 = mmio_rd32(g_pro7.efusec, MT6757_EFUSE_THERM_WORD1_OFF);
		efuse_w0 = mmio_rd32(g_pro7.efusec, MT6757_EFUSE_THERM_WORD0_OFF);
		efuse_w2 = mmio_rd32(g_pro7.efusec, MT6757_EFUSE_THERM_WORD2_OFF);
	}
	mtk_pro7_therm_cal_init(&g_pro7.tcal, efuse_w0, efuse_w1, efuse_w2);

	/* Default to MT6757CD FY2 (1638 / 2340 MHz stock DT nominal) */
	g_pro7.dvfs.segment = MTK_PRO7_SEG_FY2;

	/* Read current boot PLLs (strictly read-only) */
	ll_khz  = mtk_pro7_decode_cpu_khz(
	    mmio_rd32(g_pro7.apmixed, MT6757_ARMPLL_LL_CON1),
	    mmio_rd32(g_pro7.infracfg, MT6757_CKDIV1_SML));
	l_khz   = mtk_pro7_decode_cpu_khz(
	    mmio_rd32(g_pro7.apmixed, MT6757_ARMPLL_L_CON1),
	    mmio_rd32(g_pro7.infracfg, MT6757_CKDIV1_BIG));
	cci_khz = mtk_pro7_decode_cpu_khz(
	    mmio_rd32(g_pro7.apmixed, MT6757_CCIPLL_CON1),
	    mmio_rd32(g_pro7.infracfg, MT6757_CKDIV1_BUS));
	gpu_khz = mtk_pro7_decode_gpu_khz(
	    mmio_rd32(g_pro7.apmixed, MT6757_MMPLL_CON1));

	/* Read current MT6355 boot voltages via PWRAP WACS2 (read-only) */
	if (g_pro7.pwrap != 0 &&
	    pwrap_wacs2_read(g_pro7.pwrap, MT6355_REG_BUCK_VPROC11_CON1, &raw_vproc) == 0 &&
	    pwrap_wacs2_read(g_pro7.pwrap, MT6355_REG_LDO_VSRAM_PROC_CON1, &raw_vsram) == 0 &&
	    pwrap_wacs2_read(g_pro7.pwrap, MT6355_REG_BUCK_VGPU_CON1, &raw_vgpu) == 0) {
		g_pro7.pwrap_ready = true;
		g_pro7.dvfs.boot_vproc_10uv = mtk_pro7_pmic_val_to_vproc(raw_vproc);
		g_pro7.dvfs.boot_vsram_10uv = mtk_pro7_pmic_val_to_vsram(raw_vsram);
		g_pro7.dvfs.boot_vgpu_10uv  = mtk_pro7_pmic_val_to_vgpu(raw_vgpu);
	} else {
		/* Fail-safe: if PWRAP unreadable, downgrade any active mode to read-only! */
		if (g_pro7.dvfs.mode != MTK_PRO7_MODE_READONLY) {
			printf("meizu_cpufreq: PWRAP/MT6355 unavailable; forcing mode=0 (read-only)\n");
			g_pro7.dvfs.mode = MTK_PRO7_MODE_READONLY;
		}
		g_pro7.dvfs.boot_vproc_10uv = 0U;
		g_pro7.dvfs.boot_vsram_10uv = 0U;
		g_pro7.dvfs.boot_vgpu_10uv  = 0U;
	}
	g_pro7.dvfs.cur_vproc_10uv = g_pro7.dvfs.boot_vproc_10uv;
	g_pro7.dvfs.cur_vsram_10uv = g_pro7.dvfs.boot_vsram_10uv;
	g_pro7.dvfs.cur_vgpu_10uv  = g_pro7.dvfs.boot_vgpu_10uv;

	g_pro7.boot_cpu_idx[MTK_PRO7_DOM_LL]  = mtk_pro7_cpu_idx_for_target_khz(g_pro7.dvfs.segment, MTK_PRO7_DOM_LL, ll_khz);
	g_pro7.boot_cpu_idx[MTK_PRO7_DOM_L]   = mtk_pro7_cpu_idx_for_target_khz(g_pro7.dvfs.segment, MTK_PRO7_DOM_L, l_khz);
	g_pro7.boot_cpu_idx[MTK_PRO7_DOM_CCI] = mtk_pro7_cpu_idx_for_target_khz(g_pro7.dvfs.segment, MTK_PRO7_DOM_CCI, cci_khz);
	g_pro7.boot_gpu_idx = mtk_pro7_gpu_min_idx_for_khz(g_pro7.dvfs.segment, gpu_khz > 0U ? gpu_khz : 270000U);

	g_pro7.dvfs.cur_cpu_idx[MTK_PRO7_DOM_LL]  = g_pro7.boot_cpu_idx[MTK_PRO7_DOM_LL];
	g_pro7.dvfs.cur_cpu_idx[MTK_PRO7_DOM_L]   = g_pro7.boot_cpu_idx[MTK_PRO7_DOM_L];
	g_pro7.dvfs.cur_cpu_idx[MTK_PRO7_DOM_CCI] = g_pro7.boot_cpu_idx[MTK_PRO7_DOM_CCI];
	g_pro7.dvfs.cur_gpu_idx = g_pro7.boot_gpu_idx;
	g_pro7.dvfs.cur_gpu_posdiv = mtk_pro7_sel_to_posdiv(
	    (mmio_rd32(g_pro7.apmixed, MT6757_MMPLL_CON1) & MT6757_PLL_POSDIV_MASK) >> MT6757_PLL_POSDIV_SHIFT);

	mtk_pro7_gov_init(&g_pro7.gcfg, &g_pro7.gst,
	    g_pro7.boot_cpu_idx[MTK_PRO7_DOM_LL],
	    g_pro7.boot_cpu_idx[MTK_PRO7_DOM_L]);
	g_pro7.gcfg.busy_floor_pct = busy_arg;

	pro7_sample_thermal(&g_pro7, &ts);
	pro7_refresh_sysctls(&g_pro7, &ts);

	printf("meizu_cpufreq: mode=%u LL=%uMHz L=%uMHz CCI=%uMHz Mali=%uMHz "
	       "Vproc=%umV Vsram=%umV Vgpu=%umV temp=%d.%01dC (efuse=%s)\n",
	       (unsigned int)g_pro7.dvfs.mode,
	       ll_khz / 1000U, l_khz / 1000U, cci_khz / 1000U, gpu_khz / 1000U,
	       g_pro7.dvfs.boot_vproc_10uv / 100U,
	       g_pro7.dvfs.boot_vsram_10uv / 100U,
	       g_pro7.dvfs.boot_vgpu_10uv / 100U,
	       ts.hottest_mc / 1000, (ts.hottest_mc >= 0 ? ts.hottest_mc : -ts.hottest_mc) % 1000 / 100,
	       g_pro7.tcal.efuse_valid ? "cal" : "default");

	/* Spawn worker thread only when scaling or active thermal polling is requested */
	if (g_pro7.dvfs.mode != MTK_PRO7_MODE_READONLY || g_pro7.thermal_active != 0U) {
		if (kernel_thread_start(pro7_worker_thread, &g_pro7, &th) == KERN_SUCCESS &&
		    th != THREAD_NULL) {
			thread_deallocate(th);
		}
	}
}

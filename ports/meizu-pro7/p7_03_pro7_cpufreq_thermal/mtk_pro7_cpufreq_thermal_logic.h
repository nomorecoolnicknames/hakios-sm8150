/*
 * mtk_pro7_cpufreq_thermal_logic.h
 *
 * Pure freestanding C11 logic for Meizu PRO 7 (MT6757CD / Helio P25):
 *   - APMIXEDSYS (0x1000C000) PLL encoder/decoder for ARMPLL_LL, ARMPLL_L,
 *     CCIPLL, and Mali-T880 MP2 GPU PLL (MMPLL_CON1 @ +0x244)
 *   - INFRACFG_AO (0x10001000) CKDIV1 dividers (SML, BIG, BUS)
 *   - Verified MT6757 / MT6757CD OPP tables (FY / FY2 / FY3) and Mali OPP tables
 *   - MT6355 PMIC via PWRAP (0x1000D000) VPROC11 / VSRAM_PROC / VGPU encoding,
 *     slew settle times, and safe VSRAM-VPROC tracking
 *   - Strict mode-gated DVFS safety state machine:
 *       mode 0: strictly READ-ONLY (ZERO PLL / PMIC writes)
 *       mode 1: SAFE voltage-unchanged PLL scaling <= boot Vproc/Vgpu ceiling
 *               (ZERO PMIC writes)
 *       mode 2: Full OPP DVFS with mandatory VSRAM->VPROC->freq-up and
 *               freq-down->VPROC->VSRAM ordering + 4-stage thermal throttle
 *   - MT6757 THERM_CTRL (0x1100B000) + eFuse (0x10206180..0x10206188)
 *     calibration polynomial (4 banks: CPU-LL, CPU-L, CCI, GPU) + 4-stage
 *     thermal throttle policy with 5 C hysteresis
 *   - Cortex-A53 busy_floor + proportional + touch/app-launch boost governor
 *
 * Hardware facts verified directly against Meizu PRO 7 stock DTB
 * (pro7s-stock-boot-dtb.dts) and MediaTek pro7s-kernel-lts44 drivers.
 */

#ifndef MTK_PRO7_CPUFREQ_THERMAL_LOGIC_H
#define MTK_PRO7_CPUFREQ_THERMAL_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Verified MT6757CD MMIO Physical Bases & Register Offsets
 * ========================================================================= */

#define MT6757_TOPCKGEN_PHYS        0x10000000ULL
#define MT6757_INFRACFG_AO_PHYS     0x10001000ULL
#define MT6757_APMIXED_PHYS         0x1000C000ULL
#define MT6757_PWRAP_PHYS           0x1000D000ULL
#define MT6757_EFUSEC_PHYS          0x10206000ULL
#define MT6757_AUXADC_PHYS          0x11001000ULL
#define MT6757_THERM_CTRL_PHYS      0x1100B000ULL

#define MT6757_MMIO_PAGE_SIZE       0x1000U

/* APMIXEDSYS (0x1000C000) PLL registers (mtk_clkmgr.h:56-85, mtk_cpufreq.c:71-73) */
#define MT6757_ARMPLL_LL_CON0       0x200U
#define MT6757_ARMPLL_LL_CON1       0x204U
#define MT6757_ARMPLL_L_CON0        0x210U
#define MT6757_ARMPLL_L_CON1        0x214U
/* On MT6757, Mali GPU PLL is driven by MMPLL_CON1 (+0x244) (mtk_gpufreq.c:1496-1565) */
#define MT6757_MMPLL_CON0           0x240U
#define MT6757_MMPLL_CON1           0x244U
#define MT6757_MFGPLL_CON1          MT6757_MMPLL_CON1
#define MT6757_CCIPLL_CON0          0x290U
#define MT6757_CCIPLL_CON1          0x294U
#define MT6757_TS_CON0              0x600U
#define MT6757_TS_CON1              0x604U

/* PLL CON1 bitfields */
#define MT6757_PLL_PCW_MASK         0x003FFFFFU /* bits [21:0], Q8.14 fractional */
#define MT6757_PLL_POSDIV_SHIFT     24U
#define MT6757_PLL_POSDIV_MASK      0x07000000U /* bits [26:24]: 0=/1,1=/2,2=/4,3=/8,4=/16 */
#define MT6757_PLL_CHG_BIT          0x80000000U /* bit 31: SDM_PCW_CHG */

#define MT6757_XTAL_KHZ             26000U
#define MT6757_VCO_MIN_KHZ          1500000U
#define MT6757_VCO_MAX_KHZ          3800000U
#define MT6757_PLL_SETTLE_US        20U
#define MT6757_POS_SETTLE_US        2U

/* INFRACFG_AO (0x10001000) CPU clock mux and dividers (mtk_cpufreq.c:75-78) */
#define MT6757_TOP_CKMUXSEL         0x000U
#define MT6757_CKDIV1_BIG           0x024U /* Cluster L (cores 4..7) bits [4:0] */
#define MT6757_CKDIV1_SML           0x028U /* Cluster LL (cores 0..3) bits [4:0] */
#define MT6757_CKDIV1_BUS           0x02CU /* CCI bits [4:0] */
#define MT6757_CKDIV1_MASK          0x1FU

#define MT6757_CKDIV1_DIV1          8U
#define MT6757_CKDIV1_DIV2          10U
#define MT6757_CKDIV1_DIV4          11U

/* TOPCKGEN (0x10000000) GPU mux for transient POSDIV switches (mtk_gpufreq.c:1463-1475) */
#define MT6757_CLK_CFG_UPDATE       0x004U
#define MT6757_CLK_CFG_1            0x050U
#define MT6757_CLK_MISC_CFG_0       0x104U
#define MT6757_MFG_MUX_SHIFT        24U
#define MT6757_MFG_MUX_MASK         (0x3U << 24)
#define MT6757_MFG_MUX_MMPLL        (0x1U << 24)
#define MT6757_MFG_MUX_UNIVPLL_D3   (0x3U << 24)
#define MT6757_MFG_CK_UPDATE_BIT    (1U << 7)
#define MT6757_GPU_UNIVPLL_KHZ      416000U

/* PWRAP (0x1000D000) WACS2 registers (pwrap_hal.h:233-237, pwrap_hal_v1.h:357-360) */
#define MT6757_PWRAP_WACS2_EN       0x098U
#define MT6757_PWRAP_INIT_DONE2     0x09CU
#define MT6757_PWRAP_WACS2_CMD      0x0A0U
#define MT6757_PWRAP_WACS2_RDATA    0x0A4U
#define MT6757_PWRAP_WACS2_VLDCLR   0x0A8U
#define MT6757_PWRAP_FSM_SHIFT      16U
#define MT6757_PWRAP_FSM_MASK       0x7U
#define MT6757_PWRAP_FSM_IDLE       0x0U
#define MT6757_PWRAP_FSM_WFVLDCLR   0x6U

/* MT6355 PMIC registers (mt6355_hw.h:19-20,324,376,947; pro7s_defconfig:183) */
#define MT6355_REG_HWCID            0x0000U
#define MT6355_REG_SWCID            0x0002U
#define MT6355_REG_BUCK_VPROC11_CON1    0x101CU /* bits [6:0], 406.25 mV + 6.25 mV * val */
#define MT6355_REG_BUCK_VGPU_CON1       0x1084U /* bits [6:0], 406.25 mV + 6.25 mV * val */
#define MT6355_REG_LDO_VSRAM_PROC_CON1  0x18AAU /* bits [6:0], 518.75 mV + 6.25 mV * val */
#define MT6355_VOSEL_MASK           0x7FU

/* MT6355 voltage step & tracking constants (in 10 uV units = mV * 100, mtk_cpufreq.c:121-136,536-546) */
#define MT6355_VPROC_MIN_10UV       40625U
#define MT6355_VGPU_MIN_10UV        40625U
#define MT6355_VSRAM_MIN_10UV       51875U
#define MT6355_VOLT_STEP_10UV       625U
#define MT6355_VPROC_MAX_10UV       120000U
#define MT6355_VGPU_MAX_10UV        120000U

#define MT6757_NORMAL_DIFF_VSRAM_VPROC  10000U /* 100 mV */
#define MT6757_MAX_DIFF_VSRAM_VPROC     30000U /* 300 mV */
#define MT6757_STEP_GUARD_10UV          2500U  /* 25 mV safety margin */
#define MT6757_MIN_VSRAM_10UV           85000U /* 850 mV */
#define MT6757_MAX_VSRAM_FY_10UV        105000U /* 1050 mV */
#define MT6757_MAX_VSRAM_FY2_10UV       111875U /* 1118.75 mV */
#define MT6757_MAX_VSRAM_FY3_10UV       111875U /* 1118.75 mV */
#define MT6757_PMIC_CMD_DELAY_US        5U
#define MT6757_MIN_PMIC_SETTLE_US       25U

/* EFUSEC (0x10206000) thermal calibration offsets (tscpu_settings.h:131-133, mtk_tc.c:418-454) */
#define MT6757_EFUSE_THERM_WORD1_OFF    0x180U /* ADDRESS_INDEX_1 = 45 */
#define MT6757_EFUSE_THERM_WORD0_OFF    0x184U /* ADDRESS_INDEX_0 = 46 */
#define MT6757_EFUSE_THERM_WORD2_OFF    0x188U /* ADDRESS_INDEX_2 = 47 */

/* THERM_CTRL (0x1100B000) registers (tscpu_settings.h:510-575) */
#define MT6757_THERM_MONCTL0        0x000U
#define MT6757_THERM_MONCTL1        0x004U
#define MT6757_THERM_MONCTL2        0x008U
#define MT6757_THERM_MONINT         0x00CU
#define MT6757_THERM_MONINTSTS      0x010U
#define MT6757_THERM_MSRCTL0        0x038U
#define MT6757_THERM_MSR0           0x090U
#define MT6757_THERM_MSR1           0x094U
#define MT6757_THERM_MSR2           0x098U
#define MT6757_THERM_MSR3           0x0B8U
#define MT6757_THERM_PTPCORESEL     0x400U
#define MT6757_THERM_RAW_MASK       0x0FFFU

/* =========================================================================
 * 2. Operating Mode, Domain, Segment & OPP Definitions
 * ========================================================================= */

typedef enum {
	MTK_PRO7_MODE_READONLY = 0,       /* DEFAULT: strictly read-only probe, 0 PLL/PMIC writes */
	MTK_PRO7_MODE_SAFE_NO_PMIC = 1,   /* PLL scaling capped to boot Vproc/Vgpu, 0 PMIC writes */
	MTK_PRO7_MODE_FULL_DVFS = 2       /* Full OPP + VSRAM/VPROC ordering + thermal throttle */
} mtk_pro7_cpufreq_mode_t;

typedef enum {
	MTK_PRO7_DOM_LL = 0,  /* Cluster 0: 4x Cortex-A53 up to 1.638 (1.690) GHz */
	MTK_PRO7_DOM_L  = 1,  /* Cluster 1: 4x Cortex-A53 up to 2.340 (2.392) GHz */
	MTK_PRO7_DOM_CCI = 2, /* Coherent interconnect up to 0.988-1.040 GHz */
	MTK_PRO7_DOM_CPU_COUNT = 3
} mtk_pro7_cpu_domain_t;

typedef enum {
	MTK_PRO7_SEG_FY  = 0, /* MT6757  (Olympus / P20): 1638 / 2340 / 988 MHz @ 1025 mV */
	MTK_PRO7_SEG_FY2 = 1, /* MT6757T (Kibo / P25):    1638 / 2340 / 1014 MHz @ 1075 mV */
	MTK_PRO7_SEG_FY3 = 2  /* MT6757CD (Kibo+ / P25):  1690 / 2392 / 1040 MHz @ 1118.75 mV */
} mtk_pro7_segment_t;

#define MT6757_CPU_OPP_COUNT    16U
#define MT6757_GPU_OPP_COUNT    8U

typedef struct {
	uint32_t khz;       /* Target frequency in kHz */
	uint32_t volt_10uv; /* Required Vproc11 in 10 uV (mV * 100) */
	uint8_t  pos_div;   /* PLL post-divider: 1, 2, or 4 */
	uint8_t  clk_div;   /* INFRACFG CKDIV1:  1, 2, or 4 */
} mtk_pro7_cpu_opp_t;

typedef struct {
	uint32_t khz;       /* Target Mali frequency in kHz */
	uint32_t volt_10uv; /* Required Vgpu in 10 uV (mV * 100) */
} mtk_pro7_gpu_opp_t;

/*
 * Exact MT6757 / MT6757CD OPP tables from pro7s-kernel-lts44
 * drivers/misc/mediatek/base/power/mt6757/mtk_cpufreq.c:142-355,898-1156
 */
static const mtk_pro7_cpu_opp_t mt6757_opp_ll_fy[MT6757_CPU_OPP_COUNT] = {
	{ 1638000U, 102500U, 1U, 1U }, { 1560000U,  99375U, 1U, 1U },
	{ 1508000U,  96875U, 1U, 1U }, { 1443000U,  94375U, 2U, 1U },
	{ 1378000U,  91875U, 2U, 1U }, { 1300000U,  88750U, 2U, 1U },
	{ 1235000U,  86875U, 2U, 1U }, { 1183000U,  85000U, 2U, 1U },
	{ 1066000U,  81250U, 2U, 1U }, {  949000U,  77500U, 2U, 1U },
	{  806000U,  73750U, 2U, 1U }, {  676000U,  70000U, 2U, 2U },
	{  559000U,  67500U, 2U, 2U }, {  442000U,  65000U, 2U, 2U },
	{  377000U,  62500U, 2U, 2U }, {  221000U,  60000U, 2U, 4U }
};

static const mtk_pro7_cpu_opp_t mt6757_opp_l_fy[MT6757_CPU_OPP_COUNT] = {
	{ 2340000U, 102500U, 1U, 1U }, { 2262000U,  99375U, 1U, 1U },
	{ 2197000U,  96875U, 1U, 1U }, { 2132000U,  94375U, 1U, 1U },
	{ 2067000U,  91875U, 1U, 1U }, { 1963000U,  88750U, 1U, 1U },
	{ 1872000U,  86875U, 1U, 1U }, { 1794000U,  85000U, 1U, 1U },
	{ 1638000U,  81250U, 1U, 1U }, { 1456000U,  77500U, 2U, 1U },
	{ 1248000U,  73750U, 2U, 1U }, { 1040000U,  70000U, 2U, 1U },
	{  897000U,  67500U, 2U, 1U }, {  754000U,  65000U, 2U, 1U },
	{  533000U,  62500U, 2U, 2U }, {  442000U,  60000U, 2U, 2U }
};

static const mtk_pro7_cpu_opp_t mt6757_opp_cci_fy[MT6757_CPU_OPP_COUNT] = {
	{  988000U, 102500U, 2U, 1U }, {  949000U,  99375U, 2U, 1U },
	{  910000U,  96875U, 2U, 1U }, {  858000U,  94375U, 2U, 1U },
	{  819000U,  91875U, 2U, 1U }, {  767000U,  88750U, 2U, 1U },
	{  741000U,  86875U, 2U, 2U }, {  702000U,  85000U, 2U, 2U },
	{  650000U,  81250U, 2U, 2U }, {  572000U,  77500U, 2U, 2U },
	{  494000U,  73750U, 2U, 2U }, {  416000U,  70000U, 2U, 2U },
	{  351000U,  67500U, 2U, 4U }, {  286000U,  65000U, 2U, 4U },
	{  234000U,  62500U, 2U, 4U }, {  195000U,  60000U, 2U, 4U }
};

/* FY2 (CPU_LEVEL_1): note opp_tbl_LL_e1_1 uses VOLT1=1025mV for OPP0 (line 920) */
static const mtk_pro7_cpu_opp_t mt6757_opp_ll_fy2[MT6757_CPU_OPP_COUNT] = {
	{ 1638000U, 102500U, 1U, 1U }, { 1638000U, 102500U, 1U, 1U },
	{ 1560000U,  99375U, 1U, 1U }, { 1508000U,  96875U, 1U, 1U },
	{ 1443000U,  94375U, 2U, 1U }, { 1378000U,  91875U, 2U, 1U },
	{ 1300000U,  88750U, 2U, 1U }, { 1183000U,  85000U, 2U, 1U },
	{ 1066000U,  81250U, 2U, 1U }, {  936000U,  77500U, 2U, 1U },
	{  806000U,  73750U, 2U, 1U }, {  663000U,  70000U, 2U, 2U },
	{  559000U,  67500U, 2U, 2U }, {  455000U,  65000U, 2U, 2U },
	{  390000U,  62500U, 2U, 2U }, {  247000U,  60000U, 2U, 4U }
};

static const mtk_pro7_cpu_opp_t mt6757_opp_l_fy2[MT6757_CPU_OPP_COUNT] = {
	{ 2340000U, 107500U, 1U, 1U }, { 2288000U, 102500U, 1U, 1U },
	{ 2236000U,  99375U, 1U, 1U }, { 2184000U,  96875U, 1U, 1U },
	{ 2132000U,  94375U, 1U, 1U }, { 2080000U,  91875U, 1U, 1U },
	{ 1976000U,  88750U, 1U, 1U }, { 1820000U,  85000U, 1U, 1U },
	{ 1664000U,  81250U, 1U, 1U }, { 1469000U,  77500U, 2U, 1U },
	{ 1261000U,  73750U, 2U, 1U }, { 1040000U,  70000U, 2U, 1U },
	{  910000U,  67500U, 2U, 1U }, {  767000U,  65000U, 2U, 1U },
	{  572000U,  62500U, 2U, 2U }, {  494000U,  60000U, 2U, 2U }
};

static const mtk_pro7_cpu_opp_t mt6757_opp_cci_fy2[MT6757_CPU_OPP_COUNT] = {
	{ 1014000U, 107500U, 2U, 1U }, {  988000U, 102500U, 2U, 1U },
	{  949000U,  99375U, 2U, 1U }, {  910000U,  96875U, 2U, 1U },
	{  858000U,  94375U, 2U, 1U }, {  819000U,  91875U, 2U, 1U },
	{  767000U,  88750U, 2U, 1U }, {  702000U,  85000U, 2U, 2U },
	{  650000U,  81250U, 2U, 2U }, {  572000U,  77500U, 2U, 2U },
	{  494000U,  73750U, 2U, 2U }, {  416000U,  70000U, 2U, 2U },
	{  351000U,  67500U, 2U, 4U }, {  286000U,  65000U, 2U, 4U },
	{  234000U,  62500U, 2U, 4U }, {  195000U,  60000U, 2U, 4U }
};

/* FY3 (CPU_LEVEL_2, MT6757CD Kibo+ + MT6355) */
static const mtk_pro7_cpu_opp_t mt6757_opp_ll_fy3[MT6757_CPU_OPP_COUNT] = {
	{ 1690000U, 111875U, 1U, 1U }, { 1664000U, 107500U, 1U, 1U },
	{ 1638000U, 102500U, 1U, 1U }, { 1560000U,  99375U, 1U, 1U },
	{ 1508000U,  96875U, 1U, 1U }, { 1378000U,  91875U, 2U, 1U },
	{ 1300000U,  88750U, 2U, 1U }, { 1183000U,  85000U, 2U, 1U },
	{ 1066000U,  81250U, 2U, 1U }, {  936000U,  77500U, 2U, 1U },
	{  806000U,  73750U, 2U, 1U }, {  663000U,  70000U, 2U, 2U },
	{  559000U,  67500U, 2U, 2U }, {  455000U,  65000U, 2U, 2U },
	{  390000U,  62500U, 2U, 2U }, {  247000U,  60000U, 2U, 4U }
};

static const mtk_pro7_cpu_opp_t mt6757_opp_l_fy3[MT6757_CPU_OPP_COUNT] = {
	{ 2392000U, 111875U, 1U, 1U }, { 2340000U, 107500U, 1U, 1U },
	{ 2288000U, 102500U, 1U, 1U }, { 2236000U,  99375U, 1U, 1U },
	{ 2184000U,  96875U, 1U, 1U }, { 2080000U,  91875U, 1U, 1U },
	{ 1976000U,  88750U, 1U, 1U }, { 1820000U,  85000U, 1U, 1U },
	{ 1664000U,  81250U, 1U, 1U }, { 1469000U,  77500U, 2U, 1U },
	{ 1261000U,  73750U, 2U, 1U }, { 1040000U,  70000U, 2U, 1U },
	{  910000U,  67500U, 2U, 1U }, {  767000U,  65000U, 2U, 1U },
	{  572000U,  62500U, 2U, 2U }, {  494000U,  60000U, 2U, 2U }
};

static const mtk_pro7_cpu_opp_t mt6757_opp_cci_fy3[MT6757_CPU_OPP_COUNT] = {
	{ 1040000U, 111875U, 2U, 1U }, { 1014000U, 107500U, 2U, 1U },
	{  988000U, 102500U, 2U, 1U }, {  949000U,  99375U, 2U, 1U },
	{  910000U,  96875U, 2U, 1U }, {  819000U,  91875U, 2U, 1U },
	{  767000U,  88750U, 2U, 1U }, {  702000U,  85000U, 2U, 2U },
	{  650000U,  81250U, 2U, 2U }, {  572000U,  77500U, 2U, 2U },
	{  494000U,  73750U, 2U, 2U }, {  416000U,  70000U, 2U, 2U },
	{  351000U,  67500U, 2U, 4U }, {  286000U,  65000U, 2U, 4U },
	{  234000U,  62500U, 2U, 4U }, {  195000U,  60000U, 2U, 4U }
};

/* Mali-T880 MP2 OPP tables (mtk_gpufreq.c:149-176,292-311) */
static const mtk_pro7_gpu_opp_t mt6757_opp_gpu_std[MT6757_GPU_OPP_COUNT] = {
	{  900000U, 90000U }, { 785000U, 85000U },
	{  720000U, 80000U }, { 600000U, 75000U },
	{  485000U, 70000U }, { 390000U, 65000U },
	{  310000U, 62500U }, { 270000U, 61250U }
};

static const mtk_pro7_gpu_opp_t mt6757_opp_gpu_kibo[MT6757_GPU_OPP_COUNT] = {
	{ 1000000U, 90000U }, { 915000U, 85000U },
	{  830000U, 80000U }, { 650000U, 75000U },
	{  485000U, 70000U }, { 390000U, 65000U },
	{  310000U, 62500U }, { 270000U, 61250U }
};

static inline mtk_pro7_segment_t
mtk_pro7_decode_segment(uint32_t devinfo30, bool has_mt6355)
{
	uint32_t code = (devinfo30 >> 5) & 0x7U;

	switch (code) {
	case 0U:
		return MTK_PRO7_SEG_FY;
	case 1U:
		return MTK_PRO7_SEG_FY2;
	case 3U:
	case 7U:
		return has_mt6355 ? MTK_PRO7_SEG_FY3 : MTK_PRO7_SEG_FY2;
	default:
		return MTK_PRO7_SEG_FY;
	}
}

static inline const mtk_pro7_cpu_opp_t *
mtk_pro7_cpu_opp_table(mtk_pro7_segment_t seg, mtk_pro7_cpu_domain_t dom)
{
	switch (seg) {
	case MTK_PRO7_SEG_FY2:
		if (dom == MTK_PRO7_DOM_LL)  return mt6757_opp_ll_fy2;
		if (dom == MTK_PRO7_DOM_L)   return mt6757_opp_l_fy2;
		return mt6757_opp_cci_fy2;
	case MTK_PRO7_SEG_FY3:
		if (dom == MTK_PRO7_DOM_LL)  return mt6757_opp_ll_fy3;
		if (dom == MTK_PRO7_DOM_L)   return mt6757_opp_l_fy3;
		return mt6757_opp_cci_fy3;
	case MTK_PRO7_SEG_FY:
	default:
		if (dom == MTK_PRO7_DOM_LL)  return mt6757_opp_ll_fy;
		if (dom == MTK_PRO7_DOM_L)   return mt6757_opp_l_fy;
		return mt6757_opp_cci_fy;
	}
}

static inline const mtk_pro7_gpu_opp_t *
mtk_pro7_gpu_opp_table(mtk_pro7_segment_t seg)
{
	return (seg == MTK_PRO7_SEG_FY) ? mt6757_opp_gpu_std : mt6757_opp_gpu_kibo;
}

static inline uint32_t
mtk_pro7_max_vsram_10uv(mtk_pro7_segment_t seg)
{
	return (seg == MTK_PRO7_SEG_FY) ? MT6757_MAX_VSRAM_FY_10UV : MT6757_MAX_VSRAM_FY2_10UV;
}

/* =========================================================================
 * 3. APMIXEDSYS PLL & CKDIV1 Encoder / Decoder (26 MHz XTAL, 22-bit Q8.14)
 * ========================================================================= */

static inline uint32_t
mtk_pro7_posdiv_to_sel(uint8_t pos_div)
{
	switch (pos_div) {
	case 1U:  return 0U;
	case 2U:  return 1U;
	case 4U:  return 2U;
	case 8U:  return 3U;
	case 16U: return 4U;
	default:  return 0U;
	}
}

static inline uint8_t
mtk_pro7_sel_to_posdiv(uint32_t sel)
{
	switch (sel & 0x7U) {
	case 0U: return 1U;
	case 1U: return 2U;
	case 2U: return 4U;
	case 3U: return 8U;
	default: return 16U;
	}
}

static inline uint32_t
mtk_pro7_clkdiv_to_ckdiv1(uint8_t clk_div)
{
	switch (clk_div) {
	case 1U: return MT6757_CKDIV1_DIV1;
	case 2U: return MT6757_CKDIV1_DIV2;
	case 4U: return MT6757_CKDIV1_DIV4;
	default: return MT6757_CKDIV1_DIV1;
	}
}

static inline uint8_t
mtk_pro7_ckdiv1_to_clkdiv(uint32_t ckdiv1)
{
	switch (ckdiv1 & MT6757_CKDIV1_MASK) {
	case MT6757_CKDIV1_DIV1: return 1U;
	case MT6757_CKDIV1_DIV2: return 2U;
	case MT6757_CKDIV1_DIV4: return 4U;
	default: return 1U;
	}
}

/* Compute 22-bit fractional PCW (Q8.14) for a VCO frequency in kHz. */
static inline uint32_t
mtk_pro7_vco_khz_to_pcw(uint32_t vco_khz)
{
	uint64_t num = (uint64_t)vco_khz * 16384ULL + (MT6757_XTAL_KHZ / 2U);
	uint32_t pcw = (uint32_t)(num / MT6757_XTAL_KHZ);
	return pcw & MT6757_PLL_PCW_MASK;
}

/* Encode ARMPLL_{LL,L}_CON1 or CCIPLL_CON1 register word (with CHG bit). */
static inline uint32_t
mtk_pro7_encode_cpu_con1(uint32_t target_khz, uint8_t pos_div, uint8_t clk_div, bool set_chg)
{
	uint32_t vco_khz = target_khz * (uint32_t)pos_div * (uint32_t)clk_div;
	uint32_t pcw = mtk_pro7_vco_khz_to_pcw(vco_khz);
	uint32_t pos_sel = mtk_pro7_posdiv_to_sel(pos_div);

	return (set_chg ? MT6757_PLL_CHG_BIT : 0U) |
	       (pos_sel << MT6757_PLL_POSDIV_SHIFT) |
	       pcw;
}

/* Decode CPU frequency (kHz) from CON1 and INFRACFG_AO CKDIV1[4:0] (mtk_cpufreq.c:1403-1478). */
static inline uint32_t
mtk_pro7_decode_cpu_khz(uint32_t con1, uint32_t ckdiv1)
{
	uint32_t pcw = con1 & MT6757_PLL_PCW_MASK;
	uint32_t pos_sel = (con1 & MT6757_PLL_POSDIV_MASK) >> MT6757_PLL_POSDIV_SHIFT;
	uint32_t pos_div = (uint32_t)mtk_pro7_sel_to_posdiv(pos_sel);
	uint64_t vco_khz = ((uint64_t)pcw * MT6757_XTAL_KHZ + 8192ULL) >> 14;
	uint64_t freq = vco_khz / pos_div;

	switch (ckdiv1 & MT6757_CKDIV1_MASK) {
	case 8U:  break;
	case 9U:  freq = (freq * 3U) / 4U; break;
	case 10U: freq = (freq * 2U) / 4U; break;
	case 11U: freq = (freq * 1U) / 4U; break;
	case 16U: break;
	case 17U: freq = (freq * 4U) / 5U; break;
	case 18U: freq = (freq * 3U) / 5U; break;
	case 19U: freq = (freq * 2U) / 5U; break;
	case 20U: freq = (freq * 1U) / 5U; break;
	case 24U: break;
	case 25U: freq = (freq * 5U) / 6U; break;
	case 26U: freq = (freq * 4U) / 6U; break;
	case 27U: freq = (freq * 3U) / 6U; break;
	case 28U: freq = (freq * 2U) / 6U; break;
	case 29U: freq = (freq * 1U) / 6U; break;
	default:  break;
	}
	return (uint32_t)freq;
}

/* Select Mali MMPLL_CON1 POSTDIV keeping VCO inside [1500, 3800] MHz (mtk_gpufreq.h:20-29). */
static inline uint8_t
mtk_pro7_gpu_posdiv_for_khz(uint32_t khz)
{
	if (khz < 375000U) {
		return 8U; /* pos_sel=3 (/8): 270..310 MHz -> VCO 2160..2480 MHz */
	}
	if (khz <= 950000U) {
		return 4U; /* pos_sel=2 (/4): 390..915 MHz -> VCO 1560..3660 MHz */
	}
	return 2U;     /* pos_sel=1 (/2): 1000 MHz     -> VCO 2000 MHz */
}

/* Encode Mali GPU MMPLL_CON1 (+0x244) register word. */
static inline uint32_t
mtk_pro7_encode_gpu_con1(uint32_t target_khz, bool set_chg)
{
	uint8_t pos_div = mtk_pro7_gpu_posdiv_for_khz(target_khz);
	uint32_t vco_khz = target_khz * (uint32_t)pos_div;
	uint32_t pcw = mtk_pro7_vco_khz_to_pcw(vco_khz);
	uint32_t pos_sel = mtk_pro7_posdiv_to_sel(pos_div);

	return (set_chg ? MT6757_PLL_CHG_BIT : 0U) |
	       (pos_sel << MT6757_PLL_POSDIV_SHIFT) |
	       pcw;
}

/* Decode Mali GPU frequency (kHz) from MMPLL_CON1 (mtk_gpufreq.c:1702-1722). */
static inline uint32_t
mtk_pro7_decode_gpu_khz(uint32_t con1)
{
	uint32_t pcw = con1 & MT6757_PLL_PCW_MASK;
	uint32_t pos_sel = (con1 & MT6757_PLL_POSDIV_MASK) >> MT6757_PLL_POSDIV_SHIFT;
	uint32_t pos_div = (uint32_t)mtk_pro7_sel_to_posdiv(pos_sel);
	uint64_t vco_khz;

	if (pcw < 0x10000U || pcw > MT6757_PLL_PCW_MASK) {
		return 0U;
	}
	vco_khz = ((uint64_t)pcw * MT6757_XTAL_KHZ + 8192ULL) >> 14;
	return (uint32_t)(vco_khz / pos_div);
}

/* =========================================================================
 * 4. MT6355 PMIC Voltage Conversion & Settle Time (mtk_cpufreq.c:131-136,536-546)
 * ========================================================================= */

static inline uint32_t
mtk_pro7_vproc_to_pmic_val(uint32_t volt_10uv)
{
	if (volt_10uv <= MT6355_VPROC_MIN_10UV) {
		return 0U;
	}
	if (volt_10uv > MT6355_VPROC_MAX_10UV) {
		volt_10uv = MT6355_VPROC_MAX_10UV;
	}
	return ((volt_10uv - MT6355_VPROC_MIN_10UV + MT6355_VOLT_STEP_10UV - 1U) /
	        MT6355_VOLT_STEP_10UV) & MT6355_VOSEL_MASK;
}

static inline uint32_t
mtk_pro7_pmic_val_to_vproc(uint32_t val)
{
	return (val & MT6355_VOSEL_MASK) * MT6355_VOLT_STEP_10UV + MT6355_VPROC_MIN_10UV;
}

static inline uint32_t
mtk_pro7_vsram_to_pmic_val(uint32_t volt_10uv)
{
	if (volt_10uv <= MT6355_VSRAM_MIN_10UV) {
		return 0U;
	}
	return ((volt_10uv - MT6355_VSRAM_MIN_10UV + MT6355_VOLT_STEP_10UV - 1U) /
	        MT6355_VOLT_STEP_10UV) & MT6355_VOSEL_MASK;
}

static inline uint32_t
mtk_pro7_pmic_val_to_vsram(uint32_t val)
{
	return (val & MT6355_VOSEL_MASK) * MT6355_VOLT_STEP_10UV + MT6355_VSRAM_MIN_10UV;
}

static inline uint32_t
mtk_pro7_vgpu_to_pmic_val(uint32_t volt_10uv)
{
	return mtk_pro7_vproc_to_pmic_val(volt_10uv); /* Identical 406.25mV + 6.25mV*val */
}

static inline uint32_t
mtk_pro7_pmic_val_to_vgpu(uint32_t val)
{
	return mtk_pro7_pmic_val_to_vproc(val);
}

static inline uint32_t
mtk_pro7_volt_settle_us(uint32_t old_10uv, uint32_t new_10uv)
{
	uint32_t us;

	if (new_10uv == old_10uv) {
		return 0U;
	}
	if (new_10uv > old_10uv) {
		us = ((new_10uv - old_10uv) + 1249U) / 1250U + MT6757_PMIC_CMD_DELAY_US;
	} else {
		us = ((old_10uv - new_10uv) * 2U) / 625U + MT6757_PMIC_CMD_DELAY_US;
	}
	return (us < MT6757_MIN_PMIC_SETTLE_US) ? MT6757_MIN_PMIC_SETTLE_US : us;
}

static inline uint32_t
mtk_pro7_pwrap_encode_cmd(bool is_write, uint16_t pmic_adr, uint16_t wdata)
{
	return ((is_write ? 1U : 0U) << 31) |
	       (((uint32_t)(pmic_adr >> 1) & 0x7FFFU) << 16) |
	       (is_write ? (uint32_t)wdata : 0U);
}

/* =========================================================================
 * 5. Safe-at-Boot-Vproc Ceiling & OPP Lookup Helpers
 * ========================================================================= */

/*
 * Return the fastest (lowest index) CPU OPP guaranteed safe at `max_volt_10uv`
 * (i.e. opp.volt_10uv <= max_volt_10uv). If even the slowest OPP exceeds
 * `max_volt_10uv`, return MT6757_CPU_OPP_COUNT - 1 (slowest floor).
 */
static inline uint32_t
mtk_pro7_safe_cpu_min_idx_for_volt(mtk_pro7_segment_t seg,
                                   mtk_pro7_cpu_domain_t dom,
                                   uint32_t max_volt_10uv)
{
	const mtk_pro7_cpu_opp_t *tbl = mtk_pro7_cpu_opp_table(seg, dom);
	uint32_t i;

	for (i = 0U; i < MT6757_CPU_OPP_COUNT; i++) {
		if (tbl[i].volt_10uv <= max_volt_10uv) {
			return i;
		}
	}
	return MT6757_CPU_OPP_COUNT - 1U;
}

/* Return fastest (lowest index) CPU OPP whose frequency <= max_khz. */
static inline uint32_t
mtk_pro7_cpu_min_idx_for_khz(mtk_pro7_segment_t seg,
                             mtk_pro7_cpu_domain_t dom,
                             uint32_t max_khz)
{
	const mtk_pro7_cpu_opp_t *tbl = mtk_pro7_cpu_opp_table(seg, dom);
	uint32_t i;

	for (i = 0U; i < MT6757_CPU_OPP_COUNT; i++) {
		if (tbl[i].khz <= max_khz) {
			return i;
		}
	}
	return MT6757_CPU_OPP_COUNT - 1U;
}

/* Return slowest (highest index) CPU OPP whose frequency >= target_khz. */
static inline uint32_t
mtk_pro7_cpu_idx_for_target_khz(mtk_pro7_segment_t seg,
                                mtk_pro7_cpu_domain_t dom,
                                uint32_t target_khz)
{
	const mtk_pro7_cpu_opp_t *tbl = mtk_pro7_cpu_opp_table(seg, dom);
	uint32_t best = 0U;
	uint32_t i;

	for (i = 1U; i < MT6757_CPU_OPP_COUNT; i++) {
		if (tbl[i].khz >= target_khz) {
			best = i;
		} else {
			break;
		}
	}
	return best;
}

static inline uint32_t
mtk_pro7_safe_gpu_min_idx_for_volt(mtk_pro7_segment_t seg, uint32_t max_volt_10uv)
{
	const mtk_pro7_gpu_opp_t *tbl = mtk_pro7_gpu_opp_table(seg);
	uint32_t i;

	for (i = 0U; i < MT6757_GPU_OPP_COUNT; i++) {
		if (tbl[i].volt_10uv <= max_volt_10uv) {
			return i;
		}
	}
	return MT6757_GPU_OPP_COUNT - 1U;
}

static inline uint32_t
mtk_pro7_gpu_min_idx_for_khz(mtk_pro7_segment_t seg, uint32_t max_khz)
{
	const mtk_pro7_gpu_opp_t *tbl = mtk_pro7_gpu_opp_table(seg);
	uint32_t i;

	for (i = 0U; i < MT6757_GPU_OPP_COUNT; i++) {
		if (tbl[i].khz <= max_khz) {
			return i;
		}
	}
	return MT6757_GPU_OPP_COUNT - 1U;
}

/* =========================================================================
 * 6. MT6757 THERM_CTRL (0x1100B000) Calibration & 4-Stage Throttle FSM
 * ========================================================================= */

typedef enum {
	MTK_PRO7_TS_MCU1 = 0, /* Bank0: CPU-LL, Bank2: CCI */
	MTK_PRO7_TS_MCU2 = 1, /* Bank1: CPU-L,  Bank2: CCI */
	MTK_PRO7_TS_MCU3 = 2, /* Bank3: GPU/SoC */
	MTK_PRO7_TS_MCU4 = 3, /* Bank3: GPU/SoC */
	MTK_PRO7_TS_MCU5 = 4, /* Bank3: GPU/SoC */
	MTK_PRO7_TS_ABB  = 5, /* Analog baseband */
	MTK_PRO7_TS_COUNT = 6
} mtk_pro7_ts_sensor_t;

typedef enum {
	MTK_PRO7_THERM_BANK0_LL  = 0, /* TS_MCU1 */
	MTK_PRO7_THERM_BANK1_L   = 1, /* TS_MCU2 */
	MTK_PRO7_THERM_BANK2_CCI = 2, /* TS_MCU1, TS_MCU2 */
	MTK_PRO7_THERM_BANK3_GPU = 3, /* TS_MCU3, TS_MCU4, TS_MCU5 */
	MTK_PRO7_THERM_BANK_COUNT = 4
} mtk_pro7_therm_bank_t;

typedef struct {
	int32_t adc_ge_t;
	int32_t adc_oe_t;
	int32_t o_vts[MTK_PRO7_TS_COUNT];
	int32_t degc_cali;
	int32_t adc_cali_en_t;
	int32_t o_slope;
	int32_t o_slope_sign;
	int32_t id;
	/* Precomputed intermediates (mtk_tc.c:486-510) */
	int32_t ge;
	int32_t oe;
	int32_t gain;
	int32_t x_roomt[MTK_PRO7_TS_COUNT];
	bool    efuse_valid;
} mtk_pro7_therm_cal_t;

/*
 * Parse MT6757 eFuse thermal calibration words (mtk_tc.c:351-521):
 *   word0 = *(0x10206184) (ADDRESS_INDEX_0 = 46)
 *   word1 = *(0x10206180) (ADDRESS_INDEX_1 = 45)
 *   word2 = *(0x10206188) (ADDRESS_INDEX_2 = 47)
 */
static inline void
mtk_pro7_therm_cal_init(mtk_pro7_therm_cal_t *cal,
                        uint32_t word0, uint32_t word1, uint32_t word2)
{
	int32_t i;

	cal->adc_ge_t      = (int32_t)((word0 >> 22) & 0x3FFU);
	cal->adc_oe_t      = (int32_t)((word0 >> 12) & 0x3FFU);
	cal->o_vts[MTK_PRO7_TS_MCU1] = (int32_t)((word1 >> 17) & 0x1FFU);
	cal->o_vts[MTK_PRO7_TS_MCU2] = (int32_t)((word1 >> 8)  & 0x1FFU);
	cal->o_vts[MTK_PRO7_TS_MCU3] = (int32_t)(word0 & 0x1FFU);
	cal->o_vts[MTK_PRO7_TS_MCU4] = (int32_t)((word2 >> 23) & 0x1FFU);
	cal->o_vts[MTK_PRO7_TS_MCU5] = (int32_t)((word2 >> 5)  & 0x1FFU);
	cal->o_vts[MTK_PRO7_TS_ABB]  = (int32_t)((word2 >> 14) & 0x1FFU);
	cal->degc_cali     = (int32_t)((word1 >> 1) & 0x3FU);
	cal->adc_cali_en_t = (int32_t)(word1 & 0x1U);
	cal->o_slope_sign  = (int32_t)((word1 >> 7) & 0x1U);
	cal->o_slope       = (int32_t)((word1 >> 26) & 0x3FU);
	cal->id            = (int32_t)((word0 >> 9) & 0x1U);

	/* TSMC silicon (ID == 0) ignores O_SLOPE eFuse (mtk_tc.c:461-462) */
	if (cal->id == 0) {
		cal->o_slope = 0;
	}

	if (cal->adc_cali_en_t == 1) {
		cal->efuse_valid = true;
		/* eDataCorrector() bounds (mtk_tc.c:368-403) */
		if (cal->adc_ge_t < 265 || cal->adc_ge_t > 758) {
			cal->adc_ge_t = 512;
		}
		if (cal->adc_oe_t < 265 || cal->adc_oe_t > 758) {
			cal->adc_oe_t = 512;
		}
		for (i = 0; i < (int32_t)MTK_PRO7_TS_COUNT; i++) {
			if (cal->o_vts[i] < -8 || cal->o_vts[i] > 484) {
				cal->o_vts[i] = 260;
			}
		}
		if (cal->degc_cali < 1 || cal->degc_cali > 63) {
			cal->degc_cali = 40;
		}
	} else {
		/* Uncalibrated defaults (mtk_tc.c:469-481) */
		cal->efuse_valid = false;
		cal->adc_ge_t = 512;
		cal->adc_oe_t = 512;
		for (i = 0; i < (int32_t)MTK_PRO7_TS_COUNT; i++) {
			cal->o_vts[i] = 260;
		}
		cal->degc_cali = 40;
		cal->o_slope_sign = 0;
		cal->o_slope = 0;
	}

	/* tscpu_thermal_cal_prepare_2() (mtk_tc.c:491-509) */
	cal->ge = ((cal->adc_ge_t - 512) * 10000) / 4096;
	cal->oe = cal->adc_oe_t - 512;
	cal->gain = 10000 + cal->ge;
	if (cal->gain <= 0) {
		cal->gain = 10000;
	}
	for (i = 0; i < (int32_t)MTK_PRO7_TS_COUNT; i++) {
		int64_t fmt = (int64_t)cal->o_vts[i] + 3350 - cal->oe;
		cal->x_roomt[i] = (int32_t)((((fmt * 10000) / 4096) * 10000) / cal->gain);
	}
}

/*
 * Convert 12-bit THERM_CTRL TEMPMSR raw ADC code to millidegrees Celsius.
 * Exact MT6757 formula from mtk_tc.c:556-593 & 936 (returns 0.1 C * 100 = mC).
 */
static inline int32_t
mtk_pro7_therm_raw_to_mc(const mtk_pro7_therm_cal_t *cal,
                         uint32_t raw_adc,
                         mtk_pro7_ts_sensor_t sensor)
{
	uint32_t raw = raw_adc & MT6757_THERM_RAW_MASK;
	int64_t format_1, format_2, format_3, format_4;
	int64_t slope_denom;

	if (raw == 0U || (unsigned int)sensor >= (unsigned int)MTK_PRO7_TS_COUNT) {
		return 0;
	}

	format_1 = ((int64_t)cal->degc_cali * 10) / 2; /* 0.1 C */
	format_2 = (int64_t)raw - (int64_t)cal->oe;
	format_3 = ((((format_2 * 10000) / 4096) * 10000) / (int64_t)cal->gain) -
	           (int64_t)cal->x_roomt[sensor];
	format_3 = (format_3 * 15) / 18;

	if (cal->o_slope_sign == 0) {
		slope_denom = 1528 + (int64_t)cal->o_slope * 10;
	} else {
		slope_denom = 1528 - (int64_t)cal->o_slope * 10;
	}
	if (slope_denom <= 0) {
		slope_denom = 1528;
	}

	format_4 = (format_3 * 1000) / slope_denom; /* 0.1 C */
	format_4 = -format_4;                       /* NTC inversion */

	return (int32_t)((format_1 + format_4) * 100); /* millidegrees C */
}

/*
 * Inverse conversion: millidegrees Celsius -> 12-bit ADC raw threshold
 * (mtk_tc.c:524-553). Useful for HW protect register verification & round-trip tests.
 */
static inline int32_t
mtk_pro7_therm_mc_to_raw(const mtk_pro7_therm_cal_t *cal,
                         int32_t temp_mc,
                         mtk_pro7_ts_sensor_t sensor)
{
	int64_t format_1, format_2, format_3, format_4;
	int64_t slope;

	if ((unsigned int)sensor >= (unsigned int)MTK_PRO7_TS_COUNT) {
		return 0;
	}
	slope = (cal->o_slope_sign == 0)
	    ? (1528 + (int64_t)cal->o_slope * 10)
	    : (1528 - (int64_t)cal->o_slope * 10);

	format_1 = (int64_t)temp_mc - ((int64_t)cal->degc_cali * 1000) / 2;
	format_2 = ((format_1 * slope) / 10) * 18 / 15;
	format_2 = -format_2;
	format_3 = (format_2 / 1000) + (int64_t)cal->x_roomt[sensor] * 10;
	format_4 = (((format_3 * 4096) / 10000) * (int64_t)cal->gain) / 100000 + (int64_t)cal->oe;
	return (int32_t)format_4;
}

typedef struct {
	int32_t cpu_ll_mc;  /* Bank 0: TS_MCU1 */
	int32_t cpu_l_mc;   /* Bank 1: TS_MCU2 */
	int32_t cci_mc;     /* Bank 2: max(TS_MCU1, TS_MCU2) */
	int32_t gpu_mc;     /* Bank 3: max(TS_MCU3, TS_MCU4, TS_MCU5) */
	int32_t cpu_mc;     /* max(cpu_ll, cpu_l, cci) */
	int32_t hottest_mc; /* max(cpu_mc, gpu_mc) */
	uint8_t valid_mask; /* bit 0..3 per bank */
} mtk_pro7_therm_sample_t;

static inline int32_t
mtk_pro7_max_i32(int32_t a, int32_t b)
{
	return (a >= b) ? a : b;
}

static inline void
mtk_pro7_therm_aggregate(const mtk_pro7_therm_cal_t *cal,
                         uint32_t b0_msr0,
                         uint32_t b1_msr0,
                         uint32_t b2_msr0, uint32_t b2_msr1,
                         uint32_t b3_msr0, uint32_t b3_msr1, uint32_t b3_msr2,
                         mtk_pro7_therm_sample_t *out)
{
	int32_t b2_t0, b2_t1, b3_t0, b3_t1, b3_t2;

	out->valid_mask = 0U;
	out->cpu_ll_mc = mtk_pro7_therm_raw_to_mc(cal, b0_msr0, MTK_PRO7_TS_MCU1);
	if ((b0_msr0 & MT6757_THERM_RAW_MASK) != 0U) {
		out->valid_mask |= (1U << 0);
	}

	out->cpu_l_mc = mtk_pro7_therm_raw_to_mc(cal, b1_msr0, MTK_PRO7_TS_MCU2);
	if ((b1_msr0 & MT6757_THERM_RAW_MASK) != 0U) {
		out->valid_mask |= (1U << 1);
	}

	b2_t0 = mtk_pro7_therm_raw_to_mc(cal, b2_msr0, MTK_PRO7_TS_MCU1);
	b2_t1 = mtk_pro7_therm_raw_to_mc(cal, b2_msr1, MTK_PRO7_TS_MCU2);
	out->cci_mc = mtk_pro7_max_i32(b2_t0, b2_t1);
	if (((b2_msr0 | b2_msr1) & MT6757_THERM_RAW_MASK) != 0U) {
		out->valid_mask |= (1U << 2);
	}

	b3_t0 = mtk_pro7_therm_raw_to_mc(cal, b3_msr0, MTK_PRO7_TS_MCU3);
	b3_t1 = mtk_pro7_therm_raw_to_mc(cal, b3_msr1, MTK_PRO7_TS_MCU4);
	b3_t2 = mtk_pro7_therm_raw_to_mc(cal, b3_msr2, MTK_PRO7_TS_MCU5);
	out->gpu_mc = mtk_pro7_max_i32(mtk_pro7_max_i32(b3_t0, b3_t1), b3_t2);
	if (((b3_msr0 | b3_msr1 | b3_msr2) & MT6757_THERM_RAW_MASK) != 0U) {
		out->valid_mask |= (1U << 3);
	}

	out->cpu_mc = mtk_pro7_max_i32(mtk_pro7_max_i32(out->cpu_ll_mc, out->cpu_l_mc), out->cci_mc);
	out->hottest_mc = mtk_pro7_max_i32(out->cpu_mc, out->gpu_mc);
}

/*
 * 4-stage thermal throttle policy with 5 C hysteresis:
 *   Stage 0 (NORMAL):    < 70 C   -> full OPP (L 2.34 GHz, LL 1.64 GHz, Mali full)
 *   Stage 1 (WARM):      70-79 C  -> L <= 1.90 GHz, LL <= 1.44 GHz, Mali <= 720 MHz
 *   Stage 2 (HOT):       80-87 C  -> L <= 1.40 GHz, LL <= 1.07 GHz, Mali <= 485 MHz
 *   Stage 3 (EMERGENCY): >= 88 C  -> L <= 0.90 GHz, LL <= 0.68 GHz, Mali <= 310 MHz
 * Note: >= 75 C is strictly inside Stage 1+ (stepped down); >= 88 C hits emergency floor.
 */
typedef enum {
	MTK_PRO7_THROTTLE_NORMAL    = 0,
	MTK_PRO7_THROTTLE_WARM      = 1,
	MTK_PRO7_THROTTLE_HOT       = 2,
	MTK_PRO7_THROTTLE_EMERGENCY = 3
} mtk_pro7_throttle_stage_t;

#define MT6757_THERM_STAGE1_UP_MC     70000
#define MT6757_THERM_STAGE2_UP_MC     80000
#define MT6757_THERM_STAGE3_UP_MC     88000
#define MT6757_THERM_HYST_MC           5000

#define MT6757_THERM_STAGE1_L_CAP_KHZ   1900000U
#define MT6757_THERM_STAGE2_L_CAP_KHZ   1400000U
#define MT6757_THERM_STAGE3_L_CAP_KHZ    900000U

#define MT6757_THERM_STAGE1_LL_CAP_KHZ  1443000U
#define MT6757_THERM_STAGE2_LL_CAP_KHZ  1066000U
#define MT6757_THERM_STAGE3_LL_CAP_KHZ   676000U

#define MT6757_THERM_STAGE1_GPU_CAP_KHZ  720000U
#define MT6757_THERM_STAGE2_GPU_CAP_KHZ  485000U
#define MT6757_THERM_STAGE3_GPU_CAP_KHZ  310000U

static inline mtk_pro7_throttle_stage_t
mtk_pro7_thermal_step_stage(mtk_pro7_throttle_stage_t cur, int32_t hottest_mc)
{
	/* Immediate escalation */
	if (hottest_mc >= MT6757_THERM_STAGE3_UP_MC) {
		return MTK_PRO7_THROTTLE_EMERGENCY;
	}
	if (hottest_mc >= MT6757_THERM_STAGE2_UP_MC && cur < MTK_PRO7_THROTTLE_HOT) {
		return MTK_PRO7_THROTTLE_HOT;
	}
	if (hottest_mc >= MT6757_THERM_STAGE1_UP_MC && cur < MTK_PRO7_THROTTLE_WARM) {
		return MTK_PRO7_THROTTLE_WARM;
	}

	/* Hysteretic de-escalation (5 C margin below each trip point) */
	if (cur == MTK_PRO7_THROTTLE_EMERGENCY &&
	    hottest_mc <= (MT6757_THERM_STAGE3_UP_MC - MT6757_THERM_HYST_MC)) {
		cur = MTK_PRO7_THROTTLE_HOT;
	}
	if (cur == MTK_PRO7_THROTTLE_HOT &&
	    hottest_mc <= (MT6757_THERM_STAGE2_UP_MC - MT6757_THERM_HYST_MC)) {
		cur = MTK_PRO7_THROTTLE_WARM;
	}
	if (cur == MTK_PRO7_THROTTLE_WARM &&
	    hottest_mc <= (MT6757_THERM_STAGE1_UP_MC - MT6757_THERM_HYST_MC)) {
		cur = MTK_PRO7_THROTTLE_NORMAL;
	}
	return cur;
}

static inline uint32_t
mtk_pro7_thermal_cpu_cap_khz(mtk_pro7_throttle_stage_t stage, mtk_pro7_cpu_domain_t dom)
{
	if (stage == MTK_PRO7_THROTTLE_NORMAL) {
		return UINT32_MAX;
	}
	if (dom == MTK_PRO7_DOM_L) {
		if (stage == MTK_PRO7_THROTTLE_WARM) return MT6757_THERM_STAGE1_L_CAP_KHZ;
		if (stage == MTK_PRO7_THROTTLE_HOT)  return MT6757_THERM_STAGE2_L_CAP_KHZ;
		return MT6757_THERM_STAGE3_L_CAP_KHZ;
	}
	if (dom == MTK_PRO7_DOM_LL) {
		if (stage == MTK_PRO7_THROTTLE_WARM) return MT6757_THERM_STAGE1_LL_CAP_KHZ;
		if (stage == MTK_PRO7_THROTTLE_HOT)  return MT6757_THERM_STAGE2_LL_CAP_KHZ;
		return MT6757_THERM_STAGE3_LL_CAP_KHZ;
	}
	/* CCI scales proportionally with big cluster */
	if (stage == MTK_PRO7_THROTTLE_WARM) return 819000U;
	if (stage == MTK_PRO7_THROTTLE_HOT)  return 572000U;
	return 351000U;
}

static inline uint32_t
mtk_pro7_thermal_gpu_cap_khz(mtk_pro7_throttle_stage_t stage)
{
	if (stage == MTK_PRO7_THROTTLE_NORMAL) return UINT32_MAX;
	if (stage == MTK_PRO7_THROTTLE_WARM)   return MT6757_THERM_STAGE1_GPU_CAP_KHZ;
	if (stage == MTK_PRO7_THROTTLE_HOT)    return MT6757_THERM_STAGE2_GPU_CAP_KHZ;
	return MT6757_THERM_STAGE3_GPU_CAP_KHZ;
}

/* Map 4-stage throttle to HakiosThermalReport() iOS IOPM level (0=Normal, 1=Danger, 2=Critical). */
static inline int
mtk_pro7_thermal_ios_level(mtk_pro7_throttle_stage_t stage)
{
	if (stage >= MTK_PRO7_THROTTLE_EMERGENCY) {
		return 2; /* kIOPMThermalLevelCritical */
	}
	if (stage >= MTK_PRO7_THROTTLE_WARM) {
		return 1; /* kIOPMThermalLevelDanger */
	}
	return 0;     /* kIOPMThermalLevelNormal */
}

/* =========================================================================
 * 7. A53 busy_floor + Proportional Governor (modeled on vayu cpufreq_gov_prop)
 * ========================================================================= */

typedef struct {
	uint32_t headroom_pct;       /* default 125% */
	uint32_t busy_floor_pct;     /* default 55% -> immediate top OPP burst */
	uint32_t saturated_pct;      /* default 85% -> 2x frequency jump */
	uint32_t idle_thresh_pct;    /* default 12% -> clean idle drop */
	uint32_t smooth_old_weight;  /* out of 10, default 7 */
	uint32_t up_samples;         /* default 1 */
	uint32_t down_samples;       /* default 3 */
	uint32_t dwell_ms;           /* default 250 ms */
} mtk_pro7_gov_cfg_t;

typedef struct {
	uint32_t smoothed_x10[2];    /* [LL, L] smoothed busy % * 10 */
	uint32_t cur_idx[2];         /* current governor OPP index */
	uint32_t pending_idx[2];
	uint32_t pending_cnt[2];
	uint64_t last_change_ms[2];
	uint64_t boost_until_ms;     /* touch / SpringBoard / app launch boost deadline */
	bool     display_off;
} mtk_pro7_gov_state_t;

static inline void
mtk_pro7_gov_init(mtk_pro7_gov_cfg_t *cfg, mtk_pro7_gov_state_t *st,
                  uint32_t init_ll_idx, uint32_t init_l_idx)
{
	cfg->headroom_pct      = 125U;
	cfg->busy_floor_pct    = 55U;
	cfg->saturated_pct     = 85U;
	cfg->idle_thresh_pct   = 12U;
	cfg->smooth_old_weight = 7U;
	cfg->up_samples        = 1U;
	cfg->down_samples      = 3U;
	cfg->dwell_ms          = 250U;

	st->smoothed_x10[0]   = 0U;
	st->smoothed_x10[1]   = 0U;
	st->cur_idx[0]        = init_ll_idx;
	st->cur_idx[1]        = init_l_idx;
	st->pending_idx[0]    = init_ll_idx;
	st->pending_idx[1]    = init_l_idx;
	st->pending_cnt[0]    = 0U;
	st->pending_cnt[1]    = 0U;
	st->last_change_ms[0] = 0ULL;
	st->last_change_ms[1] = 0ULL;
	st->boost_until_ms    = 0ULL;
	st->display_off       = false;
}

/*
 * Step governor for cluster `dom` (LL=0 or L=1).
 * `min_allowed_idx` is the fastest allowed OPP index (accounting for mode-1
 * boot-Vproc ceiling, DT cap, and thermal cap). Returns desired OPP index.
 */
static inline uint32_t
mtk_pro7_gov_step_cluster(const mtk_pro7_gov_cfg_t *cfg,
                          mtk_pro7_gov_state_t *st,
                          mtk_pro7_segment_t seg,
                          mtk_pro7_cpu_domain_t dom,
                          uint32_t busiest_pct,
                          uint64_t now_ms,
                          uint32_t min_allowed_idx)
{
	const mtk_pro7_cpu_opp_t *tbl = mtk_pro7_cpu_opp_table(seg, dom);
	uint32_t d = (dom == MTK_PRO7_DOM_L) ? 1U : 0U;
	uint32_t now_idx, want_idx, share_pct;
	uint32_t max_idx = MT6757_CPU_OPP_COUNT - 1U;
	bool boost_active;

	if (busiest_pct > 100U) {
		busiest_pct = 100U;
	}
	if (min_allowed_idx > max_idx) {
		min_allowed_idx = max_idx;
	}

	/* Fast attack, smooth decay (vayu governor_prop_sample) */
	if (busiest_pct * 10U > st->smoothed_x10[d]) {
		st->smoothed_x10[d] = busiest_pct * 10U;
	} else {
		st->smoothed_x10[d] = (st->smoothed_x10[d] * cfg->smooth_old_weight +
		                       busiest_pct * 10U * (10U - cfg->smooth_old_weight)) / 10U;
	}
	share_pct = (st->smoothed_x10[d] + 5U) / 10U;

	/* Screen-off: drop immediately to lowest OPP */
	if (st->display_off) {
		st->cur_idx[d] = max_idx;
		st->pending_cnt[d] = 0U;
		st->last_change_ms[d] = now_ms;
		return max_idx;
	}

	now_idx = st->cur_idx[d];
	if (now_idx < min_allowed_idx) {
		now_idx = min_allowed_idx;
	}
	if (now_idx > max_idx) {
		now_idx = max_idx;
	}

	boost_active = (st->boost_until_ms != 0ULL && now_ms < st->boost_until_ms);

	/* Immediate burst: touch/app boost or busy_floor hits top allowed OPP */
	if (boost_active || busiest_pct >= cfg->busy_floor_pct) {
		want_idx = min_allowed_idx;
	} else if (share_pct <= cfg->idle_thresh_pct) {
		want_idx = max_idx;
	} else {
		uint64_t target_khz;
		if (share_pct >= cfg->saturated_pct) {
			target_khz = 2ULL * (uint64_t)tbl[now_idx].khz;
		} else {
			target_khz = ((uint64_t)tbl[now_idx].khz * share_pct * cfg->headroom_pct) / 10000ULL;
		}
		if (target_khz > UINT32_MAX) {
			target_khz = UINT32_MAX;
		}
		want_idx = mtk_pro7_cpu_idx_for_target_khz(seg, dom, (uint32_t)target_khz);
	}

	if (want_idx < min_allowed_idx) {
		want_idx = min_allowed_idx;
	}

	/* If current OPP was capped by thermal/mode, enforce cap immediately */
	if (st->cur_idx[d] < min_allowed_idx) {
		st->cur_idx[d] = min_allowed_idx;
		st->pending_cnt[d] = 0U;
		st->last_change_ms[d] = now_ms;
	}

	if (want_idx == st->cur_idx[d]) {
		st->pending_cnt[d] = 0U;
		return st->cur_idx[d];
	}

	/* Faster (lower OPP index) */
	if (want_idx < st->cur_idx[d]) {
		if (boost_active || busiest_pct >= cfg->busy_floor_pct ||
		    (st->cur_idx[d] - want_idx) >= 2U || cfg->up_samples <= 1U) {
			st->cur_idx[d] = want_idx;
			st->pending_cnt[d] = 0U;
			st->last_change_ms[d] = now_ms;
			return st->cur_idx[d];
		}
		if (st->pending_cnt[d] == 0U || st->pending_idx[d] >= st->cur_idx[d]) {
			st->pending_idx[d] = want_idx;
			st->pending_cnt[d] = 1U;
		} else {
			if (want_idx > st->pending_idx[d]) {
				st->pending_idx[d] = want_idx;
			}
			st->pending_cnt[d]++;
		}
		if (st->pending_cnt[d] >= cfg->up_samples) {
			st->cur_idx[d] = st->pending_idx[d];
			st->pending_cnt[d] = 0U;
			st->last_change_ms[d] = now_ms;
		}
		return st->cur_idx[d];
	}

	/* Slower (higher OPP index): require down_samples + dwell_ms */
	if (st->pending_cnt[d] == 0U || st->pending_idx[d] <= st->cur_idx[d]) {
		st->pending_idx[d] = want_idx;
		st->pending_cnt[d] = 1U;
	} else {
		if (want_idx < st->pending_idx[d]) {
			st->pending_idx[d] = want_idx;
		}
		st->pending_cnt[d]++;
	}
	if (st->pending_cnt[d] >= cfg->down_samples &&
	    (now_ms >= st->last_change_ms[d] &&
	     (now_ms - st->last_change_ms[d]) >= cfg->dwell_ms)) {
		st->cur_idx[d] = st->pending_idx[d];
		st->pending_cnt[d] = 0U;
		st->last_change_ms[d] = now_ms;
	}
	return st->cur_idx[d];
}

/* CCI follows the faster (lower index) of LL and L, clamped by min_allowed_idx. */
static inline uint32_t
mtk_pro7_gov_cci_idx(uint32_t ll_idx, uint32_t l_idx, uint32_t min_allowed_cci_idx)
{
	uint32_t want = (ll_idx < l_idx) ? ll_idx : l_idx;
	if (want < min_allowed_cci_idx) {
		want = min_allowed_cci_idx;
	}
	if (want >= MT6757_CPU_OPP_COUNT) {
		want = MT6757_CPU_OPP_COUNT - 1U;
	}
	return want;
}

/* =========================================================================
 * 8. Mode-Gated DVFS Safety Executor (Abstracted Hardware Callbacks)
 * ========================================================================= */

typedef struct {
	int  (*set_vsram_10uv)(void *ctx, uint32_t volt_10uv);
	int  (*set_vproc_10uv)(void *ctx, uint32_t volt_10uv);
	int  (*set_vgpu_10uv)(void *ctx, uint32_t volt_10uv);
	int  (*write_cpu_pll)(void *ctx, mtk_pro7_cpu_domain_t dom, uint32_t con1);
	int  (*write_cpu_ckdiv1)(void *ctx, mtk_pro7_cpu_domain_t dom, uint32_t ckdiv1);
	int  (*write_gpu_pll)(void *ctx, uint32_t con1, bool switch_univpll);
	void (*delay_us)(void *ctx, uint32_t us);
} mtk_pro7_hw_ops_t;

typedef struct {
	mtk_pro7_cpufreq_mode_t mode;
	mtk_pro7_segment_t      segment;
	bool                    allow_fy3_turbo; /* default false -> 1638/2340 MHz DT cap */
	uint32_t                boot_vproc_10uv;
	uint32_t                boot_vsram_10uv;
	uint32_t                boot_vgpu_10uv;
	uint32_t                cur_vproc_10uv;
	uint32_t                cur_vsram_10uv;
	uint32_t                cur_vgpu_10uv;
	uint32_t                cur_cpu_idx[MTK_PRO7_DOM_CPU_COUNT];
	uint32_t                cur_gpu_idx;
	uint8_t                 cur_gpu_posdiv;
	mtk_pro7_throttle_stage_t thermal_stage;
} mtk_pro7_dvfs_state_t;

/* Compute fastest allowed CPU OPP index under current mode, DT cap, and thermal stage. */
static inline uint32_t
mtk_pro7_effective_cpu_min_idx(const mtk_pro7_dvfs_state_t *st, mtk_pro7_cpu_domain_t dom)
{
	uint32_t min_idx = 0U;
	uint32_t cap_idx;

	/* Stock PRO 7 DT cap: 1638 MHz (LL) / 2340 MHz (L) unless turbo explicitly opted in */
	if (st->segment == MTK_PRO7_SEG_FY3 && !st->allow_fy3_turbo) {
		uint32_t dt_cap_khz = (dom == MTK_PRO7_DOM_LL) ? 1638000U :
		                      (dom == MTK_PRO7_DOM_L)  ? 2340000U : 1014000U;
		cap_idx = mtk_pro7_cpu_min_idx_for_khz(st->segment, dom, dt_cap_khz);
		if (cap_idx > min_idx) min_idx = cap_idx;
	}

	/* Mode 1: strictly capped to boot Vproc (ZERO PMIC writes!) */
	if (st->mode == MTK_PRO7_MODE_SAFE_NO_PMIC) {
		cap_idx = mtk_pro7_safe_cpu_min_idx_for_volt(st->segment, dom, st->boot_vproc_10uv);
		if (cap_idx > min_idx) min_idx = cap_idx;
	}

	/* Thermal cap applies in both mode 1 and mode 2 */
	if (st->thermal_stage != MTK_PRO7_THROTTLE_NORMAL) {
		uint32_t tcap_khz = mtk_pro7_thermal_cpu_cap_khz(st->thermal_stage, dom);
		cap_idx = mtk_pro7_cpu_min_idx_for_khz(st->segment, dom, tcap_khz);
		if (cap_idx > min_idx) min_idx = cap_idx;
	}

	return min_idx;
}

static inline uint32_t
mtk_pro7_effective_gpu_min_idx(const mtk_pro7_dvfs_state_t *st)
{
	uint32_t min_idx = 0U;
	uint32_t cap_idx;

	if (st->mode == MTK_PRO7_MODE_SAFE_NO_PMIC) {
		cap_idx = mtk_pro7_safe_gpu_min_idx_for_volt(st->segment, st->boot_vgpu_10uv);
		if (cap_idx > min_idx) min_idx = cap_idx;
	}
	if (st->thermal_stage != MTK_PRO7_THROTTLE_NORMAL) {
		uint32_t tcap_khz = mtk_pro7_thermal_gpu_cap_khz(st->thermal_stage);
		cap_idx = mtk_pro7_gpu_min_idx_for_khz(st->segment, tcap_khz);
		if (cap_idx > min_idx) min_idx = cap_idx;
	}
	return min_idx;
}

/*
 * Ramp VPROC11 + VSRAM_PROC together honoring MT6757's 100 mV nominal /
 * 275 mV max step differential (mtk_cpufreq.c:1949-2046).
 * Strictly forbidden unless mode == MTK_PRO7_MODE_FULL_DVFS!
 */
static inline int
mtk_pro7_ramp_vproc_vsram(mtk_pro7_dvfs_state_t *st,
                          const mtk_pro7_hw_ops_t *ops,
                          void *ctx,
                          uint32_t target_vproc_10uv)
{
	uint32_t max_vsram = mtk_pro7_max_vsram_10uv(st->segment);
	uint32_t step_limit = MT6757_MAX_DIFF_VSRAM_VPROC - MT6757_STEP_GUARD_10UV;
	int rc;

	if (st->mode != MTK_PRO7_MODE_FULL_DVFS) {
		return -1; /* Hard safety interlock: ZERO PMIC writes in mode 0/1 */
	}
	if (target_vproc_10uv == st->cur_vproc_10uv) {
		return 0;
	}

	if (target_vproc_10uv > st->cur_vproc_10uv) {
		/* UP: VSRAM first, then VPROC */
		uint32_t target_vsram = target_vproc_10uv + MT6757_NORMAL_DIFF_VSRAM_VPROC;
		uint32_t guard = 0U;
		if (target_vsram < MT6757_MIN_VSRAM_10UV) target_vsram = MT6757_MIN_VSRAM_10UV;
		if (target_vsram > max_vsram) target_vsram = max_vsram;

		while ((st->cur_vproc_10uv < target_vproc_10uv || st->cur_vsram_10uv < target_vsram) &&
		       guard++ < 16U) {
			uint32_t old_vproc = st->cur_vproc_10uv;
			uint32_t old_vsram = st->cur_vsram_10uv;
			uint32_t next_vsram = old_vproc + step_limit;
			uint32_t next_vproc;
			uint32_t d1, d2;

			if (next_vsram > target_vsram) next_vsram = target_vsram;
			if (next_vsram < MT6757_MIN_VSRAM_10UV) next_vsram = MT6757_MIN_VSRAM_10UV;
			if (next_vsram > max_vsram) next_vsram = max_vsram;

			if (next_vsram != st->cur_vsram_10uv) {
				rc = ops->set_vsram_10uv(ctx, next_vsram);
				if (rc != 0) return rc;
				st->cur_vsram_10uv = next_vsram;
			}

			if (next_vsram >= target_vsram) {
				next_vproc = target_vproc_10uv;
			} else {
				next_vproc = next_vsram - MT6757_NORMAL_DIFF_VSRAM_VPROC;
				if (next_vproc > target_vproc_10uv) next_vproc = target_vproc_10uv;
			}

			if (next_vproc != st->cur_vproc_10uv) {
				rc = ops->set_vproc_10uv(ctx, next_vproc);
				if (rc != 0) return rc;
				st->cur_vproc_10uv = next_vproc;
			}

			d1 = mtk_pro7_volt_settle_us(old_vsram, st->cur_vsram_10uv);
			d2 = mtk_pro7_volt_settle_us(old_vproc, st->cur_vproc_10uv);
			if (ops->delay_us != NULL) {
				ops->delay_us(ctx, (d1 > d2) ? d1 : d2);
			}
		}
	} else {
		/* DOWN: VPROC first, then VSRAM */
		uint32_t guard = 0U;

		while (st->cur_vproc_10uv > target_vproc_10uv && guard++ < 16U) {
			uint32_t old_vproc = st->cur_vproc_10uv;
			uint32_t old_vsram = st->cur_vsram_10uv;
			uint32_t next_vproc;
			uint32_t next_vsram;
			uint32_t d1, d2;

			if (old_vsram > step_limit && (old_vsram - step_limit) > target_vproc_10uv) {
				next_vproc = old_vsram - step_limit;
			} else {
				next_vproc = target_vproc_10uv;
			}

			rc = ops->set_vproc_10uv(ctx, next_vproc);
			if (rc != 0) return rc;
			st->cur_vproc_10uv = next_vproc;

			next_vsram = next_vproc + MT6757_NORMAL_DIFF_VSRAM_VPROC;
			if (next_vsram < MT6757_MIN_VSRAM_10UV) next_vsram = MT6757_MIN_VSRAM_10UV;
			if (next_vsram > max_vsram) next_vsram = max_vsram;

			if (next_vsram != st->cur_vsram_10uv) {
				rc = ops->set_vsram_10uv(ctx, next_vsram);
				if (rc != 0) return rc;
				st->cur_vsram_10uv = next_vsram;
			}

			d1 = mtk_pro7_volt_settle_us(old_vsram, st->cur_vsram_10uv);
			d2 = mtk_pro7_volt_settle_us(old_vproc, st->cur_vproc_10uv);
			if (ops->delay_us != NULL) {
				ops->delay_us(ctx, (d1 > d2) ? d1 : d2);
			}
		}
	}
	return 0;
}

/* Glitch-safe single-domain CPU PLL frequency switch (mtk_cpufreq.c:1703-1735). */
static inline int
mtk_pro7_apply_cpu_pll_one(mtk_pro7_dvfs_state_t *st,
                           const mtk_pro7_hw_ops_t *ops,
                           void *ctx,
                           mtk_pro7_cpu_domain_t dom,
                           uint32_t target_idx)
{
	const mtk_pro7_cpu_opp_t *tbl = mtk_pro7_cpu_opp_table(st->segment, dom);
	const mtk_pro7_cpu_opp_t *cur = &tbl[st->cur_cpu_idx[dom]];
	const mtk_pro7_cpu_opp_t *tgt = &tbl[target_idx];
	uint32_t con1;
	int rc;

	if (target_idx == st->cur_cpu_idx[dom]) {
		return 0;
	}

	/* Step 1: Increase pos_div / clk_div BEFORE changing PCW (avoids transient overspeed) */
	if (cur->pos_div < tgt->pos_div) {
		uint32_t cur_vco_khz = cur->khz * (uint32_t)cur->pos_div * (uint32_t)cur->clk_div;
		uint32_t mid_con1 = (mtk_pro7_posdiv_to_sel(tgt->pos_div) << MT6757_PLL_POSDIV_SHIFT) |
		                    mtk_pro7_vco_khz_to_pcw(cur_vco_khz);
		rc = ops->write_cpu_pll(ctx, dom, mid_con1);
		if (rc != 0) return rc;
		if (ops->delay_us != NULL) ops->delay_us(ctx, MT6757_POS_SETTLE_US);
	}
	if (cur->clk_div < tgt->clk_div) {
		rc = ops->write_cpu_ckdiv1(ctx, dom, mtk_pro7_clkdiv_to_ckdiv1(tgt->clk_div));
		if (rc != 0) return rc;
		if (ops->delay_us != NULL) ops->delay_us(ctx, MT6757_POS_SETTLE_US);
	}

	/* Step 2: Program target PCW (with larger of cur/tgt pos_div until step 3) + CHG bit */
	{
		uint8_t active_pos = (cur->pos_div > tgt->pos_div) ? cur->pos_div : tgt->pos_div;
		uint32_t vco_khz = tgt->khz * (uint32_t)tgt->pos_div * (uint32_t)tgt->clk_div;
		con1 = MT6757_PLL_CHG_BIT |
		       (mtk_pro7_posdiv_to_sel(active_pos) << MT6757_PLL_POSDIV_SHIFT) |
		       mtk_pro7_vco_khz_to_pcw(vco_khz);
		rc = ops->write_cpu_pll(ctx, dom, con1);
		if (rc != 0) return rc;
		if (ops->delay_us != NULL) ops->delay_us(ctx, MT6757_PLL_SETTLE_US);
	}

	/* Step 3: Decrease clk_div / pos_div AFTER VCO settled */
	if (cur->clk_div > tgt->clk_div) {
		rc = ops->write_cpu_ckdiv1(ctx, dom, mtk_pro7_clkdiv_to_ckdiv1(tgt->clk_div));
		if (rc != 0) return rc;
		if (ops->delay_us != NULL) ops->delay_us(ctx, MT6757_POS_SETTLE_US);
	}
	if (cur->pos_div > tgt->pos_div) {
		con1 = mtk_pro7_encode_cpu_con1(tgt->khz, tgt->pos_div, tgt->clk_div, true);
		rc = ops->write_cpu_pll(ctx, dom, con1);
		if (rc != 0) return rc;
		if (ops->delay_us != NULL) ops->delay_us(ctx, MT6757_POS_SETTLE_US);
	}

	st->cur_cpu_idx[dom] = target_idx;
	return 0;
}

/*
 * Coordinated CPU cluster + CCI DVFS transition across shared VPROC11 rail.
 * Enforces:
 *   - mode 0: returns 0 immediately with ZERO writes.
 *   - mode 1: clamps all targets to boot_vproc ceiling; ZERO PMIC writes.
 *   - mode 2: Vproc-UP before freq-UP, freq-DOWN before Vproc-DOWN.
 */
static inline int
mtk_pro7_set_cpu_opps(mtk_pro7_dvfs_state_t *st,
                      const mtk_pro7_hw_ops_t *ops,
                      void *ctx,
                      uint32_t want_ll_idx,
                      uint32_t want_l_idx,
                      uint32_t want_cci_idx)
{
	uint32_t idx[MTK_PRO7_DOM_CPU_COUNT];
	uint32_t target_vproc = 0U;
	uint32_t d;
	int rc;

	if (st->mode == MTK_PRO7_MODE_READONLY) {
		return 0; /* STRICT 0-write guarantee */
	}

	idx[MTK_PRO7_DOM_LL]  = want_ll_idx;
	idx[MTK_PRO7_DOM_L]   = want_l_idx;
	idx[MTK_PRO7_DOM_CCI] = want_cci_idx;

	for (d = 0U; d < MTK_PRO7_DOM_CPU_COUNT; d++) {
		uint32_t min_allowed = mtk_pro7_effective_cpu_min_idx(st, (mtk_pro7_cpu_domain_t)d);
		const mtk_pro7_cpu_opp_t *tbl = mtk_pro7_cpu_opp_table(st->segment, (mtk_pro7_cpu_domain_t)d);

		if (idx[d] < min_allowed) {
			idx[d] = min_allowed;
		}
		if (idx[d] >= MT6757_CPU_OPP_COUNT) {
			idx[d] = MT6757_CPU_OPP_COUNT - 1U;
		}
		if (tbl[idx[d]].volt_10uv > target_vproc) {
			target_vproc = tbl[idx[d]].volt_10uv;
		}
	}

	/* Phase 1: Raise VPROC11 + VSRAM_PROC BEFORE any PLL rises (mode 2 only) */
	if (st->mode == MTK_PRO7_MODE_FULL_DVFS && target_vproc > st->cur_vproc_10uv) {
		rc = mtk_pro7_ramp_vproc_vsram(st, ops, ctx, target_vproc);
		if (rc != 0) return rc;
	}

	/* Phase 2: Switch PLLs (LL, L, CCI) */
	for (d = 0U; d < MTK_PRO7_DOM_CPU_COUNT; d++) {
		rc = mtk_pro7_apply_cpu_pll_one(st, ops, ctx, (mtk_pro7_cpu_domain_t)d, idx[d]);
		if (rc != 0) return rc;
	}

	/* Phase 3: Lower VPROC11 + VSRAM_PROC AFTER all PLLs dropped (mode 2 only) */
	if (st->mode == MTK_PRO7_MODE_FULL_DVFS && target_vproc < st->cur_vproc_10uv) {
		rc = mtk_pro7_ramp_vproc_vsram(st, ops, ctx, target_vproc);
		if (rc != 0) return rc;
	}

	return 0;
}

/*
 * Mali-T880 MP2 GPU DVFS transition (MMPLL_CON1 + VGPU).
 * Enforces mode 0 (0 writes), mode 1 (boot_vgpu ceiling, 0 PMIC writes),
 * mode 2 (VGPU-up before freq-up, freq-down before VGPU-down).
 */
static inline int
mtk_pro7_set_gpu_opp(mtk_pro7_dvfs_state_t *st,
                     const mtk_pro7_hw_ops_t *ops,
                     void *ctx,
                     uint32_t want_gpu_idx)
{
	const mtk_pro7_gpu_opp_t *tbl = mtk_pro7_gpu_opp_table(st->segment);
	uint32_t min_allowed;
	uint32_t target_khz, target_vgpu, con1;
	uint8_t new_posdiv;
	bool need_univ_switch;
	int rc;

	if (st->mode == MTK_PRO7_MODE_READONLY) {
		return 0; /* STRICT 0-write guarantee */
	}

	min_allowed = mtk_pro7_effective_gpu_min_idx(st);
	if (want_gpu_idx < min_allowed) {
		want_gpu_idx = min_allowed;
	}
	if (want_gpu_idx >= MT6757_GPU_OPP_COUNT) {
		want_gpu_idx = MT6757_GPU_OPP_COUNT - 1U;
	}
	if (want_gpu_idx == st->cur_gpu_idx) {
		return 0;
	}

	target_khz  = tbl[want_gpu_idx].khz;
	target_vgpu = tbl[want_gpu_idx].volt_10uv;
	new_posdiv  = mtk_pro7_gpu_posdiv_for_khz(target_khz);
	need_univ_switch = (new_posdiv != st->cur_gpu_posdiv);
	con1 = mtk_pro7_encode_gpu_con1(target_khz, true);

	/* Phase 1: Raise VGPU before raising Mali freq (mode 2 only) */
	if (st->mode == MTK_PRO7_MODE_FULL_DVFS && target_vgpu > st->cur_vgpu_10uv) {
		uint32_t old_v = st->cur_vgpu_10uv;
		rc = ops->set_vgpu_10uv(ctx, target_vgpu);
		if (rc != 0) return rc;
		st->cur_vgpu_10uv = target_vgpu;
		if (ops->delay_us != NULL) {
			ops->delay_us(ctx, mtk_pro7_volt_settle_us(old_v, target_vgpu));
		}
	}

	/* Phase 2: Program MMPLL_CON1 (transient UNIVPLL_D3 switch if POSDIV changes) */
	rc = ops->write_gpu_pll(ctx, con1, need_univ_switch);
	if (rc != 0) return rc;
	if (ops->delay_us != NULL) {
		ops->delay_us(ctx, MT6757_PLL_SETTLE_US);
	}
	st->cur_gpu_idx = want_gpu_idx;
	st->cur_gpu_posdiv = new_posdiv;

	/* Phase 3: Lower VGPU after lowering Mali freq (mode 2 only) */
	if (st->mode == MTK_PRO7_MODE_FULL_DVFS && target_vgpu < st->cur_vgpu_10uv) {
		uint32_t old_v = st->cur_vgpu_10uv;
		rc = ops->set_vgpu_10uv(ctx, target_vgpu);
		if (rc != 0) return rc;
		st->cur_vgpu_10uv = target_vgpu;
		if (ops->delay_us != NULL) {
			ops->delay_us(ctx, mtk_pro7_volt_settle_us(old_v, target_vgpu));
		}
	}

	return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_CPUFREQ_THERMAL_LOGIC_H */

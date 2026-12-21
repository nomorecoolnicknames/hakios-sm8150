/*
 * test_p7_03_cpufreq_thermal.c
 *
 * Comprehensive host C11 ASan+UBSan verification suite for Meizu PRO 7
 * (MT6757CD) CPUFreq, Mali MFGPLL/MMPLL, MT6355 Vproc/Vsram ordering,
 * THERM_CTRL calibration & 4-stage throttle hysteresis, and A53 busy_floor governor.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_cpufreq_thermal_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, ...) do {                                              \
	if (cond) {                                                            \
		g_pass++;                                                          \
	} else {                                                               \
		g_fail++;                                                          \
		fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__);             \
		fprintf(stderr, __VA_ARGS__);                                      \
		fprintf(stderr, "\n");                                             \
	}                                                                      \
} while (0)

/* =========================================================================
 * Mock Hardware Trace Recorder for Strict Safety & Ordering Verification
 * ========================================================================= */

typedef enum {
	EV_VSRAM = 1,
	EV_VPROC = 2,
	EV_VGPU  = 3,
	EV_CPU_PLL = 4,
	EV_CPU_CKDIV = 5,
	EV_GPU_PLL = 6,
	EV_DELAY = 7
} mock_ev_kind_t;

typedef struct {
	mock_ev_kind_t kind;
	uint32_t       arg0;
	uint32_t       arg1;
	uint32_t       vproc_at_ev;
	uint32_t       vsram_at_ev;
	uint32_t       vgpu_at_ev;
	uint32_t       ll_khz_at_ev;
	uint32_t       l_khz_at_ev;
	uint32_t       cci_khz_at_ev;
	uint32_t       gpu_khz_at_ev;
} mock_event_t;

#define MAX_EVENTS 512

typedef struct {
	uint32_t cur_vproc_10uv;
	uint32_t cur_vsram_10uv;
	uint32_t cur_vgpu_10uv;
	uint32_t cpu_con1[3];
	uint32_t cpu_ckdiv1[3];
	uint32_t gpu_con1;
	uint32_t pll_writes;
	uint32_t ckdiv_writes;
	uint32_t pmic_writes;
	uint32_t gpu_univ_switches;
	uint32_t total_delay_us;
	uint32_t n_events;
	mock_event_t events[MAX_EVENTS];
	bool     ordering_violation;
	bool     vsram_diff_violation;
} mock_hw_t;

static void
mock_record(mock_hw_t *m, mock_ev_kind_t kind, uint32_t a0, uint32_t a1)
{
	if (m->n_events < MAX_EVENTS) {
		mock_event_t *e = &m->events[m->n_events++];
		e->kind = kind;
		e->arg0 = a0;
		e->arg1 = a1;
		e->vproc_at_ev = m->cur_vproc_10uv;
		e->vsram_at_ev = m->cur_vsram_10uv;
		e->vgpu_at_ev  = m->cur_vgpu_10uv;
		e->ll_khz_at_ev  = mtk_pro7_decode_cpu_khz(m->cpu_con1[0], m->cpu_ckdiv1[0]);
		e->l_khz_at_ev   = mtk_pro7_decode_cpu_khz(m->cpu_con1[1], m->cpu_ckdiv1[1]);
		e->cci_khz_at_ev = mtk_pro7_decode_cpu_khz(m->cpu_con1[2], m->cpu_ckdiv1[2]);
		e->gpu_khz_at_ev = mtk_pro7_decode_gpu_khz(m->gpu_con1);
	}
}

static void
mock_check_vsram_window(mock_hw_t *m)
{
	/* Hardware rule: VSRAM >= VPROC (or within MAX_DIFF <= 300 mV) */
	if (m->cur_vsram_10uv < m->cur_vproc_10uv) {
		/* Allowed only when VPROC reaches max_vsram (1118.75mV == 1118.75mV) */
		m->vsram_diff_violation = true;
	}
	if (m->cur_vsram_10uv > m->cur_vproc_10uv + MT6757_MAX_DIFF_VSRAM_VPROC) {
		m->vsram_diff_violation = true;
	}
}

static int
mock_set_vsram(void *ctx, uint32_t v)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->cur_vsram_10uv = v;
	m->pmic_writes++;
	mock_check_vsram_window(m);
	mock_record(m, EV_VSRAM, v, 0U);
	return 0;
}

static int
mock_set_vproc(void *ctx, uint32_t v)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->cur_vproc_10uv = v;
	m->pmic_writes++;
	mock_check_vsram_window(m);
	mock_record(m, EV_VPROC, v, 0U);
	return 0;
}

static int
mock_set_vgpu(void *ctx, uint32_t v)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->cur_vgpu_10uv = v;
	m->pmic_writes++;
	mock_record(m, EV_VGPU, v, 0U);
	return 0;
}

static int
mock_write_cpu_pll(void *ctx, mtk_pro7_cpu_domain_t dom, uint32_t con1)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->cpu_con1[dom] = con1;
	m->pll_writes++;
	mock_record(m, EV_CPU_PLL, (uint32_t)dom, con1);
	return 0;
}

static int
mock_write_cpu_ckdiv1(void *ctx, mtk_pro7_cpu_domain_t dom, uint32_t ckdiv1)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->cpu_ckdiv1[dom] = ckdiv1;
	m->ckdiv_writes++;
	mock_record(m, EV_CPU_CKDIV, (uint32_t)dom, ckdiv1);
	return 0;
}

static int
mock_write_gpu_pll(void *ctx, uint32_t con1, bool switch_univ)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->gpu_con1 = con1;
	m->pll_writes++;
	if (switch_univ) m->gpu_univ_switches++;
	mock_record(m, EV_GPU_PLL, con1, switch_univ ? 1U : 0U);
	return 0;
}

static void
mock_delay(void *ctx, uint32_t us)
{
	mock_hw_t *m = (mock_hw_t *)ctx;
	m->total_delay_us += us;
	mock_record(m, EV_DELAY, us, 0U);
}

static const mtk_pro7_hw_ops_t mock_ops = {
	.set_vsram_10uv   = mock_set_vsram,
	.set_vproc_10uv   = mock_set_vproc,
	.set_vgpu_10uv    = mock_set_vgpu,
	.write_cpu_pll    = mock_write_cpu_pll,
	.write_cpu_ckdiv1 = mock_write_cpu_ckdiv1,
	.write_gpu_pll    = mock_write_gpu_pll,
	.delay_us         = mock_delay
};

static void
mock_init_from_state(mock_hw_t *m, const mtk_pro7_dvfs_state_t *st)
{
	uint32_t d;
	memset(m, 0, sizeof(*m));
	m->cur_vproc_10uv = st->cur_vproc_10uv;
	m->cur_vsram_10uv = st->cur_vsram_10uv;
	m->cur_vgpu_10uv  = st->cur_vgpu_10uv;
	for (d = 0U; d < MTK_PRO7_DOM_CPU_COUNT; d++) {
		const mtk_pro7_cpu_opp_t *o = &mtk_pro7_cpu_opp_table(st->segment, (mtk_pro7_cpu_domain_t)d)[st->cur_cpu_idx[d]];
		m->cpu_con1[d] = mtk_pro7_encode_cpu_con1(o->khz, o->pos_div, o->clk_div, true);
		m->cpu_ckdiv1[d] = mtk_pro7_clkdiv_to_ckdiv1(o->clk_div);
	}
	{
		const mtk_pro7_gpu_opp_t *g = &mtk_pro7_gpu_opp_table(st->segment)[st->cur_gpu_idx];
		m->gpu_con1 = mtk_pro7_encode_gpu_con1(g->khz, true);
	}
}

/* =========================================================================
 * Test 1: PCW / POSDIV / CKDIV1 Round-Trip Across EVERY MT6757CD OPP (<1 MHz)
 * ========================================================================= */
static void
test_pll_roundtrip_all_opps(void)
{
	mtk_pro7_segment_t segs[3] = { MTK_PRO7_SEG_FY, MTK_PRO7_SEG_FY2, MTK_PRO7_SEG_FY3 };
	uint32_t s, d, i;

	for (s = 0U; s < 3U; s++) {
		for (d = 0U; d < MTK_PRO7_DOM_CPU_COUNT; d++) {
			const mtk_pro7_cpu_opp_t *tbl = mtk_pro7_cpu_opp_table(segs[s], (mtk_pro7_cpu_domain_t)d);
			for (i = 0U; i < MT6757_CPU_OPP_COUNT; i++) {
				uint32_t con1 = mtk_pro7_encode_cpu_con1(tbl[i].khz, tbl[i].pos_div, tbl[i].clk_div, true);
				uint32_t ckdiv1 = mtk_pro7_clkdiv_to_ckdiv1(tbl[i].clk_div);
				uint32_t decoded = mtk_pro7_decode_cpu_khz(con1, ckdiv1);
				uint32_t vco = tbl[i].khz * (uint32_t)tbl[i].pos_div * (uint32_t)tbl[i].clk_div;
				uint32_t err = (decoded > tbl[i].khz) ? (decoded - tbl[i].khz) : (tbl[i].khz - decoded);

				CHECK((con1 & MT6757_PLL_CHG_BIT) != 0U, "CHG bit missing");
				CHECK(vco >= MT6757_VCO_MIN_KHZ && vco <= MT6757_VCO_MAX_KHZ,
				      "VCO %u kHz out of [1.5, 3.8] GHz for seg=%u dom=%u opp=%u", vco, s, d, i);
				CHECK(err == 0U,
				      "CPU roundtrip err=%u kHz (want %u got %u) seg=%u dom=%u opp=%u",
				      err, tbl[i].khz, decoded, s, d, i);
			}
		}

		/* Mali GPU OPPs (both MT6757 900 MHz and MT6757CD Kibo+ 1000 MHz) */
		{
			const mtk_pro7_gpu_opp_t *gtbl = mtk_pro7_gpu_opp_table(segs[s]);
			for (i = 0U; i < MT6757_GPU_OPP_COUNT; i++) {
				uint32_t con1 = mtk_pro7_encode_gpu_con1(gtbl[i].khz, true);
				uint32_t decoded = mtk_pro7_decode_gpu_khz(con1);
				uint8_t pos = mtk_pro7_gpu_posdiv_for_khz(gtbl[i].khz);
				uint32_t vco = gtbl[i].khz * (uint32_t)pos;
				uint32_t err = (decoded > gtbl[i].khz) ? (decoded - gtbl[i].khz) : (gtbl[i].khz - decoded);

				CHECK(vco >= MT6757_VCO_MIN_KHZ && vco <= MT6757_VCO_MAX_KHZ,
				      "GPU VCO %u kHz out of range for %u kHz", vco, gtbl[i].khz);
				CHECK(err < 1000U,
				      "GPU roundtrip err=%u kHz >= 1 MHz (want %u got %u)", err, gtbl[i].khz, decoded);
			}
		}
	}

	/* Spot-check exact canonical PCW bit values for 2340 MHz & 1638 MHz */
	CHECK((mtk_pro7_encode_cpu_con1(2340000U, 1U, 1U, true) & MT6757_PLL_PCW_MASK) == 0x168000U,
	      "2340 MHz PCW must be 90 << 14 = 0x168000");
	CHECK((mtk_pro7_encode_cpu_con1(1638000U, 1U, 1U, true) & MT6757_PLL_PCW_MASK) == 0x0FC000U,
	      "1638 MHz PCW must be 63 << 14 = 0x0FC000");

	/* MT6355 PMIC voltage round-trip across every OPP voltage */
	CHECK(mtk_pro7_pmic_val_to_vproc(mtk_pro7_vproc_to_pmic_val(107500U)) == 107500U, "1075mV Vproc roundtrip");
	CHECK(mtk_pro7_pmic_val_to_vproc(mtk_pro7_vproc_to_pmic_val(111875U)) == 111875U, "1118.75mV Vproc roundtrip");
	CHECK(mtk_pro7_pmic_val_to_vproc(mtk_pro7_vproc_to_pmic_val(60000U))  ==  60000U, "600mV Vproc roundtrip");
	CHECK(mtk_pro7_pmic_val_to_vsram(mtk_pro7_vsram_to_pmic_val(111875U)) == 111875U, "1118.75mV Vsram roundtrip");
	CHECK(mtk_pro7_pmic_val_to_vsram(mtk_pro7_vsram_to_pmic_val(85000U))  ==  85000U, "850mV Vsram roundtrip");
	CHECK(mtk_pro7_pmic_val_to_vgpu(mtk_pro7_vgpu_to_pmic_val(90000U))    ==  90000U, "900mV Vgpu roundtrip");
	CHECK(mtk_pro7_pmic_val_to_vgpu(mtk_pro7_vgpu_to_pmic_val(61250U))    ==  61250U, "612.5mV Vgpu roundtrip");

	/* PWRAP WACS2_CMD encoding verification (pwrap_hal.c:592-594) */
	CHECK(mtk_pro7_pwrap_encode_cmd(false, MT6355_REG_BUCK_VPROC11_CON1, 0U) == (((0x101CU >> 1) << 16)),
	      "PWRAP read cmd encoding");
	CHECK(mtk_pro7_pwrap_encode_cmd(true, MT6355_REG_BUCK_VPROC11_CON1, 0x6BU) == (0x80000000U | ((0x101CU >> 1) << 16) | 0x6BU),
	      "PWRAP write cmd encoding");

	/* Segment decoding (mtk_cpufreq.c:467-482) */
	CHECK(mtk_pro7_decode_segment(0U << 5, true) == MTK_PRO7_SEG_FY,  "seg 0 -> FY");
	CHECK(mtk_pro7_decode_segment(1U << 5, true) == MTK_PRO7_SEG_FY2, "seg 1 -> FY2");
	CHECK(mtk_pro7_decode_segment(3U << 5, true) == MTK_PRO7_SEG_FY3, "seg 3 + MT6355 -> FY3");
	CHECK(mtk_pro7_decode_segment(7U << 5, true) == MTK_PRO7_SEG_FY3, "seg 7 + MT6355 -> FY3");
	CHECK(mtk_pro7_decode_segment(3U << 5, false) == MTK_PRO7_SEG_FY2, "seg 3 no MT6355 -> FY2");
}

/* =========================================================================
 * Test 2: Mode 0 (DEFAULT) Strict 0-Write Safety Guarantee
 * ========================================================================= */
static void
test_mode0_zero_write_safety(void)
{
	mtk_pro7_dvfs_state_t st;
	mock_hw_t hw;
	int rc;

	memset(&st, 0, sizeof(st));
	st.mode = MTK_PRO7_MODE_READONLY;
	st.segment = MTK_PRO7_SEG_FY2;
	st.boot_vproc_10uv = 85000U;
	st.boot_vsram_10uv = 95000U;
	st.boot_vgpu_10uv  = 75000U;
	st.cur_vproc_10uv  = 85000U;
	st.cur_vsram_10uv  = 95000U;
	st.cur_vgpu_10uv   = 75000U;
	st.cur_cpu_idx[0] = 8U;
	st.cur_cpu_idx[1] = 8U;
	st.cur_cpu_idx[2] = 8U;
	st.cur_gpu_idx = 4U;
	st.cur_gpu_posdiv = 4U;

	mock_init_from_state(&hw, &st);

	rc = mtk_pro7_set_cpu_opps(&st, &mock_ops, &hw, 0U, 0U, 0U);
	CHECK(rc == 0, "mode 0 cpu call succeeds as no-op");
	rc = mtk_pro7_set_gpu_opp(&st, &mock_ops, &hw, 0U);
	CHECK(rc == 0, "mode 0 gpu call succeeds as no-op");
	CHECK(hw.pll_writes == 0U && hw.ckdiv_writes == 0U && hw.pmic_writes == 0U,
	      "mode 0 MUST perform ZERO writes (got pll=%u ckdiv=%u pmic=%u)",
	      hw.pll_writes, hw.ckdiv_writes, hw.pmic_writes);
	CHECK(mtk_pro7_ramp_vproc_vsram(&st, &mock_ops, &hw, 107500U) != 0,
	      "mode 0 direct ramp_vproc_vsram must fail hard interlock");
	CHECK(hw.pmic_writes == 0U, "mode 0 still 0 PMIC writes after interlock");
}

/* =========================================================================
 * Test 3: Mode 1 SAFE Voltage-Unchanged Ceiling (ZERO PMIC Writes!)
 * ========================================================================= */
static void
test_mode1_safe_voltage_ceiling(void)
{
	mtk_pro7_dvfs_state_t st;
	mock_hw_t hw;
	int rc;

	memset(&st, 0, sizeof(st));
	st.mode = MTK_PRO7_MODE_SAFE_NO_PMIC;
	st.segment = MTK_PRO7_SEG_FY2;
	st.boot_vproc_10uv = 85000U; /* 850 mV -> OPP7 (1183 LL / 1820 L / 702 CCI) */
	st.boot_vsram_10uv = 95000U;
	st.boot_vgpu_10uv  = 75000U; /* 750 mV -> GPU OPP3 (650 MHz on Kibo+) */
	st.cur_vproc_10uv  = 85000U;
	st.cur_vsram_10uv  = 95000U;
	st.cur_vgpu_10uv   = 75000U;
	st.cur_cpu_idx[0] = 12U;
	st.cur_cpu_idx[1] = 12U;
	st.cur_cpu_idx[2] = 12U;
	st.cur_gpu_idx = 6U;
	st.cur_gpu_posdiv = 8U;

	mock_init_from_state(&hw, &st);

	/* Request OPP 0 (2.34 GHz / 1075 mV): mode 1 MUST clamp to OPP 7 (850 mV)! */
	rc = mtk_pro7_set_cpu_opps(&st, &mock_ops, &hw, 0U, 0U, 0U);
	CHECK(rc == 0, "mode 1 cpu scale succeeded");
	CHECK(hw.pmic_writes == 0U, "mode 1 MUST perform ZERO PMIC writes (got %u)", hw.pmic_writes);
	CHECK(hw.pll_writes > 0U, "mode 1 scaled PLLs within safe boot Vproc");
	CHECK(st.cur_cpu_idx[MTK_PRO7_DOM_LL]  == 7U, "LL clamped to OPP7 (1183 MHz @ 850 mV), got %u", st.cur_cpu_idx[0]);
	CHECK(st.cur_cpu_idx[MTK_PRO7_DOM_L]   == 7U, "L clamped to OPP7 (1820 MHz @ 850 mV), got %u", st.cur_cpu_idx[1]);
	CHECK(st.cur_cpu_idx[MTK_PRO7_DOM_CCI] == 7U, "CCI clamped to OPP7 (702 MHz @ 850 mV), got %u", st.cur_cpu_idx[2]);
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[1], hw.cpu_ckdiv1[1]) == 1820000U,
	      "Cluster L programmed to exact 1820 MHz");

	/* Request GPU OPP 0 (1000 MHz / 900 mV): mode 1 MUST clamp to OPP 3 (650 MHz @ 750 mV)! */
	rc = mtk_pro7_set_gpu_opp(&st, &mock_ops, &hw, 0U);
	CHECK(rc == 0, "mode 1 gpu scale succeeded");
	CHECK(hw.pmic_writes == 0U, "mode 1 GPU MUST perform ZERO PMIC writes");
	CHECK(st.cur_gpu_idx == 3U, "GPU clamped to OPP3 (650 MHz @ 750 mV), got %u", st.cur_gpu_idx);
	CHECK(hw.gpu_univ_switches == 1U, "GPU posdiv 8->4 switched via UNIVPLL_D3");
	CHECK(mtk_pro7_ramp_vproc_vsram(&st, &mock_ops, &hw, 107500U) != 0,
	      "mode 1 direct ramp_vproc_vsram rejected");
}

/* =========================================================================
 * Test 4: Mode 2 Vproc-Before-Freq-UP & Freq-Down-Before-Vproc-DOWN Ordering
 * ========================================================================= */
static void
test_mode2_voltage_frequency_ordering(void)
{
	mtk_pro7_dvfs_state_t st;
	mock_hw_t hw;
	uint32_t i;
	uint32_t last_vproc_ev = 0U, first_pll_ev = 9999U;
	uint32_t last_pll_ev = 0U, first_vproc_ev = 9999U;
	int rc;

	memset(&st, 0, sizeof(st));
	st.mode = MTK_PRO7_MODE_FULL_DVFS;
	st.segment = MTK_PRO7_SEG_FY2;
	st.boot_vproc_10uv = 60000U;
	st.boot_vsram_10uv = 85000U;
	st.boot_vgpu_10uv  = 61250U;
	st.cur_vproc_10uv  = 60000U;
	st.cur_vsram_10uv  = 85000U;
	st.cur_vgpu_10uv   = 61250U;
	st.cur_cpu_idx[0] = 15U; /* 247 MHz LL */
	st.cur_cpu_idx[1] = 15U; /* 494 MHz L */
	st.cur_cpu_idx[2] = 15U; /* 195 MHz CCI */
	st.cur_gpu_idx = 7U;     /* 270 MHz GPU */
	st.cur_gpu_posdiv = 8U;

	mock_init_from_state(&hw, &st);

	/* 4a. Ramp ALL UP from idle (600 mV) -> full speed (1638/2340/1014 MHz @ 1075 mV) */
	rc = mtk_pro7_set_cpu_opps(&st, &mock_ops, &hw, 0U, 0U, 0U);
	CHECK(rc == 0, "mode 2 ramp UP succeeded");
	CHECK(!hw.vsram_diff_violation, "VSRAM-VPROC differential window never violated on UP");
	CHECK(st.cur_vproc_10uv == 107500U, "Vproc reached 1075 mV (got %u)", st.cur_vproc_10uv);
	CHECK(st.cur_vsram_10uv == 111875U, "Vsram capped cleanly at max 1118.75 mV (got %u)", st.cur_vsram_10uv);
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[0], hw.cpu_ckdiv1[0]) == 1638000U, "LL hit 1638 MHz");
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[1], hw.cpu_ckdiv1[1]) == 2340000U, "L hit 2340 MHz");
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[2], hw.cpu_ckdiv1[2]) == 1014000U, "CCI hit 1014 MHz");

	for (i = 0U; i < hw.n_events; i++) {
		if (hw.events[i].kind == EV_VPROC || hw.events[i].kind == EV_VSRAM) {
			last_vproc_ev = i;
		}
		if ((hw.events[i].kind == EV_CPU_PLL || hw.events[i].kind == EV_CPU_CKDIV) && i < first_pll_ev) {
			first_pll_ev = i;
		}
		/* Check no overspeed glitch during pos_div 2->1 transition on L */
		if (hw.events[i].kind == EV_CPU_PLL || hw.events[i].kind == EV_CPU_CKDIV) {
			CHECK(hw.events[i].l_khz_at_ev <= 2340000U,
			      "Cluster L transient overspeed %u kHz!", hw.events[i].l_khz_at_ev);
			CHECK(hw.events[i].ll_khz_at_ev <= 1638000U,
			      "Cluster LL transient overspeed %u kHz!", hw.events[i].ll_khz_at_ev);
			CHECK(hw.events[i].vproc_at_ev == 107500U,
			      "Vproc MUST already be 1075 mV before PLL write (was %u)", hw.events[i].vproc_at_ev);
		}
	}
	CHECK(last_vproc_ev < first_pll_ev,
	      "STRICT ORDERING UP: all PMIC writes (%u) must precede first PLL write (%u)",
	      last_vproc_ev, first_pll_ev);

	/* 4b. Ramp ALL DOWN from full speed (1075 mV) -> idle (600 mV) */
	hw.n_events = 0U;
	rc = mtk_pro7_set_cpu_opps(&st, &mock_ops, &hw, 15U, 15U, 15U);
	CHECK(rc == 0, "mode 2 ramp DOWN succeeded");
	CHECK(!hw.vsram_diff_violation, "VSRAM-VPROC differential window never violated on DOWN");
	CHECK(st.cur_vproc_10uv == 60000U, "Vproc returned to 600 mV");
	CHECK(st.cur_vsram_10uv == 85000U, "Vsram stayed >= MIN_VSRAM 850 mV");
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[1], hw.cpu_ckdiv1[1]) == 494000U, "L dropped to 494 MHz");

	for (i = 0U; i < hw.n_events; i++) {
		if (hw.events[i].kind == EV_CPU_PLL || hw.events[i].kind == EV_CPU_CKDIV) {
			last_pll_ev = i;
			CHECK(hw.events[i].vproc_at_ev == 107500U,
			      "Vproc must remain 1075 mV while PLLs ramp down (was %u)", hw.events[i].vproc_at_ev);
		}
		if ((hw.events[i].kind == EV_VPROC || hw.events[i].kind == EV_VSRAM) && i < first_vproc_ev) {
			first_vproc_ev = i;
		}
	}
	CHECK(last_pll_ev < first_vproc_ev,
	      "STRICT ORDERING DOWN: all PLL drops (%u) must precede first PMIC drop (%u)",
	      last_pll_ev, first_vproc_ev);

	/* 4c. Shared VPROC11 rail safety: L at OPP0 (1075mV), LL at OPP15 (600mV) -> Vproc stays 1075mV! */
	rc = mtk_pro7_set_cpu_opps(&st, &mock_ops, &hw, 15U, 0U, 15U);
	CHECK(rc == 0 && st.cur_vproc_10uv == 107500U,
	      "Shared VPROC11 tracks max(LL, L, CCI) = 1075 mV (got %u)", st.cur_vproc_10uv);

	/* 4d. Mali GPU mode 2 UP (270 -> 1000 MHz) & DOWN (1000 -> 270 MHz) ordering */
	hw.n_events = 0U;
	rc = mtk_pro7_set_gpu_opp(&st, &mock_ops, &hw, 0U);
	CHECK(rc == 0 && st.cur_vgpu_10uv == 90000U, "GPU ramped to 1000 MHz @ 900 mV");
	CHECK(hw.n_events >= 3U && hw.events[0].kind == EV_VGPU && hw.events[2].kind == EV_GPU_PLL,
	      "GPU UP: VGPU write precedes MMPLL_CON1 write");

	hw.n_events = 0U;
	rc = mtk_pro7_set_gpu_opp(&st, &mock_ops, &hw, 7U);
	CHECK(rc == 0 && st.cur_vgpu_10uv == 61250U, "GPU dropped to 270 MHz @ 612.5 mV");
	CHECK(hw.n_events >= 3U && hw.events[0].kind == EV_GPU_PLL && hw.events[2].kind == EV_VGPU,
	      "GPU DOWN: MMPLL_CON1 drop precedes VGPU drop");
}

/* =========================================================================
 * Test 5: Exact MT6757 Thermal Calibration Formula & 4-Bank Aggregation
 * ========================================================================= */
static void
test_mt6757_thermal_calibration(void)
{
	mtk_pro7_therm_cal_t cal;
	mtk_pro7_therm_sample_t samp;
	int32_t t_mc, raw_back;
	uint32_t w0, w1, w2;

	/* 5a. Uncalibrated defaults (adc_cali_en_t == 0) */
	mtk_pro7_therm_cal_init(&cal, 0U, 0U, 0U);
	CHECK(!cal.efuse_valid, "uncalibrated efuse flagged false");
	CHECK(cal.adc_ge_t == 512 && cal.adc_oe_t == 512 && cal.degc_cali == 40, "default cal constants");
	CHECK(cal.gain == 10000 && cal.oe == 0, "default gain=10000 oe=0");
	/* At room temp ADC=3610 (= 260 + 3350), temperature must equal DEGC_cali/2 = 20.0 C */
	t_mc = mtk_pro7_therm_raw_to_mc(&cal, 3610U, MTK_PRO7_TS_MCU1);
	CHECK(t_mc == 20000, "room temp raw=3610 -> expected 20000 mC, got %d", t_mc);
	/* At raw=3200 (hotter die, NTC lowers ADC): exact hand-verified 74500 mC (74.5 C) */
	t_mc = mtk_pro7_therm_raw_to_mc(&cal, 3200U, MTK_PRO7_TS_MCU2);
	CHECK(t_mc == 74500, "hot raw=3200 -> expected 74500 mC, got %d", t_mc);
	/* At raw=3098: ~88 C */
	t_mc = mtk_pro7_therm_raw_to_mc(&cal, 3098U, MTK_PRO7_TS_MCU2);
	CHECK(t_mc >= 87500 && t_mc <= 88500, "emergency raw=3098 -> ~88 C, got %d mC", t_mc);
	/* Raw 0 returns 0 */
	CHECK(mtk_pro7_therm_raw_to_mc(&cal, 0U, MTK_PRO7_TS_MCU1) == 0, "raw=0 returns 0");

	/* 5b. Calibrated non-TSMC eFuse (ID=1, O_SLOPE=12, sign=0, ge=530, oe=500, degc_cali=50=25C) */
	w0 = ((530U & 0x3FFU) << 22) | ((500U & 0x3FFU) << 12) | (1U << 9) | (280U & 0x1FFU);
	w1 = ((12U & 0x3FU) << 26) | ((270U & 0x1FFU) << 17) | ((275U & 0x1FFU) << 8) |
	     (0U << 7) | ((50U & 0x3FU) << 1) | 1U;
	w2 = ((290U & 0x1FFU) << 23) | ((265U & 0x1FFU) << 14) | ((285U & 0x1FFU) << 5);
	mtk_pro7_therm_cal_init(&cal, w0, w1, w2);
	CHECK(cal.efuse_valid, "calibrated efuse valid");
	CHECK(cal.o_slope == 12 && cal.id == 1 && cal.degc_cali == 50, "non-TSMC preserves o_slope=12");
	CHECK(cal.o_vts[0] == 270 && cal.o_vts[1] == 275 && cal.o_vts[2] == 280 &&
	      cal.o_vts[3] == 290 && cal.o_vts[4] == 285 && cal.o_vts[5] == 265,
	      "all 6 sensor eFuse offsets unpacked accurately");

	/* Round-trip: temp_mc -> raw -> temp_mc within <= 0.3 C across 25..100 C */
	{
		int32_t test_temps[5] = { 25000, 45000, 70000, 80000, 95000 };
		int k;
		for (k = 0; k < 5; k++) {
			raw_back = mtk_pro7_therm_mc_to_raw(&cal, test_temps[k], MTK_PRO7_TS_MCU2);
			t_mc = mtk_pro7_therm_raw_to_mc(&cal, (uint32_t)raw_back, MTK_PRO7_TS_MCU2);
			CHECK(abs(t_mc - test_temps[k]) <= 300,
			      "thermal roundtrip %d mC -> raw %d -> %d mC (err=%d)",
			      test_temps[k], raw_back, t_mc, abs(t_mc - test_temps[k]));
		}
	}

	/* 5c. TSMC ID=0 forces O_SLOPE=0 even when eFuse field is nonzero (mtk_tc.c:461-462) */
	w0 &= ~(1U << 9);
	mtk_pro7_therm_cal_init(&cal, w0, w1, w2);
	CHECK(cal.id == 0 && cal.o_slope == 0, "TSMC ID=0 zeroes O_SLOPE");

	/* 5d. eDataCorrector clamps corrupt out-of-range eFuse values */
	w0 = ((999U & 0x3FFU) << 22) | ((100U & 0x3FFU) << 12) | (510U & 0x1FFU);
	w1 = (0U << 1) | 1U; /* degc_cali=0 invalid, en=1 */
	mtk_pro7_therm_cal_init(&cal, w0, w1, 0U);
	CHECK(cal.adc_ge_t == 512 && cal.adc_oe_t == 512 && cal.degc_cali == 40 && cal.o_vts[2] == 260,
	      "corrupt efuse clamped by eDataCorrector");

	/* 5e. Multi-bank aggregation picks hottest across Bank0..Bank3 */
	mtk_pro7_therm_cal_init(&cal, 0U, 0U, 0U);
	mtk_pro7_therm_aggregate(&cal,
	    3400U,        /* Bank0 LL  (~48 C) */
	    3200U,        /* Bank1 L   (74.5 C) */
	    3450U, 3350U, /* Bank2 CCI */
	    3500U, 3150U, 3480U, /* Bank3 GPU (TS_MCU4 hottest ~81.1 C) */
	    &samp);
	CHECK(samp.valid_mask == 0x0FU, "all 4 thermal banks valid");
	CHECK(samp.cpu_l_mc == 74500, "Bank1 CPU-L = 74.5 C");
	CHECK(samp.cpu_mc == samp.cpu_l_mc, "CPU max = CPU-L");
	CHECK(samp.gpu_mc > 80000 && samp.hottest_mc == samp.gpu_mc, "GPU Bank3 hottest (>80 C)");
}

/* =========================================================================
 * Test 6: 4-Stage Thermal Throttle Hysteresis & Emergency Cap Enforcement
 * ========================================================================= */
static void
test_thermal_throttle_hysteresis(void)
{
	mtk_pro7_throttle_stage_t stg = MTK_PRO7_THROTTLE_NORMAL;
	mtk_pro7_dvfs_state_t dvfs;
	mock_hw_t hw;

	/* Escalation: 69 C -> 0, 70 C -> 1, 75 C -> 1, 80 C -> 2, 88 C -> 3 */
	stg = mtk_pro7_thermal_step_stage(stg, 69900);
	CHECK(stg == MTK_PRO7_THROTTLE_NORMAL && mtk_pro7_thermal_ios_level(stg) == 0, "69.9 C -> stage 0 / Normal");
	stg = mtk_pro7_thermal_step_stage(stg, 70000);
	CHECK(stg == MTK_PRO7_THROTTLE_WARM && mtk_pro7_thermal_ios_level(stg) == 1, "70.0 C -> stage 1 / Danger");
	stg = mtk_pro7_thermal_step_stage(stg, 75000);
	CHECK(stg == MTK_PRO7_THROTTLE_WARM, "75.0 C stays stage 1 (stepped down)");
	stg = mtk_pro7_thermal_step_stage(stg, 80000);
	CHECK(stg == MTK_PRO7_THROTTLE_HOT && mtk_pro7_thermal_ios_level(stg) == 1, "80.0 C -> stage 2 / Danger");
	stg = mtk_pro7_thermal_step_stage(stg, 88000);
	CHECK(stg == MTK_PRO7_THROTTLE_EMERGENCY && mtk_pro7_thermal_ios_level(stg) == 2, "88.0 C -> stage 3 / Critical");

	/* Hysteresis: must NOT drop at 84 C (needs <= 83 C) */
	stg = mtk_pro7_thermal_step_stage(stg, 84000);
	CHECK(stg == MTK_PRO7_THROTTLE_EMERGENCY, "84 C stays EMERGENCY (hysteresis)");
	stg = mtk_pro7_thermal_step_stage(stg, 83000);
	CHECK(stg == MTK_PRO7_THROTTLE_HOT, "83 C drops EMERGENCY -> HOT");
	stg = mtk_pro7_thermal_step_stage(stg, 76000);
	CHECK(stg == MTK_PRO7_THROTTLE_HOT, "76 C stays HOT (hysteresis)");
	stg = mtk_pro7_thermal_step_stage(stg, 75000);
	CHECK(stg == MTK_PRO7_THROTTLE_WARM, "75 C drops HOT -> WARM");
	stg = mtk_pro7_thermal_step_stage(stg, 66000);
	CHECK(stg == MTK_PRO7_THROTTLE_WARM, "66 C stays WARM (hysteresis)");
	stg = mtk_pro7_thermal_step_stage(stg, 65000);
	CHECK(stg == MTK_PRO7_THROTTLE_NORMAL, "65 C returns WARM -> NORMAL");

	/* Verify Mode 2 hardware caps for each stage on FY2 */
	memset(&dvfs, 0, sizeof(dvfs));
	dvfs.mode = MTK_PRO7_MODE_FULL_DVFS;
	dvfs.segment = MTK_PRO7_SEG_FY2;
	dvfs.cur_vproc_10uv = 107500U;
	dvfs.cur_vsram_10uv = 111875U;
	dvfs.cur_vgpu_10uv  = 90000U;
	dvfs.cur_cpu_idx[0] = 0U;
	dvfs.cur_cpu_idx[1] = 0U;
	dvfs.cur_cpu_idx[2] = 0U;
	dvfs.cur_gpu_idx = 0U;
	dvfs.cur_gpu_posdiv = 2U;
	mock_init_from_state(&hw, &dvfs);

	/* Stage 1 (70-79 C): cap L <= 1900 MHz (1820 MHz on FY2) */
	dvfs.thermal_stage = MTK_PRO7_THROTTLE_WARM;
	(void)mtk_pro7_set_cpu_opps(&dvfs, &mock_ops, &hw, 0U, 0U, 0U);
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[1], hw.cpu_ckdiv1[1]) <= 1900000U, "Stage 1 L <= 1.9 GHz");

	/* Stage 2 (80-87 C): cap L <= 1400 MHz (1261 MHz on FY2) */
	dvfs.thermal_stage = MTK_PRO7_THROTTLE_HOT;
	(void)mtk_pro7_set_cpu_opps(&dvfs, &mock_ops, &hw, 0U, 0U, 0U);
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[1], hw.cpu_ckdiv1[1]) <= 1400000U, "Stage 2 L <= 1.4 GHz");

	/* Stage 3 (>= 88 C): emergency floor L <= 900 MHz, Mali <= 310 MHz */
	dvfs.thermal_stage = MTK_PRO7_THROTTLE_EMERGENCY;
	(void)mtk_pro7_set_cpu_opps(&dvfs, &mock_ops, &hw, 0U, 0U, 0U);
	(void)mtk_pro7_set_gpu_opp(&dvfs, &mock_ops, &hw, 0U);
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[1], hw.cpu_ckdiv1[1]) <= 900000U, "Stage 3 L <= 0.9 GHz");
	CHECK(mtk_pro7_decode_cpu_khz(hw.cpu_con1[0], hw.cpu_ckdiv1[0]) <= 676000U, "Stage 3 LL <= 676 MHz");
	CHECK(mtk_pro7_decode_gpu_khz(hw.gpu_con1) <= 310000U, "Stage 3 Mali <= 310 MHz");
}

/* =========================================================================
 * Test 7: A53 busy_floor Governor (Instant 2.34 GHz Burst + Clean Idle Drop)
 * ========================================================================= */
static void
test_a53_busy_floor_governor(void)
{
	mtk_pro7_gov_cfg_t cfg;
	mtk_pro7_gov_state_t gst;
	uint32_t idx;

	mtk_pro7_gov_init(&cfg, &gst, 15U, 15U);

	/* SpringBoard / App launch spike (60% busy >= 55% busy_floor): instant OPP 0 (2.34 GHz)! */
	idx = mtk_pro7_gov_step_cluster(&cfg, &gst, MTK_PRO7_SEG_FY2, MTK_PRO7_DOM_L, 60U, 100ULL, 0U);
	CHECK(idx == 0U, "busy_floor burst must hit OPP0 (2.34 GHz) in 1 sample, got %u", idx);

	/* Idle samples: stays high during dwell_ms (250 ms), then drops cleanly to idle floor */
	idx = mtk_pro7_gov_step_cluster(&cfg, &gst, MTK_PRO7_SEG_FY2, MTK_PRO7_DOM_L, 2U, 200ULL, 0U);
	CHECK(idx == 0U, "dwell holds OPP0 at 200 ms");
	/* Feed enough low-load samples past dwell_ms so smoothed_x10 decays <= 12% */
	for (uint64_t t = 300ULL; t <= 1200ULL; t += 100ULL) {
		idx = mtk_pro7_gov_step_cluster(&cfg, &gst, MTK_PRO7_SEG_FY2, MTK_PRO7_DOM_L, 0U, t, 0U);
	}
	CHECK(idx == 15U, "sustained idle drops cleanly to OPP15 (494 MHz), got %u", idx);

	/* Touch boost hits OPP0 immediately even at 5% load */
	gst.boost_until_ms = 1600ULL;
	idx = mtk_pro7_gov_step_cluster(&cfg, &gst, MTK_PRO7_SEG_FY2, MTK_PRO7_DOM_L, 5U, 1300ULL, 0U);
	CHECK(idx == 0U, "touch boost hits OPP0 immediately");

	/* Display off forces minimum OPP immediately even during boost */
	gst.display_off = true;
	idx = mtk_pro7_gov_step_cluster(&cfg, &gst, MTK_PRO7_SEG_FY2, MTK_PRO7_DOM_L, 90U, 1400ULL, 0U);
	CHECK(idx == 15U, "display_off drops immediately to OPP15");

	/* CCI tracks fastest of LL/L */
	CHECK(mtk_pro7_gov_cci_idx(12U, 0U, 0U) == 0U, "CCI tracks Cluster L OPP0");
	CHECK(mtk_pro7_gov_cci_idx(10U, 14U, 4U) == 10U, "CCI tracks Cluster LL OPP10");
	CHECK(mtk_pro7_gov_cci_idx(0U, 0U, 7U) == 7U, "CCI respects thermal/mode ceiling OPP7");
}

int
main(void)
{
	test_pll_roundtrip_all_opps();
	test_mode0_zero_write_safety();
	test_mode1_safe_voltage_ceiling();
	test_mode2_voltage_frequency_ordering();
	test_mt6757_thermal_calibration();
	test_thermal_throttle_hysteresis();
	test_a53_busy_floor_governor();

	printf("P7-03 MT6757CD CPUFreq/Mali/Thermal test suite: %d passed, %d failed\n",
	       g_pass, g_fail);
	return (g_fail == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}

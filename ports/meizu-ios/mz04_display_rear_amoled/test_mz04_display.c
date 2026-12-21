/*
 * test_mz04_display.c
 *
 * Comprehensive host C11 ASan+UBSan verification suite for MZ04:
 *   - MediaTek Primary Display (OVL0, RDMA0, DISP_MUTEX, DSI0 Command/Video, Backlight)
 *   - Meizu PRO 7 Rear 1.91" AMOLED (RM67162 240x536 on DSI1 @ 0x14023000)
 *   - iOS StandBy / Dynamic Island / Selfie NV12 Renderer + Burn-In Protection
 *   - XNU-8796 driver entrypoints (mtk_meizu_fb.c & mtk_pro7_rear_amoled.c) & boot-arg gates
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_meizu_display_logic.h"

/* Forward declarations for test entrypoints in mtk_meizu_fb.c & mtk_pro7_rear_amoled.c */
extern void mtk_meizu_fb_reset_for_test(uint32_t meizu_fb,
                                        uint32_t meizu_fb_flip,
                                        uint32_t meizu_backlight,
                                        uint32_t meizu_fb_te,
                                        const mtk_disp_mmio_ops_t *mmio_override);
extern int  mtk_meizu_fb_init(uint64_t fb_phys, uint32_t width, uint32_t height,
                              uint32_t row_bytes, uint64_t vram_size);
extern int  mtk_meizu_fb_present(uint32_t next_phys_addr);
extern int  mtk_meizu_fb_vsync_irq(void);
extern int  mtk_meizu_fb_set_backlight(uint8_t level_0_255);
extern int  mtk_meizu_fb_set_hbm(int enable);
extern int  mtk_meizu_fb_set_lut(uint8_t lut_mode);
extern void mtk_meizu_fb_get_stats(mtk_rdma_vsync_state_t *vsync_out,
                                   uint64_t *present_out,
                                   uint32_t *front_pa_out);

extern void mtk_pro7_rear_reset_for_test(uint32_t rear_enable,
                                         uint32_t rear_init,
                                         uint32_t rear_te,
                                         uint32_t fake_pa0,
                                         uint32_t fake_pa1,
                                         const mtk_disp_mmio_ops_t *mmio_override);
extern int  mtk_pro7_rear_init(void);
extern int  mtk_pro7_rear_handle_ioctl(uint32_t cmd, void *data, const void *host_pixel_buf);
extern const uint16_t *mtk_pro7_rear_get_front_fb(void);

/* ============================================================================
 * Mock MMIO Bus with Full Register Store & Write Transaction Log
 * ============================================================================ */

#define MOCK_MAX_REGS 256
#define MOCK_MAX_LOG  2048

typedef struct {
	uint64_t addr;
	uint32_t val;
} mock_reg_t;

typedef struct {
	mock_reg_t regs[MOCK_MAX_REGS];
	size_t     reg_cnt;
	mock_reg_t log[MOCK_MAX_LOG];
	size_t     log_cnt;
	uint32_t   udelay_total_us;
	uint32_t   dsb_cnt;
	/* Optional countdown to simulate DSI_INTSTA.BUSY clearing after N polls */
	uint64_t   busy_addr;
	uint32_t   busy_polls_left;
} mock_mmio_t;

static void
mock_reset(mock_mmio_t *m)
{
	memset(m, 0, sizeof(*m));
}

static void
mock_set_reg(mock_mmio_t *m, uint64_t addr, uint32_t val)
{
	size_t i;
	for (i = 0; i < m->reg_cnt; i++) {
		if (m->regs[i].addr == addr) {
			m->regs[i].val = val;
			return;
		}
	}
	if (m->reg_cnt < MOCK_MAX_REGS) {
		m->regs[m->reg_cnt].addr = addr;
		m->regs[m->reg_cnt].val  = val;
		m->reg_cnt++;
	}
}

static uint32_t
mock_get_reg(const mock_mmio_t *m, uint64_t addr)
{
	size_t i;
	for (i = 0; i < m->reg_cnt; i++) {
		if (m->regs[i].addr == addr) {
			return m->regs[i].val;
		}
	}
	return 0U;
}

static uint32_t
mock_read32(void *ctx, uint64_t phys_addr)
{
	mock_mmio_t *m = (mock_mmio_t *)ctx;
	uint32_t v = mock_get_reg(m, phys_addr);
	if (phys_addr == m->busy_addr && m->busy_polls_left > 0U) {
		m->busy_polls_left--;
		return v | MTK_DSI_INTSTA_BUSY;
	}
	return v;
}

static void
mock_write32(void *ctx, uint64_t phys_addr, uint32_t val)
{
	mock_mmio_t *m = (mock_mmio_t *)ctx;
	/* Emulate MediaTek RDMA_INT_STATUS W0C (~status clears bits) */
	if (phys_addr == MT6757_DISP_RDMA0_BASE + MTK_RDMA_INT_STATUS ||
	    phys_addr == MT6797_DISP_RDMA0_BASE + MTK_RDMA_INT_STATUS) {
		uint32_t cur = mock_get_reg(m, phys_addr);
		mock_set_reg(m, phys_addr, cur & val);
	} else {
		mock_set_reg(m, phys_addr, val);
	}
	if (m->log_cnt < MOCK_MAX_LOG) {
		m->log[m->log_cnt].addr = phys_addr;
		m->log[m->log_cnt].val  = val;
		m->log_cnt++;
	}
}

static void
mock_udelay(void *ctx, uint32_t us)
{
	mock_mmio_t *m = (mock_mmio_t *)ctx;
	m->udelay_total_us += us;
}

static void
mock_dsb(void *ctx)
{
	mock_mmio_t *m = (mock_mmio_t *)ctx;
	m->dsb_cnt++;
}

static mtk_disp_mmio_ops_t
mock_make_ops(mock_mmio_t *m)
{
	mtk_disp_mmio_ops_t ops;
	ops.ctx     = m;
	ops.read32  = mock_read32;
	ops.write32 = mock_write32;
	ops.udelay  = mock_udelay;
	ops.dsb     = mock_dsb;
	return ops;
}

/* ============================================================================
 * Minimal Test Harness
 * ============================================================================ */

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

/* ============================================================================
 * Test Cases
 * ============================================================================ */

static void
test_soc_profiles_and_stride(void)
{
	mtk_soc_disp_profile_t pro7 = mtk_disp_get_soc_profile(MTK_SOC_MT6757_PRO7);
	mtk_soc_disp_profile_t mx6  = mtk_disp_get_soc_profile(MTK_SOC_MT6797_MX6);

	/* DTB-verified PRO 7 (MT6757CD) addresses & IRQs */
	CHECK(pro7.ovl0_base     == 0x1400B000ULL);
	CHECK(pro7.ovl1_base     == 0x1400C000ULL);
	CHECK(pro7.ovl0_2l_base  == 0x1400D000ULL);
	CHECK(pro7.rdma0_base    == 0x1400F000ULL);
	CHECK(pro7.rdma1_base    == 0x14010000ULL);
	CHECK(pro7.dsi0_base     == 0x14022000ULL);
	CHECK(pro7.dsi1_base     == 0x14023000ULL);
	CHECK(pro7.mutex_base    == 0x14025000ULL);
	CHECK(pro7.disp_pwm_base == 0x1100E000ULL);
	CHECK(pro7.irq_rdma0     == 0xC0U);
	CHECK(pro7.irq_dsi0      == 0xD2U);
	CHECK(pro7.irq_dsi1      == 0xD3U);
	CHECK(pro7.primary_dsi_mode == MTK_DSI_MODE_CMD);
	CHECK(pro7.primary_bl_type  == MTK_BL_TYPE_DCS_0X51);
	CHECK(pro7.has_rear_amoled  == true);
	CHECK(pro7.mutex_v2_split_mod == true);

	/* DTB-verified MX6 (MT6797) addresses & IRQs */
	CHECK(mx6.ovl0_base     == 0x1400B000ULL);
	CHECK(mx6.rdma0_base    == 0x1400F000ULL);
	CHECK(mx6.dsi0_base     == 0x1401C000ULL);
	CHECK(mx6.mutex_base    == 0x1401F000ULL);
	CHECK(mx6.disp_pwm_base == 0x1100F000ULL);
	CHECK(mx6.irq_rdma0     == 0xD9U);
	CHECK(mx6.primary_dsi_mode == MTK_DSI_MODE_BURST_VDO);
	CHECK(mx6.primary_bl_type  == MTK_BL_TYPE_DISP_PWM);
	CHECK(mx6.has_rear_amoled  == false);
	CHECK(mx6.mutex_v2_split_mod == false);

	/* 32-pixel alignment stride check: 1080 -> 1088 * 4 = 4352 B */
	CHECK(mtk_disp_stride_align32(1080U, 4U) == 4352U);
	CHECK(mtk_disp_stride_align32(240U, 2U)  == 512U);
	CHECK(mtk_disp_stride_align32(256U, 4U)  == 1024U);
	/* Two 4352x1920 frames fit easily inside stock 0x17bb000 VRAM */
	CHECK(2ULL * (uint64_t)MEIZU_PRIMARY_STRIDE_32 * MEIZU_PRIMARY_HEIGHT < MEIZU_STOCK_VRAM_SIZE);
}

static void
test_ovl0_alpha_clear_and_flip(void)
{
	mock_mmio_t m;
	mtk_disp_mmio_ops_t ops;
	uint32_t after;

	mock_reset(&m);
	ops = mock_make_ops(&m);

	/* Simulate LK leaving OVL0_L0_CON with BGRA8888 (CFMT=2), AEN=1, alpha=0x80 */
	mock_set_reg(&m, MT6757_DISP_OVL0_BASE + MTK_OVL_L0_CON,
	             (MTK_OVL_CFMT_BGRA8888 << MTK_OVL_LCON_CFMT_SHIFT) |
	             MTK_OVL_LCON_CLRFMT_MAN | MTK_OVL_LCON_AEN | 0x80U);

	after = mtk_ovl_clear_layer_alpha(&ops, MT6757_DISP_OVL0_BASE, 0U);
	CHECK((after & MTK_OVL_LCON_AEN) == 0U);
	CHECK((after & MTK_OVL_LCON_ALPHA_MASK) == 0xFFU);
	CHECK(((after & MTK_OVL_LCON_CFMT_MASK) >> MTK_OVL_LCON_CFMT_SHIFT) == MTK_OVL_CFMT_BGRA8888);
	CHECK((after & MTK_OVL_LCON_CLRFMT_MAN) != 0U);
	CHECK(mock_get_reg(&m, MT6757_DISP_OVL0_BASE + MTK_OVL_L0_CON) == after);

	/* Double-buffered OVL_L0_ADDR (0xF40) flip */
	mtk_ovl_flip_layer0_addr(&ops, MT6757_DISP_OVL0_BASE, 0x79800000U);
	CHECK(mock_get_reg(&m, MT6757_DISP_OVL0_BASE + MTK_OVL_L0_ADDR) == 0x79800000U);
	CHECK(m.dsb_cnt >= 2U);
}

static void
test_dsi_cmdq_packet_encoding(void)
{
	uint32_t words[8];
	uint32_t n;
	uint8_t  bl = 0xB4U;
	uint8_t  caset[4] = { 0x00U, 0x00U, 0x00U, 0xEFU }; /* 0..239 */
	uint8_t  page = 0x04U;

	/* DCS 0x51 brightness (1 param, cmd < 0xB0 -> Short1 Data_ID=0x15) */
	n = mtk_dsi_encode_cmdq_packet(0x51U, &bl, 1U, words, 8U);
	CHECK(n == 1U);
	CHECK(words[0] == 0xB4511500U); /* Data1=0xB4, Data0=0x51, Data_ID=0x15, CONFG=0x00 */

	/* DCS 0x11 Sleep Out (0 params, cmd < 0xB0 -> Short0 Data_ID=0x05) */
	n = mtk_dsi_encode_cmdq_packet(0x11U, NULL, 0U, words, 8U);
	CHECK(n == 1U);
	CHECK(words[0] == 0x00110500U);

	/* RM67162 vendor page switch 0xFE 0x04 (cmd >= 0xB0 -> Generic Short2 Data_ID=0x23) */
	n = mtk_dsi_encode_cmdq_packet(0xFEU, &page, 1U, words, 8U);
	CHECK(n == 1U);
	CHECK(words[0] == 0x04FE2300U);

	/* CASET 0x2A (4 params -> Long packet Data_ID=0x39, WC=5, 3 words, matches lcm_update!) */
	n = mtk_dsi_encode_cmdq_packet(0x2AU, caset, 4U, words, 8U);
	CHECK(n == 3U);
	CHECK(words[0] == 0x00053902U);
	CHECK(words[1] == 0x0000002AU);
	CHECK(words[2] == 0x000000EFU);

	/* Invalid inputs rejected */
	CHECK(mtk_dsi_encode_cmdq_packet(0x51U, NULL, 1U, words, 8U) == 0U);
	CHECK(mtk_dsi_encode_cmdq_packet(0x2AU, caset, 4U, words, 2U) == 0U);
}

static void
test_cmd_mode_dsi0_mutex_and_te_sequence(void)
{
	mock_mmio_t m;
	mtk_disp_mmio_ops_t ops;
	mtk_soc_disp_profile_t pro7 = mtk_disp_get_soc_profile(MTK_SOC_MT6757_PRO7);
	bool ok;
	int  idx_cmdq = -1, idx_cmdq_sz = -1, idx_mutex_en = -1, idx_start0 = -1, idx_start1 = -1;
	size_t i;

	mock_reset(&m);
	ops = mock_make_ops(&m);

	/* Simulate DSI0 busy for 3 polls before clearing */
	m.busy_addr       = pro7.dsi0_base + MTK_DSI_INTSTA;
	m.busy_polls_left = 3U;

	ok = mtk_dsi_cmd_mode_flush(&ops, &pro7, 0U, pro7.dsi0_base, true);
	CHECK(ok == true);
	CHECK(m.busy_polls_left == 0U);
	CHECK(m.udelay_total_us == 15U); /* 3 polls * 5 us */

	/* Verify exact hardware ordering: CMDQ[0] -> CMDQ_SIZE=1 -> MUTEX0_EN=1 -> DSI_START 0 -> 1 */
	for (i = 0; i < m.log_cnt; i++) {
		if (m.log[i].addr == pro7.dsi0_base + MTK_DSI_CMDQ_ENTRY(0U) &&
		    m.log[i].val  == MTK_DSI_CMDQ_RAMWR_TE_WORD) {
			idx_cmdq = (int)i;
		}
		if (m.log[i].addr == pro7.dsi0_base + MTK_DSI_CMDQ_SIZE && m.log[i].val == 1U) {
			idx_cmdq_sz = (int)i;
		}
		if (m.log[i].addr == pro7.mutex_base + MTK_MUTEX_EN(0U) && m.log[i].val == 1U) {
			idx_mutex_en = (int)i;
		}
		if (m.log[i].addr == pro7.dsi0_base + MTK_DSI_START && m.log[i].val == 0U) {
			idx_start0 = (int)i;
		}
		if (m.log[i].addr == pro7.dsi0_base + MTK_DSI_START && m.log[i].val == 1U) {
			idx_start1 = (int)i;
		}
	}

	CHECK(idx_cmdq >= 0);
	CHECK(idx_cmdq_sz > idx_cmdq);
	CHECK(idx_mutex_en > idx_cmdq_sz);
	CHECK(idx_start0 > idx_mutex_en);
	CHECK(idx_start1 > idx_start0);
	CHECK((mock_get_reg(&m, pro7.dsi0_base + MTK_DSI_TXRX_CTRL) & MTK_DSI_TXRX_EXT_TE_EN) != 0U);
}

static void
test_backlight_pro7_dcs_and_mx6_pwm(void)
{
	mock_mmio_t m;
	mtk_disp_mmio_ops_t ops;
	mtk_soc_disp_profile_t pro7 = mtk_disp_get_soc_profile(MTK_SOC_MT6757_PRO7);
	mtk_soc_disp_profile_t mx6  = mtk_disp_get_soc_profile(MTK_SOC_MT6797_MX6);

	/* PRO 7: DCS 0x51 over DSI0 + HBM 0x53 + LUT 0x57 */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	CHECK(mtk_primary_set_backlight(&ops, &pro7, 200U) == true);
	CHECK(mock_get_reg(&m, pro7.dsi0_base + MTK_DSI_CMDQ_ENTRY(0U)) == 0xC8511500U);
	CHECK(mtk_pro7_d53g_set_hbm(&ops, pro7.dsi0_base, true) == true);
	CHECK(mock_get_reg(&m, pro7.dsi0_base + MTK_DSI_CMDQ_ENTRY(0U)) == 0xE0531500U);
	CHECK(mtk_pro7_d53g_set_lut(&ops, pro7.dsi0_base, 1U) == true); /* sRGB = 0x4C */
	CHECK(mock_get_reg(&m, pro7.dsi0_base + MTK_DSI_CMDQ_ENTRY(0U)) == 0x4C571500U);

	/* MX6: DISP_PWM @ 0x1100f000 with 10-bit duty and COMMIT 1->0 pulse */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	CHECK(mtk_primary_set_backlight(&ops, &mx6, 255U) == true);
	CHECK(mock_get_reg(&m, mx6.disp_pwm_base + MTK_DISP_PWM_EN) == 1U);
	CHECK(mock_get_reg(&m, mx6.disp_pwm_base + MTK_DISP_PWM_CON_1) == ((1023U << 16) | 1023U));
	CHECK(mock_get_reg(&m, mx6.disp_pwm_base + MTK_DISP_PWM_COMMIT) == 0U);
	CHECK(mtk_primary_set_backlight(&ops, &mx6, 0U) == true);
	CHECK(mock_get_reg(&m, mx6.disp_pwm_base + MTK_DISP_PWM_EN) == 0U);
}

static void
test_rdma0_vsync_irq_w0c(void)
{
	mock_mmio_t m;
	mtk_disp_mmio_ops_t ops;
	mtk_rdma_vsync_state_t st;

	mock_reset(&m);
	memset(&st, 0, sizeof(st));
	ops = mock_make_ops(&m);

	mtk_rdma_enable_vsync_irq(&ops, MT6757_DISP_RDMA0_BASE, true);
	CHECK((mock_get_reg(&m, MT6757_DISP_RDMA0_BASE + MTK_RDMA_INT_ENABLE) & MTK_RDMA_INT_FRAME_END) != 0U);

	/* Raise FRAME_START + FRAME_END */
	mock_set_reg(&m, MT6757_DISP_RDMA0_BASE + MTK_RDMA_INT_STATUS,
	             MTK_RDMA_INT_FRAME_START | MTK_RDMA_INT_FRAME_END);
	CHECK(mtk_rdma_handle_irq(&ops, MT6757_DISP_RDMA0_BASE, 16666667ULL, &st) == true);
	CHECK(st.vsync_count == 1ULL);
	CHECK(st.frame_start_count == 1ULL);
	CHECK(st.last_vsync_ns == 16666667ULL);
	/* W0C (~status) cleared all asserted bits */
	CHECK(mock_get_reg(&m, MT6757_DISP_RDMA0_BASE + MTK_RDMA_INT_STATUS) == 0U);

	/* Underflow without FRAME_END returns false but increments error counter */
	mock_set_reg(&m, MT6757_DISP_RDMA0_BASE + MTK_RDMA_INT_STATUS, MTK_RDMA_INT_FIFO_UNDERFLOW);
	CHECK(mtk_rdma_handle_irq(&ops, MT6757_DISP_RDMA0_BASE, 33333333ULL, &st) == false);
	CHECK(st.underflow_count == 1ULL);
	CHECK(mock_get_reg(&m, MT6757_DISP_RDMA0_BASE + MTK_RDMA_INT_STATUS) == 0U);
}

static void
test_rm67162_rear_panel_tables_and_dsi1_present(void)
{
	mock_mmio_t m;
	mtk_disp_mmio_ops_t ops;
	mtk_soc_disp_profile_t pro7 = mtk_disp_get_soc_profile(MTK_SOC_MT6757_PRO7);
	uint8_t applied = 0U;

	/* Verify exact 19-entry stock RM67162 init table & 121ms Sleep Out delay */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	CHECK(mtk_rm67162_init(&ops, pro7.dsi1_base) == true);
	CHECK(m.udelay_total_us == 121000U);
	/* Last command pushed before END is Display On (0x29, 0 params -> 0x00290500) */
	CHECK(mock_get_reg(&m, pro7.dsi1_base + MTK_DSI_CMDQ_ENTRY(0U)) == 0x00290500U);

	/* Brightness clamping [10, 255] + 0 off */
	CHECK(mtk_rm67162_set_brightness(&ops, pro7.dsi1_base, 3U, &applied) == true);
	CHECK(applied == 10U);
	CHECK(mock_get_reg(&m, pro7.dsi1_base + MTK_DSI_CMDQ_ENTRY(0U)) == 0x0A511500U);
	CHECK(mtk_rm67162_set_brightness(&ops, pro7.dsi1_base, 999U, &applied) == true);
	CHECK(applied == 255U);
	CHECK(mock_get_reg(&m, pro7.dsi1_base + MTK_DSI_CMDQ_ENTRY(0U)) == 0xFF511500U);
	CHECK(mtk_rm67162_set_brightness(&ops, pro7.dsi1_base, 0U, &applied) == true);
	CHECK(applied == 0U);

	/* Present 240x536 RGB565 frame on OVL1 -> RDMA1 -> DSI1 via MUTEX1 */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	CHECK(mtk_rm67162_present_frame(&ops, &pro7, 0x7A000000U, true, false) == true);
	CHECK(mock_get_reg(&m, pro7.ovl1_base + MTK_OVL_L0_ADDR) == 0x7A000000U);
	CHECK(mock_get_reg(&m, pro7.ovl1_base + MTK_OVL_L0_PITCH) == 480U);
	CHECK(mock_get_reg(&m, pro7.ovl1_base + MTK_OVL_ROI_SIZE) == ((536U << 16) | 240U));
	CHECK(mock_get_reg(&m, pro7.mutex_base + MT6757_MUTEX_MOD0(1U)) ==
	      (MT6757_MUTEX_MOD0_OVL1 | MT6757_MUTEX_MOD0_RDMA1));
	CHECK(mock_get_reg(&m, pro7.mutex_base + MT6757_MUTEX_MOD1(1U)) == MT6757_MUTEX_MOD1_DSI1);
	CHECK(mock_get_reg(&m, pro7.dsi1_base + MTK_DSI_CMDQ_ENTRY(0U)) == MTK_DSI_CMDQ_RAMWR_WORD);
	CHECK(mock_get_reg(&m, pro7.dsi1_base + MTK_DSI_START) == 1U);

	/* Suspend pushes 0xFE 0x00, 0x28, 0x10 + 121ms delay */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	CHECK(mtk_rm67162_suspend(&ops, pro7.dsi1_base) == true);
	CHECK(m.udelay_total_us == 121000U);
	CHECK(mock_get_reg(&m, pro7.dsi1_base + MTK_DSI_CMDQ_ENTRY(0U)) == 0x00100500U);
}

static void
test_rear_renderer_standby_selfie_and_burnin(void)
{
	static uint16_t fb[MEIZU_REAR_PIXELS];
	static uint16_t fb_shifted[MEIZU_REAR_PIXELS];
	uint16_t patch[4];
	uint32_t bgra_patch[2];
	uint8_t  y_plane[16 * 16];
	uint8_t  uv_plane[16 * 8];
	mtk_rear_canvas_t c = { fb, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
	mtk_rear_canvas_t c2 = { fb_shifted, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT };
	meizu_rear_standby_req_t req;
	mtk_rear_burnin_pm_t pm;
	uint32_t nonzero = 0U, diffs = 0U, i;

	/* RGB565 rotation & clipping check */
	mtk_rear_clear(&c, 0U);
	patch[0] = 0xF800U; /* red */
	patch[1] = 0x07E0U; /* green */
	patch[2] = 0x001FU; /* blue */
	patch[3] = 0xFFFFU; /* white */
	mtk_rear_blit_rgb565(&c, patch, 2U, 2U, 2U, 10, 20, MEIZU_REAR_ROT_90);
	/* ROT_90: (sx=0,sy=0)->(x+1,y+0), (sx=1,sy=0)->(x+1,y+1), (sx=0,sy=1)->(x+0,y+0) */
	CHECK(fb[20U * 240U + 11U] == 0xF800U);
	CHECK(fb[21U * 240U + 11U] == 0x07E0U);
	CHECK(fb[20U * 240U + 10U] == 0x001FU);
	CHECK(fb[21U * 240U + 10U] == 0xFFFFU);

	/* BGRA8888 -> RGB565 blit */
	bgra_patch[0] = 0xFFFF0000U; /* pure red in BGRA8888 (R=0xFF at bits 23:16) */
	bgra_patch[1] = 0xFF0000FFU; /* pure blue */
	mtk_rear_blit_bgra8888(&c, bgra_patch, 2U, 1U, 2U, 0, 0, MEIZU_REAR_ROT_0);
	CHECK(fb[0] == 0xF800U);
	CHECK(fb[1] == 0x001FU);

	/* StandBy Clock + Battery + Dynamic Island + Pixel-Shift verification */
	memset(&req, 0, sizeof(req));
	req.mode        = MEIZU_STANDBY_CLOCK;
	req.hour        = 9U;
	req.minute      = 41U;
	req.second      = 0U;
	req.battery_pct = 85U;
	req.charging    = 1U;
	req.tick        = 0U;
	snprintf(req.date_str, sizeof(req.date_str), "MON DEC 21");
	mtk_rear_render_standby(&c, &req, NULL, NULL, 0U, 0U);
	for (i = 0U; i < MEIZU_REAR_PIXELS; i++) {
		if (fb[i] != 0U) nonzero++;
	}
	CHECK(nonzero > 4000U); /* visible clock + pill + battery */
	CHECK(mtk_rear_compute_apl(&c) < 80U); /* AMOLED dark efficiency */

	/* Advance tick by 20 -> orbit shifts pixels to prevent static burn-in */
	req.tick = 20U;
	mtk_rear_render_standby(&c2, &req, NULL, NULL, 0U, 0U);
	for (i = 0U; i < MEIZU_REAR_PIXELS; i++) {
		if (fb[i] != fb_shifted[i]) diffs++;
	}
	CHECK(diffs > 2000U);

	/* Selfie NV12 viewfinder blit with horizontal mirror */
	memset(y_plane, 200, sizeof(y_plane));
	memset(uv_plane, 128, sizeof(uv_plane));
	/* Make left half of source dark, right half bright -> mirrored should have left bright! */
	for (i = 0U; i < 16U; i++) {
		memset(&y_plane[i * 16U], 20, 8U);
	}
	req.mode          = MEIZU_STANDBY_SELFIE;
	req.countdown_sec = 3U;
	req.tick          = 0U;
	mtk_rear_render_standby(&c, &req, y_plane, uv_plane, 16U, 16U);
	/* Sample left vs right side inside mirrored 212x288 viewfinder (x=14..225, y=88..375) */
	{
		uint16_t left_px  = fb[120U * 240U + 30U];
		uint16_t right_px = fb[120U * 240U + 200U];
		CHECK(left_px > right_px); /* mirrored! */
	}

	/* Burn-in idle power manager & APL limiter */
	mtk_rear_burnin_pm_init(&pm, 220U);
	CHECK(mtk_rear_burnin_pm_step(&pm, 0U, 50U)  == MEIZU_REAR_POWER_ON);
	CHECK(pm.effective_bl == 220U);
	CHECK(mtk_rear_burnin_pm_step(&pm, 5U, 200U) == MEIZU_REAR_POWER_ON);
	CHECK(pm.effective_bl == 180U); /* APL > 140 capped brightness to 180 */
	CHECK(mtk_rear_burnin_pm_step(&pm, 20U, 30U) == MEIZU_REAR_POWER_IDLE_DIM);
	CHECK(pm.effective_bl == 20U);
	CHECK(mtk_rear_burnin_pm_step(&pm, 50U, 30U) == MEIZU_REAR_POWER_OFF);
	CHECK(pm.effective_bl == 0U);
}

static void
test_bootarg_safety_gates_and_xnu_drivers(void)
{
	mock_mmio_t m;
	mtk_disp_mmio_ops_t ops;
	mtk_rdma_vsync_state_t vs;
	uint64_t pres = 0ULL;
	uint32_t fpa  = 0U;
	meizu_rear_info_t info;
	meizu_rear_standby_req_t sreq;
	uint32_t val;

	/* 1. Primary FB driver with meizu_fb=0 MUST do ZERO MMIO writes! */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	mtk_meizu_fb_reset_for_test(0U, 1U, 1U, 1U, &ops);
	CHECK(mtk_meizu_fb_init(0x78000000ULL, 1080U, 1920U, 4352U, MEIZU_STOCK_VRAM_SIZE) == 0);
	CHECK(mtk_meizu_fb_present(0U) == 0);
	CHECK(mtk_meizu_fb_set_backlight(128U) == 0);
	CHECK(mtk_meizu_fb_vsync_irq() == 0);
	CHECK(m.log_cnt == 0U);

	/* 2. Primary FB driver with meizu_fb=1 (PRO 7 CMD mode), flip=1, backlight=1 */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	mock_set_reg(&m, MT6757_DISP_OVL0_BASE + MTK_OVL_L0_CON, MTK_OVL_LCON_AEN | 0x2000U);
	mtk_meizu_fb_reset_for_test(1U, 1U, 1U, 1U, &ops);
	CHECK(mtk_meizu_fb_init(0x78000000ULL, 1080U, 1920U, 4352U, MEIZU_STOCK_VRAM_SIZE) == 0);
	CHECK((mock_get_reg(&m, MT6757_DISP_OVL0_BASE + MTK_OVL_L0_CON) & MTK_OVL_LCON_AEN) == 0U);
	CHECK(mtk_meizu_fb_present(0U) == 0);
	mtk_meizu_fb_get_stats(&vs, &pres, &fpa);
	CHECK(pres == 1ULL);
	CHECK(fpa == 0x78000000U + 4352U * 1920U); /* flipped to buffer 1 */
	CHECK(mock_get_reg(&m, MT6757_DSI0_BASE + MTK_DSI_CMDQ_ENTRY(0U)) == MTK_DSI_CMDQ_RAMWR_TE_WORD);
	CHECK(mtk_meizu_fb_set_backlight(180U) == 0);
	CHECK(mock_get_reg(&m, MT6757_DSI0_BASE + MTK_DSI_CMDQ_ENTRY(0U)) == 0xB4511500U);
	CHECK(mtk_meizu_fb_set_hbm(1) == 0);
	CHECK(mtk_meizu_fb_set_lut(3U) == 0);
	mock_set_reg(&m, MT6757_DISP_RDMA0_BASE + MTK_RDMA_INT_STATUS, MTK_RDMA_INT_FRAME_END);
	CHECK(mtk_meizu_fb_vsync_irq() == 1);
	mtk_meizu_fb_get_stats(&vs, &pres, &fpa);
	CHECK(vs.vsync_count == 1ULL);

	/* 3. Rear AMOLED driver with meizu_rear_amoled=0 MUST do ZERO MMIO writes! */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	mtk_pro7_rear_reset_for_test(0U, 1U, 0U, 0x7A000000U, 0x7A080000U, &ops);
	CHECK(mtk_pro7_rear_init() == 0);
	memset(&sreq, 0, sizeof(sreq));
	sreq.hour = 10U; sreq.minute = 15U; sreq.battery_pct = 90U;
	CHECK(mtk_pro7_rear_handle_ioctl(MEIZU_REAR_IOC_DRAW_STANDBY, &sreq, NULL) == 0);
	val = 200U;
	CHECK(mtk_pro7_rear_handle_ioctl(MEIZU_REAR_IOC_SET_BRIGHTNESS, &val, NULL) == 0);
	val = MEIZU_REAR_POWER_OFF;
	CHECK(mtk_pro7_rear_handle_ioctl(MEIZU_REAR_IOC_SET_POWER, &val, NULL) == 0);
	CHECK(m.log_cnt == 0U); /* ZERO hardware register writes! */

	/* 4. Rear AMOLED driver with meizu_rear_amoled=1, init=1 drives OVL1/MUTEX1/DSI1 */
	mock_reset(&m);
	ops = mock_make_ops(&m);
	mtk_pro7_rear_reset_for_test(1U, 1U, 0U, 0x7A000000U, 0x7A080000U, &ops);
	CHECK(mtk_pro7_rear_init() == 0);
	CHECK(mtk_pro7_rear_handle_ioctl(MEIZU_REAR_IOC_DRAW_STANDBY, &sreq, NULL) == 0);
	CHECK(mtk_pro7_rear_handle_ioctl(MEIZU_REAR_IOC_INFO, &info, NULL) == 0);
	CHECK(info.width == 240U && info.height == 536U && info.dpi == 320U);
	CHECK(info.frame_count == 1U && info.hw_enabled == 1U);
	CHECK(info.dsi1_base == 0x14023000ULL);
	CHECK(mock_get_reg(&m, MT6757_DISP_OVL1_BASE + MTK_OVL_L0_ADDR) == 0x7A080000U);
	CHECK(mtk_pro7_rear_get_front_fb() != NULL);
}

int
main(void)
{
	test_soc_profiles_and_stride();
	test_ovl0_alpha_clear_and_flip();
	test_dsi_cmdq_packet_encoding();
	test_cmd_mode_dsi0_mutex_and_te_sequence();
	test_backlight_pro7_dcs_and_mx6_pwm();
	test_rdma0_vsync_irq_w0c();
	test_rm67162_rear_panel_tables_and_dsi1_present();
	test_rear_renderer_standby_selfie_and_burnin();
	test_bootarg_safety_gates_and_xnu_drivers();

	printf("MZ04 Display & Rear AMOLED test suite: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

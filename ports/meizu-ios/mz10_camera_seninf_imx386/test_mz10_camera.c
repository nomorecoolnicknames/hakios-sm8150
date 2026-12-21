/*
 * test_mz10_camera.c — Host C11 ASan+UBSan Test Suite for MZ10 MediaTek Camera & Flash Core
 *
 * Build & run with both GCC and Clang:
 *   gcc   -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined test_mz10_camera.c -o test_gcc && ./test_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined test_mz10_camera.c -o test_clang && ./test_clang
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_meizu_cam_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do {                                                        \
	if (cond) {                                                             \
		g_pass++;                                                       \
	} else {                                                                \
		g_fail++;                                                       \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	}                                                                       \
} while (0)

/* ---- Mock MMIO register file for SMI_LARB2 / SENINF / CAMSV verification -------------------- */

struct mock_reg_entry {
	uint64_t pa;
	uint32_t val;
};

struct mock_mmio {
	struct mock_reg_entry regs[256];
	size_t                count;
	size_t                total_writes;
	uint32_t              fbc_pulses;
};

static uint32_t
mock_rd32(void *ctx, uint64_t pa)
{
	struct mock_mmio *m = (struct mock_mmio *)ctx;
	for (size_t i = 0; i < m->count; i++) {
		if (m->regs[i].pa == pa) {
			return m->regs[i].val;
		}
	}
	return 0u;
}

static void
mock_wr32(void *ctx, uint64_t pa, uint32_t val)
{
	struct mock_mmio *m = (struct mock_mmio *)ctx;
	m->total_writes++;
	if ((pa & 0xFFFu) == MTK_CAMSV_IMGO_FBC && (val & MTK_CAMSV_IMGO_FBC_RCNT_INC) != 0u) {
		m->fbc_pulses++;
	}
	for (size_t i = 0; i < m->count; i++) {
		if (m->regs[i].pa == pa) {
			m->regs[i].val = val;
			return;
		}
	}
	if (m->count < 256u) {
		m->regs[m->count].pa = pa;
		m->regs[m->count].val = val;
		m->count++;
	}
}

/* Stub callbacks for mtk_cam_ops_validate() testing */
static int  stub_power_on(void *ctx, uint32_t s) { (void)ctx; (void)s; return 0; }
static void stub_power_off(void *ctx, uint32_t s) { (void)ctx; (void)s; }
static int  stub_sensor_start(void *ctx, uint32_t s, uint32_t m) { (void)ctx; (void)s; (void)m; return 0; }
static void stub_sensor_stop(void *ctx, uint32_t s) { (void)ctx; (void)s; }
static int  stub_rx_start(void *ctx, uint32_t s, uint32_t m, const struct mtk_camsv_dma_cfg *d, struct mtk_camsv_ring *r)
    { (void)ctx; (void)s; (void)m; (void)d; (void)r; return 0; }
static void stub_rx_stop(void *ctx, uint32_t s) { (void)ctx; (void)s; }
static int  stub_frame_done(void *ctx, uint32_t s, struct mtk_camsv_ring *r, struct mtk_cam_frame_meta *meta)
    { (void)ctx; (void)s; (void)r; (void)meta; return -1; }
static void stub_frame_release(void *ctx, uint32_t s, struct mtk_camsv_ring *r, uint32_t slot)
    { (void)ctx; (void)s; (void)r; (void)slot; }
static void stub_read_lines(void *ctx, uint32_t slot, uint32_t y, uint32_t n, uint8_t *dst)
    { (void)ctx; (void)slot; (void)y; (void)n; (void)dst; }
static int  stub_set_exposure(void *ctx, uint32_t s, uint32_t m, uint32_t l, uint32_t g, uint32_t fl)
    { (void)ctx; (void)s; (void)m; (void)l; (void)g; (void)fl; return 0; }

static void
attach_stub_cbs(struct mtk_cam_ops *ops)
{
	ops->power_on      = stub_power_on;
	ops->power_off     = stub_power_off;
	ops->sensor_start  = stub_sensor_start;
	ops->sensor_stop   = stub_sensor_stop;
	ops->rx_start      = stub_rx_start;
	ops->rx_stop       = stub_rx_stop;
	ops->frame_done    = stub_frame_done;
	ops->frame_release = stub_frame_release;
	ops->read_lines    = stub_read_lines;
	ops->set_exposure  = stub_set_exposure;
}

/* ---- Test 1: Boot-arg gating & board isolation ---------------------------------------------- */

static void
test_boot_args_and_board_ops(void)
{
	struct mtk_cam_ops pro7, mx6, broken;

	CHECK(!mtk_meizu_cam_is_enabled(MTK_MEIZU_CAM_OFF));
	CHECK(mtk_meizu_cam_is_enabled(MTK_MEIZU_CAM_PRO7_MT6757));
	CHECK(mtk_meizu_cam_is_enabled(MTK_MEIZU_CAM_MX6_MT6797));
	CHECK(!mtk_meizu_cam_is_enabled(3u));
	CHECK(!mtk_meizu_cam_is_enabled(0xFFFFFFFFu));

	CHECK(mtk_meizu_cam_soc_from_arg(0u) == MTK_SOC_UNKNOWN);
	CHECK(mtk_meizu_cam_soc_from_arg(1u) == MTK_SOC_MT6757CD);
	CHECK(mtk_meizu_cam_soc_from_arg(2u) == MTK_SOC_MT6797);

	CHECK(!mtk_meizu_torch_is_enabled(0u));
	CHECK(mtk_meizu_torch_is_enabled(1u));
	CHECK(!mtk_meizu_torch_is_enabled(2u));

	memset(&pro7, 0, sizeof(pro7));
	mtk_meizu_fill_pro7_board(&pro7);
	CHECK(!mtk_cam_ops_validate(&pro7)); /* Missing callbacks must be rejected! */
	attach_stub_cbs(&pro7);
	CHECK(mtk_cam_ops_validate(&pro7));
	CHECK(pro7.soc == MTK_SOC_MT6757CD);
	CHECK(pro7.sensor_count == 3u);
	CHECK(pro7.smi_common_pa == 0x14028000ULL);
	CHECK(pro7.sensors[0].i2c_addr_7bit == 0x1Au);
	CHECK(pro7.sensors[0].bayer_order == MTK_HAKIOS_BAYER_RGGB);
	CHECK(pro7.sensors[1].chip_id_expected == 0x3108u);
	CHECK(pro7.sensors[1].bayer_order == MTK_HAKIOS_BAYER_GBRG);
	CHECK(pro7.sensors[2].chip_id_expected == 0x0386u);
	CHECK(pro7.sensors[2].is_mono == true);
	CHECK(mtk_cam_find_sensor_by_hakios_id(&pro7, MTK_HAKIOS_SENSOR_WIDE) == 0);
	CHECK(mtk_cam_find_sensor_by_hakios_id(&pro7, MTK_HAKIOS_SENSOR_FRONT) == 1);
	CHECK(mtk_cam_find_sensor_by_hakios_id(&pro7, MTK_HAKIOS_SENSOR_MONO) == 2);
	CHECK(mtk_cam_find_sensor_by_hakios_id(&pro7, 99u) == -1);

	memset(&mx6, 0, sizeof(mx6));
	mtk_meizu_fill_mx6_board(&mx6);
	attach_stub_cbs(&mx6);
	CHECK(mtk_cam_ops_validate(&mx6));
	CHECK(mx6.soc == MTK_SOC_MT6797);
	CHECK(mx6.sensor_count == 2u);
	CHECK(mx6.smi_common_pa == 0x14022000ULL);
	CHECK(mx6.sensors[0].i2c_addr_7bit == 0x10u);
	CHECK(mx6.sensors[0].bayer_order == MTK_HAKIOS_BAYER_RGGB);
	CHECK(mx6.sensors[1].chip_id_expected == 0x5695u);
	CHECK(mx6.sensors[1].bayer_order == MTK_HAKIOS_BAYER_BGGR);
	CHECK(mx6.sensors[1].modes[0].mipi_lanes == 2u);
	CHECK(mtk_cam_find_sensor_by_hakios_id(&mx6, MTK_HAKIOS_SENSOR_MONO) == -1);

	/* Reject missing black level, odd height, or missing callback */
	broken = pro7;
	broken.sensors[0].black_level = 0u;
	CHECK(!mtk_cam_ops_validate(&broken));
	broken = pro7;
	broken.sensors[0].modes[0].height = 1509u;
	CHECK(!mtk_cam_ops_validate(&broken));
	broken = pro7;
	broken.rx_stop = NULL;
	CHECK(!mtk_cam_ops_validate(&broken));
}

/* ---- Test 2: SMI_LARB2 PA-mode bypass (MT6757CD vs MT6797) ---------------------------------- */

static void
test_smi_larb2_pa_mode(void)
{
	struct mock_mmio m;
	struct mtk_mmio_ops ops;

	memset(&m, 0, sizeof(m));
	ops.ctx = &m;
	ops.rd32 = mock_rd32;
	ops.wr32 = mock_wr32;

	/* MT6757CD: pre-populate SMI_LARB_NON_SEC_CONx with MMU_EN=1 and domain bits 0x12 */
	for (uint32_t p = 0u; p < 4u; p++) {
		mock_wr32(&m, MTK_SMI_LARB2_BASE + MTK_MT6757_SMI_LARB_NON_SEC_CON(p), 0x13u);
	}
	uint32_t w = mtk_smi_larb2_set_pa_mode(&ops, MTK_SOC_MT6757CD, MTK_SMI_LARB2_BASE, 0x0Fu);
	CHECK(w == 4u);
	for (uint32_t p = 0u; p < 4u; p++) {
		uint32_t v = mock_rd32(&m, MTK_SMI_LARB2_BASE + MTK_MT6757_SMI_LARB_NON_SEC_CON(p));
		CHECK(v == 0x12u); /* bit 0 cleared, upper bits preserved */
	}

	/* MT6797: single 32-bit bitmask at 0xFC0 */
	mock_wr32(&m, MTK_SMI_LARB2_BASE + MTK_MT6797_SMI_LARB_MMU_EN, 0xFFFFFFFFu);
	w = mtk_smi_larb2_set_pa_mode(&ops, MTK_SOC_MT6797, MTK_SMI_LARB2_BASE, 0x000000FFu);
	CHECK(w == 1u);
	CHECK(mock_rd32(&m, MTK_SMI_LARB2_BASE + MTK_MT6797_SMI_LARB_MMU_EN) == 0xFFFFFF00u);

	/* Unknown SoC does zero writes */
	CHECK(mtk_smi_larb2_set_pa_mode(&ops, MTK_SOC_UNKNOWN, MTK_SMI_LARB2_BASE, 0x1u) == 0u);
}

/* ---- Test 3: SENINF + CAMSV RAW10 stride, TG grab & DMA ring -------------------------------- */

static void
test_seninf_camsv_dma_and_ring(void)
{
	struct mtk_camsv_dma_cfg cfg;

	/* IMX386 2x2 binned preview: 2016x1508 -> 2520 bytes/line (aligned 16 -> 2528) */
	CHECK(mtk_raw10_line_bytes(2016u) == 2520u);
	CHECK(mtk_camsv_compute_dma(2016u, 1508u, 0u, 0u, 16u, &cfg));
	CHECK(cfg.line_bytes == 2520u);
	CHECK(cfg.stride == 2528u);
	CHECK(cfg.imgo_xsize == 2519u);
	CHECK(cfg.imgo_ysize == 1507u);
	CHECK(cfg.tg_grab_pxl == ((2016u << 16) | 0u));
	CHECK(cfg.tg_grab_lin == ((1508u << 16) | 0u));
	CHECK(cfg.frame_bytes == 2528u * 1508u);
	CHECK(cfg.fmt_sel == MTK_CAMSV_FMT_RAW10);
	CHECK(cfg.pak_reg == MTK_CAMSV_PAK_MODE_RAW10);

	/* IMX386 full 12MP stills: 4032x3016 -> 5040 bytes/line (already 16-byte aligned!) */
	CHECK(mtk_raw10_line_bytes(4032u) == 5040u);
	CHECK(mtk_camsv_compute_dma(4032u, 3016u, 0u, 0u, 16u, &cfg));
	CHECK(cfg.stride == 5040u);
	CHECK(cfg.imgo_xsize == 5039u);
	CHECK(cfg.imgo_ysize == 3015u);
	CHECK(cfg.tg_grab_pxl == ((4032u << 16) | 0u));
	CHECK(cfg.tg_grab_lin == ((3016u << 16) | 0u));

	/* S5K3P8SP full 16MP: 4608x3456 -> 5760 bytes/line; OV5695 5MP: 2592x1944 -> 3240 bytes */
	CHECK(mtk_camsv_compute_dma(4608u, 3456u, 0u, 0u, 16u, &cfg));
	CHECK(cfg.line_bytes == 5760u && cfg.stride == 5760u);
	CHECK(mtk_camsv_compute_dma(2592u, 1944u, 8u, 4u, 16u, &cfg));
	CHECK(cfg.line_bytes == 3240u && cfg.stride == 3248u);
	CHECK(cfg.tg_grab_pxl == (((8u + 2592u) << 16) | 8u));
	CHECK(cfg.tg_grab_lin == (((4u + 1944u) << 16) | 4u));

	/* Reject invalid geometries */
	CHECK(!mtk_camsv_compute_dma(2015u, 1508u, 0u, 0u, 16u, &cfg)); /* width % 4 != 0 */
	CHECK(!mtk_camsv_compute_dma(2016u, 1507u, 0u, 0u, 16u, &cfg)); /* odd height */
	CHECK(!mtk_camsv_compute_dma(0u, 1508u, 0u, 0u, 16u, &cfg));

	/* Full mock MMIO programming & PASS1_DONE ring cycle on BOTH MT6757CD and MT6797 */
	struct mock_mmio m;
	struct mtk_mmio_ops mmio = { &m, mock_rd32, mock_wr32 };
	struct mtk_camsv_ring ring;
	uint64_t img_pas[3] = { 0x60000000ULL, 0x61800000ULL, 0x63000000ULL };
	uint64_t hdr_pas[3] = { 0x64800000ULL, 0x64900000ULL, 0x64A00000ULL };

	memset(&m, 0, sizeof(m));
	CHECK(mtk_camsv_compute_dma(2016u, 1508u, 0u, 0u, 16u, &cfg));
	CHECK(mtk_camsv_ring_init(&ring, 3u, img_pas, hdr_pas));
	CHECK(mtk_seninf_program(&mmio, MTK_SENINF_BASE, 0u, 0u, 4u, 2016u, 1508u));
	CHECK(mock_rd32(&m, MTK_SENINF_BASE + MTK_SENINF1_CSI2_CTRL) ==
	      (MTK_CSI2_CTRL_EN | MTK_CSI2_CTRL_DLANE_MASK(4u) | MTK_CSI2_CTRL_ECC_EN | MTK_CSI2_CTRL_CRC_EN));

	/* MT6757CD camsva@1a050000 uses FH base +0x0E04 */
	CHECK(mtk_camsv_program_start(&mmio, MTK_SOC_MT6757CD, MTK_CAMSV_INST_PA(0u), &cfg, &ring));
	CHECK(m.fbc_pulses == 3u);
	CHECK(mock_rd32(&m, MTK_CAMSV_INST_PA(0u) + MTK_CAMSV_IMGO_XSIZE) == 2519u);
	CHECK(mock_rd32(&m, MTK_CAMSV_INST_PA(0u) + MTK_CAMSV_IMGO_YSIZE) == 1507u);
	CHECK(mock_rd32(&m, MTK_CAMSV_INST_PA(0u) + MTK_MT6757_CAMSV_IMGO_FH_BASE) == 0x64A00000u);
	CHECK(mock_rd32(&m, MTK_CAMSV_INST_PA(0u) + MTK_CAMSV_TG_VF_CON) == MTK_CAMSV_TG_VFDATA_EN);

	/* PASS1_DONE interrupts advance ring slots 0 -> 1 -> 2 -> drop when all ready */
	struct mtk_cam_frame_meta meta = { 900u, 128u, 1964u };
	CHECK(mtk_camsv_ring_on_irq(&ring, MTK_CAMSV_INT_SOF, 1000ULL, &meta) == -1);
	CHECK(mtk_camsv_ring_on_irq(&ring, MTK_CAMSV_INT_HW_PASS1_DONE, 2000ULL, &meta) == 0);
	CHECK(ring.slots[0].sequence == 1ULL && ring.slots[0].state == MTK_SLOT_READY);
	CHECK(mtk_camsv_ring_on_irq(&ring, MTK_CAMSV_INT_SW_PASS1_DONE, 3000ULL, &meta) == 1);
	CHECK(mtk_camsv_ring_on_irq(&ring, MTK_CAMSV_INT_HW_PASS1_DONE | MTK_CAMSV_INT_IMGO_OVERRUN, 4000ULL, &meta) == 2);
	CHECK(ring.dma_errors == 1u);
	CHECK(mtk_camsv_ring_on_irq(&ring, MTK_CAMSV_INT_HW_PASS1_DONE, 5000ULL, &meta) == -1);
	CHECK(ring.dropped_frames == 1u);

	/* Requeue slot 0 and complete again */
	CHECK(mtk_camsv_ring_requeue(&mmio, MTK_SOC_MT6757CD, MTK_CAMSV_INST_PA(0u), &ring, 0u));
	CHECK(m.fbc_pulses == 4u);
	CHECK(mtk_camsv_ring_on_irq(&ring, MTK_CAMSV_INT_HW_PASS1_DONE, 6000ULL, &meta) == 0);
	CHECK(ring.slots[0].sequence == 4ULL);

	mtk_camsv_stop(&mmio, MTK_CAMSV_INST_PA(0u));
	CHECK(mock_rd32(&m, MTK_CAMSV_INST_PA(0u) + MTK_CAMSV_TG_VF_CON) == 0u);
	CHECK(mock_rd32(&m, MTK_CAMSV_INST_PA(0u) + MTK_CAMSV_MODULE_EN) == 0u);

	/* MT6797 camsv01@1a051000 uses FH base +0x0C04 */
	memset(&m, 0, sizeof(m));
	CHECK(mtk_camsv_ring_init(&ring, 2u, img_pas, hdr_pas));
	CHECK(mtk_camsv_program_start(&mmio, MTK_SOC_MT6797, MTK_CAMSV_INST_PA(1u), &cfg, &ring));
	CHECK(mock_rd32(&m, MTK_CAMSV_INST_PA(1u) + MTK_MT6797_CAMSV_IMGO_FH_BASE) == 0x64900000u);
}

/* ---- Test 4: IMX386, S5K3P8SP & OV5695 sensor ID, exposure & gain clamping ------------------ */

static void
test_sensor_registers_and_clamping(void)
{
	struct mtk_i2c_reg8 batch[9];
	uint16_t lines = 0u, gain_reg = 0u, fl = 0u;

	/* IMX386 chip ID = 0x0386 */
	CHECK(mtk_imx386_id_matches(0x03u, 0x86u));
	CHECK(!mtk_imx386_id_matches(0x03u, 0x87u));
	CHECK(!mtk_imx386_id_matches(0x31u, 0x08u));

	/* IMX386 SMIA analog gain: 64->0 (1x), 128->256 (2x), 256->384 (4x), 1024->480 (16x) */
	CHECK(mtk_imx386_gain_q6_to_reg(0u) == 0u);
	CHECK(mtk_imx386_gain_q6_to_reg(64u) == 0u);
	CHECK(mtk_imx386_gain_q6_to_reg(128u) == 256u);
	CHECK(mtk_imx386_gain_q6_to_reg(256u) == 384u);
	CHECK(mtk_imx386_gain_q6_to_reg(512u) == 448u);
	CHECK(mtk_imx386_gain_q6_to_reg(1024u) == 480u);
	CHECK(mtk_imx386_gain_q6_to_reg(99999u) == 480u);
	CHECK(mtk_imx386_reg_to_gain_q6(0u) == 64u);
	CHECK(mtk_imx386_reg_to_gain_q6(256u) == 128u);
	CHECK(mtk_imx386_reg_to_gain_q6(480u) == 1024u);

	/* IMX386 exposure clamping: under-min, auto-extend frame_length by margin=10, over-max */
	mtk_imx386_clamp_exposure(0u, 0u, 1964u, &lines, &fl);
	CHECK(lines == 2u && fl == 1964u);
	mtk_imx386_clamp_exposure(2500u, 1964u, 1964u, &lines, &fl);
	CHECK(lines == 2500u && fl == 2510u);
	mtk_imx386_clamp_exposure(100000u, 0u, 1964u, &lines, &fl);
	CHECK(lines == (0xFFFEu - 10u) && fl == 0xFFFEu);

	/* Atomic 9-register group-held AE batch */
	size_t n = mtk_imx386_build_ae_batch(1200u, 256u, 1964u, 1964u, batch, 9u, &lines, &gain_reg, &fl);
	CHECK(n == 9u);
	CHECK(batch[0].reg == 0x0104u && batch[0].val == 0x01u); /* group hold on */
	CHECK(batch[1].reg == 0x0340u && batch[1].val == (uint8_t)(1964u >> 8));
	CHECK(batch[2].reg == 0x0341u && batch[2].val == (uint8_t)(1964u & 0xFFu));
	CHECK(batch[3].reg == 0x0350u && batch[3].val == 0x01u);
	CHECK(batch[4].reg == 0x0202u && batch[4].val == (uint8_t)(1200u >> 8));
	CHECK(batch[5].reg == 0x0203u && batch[5].val == (uint8_t)(1200u & 0xFFu));
	CHECK(batch[6].reg == 0x0204u && batch[6].val == (uint8_t)(384u >> 8));
	CHECK(batch[7].reg == 0x0205u && batch[7].val == (uint8_t)(384u & 0xFFu));
	CHECK(batch[8].reg == 0x0104u && batch[8].val == 0x00u); /* group hold off */
	CHECK(mtk_imx386_stream_cmd(true).reg == 0x0100u && mtk_imx386_stream_cmd(true).val == 1u);
	CHECK(mtk_imx386_stream_cmd(false).reg == 0x0100u && mtk_imx386_stream_cmd(false).val == 0u);

	/* S5K3P8SP & OV5695 gain/exposure */
	CHECK(mtk_s5k3p8sp_gain_q6_to_reg(64u) == 32u);
	CHECK(mtk_s5k3p8sp_gain_q6_to_reg(2048u) == 512u);
	mtk_s5k3p8sp_clamp_exposure(4000u, 3643u, 3643u, &lines, &fl);
	CHECK(lines == 4000u && fl == 4004u);

	CHECK(mtk_ov5695_gain_q6_to_reg(64u) == 0x10u);
	CHECK(mtk_ov5695_gain_q6_to_reg(9999u) == 0xF8u);
	CHECK(mtk_ov5695_build_ae_batch(0x0123u, 128u, 2024u, 2024u, batch, 9u) == 7u);
	CHECK(batch[2].reg == 0x3502u && batch[2].val == 0x30u);
	CHECK(batch[3].reg == 0x3501u && batch[3].val == 0x12u);
	CHECK(batch[4].reg == 0x3500u && batch[4].val == 0x00u);
	CHECK(batch[5].reg == 0x3508u && batch[5].val == 0x00u);
	CHECK(batch[6].reg == 0x3509u && batch[6].val == 0x20u);
}

/* ---- Test 5: Bit-exact MIPI RAW10 <-> 16-bit Bayer unpacker (camera_isp.c parity) ----------- */

static void
test_raw10_bayer_unpacker(void)
{
	/* Exhaustive round-trip of ALL 1024 10-bit pixel values in all 4 lanes */
	uint16_t src[1024];
	uint8_t  packed[1280];
	uint16_t dst[1024];

	for (uint32_t i = 0u; i < 1024u; i++) {
		src[i] = (uint16_t)i;
	}
	CHECK(mtk_raw10_pack_line_u16(src, 1024u, packed));
	CHECK(mtk_raw10_unpack_line_u16(packed, 1024u, dst));
	for (uint32_t i = 0u; i < 1024u; i++) {
		/* Cross-check against camera_isp.c:1802 exact bit expression */
		const uint8_t *g = packed + (i / 4u) * 5u;
		uint32_t lane = i & 3u;
		uint16_t isp_v = (uint16_t)(((uint16_t)g[lane] << 2) | ((uint16_t)(g[4] >> (lane * 2u)) & 3u));
		if (dst[i] != src[i] || dst[i] != isp_v) {
			CHECK(false);
			break;
		}
	}
	CHECK(dst[0] == 0u && dst[511] == 511u && dst[1023] == 1023u);

	/* 8-bit top-of-10 fallback to MIPI RAW10 */
	uint8_t raw8[4] = { 0x10u, 0x40u, 0x80u, 0xFFu };
	uint8_t r10[5];
	uint16_t u16[4];
	CHECK(mtk_raw8_to_raw10_line(raw8, 4u, r10));
	CHECK(mtk_raw10_unpack_line_u16(r10, 4u, u16));
	CHECK(u16[0] == 0x40u && u16[1] == 0x100u && u16[2] == 0x200u && u16[3] == 0x3FCu);

	/* Full 2016x1508 synthetic frame unpack with black-level=64 subtraction */
	const uint32_t w = 2016u, h = 1508u, stride = 2528u;
	uint8_t  *raw_frame = (uint8_t *)calloc((size_t)h, (size_t)stride);
	uint16_t *u16_frame = (uint16_t *)calloc((size_t)w * (size_t)h, sizeof(uint16_t));
	uint16_t *row_in    = (uint16_t *)malloc((size_t)w * sizeof(uint16_t));
	CHECK(raw_frame != NULL && u16_frame != NULL && row_in != NULL);
	if (raw_frame != NULL && u16_frame != NULL && row_in != NULL) {
		for (uint32_t y = 0u; y < h; y++) {
			for (uint32_t x = 0u; x < w; x++) {
				row_in[x] = (uint16_t)((x + y * 3u) & 1023u);
			}
			CHECK(mtk_raw10_pack_line_u16(row_in, w, raw_frame + (size_t)y * stride));
		}
		CHECK(mtk_raw10_unpack_frame_bayer16(raw_frame, w, h, stride, 64u, u16_frame));
		/* Spot-check below black (clamped to 0) and above black (exact v - 64) */
		CHECK(u16_frame[0] == 0u);
		CHECK(u16_frame[64] == 0u);
		CHECK(u16_frame[65] == 1u);
		CHECK(u16_frame[1023] == 959u);
		CHECK(u16_frame[(size_t)(h - 1u) * w + (w - 1u)] ==
		      ((((w - 1u) + (h - 1u) * 3u) & 1023u) > 64u
		       ? ((((w - 1u) + (h - 1u) * 3u) & 1023u) - 64u) : 0u));
	}
	free(row_in);
	free(u16_frame);
	free(raw_frame);

	/* Bayer CFA channel mapping matches camera_isp.c:370-375 */
	/* RGGB (IMX386) */
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_RGGB, 0, 0) == 0u);
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_RGGB, 1, 0) == 1u);
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_RGGB, 0, 1) == 1u);
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_RGGB, 1, 1) == 2u);
	/* GBRG (S5K3P8SP) */
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_GBRG, 0, 0) == 1u);
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_GBRG, 1, 0) == 2u);
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_GBRG, 0, 1) == 0u);
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_GBRG, 1, 1) == 1u);
	/* BGGR (OV5695) */
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_BGGR, 0, 0) == 2u);
	CHECK(mtk_bayer_channel_at(MTK_HAKIOS_BAYER_BGGR, 1, 1) == 0u);
}

/* ---- Test 6: RT5081 & LM3644 flash current clamping + hard <= 3000 ms auto-OFF -------------- */

static void
test_flash_and_hard_safety_watchdog(void)
{
	struct mtk_flash_reg_write seq[4];
	struct mtk_torch_watchdog wd;

	/* RT5081 (PRO 7) current & strobe timeout clamping */
	CHECK(mtk_rt5081_torch_ua_to_code(25000u, 0u) == 0u);
	CHECK(mtk_rt5081_torch_ua_to_code(300000u, 0u) == 22u); /* (300-25)/12.5 = 22 */
	CHECK(mtk_rt5081_torch_ua_to_code(999999u, 0u) == 22u); /* clamped to PRO 7 DTB 300 mA */
	CHECK(mtk_rt5081_torch_ua_to_code(999999u, 1u) == 14u); /* clamped to PRO 7 DTB 200 mA */
	CHECK(mtk_rt5081_strobe_ua_to_code(1200000u, 0u) == 88u);
	CHECK(mtk_rt5081_strobe_ua_to_code(5000000u, 0u) == 88u); /* clamped to 1200 mA */
	CHECK(mtk_rt5081_strobe_ua_to_code(5000000u, 1u) == 72u); /* clamped to 1000 mA */
	CHECK(mtk_rt5081_strobe_timeout_code(64u) == 0u);
	CHECK(mtk_rt5081_strobe_timeout_code(1200u) == 35u);
	CHECK(mtk_rt5081_strobe_timeout_code(99999u) == 74u); /* max 2432 ms <= 3000 ms */

	CHECK(mtk_rt5081_build_torch_seq(0u, true, seq, 4u) == 1u);
	CHECK(seq[0].reg == MTK_RT5081_REG_FLEDEN && seq[0].val == 0x00u);
	CHECK(mtk_rt5081_build_torch_seq(1000u, true, seq, 4u) == 4u);
	CHECK(seq[1].reg == MTK_RT5081_REG_FLED1TORCTRL && seq[1].val == 22u);
	CHECK(seq[2].reg == MTK_RT5081_REG_FLED2TORCTRL && seq[2].val == 14u);
	CHECK(seq[3].reg == MTK_RT5081_REG_FLEDEN &&
	      seq[3].val == (MTK_RT5081_FLEDEN_TORCH_EN | MTK_RT5081_FLEDEN_CS1 | MTK_RT5081_FLEDEN_CS2));

	/* LM3644 (MX6) 3-register init + dual-channel bit-7 clear + duty clamping */
	CHECK(mtk_lm3644_torch_code_for_level(0u) == 0u);
	CHECK(mtk_lm3644_torch_code_for_level(1u) == 0x10u);
	CHECK(mtk_lm3644_torch_code_for_level(1000u) == 0x63u);
	CHECK(mtk_lm3644_torch_code_for_level(50000u) == 0x63u); /* clamped <= 140 mA */
	CHECK(mtk_lm3644_flash_code_for_index(0u) == 0x01u);
	CHECK(mtk_lm3644_flash_code_for_index(999u) == 0x54u);   /* clamped <= 996 mA */

	CHECK(mtk_lm3644_build_torch_seq(500u, false, seq, 4u) == 3u);
	CHECK(seq[0].reg == MTK_LM3644_REG_FLASH_TOUT && seq[0].val == 0x0Fu);
	CHECK(seq[1].reg == MTK_LM3644_REG_TORCH_LED1_BR && (seq[1].val & 0x80u) == 0u);
	CHECK(seq[2].reg == MTK_LM3644_REG_ENABLE && seq[2].val == MTK_LM3644_EN_TORCH_LED1);

	CHECK(mtk_lm3644_build_torch_seq(1000u, true, seq, 4u) == 4u);
	CHECK(seq[1].reg == MTK_LM3644_REG_TORCH_LED1_BR && seq[1].val == 0x63u);
	CHECK(seq[2].reg == MTK_LM3644_REG_TORCH_LED2_BR && seq[2].val == 0x63u);
	CHECK(seq[3].reg == MTK_LM3644_REG_ENABLE && seq[3].val == MTK_LM3644_EN_TORCH_BOTH);

	CHECK(mtk_lm3644_build_torch_seq(0u, true, seq, 4u) == 1u);
	CHECK(seq[0].reg == MTK_LM3644_REG_ENABLE && seq[0].val == 0x00u);

	/* Watchdog: meizu_torch=0 refuses ALL turn-on attempts */
	mtk_torch_wd_init(&wd, MTK_FLASH_RT5081, MTK_MEIZU_TORCH_OFF);
	CHECK(!mtk_torch_wd_request(&wd, 500u, 1000u, false, 100ULL));
	CHECK(!wd.lit && wd.level_per_mille == 0u);

	/* Watchdog: meizu_torch=1 strictly clamps hold_ms <= 3000 ms and auto-OFFs at 3000 ms */
	mtk_torch_wd_init(&wd, MTK_FLASH_LM3644, MTK_MEIZU_TORCH_ON);
	CHECK(mtk_torch_wd_request(&wd, 2500u, 60000u, false, 10000ULL));
	CHECK(wd.lit && wd.level_per_mille == 1000u && wd.hold_ms == MTK_TORCH_HARD_TIMEOUT_MS);
	CHECK(!mtk_torch_wd_tick(&wd, 12999ULL));
	CHECK(wd.lit);
	CHECK(mtk_torch_wd_tick(&wd, 13000ULL)); /* Exact 3000 ms boundary -> auto-OFF! */
	CHECK(!wd.lit && wd.level_per_mille == 0u && wd.auto_off_count == 1u);

	/* Movie sync mode caps hold_ms <= 2000 ms (HAKIOS_TORCH_HOLD_MOST_MS) */
	CHECK(mtk_torch_wd_request(&wd, 400u, 5000u, true, 20000ULL));
	CHECK(wd.hold_ms == MTK_TORCH_SYNC_MAX_HOLD_MS);
	CHECK(!mtk_torch_wd_tick(&wd, 21999ULL));
	CHECK(mtk_torch_wd_tick(&wd, 22000ULL));
	CHECK(!wd.lit && wd.auto_off_count == 2u);

	/* UINT64 wrap-around safety */
	uint64_t near_wrap = UINT64_MAX - 1000ULL;
	CHECK(mtk_torch_wd_request(&wd, 300u, 3000u, false, near_wrap));
	CHECK(!mtk_torch_wd_tick(&wd, near_wrap + 2999ULL));
	CHECK(mtk_torch_wd_tick(&wd, near_wrap + 3000ULL));
	CHECK(!wd.lit && wd.auto_off_count == 3u);

	/* Fault latch blocks future ON requests while OFF always succeeds */
	mtk_torch_wd_latch_fault(&wd);
	CHECK(!mtk_torch_wd_request(&wd, 200u, 1000u, false, 30000ULL));
	CHECK(mtk_torch_wd_request(&wd, 0u, 0u, false, 30000ULL));
}

int
main(void)
{
	test_boot_args_and_board_ops();
	test_smi_larb2_pa_mode();
	test_seninf_camsv_dma_and_ring();
	test_sensor_registers_and_clamping();
	test_raw10_bayer_unpacker();
	test_flash_and_hard_safety_watchdog();

	printf("MZ10 camera+flash test suite: %d passed, %d failed\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : 1;
}

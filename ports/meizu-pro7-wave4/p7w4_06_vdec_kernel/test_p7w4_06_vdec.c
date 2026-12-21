/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * test_p7w4_06_vdec.c — Host C11 ASan/UBSan Verification Suite for
 * Meizu PRO 7 (MT6757CD) Hardware Video Decoder (VDEC) Logic.
 *
 * Build & run with GCC + Clang under ASan/UBSan:
 *   gcc   -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_vdec_logic.h"

/* =========================================================================
 * Minimal Assertion Harness
 * ========================================================================= */

static uint32_t g_pass = 0u;
static uint32_t g_fail = 0u;

#define CHECK(cond, msg) do {                                                \
	if (cond) {                                                              \
		g_pass++;                                                            \
	} else {                                                                 \
		g_fail++;                                                            \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));    \
	}                                                                        \
} while (0)

#define CHECK_EQ(a, b, msg) do {                                             \
	uint64_t _va = (uint64_t)(a);                                            \
	uint64_t _vb = (uint64_t)(b);                                            \
	if (_va == _vb) {                                                        \
		g_pass++;                                                            \
	} else {                                                                 \
		g_fail++;                                                            \
		fprintf(stderr, "FAIL [%s:%d]: %s (got=0x%llx expect=0x%llx)\n",     \
		        __FILE__, __LINE__, (msg),                                   \
		        (unsigned long long)_va, (unsigned long long)_vb);           \
	}                                                                        \
} while (0)

/* =========================================================================
 * Simulated MT6757CD 7-Block VDEC MMIO Register Bank + Bus-Hang Detector
 * ========================================================================= */

#define SIM_REG_WORDS 4096u /* 16 KiB per block (covers all offsets <= 0x3FFF) */
#define SIM_TRACE_MAX 512u

typedef struct {
	bool              is_write;
	mtk_vdec_region_t reg;
	uint32_t          off;
	uint32_t          val;
} sim_trace_t;

typedef struct {
	uint32_t    regs[MTK_VDEC_REG_COUNT][SIM_REG_WORDS];
	uint32_t    total_reads;
	uint32_t    total_writes;
	uint32_t    total_delays_us;
	uint32_t    bus_hang_faults;

	/* Fault injection knobs */
	bool        fail_vde_pwr_ack;
	bool        fail_vde_sram_ack;
	bool        fail_gcon_ack;
	bool        stall_larb1_busy;
	bool        stall_decode_irq;
	uint32_t    decode_irq_after_delays; /* fire IRQ after N udelay calls */
	bool        decode_in_flight;
	uint32_t    decode_delay_count;
	bool        irq_clear_pulse_seen;
	bool        irq_clear_deassert_seen;

	sim_trace_t trace[SIM_TRACE_MAX];
	uint32_t    trace_len;
} sim_mt6757_vdec_t;

static void
sim_reset(sim_mt6757_vdec_t *s, bool lk_dis_already_on)
{
	memset(s, 0, sizeof(*s));

	/* Stock boot state: SYS_VDE is OFF (SRAM_PDN=1, ACK=1, ISO=1, CLK_DIS=1, RST_B=0) */
	s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_VDE_PWR_CON >> 2] =
	    MT6757_VDEC_VDE_SRAM_PDN | MT6757_VDEC_VDE_SRAM_PDN_ACK |
	    MT6757_VDEC_PWR_ISO | MT6757_VDEC_PWR_CLK_DIS;

	/* TOPCKGEN CLK_CFG_1: VDEC mux initially gated (bit 15 = 1) */
	s->regs[MTK_VDEC_REG_TOPCKGEN][MT6757_VDEC_CLK_CFG_1 >> 2] = MT6757_VDEC_TOP_PDN_BIT;

	if (lk_dis_already_on) {
		/* LK leaves SYS_DIS ON, TOPAXI DIS clear, SMI_COMMON ungated */
		s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_PWR_STATUS >> 2]     = MT6757_VDEC_STA_DIS_MASK;
		s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_PWR_STATUS_2ND >> 2] = MT6757_VDEC_STA_DIS_MASK;
		s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_DIS_PWR_CON >> 2] =
		    MT6757_VDEC_PWR_ON | MT6757_VDEC_PWR_ON_2ND | MT6757_VDEC_PWR_RST_B;
		s->regs[MTK_VDEC_REG_INFRACFG][MT6757_VDEC_TOPAXI_PROT_EN >> 2]   = 0u;
		s->regs[MTK_VDEC_REG_INFRACFG][MT6757_VDEC_TOPAXI_PROT_STA1 >> 2] = 0u;
		s->regs[MTK_VDEC_REG_MMSYS][MT6757_VDEC_MMSYS_CG_CON0 >> 2]       = 0xFFFFFFF8u;
	} else {
		s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_DIS_PWR_CON >> 2] =
		    MT6757_VDEC_DIS_SRAM_PDN | MT6757_VDEC_DIS_SRAM_PDN_ACK |
		    MT6757_VDEC_PWR_ISO | MT6757_VDEC_PWR_CLK_DIS;
		s->regs[MTK_VDEC_REG_INFRACFG][MT6757_VDEC_TOPAXI_PROT_EN >> 2]   = MT6757_VDEC_PROT_DIS_MASK;
		s->regs[MTK_VDEC_REG_INFRACFG][MT6757_VDEC_TOPAXI_PROT_STA1 >> 2] = MT6757_VDEC_PROT_DIS_MASK;
		s->regs[MTK_VDEC_REG_MMSYS][MT6757_VDEC_MMSYS_CG_CON0 >> 2]       = 0xFFFFFFFFu;
	}

	/* Stock SMI_LARB1 ports default to M4U enabled (0x3, bit 0 = 1) */
	for (uint32_t p = 0u; p < MT6757_SMI_LARB1_PORT_COUNT; p++) {
		s->regs[MTK_VDEC_REG_SMI_LARB1][MT6757_SMI_LARB1_NON_SEC_CON(p) >> 2] = 0x3u;
	}
}

static bool
sim_vde_is_powered(const sim_mt6757_vdec_t *s)
{
	uint32_t sta  = s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_PWR_STATUS >> 2];
	uint32_t sta2 = s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_PWR_STATUS_2ND >> 2];
	uint32_t con  = s->regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_VDE_PWR_CON >> 2];
	return ((sta & MT6757_VDEC_STA_VDE_MASK) != 0u) &&
	       ((sta2 & MT6757_VDEC_STA_VDE_MASK) != 0u) &&
	       ((con & MT6757_VDEC_PWR_ISO) == 0u) &&
	       ((con & MT6757_VDEC_VDE_SRAM_PDN_ACK) == 0u);
}

static void
sim_record(sim_mt6757_vdec_t *s, bool is_write, mtk_vdec_region_t reg, uint32_t off, uint32_t val)
{
	if (s->trace_len < SIM_TRACE_MAX) {
		s->trace[s->trace_len].is_write = is_write;
		s->trace[s->trace_len].reg      = reg;
		s->trace[s->trace_len].off      = off;
		s->trace[s->trace_len].val      = val;
		s->trace_len++;
	}
}

static uint32_t
sim_rd32(void *opaque, mtk_vdec_region_t reg, uint32_t off)
{
	sim_mt6757_vdec_t *s = (sim_mt6757_vdec_t *)opaque;
	s->total_reads++;
	if ((unsigned)reg >= (unsigned)MTK_VDEC_REG_COUNT || (off >> 2) >= SIM_REG_WORDS) {
		s->bus_hang_faults++;
		return 0u;
	}
	/* Real-silicon bus-hang guard: touching GCON/LARB1/CORE while SYS_VDE is OFF hangs AXI! */
	if ((reg == MTK_VDEC_REG_GCON || reg == MTK_VDEC_REG_SMI_LARB1 || reg == MTK_VDEC_REG_CORE) &&
	    !sim_vde_is_powered(s)) {
		s->bus_hang_faults++;
	}
	/* Touching SMI_LARB1 or CORE while VDEC_GCON clocks are gated hangs bus! */
	if (reg == MTK_VDEC_REG_SMI_LARB1 &&
	    (s->regs[MTK_VDEC_REG_GCON][MT6757_VDEC_GCON_LARB_CKEN_SET >> 2] & MT6757_VDEC_GCON_CKEN_BIT) == 0u) {
		s->bus_hang_faults++;
	}
	if (reg == MTK_VDEC_REG_CORE &&
	    (s->regs[MTK_VDEC_REG_GCON][MT6757_VDEC_GCON_VDEC_CKEN_SET >> 2] & MT6757_VDEC_GCON_CKEN_BIT) == 0u) {
		s->bus_hang_faults++;
	}

	uint32_t val = s->regs[reg][off >> 2];
	if (reg == MTK_VDEC_REG_SMI_LARB1 && off == MT6757_SMI_LARB1_STAT && s->stall_larb1_busy) {
		val = 1u;
	}
	sim_record(s, false, reg, off, val);
	return val;
}

static void
sim_wr32(void *opaque, mtk_vdec_region_t reg, uint32_t off, uint32_t val)
{
	sim_mt6757_vdec_t *s = (sim_mt6757_vdec_t *)opaque;
	s->total_writes++;
	sim_record(s, true, reg, off, val);

	if ((unsigned)reg >= (unsigned)MTK_VDEC_REG_COUNT || (off >> 2) >= SIM_REG_WORDS) {
		s->bus_hang_faults++;
		return;
	}
	if ((reg == MTK_VDEC_REG_GCON || reg == MTK_VDEC_REG_SMI_LARB1 || reg == MTK_VDEC_REG_CORE) &&
	    !sim_vde_is_powered(s)) {
		s->bus_hang_faults++;
		return;
	}

	if (reg == MTK_VDEC_REG_SCPSYS) {
		s->regs[reg][off >> 2] = val;
		bool spm_unlocked =
		    (s->regs[reg][MT6757_VDEC_SPM_PWR_CFG_EN >> 2] == MT6757_VDEC_SPM_PWR_CFG_KEY);
		if (off == MT6757_VDEC_SPM_VDE_PWR_CON && spm_unlocked) {
			if (!s->fail_vde_pwr_ack) {
				if ((val & MT6757_VDEC_PWR_ON) != 0u) {
					s->regs[reg][MT6757_VDEC_SPM_PWR_STATUS >> 2] |= MT6757_VDEC_STA_VDE_MASK;
				} else {
					s->regs[reg][MT6757_VDEC_SPM_PWR_STATUS >> 2] &= ~MT6757_VDEC_STA_VDE_MASK;
				}
				if ((val & MT6757_VDEC_PWR_ON_2ND) != 0u) {
					s->regs[reg][MT6757_VDEC_SPM_PWR_STATUS_2ND >> 2] |= MT6757_VDEC_STA_VDE_MASK;
				} else {
					s->regs[reg][MT6757_VDEC_SPM_PWR_STATUS_2ND >> 2] &= ~MT6757_VDEC_STA_VDE_MASK;
				}
			}
			if (!s->fail_vde_sram_ack) {
				if ((val & MT6757_VDEC_VDE_SRAM_PDN) != 0u) {
					s->regs[reg][off >> 2] |= MT6757_VDEC_VDE_SRAM_PDN_ACK;
				} else {
					s->regs[reg][off >> 2] &= ~MT6757_VDEC_VDE_SRAM_PDN_ACK;
				}
			}
		} else if (off == MT6757_VDEC_SPM_DIS_PWR_CON && spm_unlocked) {
			if ((val & MT6757_VDEC_PWR_ON) != 0u) {
				s->regs[reg][MT6757_VDEC_SPM_PWR_STATUS >> 2] |= MT6757_VDEC_STA_DIS_MASK;
			}
			if ((val & MT6757_VDEC_PWR_ON_2ND) != 0u) {
				s->regs[reg][MT6757_VDEC_SPM_PWR_STATUS_2ND >> 2] |= MT6757_VDEC_STA_DIS_MASK;
			}
			if ((val & MT6757_VDEC_DIS_SRAM_PDN) == 0u) {
				s->regs[reg][off >> 2] &= ~MT6757_VDEC_DIS_SRAM_PDN_ACK;
			}
		}
		return;
	}

	if (reg == MTK_VDEC_REG_INFRACFG) {
		s->regs[reg][off >> 2] = val;
		if (off == MT6757_VDEC_TOPAXI_PROT_EN) {
			s->regs[reg][MT6757_VDEC_TOPAXI_PROT_STA1 >> 2] = val;
		}
		return;
	}

	if (reg == MTK_VDEC_REG_MMSYS) {
		if (off == MT6757_VDEC_MMSYS_CG_CLR0) {
			s->regs[reg][MT6757_VDEC_MMSYS_CG_CON0 >> 2] &= ~val;
		} else if (off == MT6757_VDEC_MMSYS_CG_SET0) {
			s->regs[reg][MT6757_VDEC_MMSYS_CG_CON0 >> 2] |= val;
		} else {
			s->regs[reg][off >> 2] = val;
		}
		return;
	}

	if (reg == MTK_VDEC_REG_TOPCKGEN) {
		if (off == MT6757_VDEC_CLK_CFG_1_CLR) {
			s->regs[reg][MT6757_VDEC_CLK_CFG_1 >> 2] &= ~val;
		} else if (off == MT6757_VDEC_CLK_CFG_1_SET) {
			s->regs[reg][MT6757_VDEC_CLK_CFG_1 >> 2] |= val;
		} else {
			s->regs[reg][off >> 2] = val;
		}
		return;
	}

	if (reg == MTK_VDEC_REG_GCON) {
		/* CLK_GATE_INVERSE: SET sets STA=1 (ON), CLR clears STA=0 (OFF) */
		if (off == MT6757_VDEC_GCON_VDEC_CKEN_SET) {
			if (!s->fail_gcon_ack) {
				s->regs[reg][MT6757_VDEC_GCON_VDEC_CKEN_SET >> 2] |= val;
			}
		} else if (off == MT6757_VDEC_GCON_VDEC_CKEN_CLR) {
			s->regs[reg][MT6757_VDEC_GCON_VDEC_CKEN_SET >> 2] &= ~val;
		} else if (off == MT6757_VDEC_GCON_LARB_CKEN_SET) {
			if (!s->fail_gcon_ack) {
				s->regs[reg][MT6757_VDEC_GCON_LARB_CKEN_SET >> 2] |= val;
			}
		} else if (off == MT6757_VDEC_GCON_LARB_CKEN_CLR) {
			s->regs[reg][MT6757_VDEC_GCON_LARB_CKEN_SET >> 2] &= ~val;
		} else {
			s->regs[reg][off >> 2] = val;
		}
		return;
	}

	if (reg == MTK_VDEC_REG_CORE) {
		if (off == MT6757_VDEC_MISC_IRQ_STA) {
			/* Simulate exact MTK IRQ clear pulse: bit 4 high clears bit 16 */
			if ((val & MT6757_VDEC_IRQ_ACK_PULSE_MASK) == MT6757_VDEC_IRQ_ACK_PULSE_MASK) {
				s->irq_clear_pulse_seen = true;
				val &= ~MT6757_VDEC_IRQ_DEC_DONE_BIT;
			} else if (s->irq_clear_pulse_seen && (val & MT6757_VDEC_IRQ_CLR_BIT) == 0u) {
				s->irq_clear_deassert_seen = true;
			}
			s->regs[reg][off >> 2] = val;
		} else if (off == MT6757_VDEC_VLD_TRIGGER && val == 1u) {
			s->regs[reg][off >> 2] = val;
			s->decode_in_flight    = true;
			s->decode_delay_count  = 0u;
			if (!s->stall_decode_irq && s->decode_irq_after_delays == 0u) {
				s->regs[reg][MT6757_VDEC_MISC_IRQ_STA >> 2] |= MT6757_VDEC_IRQ_DEC_DONE_BIT;
				s->decode_in_flight = false;
			}
		} else {
			s->regs[reg][off >> 2] = val;
		}
		return;
	}

	s->regs[reg][off >> 2] = val;
}

static void
sim_udelay(void *opaque, uint32_t us)
{
	sim_mt6757_vdec_t *s = (sim_mt6757_vdec_t *)opaque;
	s->total_delays_us += us;
	if (s->decode_in_flight && !s->stall_decode_irq) {
		s->decode_delay_count++;
		if (s->decode_delay_count >= s->decode_irq_after_delays) {
			s->regs[MTK_VDEC_REG_CORE][MT6757_VDEC_MISC_IRQ_STA >> 2] |=
			    MT6757_VDEC_IRQ_DEC_DONE_BIT;
			s->decode_in_flight = false;
		}
	}
}

static mtk_vdec_hal_t
sim_make_hal(sim_mt6757_vdec_t *s)
{
	mtk_vdec_hal_t hal = {
		.opaque = s,
		.rd32   = sim_rd32,
		.wr32   = sim_wr32,
		.udelay = sim_udelay
	};
	return hal;
}

/* =========================================================================
 * Bitstream Writer Helper (for generating real valid H.264 Annex-B & AVCC!)
 * ========================================================================= */

typedef struct {
	uint8_t *buf;
	size_t   cap;
	size_t   bit_pos;
} bw_t;

static void
bw_put_bits(bw_t *bw, uint32_t val, uint32_t n)
{
	for (uint32_t i = 0u; i < n; i++) {
		uint32_t bit = (val >> (n - 1u - i)) & 1u;
		size_t byte_i = bw->bit_pos >> 3u;
		uint32_t bit_i = 7u - (uint32_t)(bw->bit_pos & 7u);
		if (byte_i < bw->cap) {
			if (bit != 0u) {
				bw->buf[byte_i] |= (uint8_t)(1u << bit_i);
			}
		}
		bw->bit_pos++;
	}
}

static void
bw_put_ue(bw_t *bw, uint32_t v)
{
	uint32_t code = v + 1u;
	uint32_t bits = 0u;
	uint32_t tmp  = code;
	while (tmp > 1u) {
		tmp >>= 1u;
		bits++;
	}
	bw_put_bits(bw, 0u, bits);
	bw_put_bits(bw, code, bits + 1u);
}

static void
bw_put_se(bw_t *bw, int32_t v)
{
	uint32_t code = (v > 0) ? (uint32_t)(2 * v - 1) : (uint32_t)(-2 * v);
	bw_put_ue(bw, code);
}

static size_t
bw_finish(bw_t *bw)
{
	/* RBSP stop bit + zero padding */
	bw_put_bits(bw, 1u, 1u);
	while ((bw->bit_pos & 7u) != 0u) {
		bw_put_bits(bw, 0u, 1u);
	}
	return bw->bit_pos >> 3u;
}

/* Build a real valid H.264 High/Baseline SPS RBSP + escape 0x000003 if present */
static size_t
build_h264_sps_nal(uint8_t *out, size_t cap, uint8_t profile_idc, uint8_t level_idc,
                   uint32_t width, uint32_t height, uint32_t max_refs, bool high_420,
                   bool add_emulation_epb)
{
	uint8_t rbsp[64];
	memset(rbsp, 0, sizeof(rbsp));
	bw_t bw = { .buf = rbsp, .cap = sizeof(rbsp), .bit_pos = 0u };

	uint32_t mb_w = (width + 15u) / 16u;
	uint32_t mb_h = (height + 15u) / 16u;
	uint32_t crop_r = (mb_w * 16u - width) / 2u;
	uint32_t crop_b = (mb_h * 16u - height) / 2u;

	bw_put_bits(&bw, profile_idc, 8u);
	bw_put_bits(&bw, 0x00u, 8u); /* constraint_set_flags */
	bw_put_bits(&bw, level_idc, 8u);
	bw_put_ue(&bw, 0u); /* sps_id = 0 */
	if (high_420) {
		bw_put_ue(&bw, 1u); /* chroma_format_idc = 1 (4:2:0) */
		bw_put_ue(&bw, 0u); /* bit_depth_luma_minus8 = 0 */
		bw_put_ue(&bw, 0u); /* bit_depth_chroma_minus8 = 0 */
		bw_put_bits(&bw, 0u, 1u); /* qpprime_y_zero_transform_bypass_flag */
		bw_put_bits(&bw, 0u, 1u); /* seq_scaling_matrix_present_flag */
	}
	bw_put_ue(&bw, 0u); /* log2_max_frame_num_minus4 = 0 -> 4 */
	bw_put_ue(&bw, 0u); /* pic_order_cnt_type = 0 */
	bw_put_ue(&bw, 2u); /* log2_max_pic_order_cnt_lsb_minus4 = 2 -> 6 */
	bw_put_ue(&bw, max_refs);
	bw_put_bits(&bw, 0u, 1u); /* gaps_in_frame_num_value_allowed_flag */
	bw_put_ue(&bw, mb_w - 1u);
	bw_put_ue(&bw, mb_h - 1u);
	bw_put_bits(&bw, 1u, 1u); /* frame_mbs_only_flag = 1 */
	bw_put_bits(&bw, 1u, 1u); /* direct_8x8_inference_flag = 1 */
	if (crop_r > 0u || crop_b > 0u) {
		bw_put_bits(&bw, 1u, 1u); /* frame_cropping_flag = 1 */
		bw_put_ue(&bw, 0u);
		bw_put_ue(&bw, crop_r);
		bw_put_ue(&bw, 0u);
		bw_put_ue(&bw, crop_b);
	} else {
		bw_put_bits(&bw, 0u, 1u);
	}
	bw_put_bits(&bw, 0u, 1u); /* vui_parameters_present_flag */
	size_t rlen = bw_finish(&bw);

	size_t pos = 0u;
	if (pos < cap) out[pos++] = 0x67u; /* nal_ref_idc=3, nal_unit_type=7 (SPS) */
	if (add_emulation_epb) {
		/* Escape any 0x00 0x00 0x00..0x03 sequences properly, plus force a known EPB test */
		uint32_t z = 0u;
		for (size_t i = 0u; i < rlen && pos < cap; i++) {
			if (z >= 2u && rbsp[i] <= 0x03u && pos < cap) {
				out[pos++] = 0x03u;
				z = 0u;
			}
			if (pos < cap) {
				out[pos++] = rbsp[i];
			}
			z = (rbsp[i] == 0x00u) ? (z + 1u) : 0u;
		}
	} else {
		for (size_t i = 0u; i < rlen && pos < cap; i++) {
			out[pos++] = rbsp[i];
		}
	}
	return pos;
}

static size_t
build_h264_pps_nal(uint8_t *out, size_t cap, bool cabac)
{
	uint8_t rbsp[32];
	memset(rbsp, 0, sizeof(rbsp));
	bw_t bw = { .buf = rbsp, .cap = sizeof(rbsp), .bit_pos = 0u };

	bw_put_ue(&bw, 0u); /* pps_id */
	bw_put_ue(&bw, 0u); /* sps_id */
	bw_put_bits(&bw, cabac ? 1u : 0u, 1u);
	bw_put_bits(&bw, 0u, 1u); /* bottom_field_pic_order */
	bw_put_ue(&bw, 0u); /* num_slice_groups_minus1 */
	bw_put_ue(&bw, 3u); /* num_ref_idx_l0_default_active_minus1 -> 4 */
	bw_put_ue(&bw, 0u); /* num_ref_idx_l1_default_active_minus1 -> 1 */
	bw_put_bits(&bw, 1u, 1u); /* weighted_pred */
	bw_put_bits(&bw, 2u, 2u); /* weighted_bipred_idc */
	bw_put_se(&bw, -2);       /* pic_init_qp_minus26 -> 24 */
	bw_put_se(&bw, 0);        /* pic_init_qs_minus26 */
	bw_put_se(&bw, 0);        /* chroma_qp_index_offset */
	bw_put_bits(&bw, 1u, 1u); /* deblocking_filter_control_present */
	size_t rlen = bw_finish(&bw);

	out[0] = 0x68u; /* nal_ref_idc=3, type=8 (PPS) */
	if (1u + rlen > cap) return 0u;
	memcpy(out + 1u, rbsp, rlen);
	return 1u + rlen;
}

static size_t
build_h264_slice_nal(uint8_t *out, size_t cap, bool is_idr, uint32_t slice_type,
                     uint32_t frame_num, uint32_t idr_pic_id, uint32_t poc_lsb)
{
	uint8_t rbsp[32];
	memset(rbsp, 0, sizeof(rbsp));
	bw_t bw = { .buf = rbsp, .cap = sizeof(rbsp), .bit_pos = 0u };

	bw_put_ue(&bw, 0u);         /* first_mb_in_slice */
	bw_put_ue(&bw, slice_type); /* slice_type (2 or 7 = I, 0 or 5 = P) */
	bw_put_ue(&bw, 0u);         /* pps_id */
	bw_put_bits(&bw, frame_num, 4u); /* log2_max_frame_num = 4 */
	if (is_idr) {
		bw_put_ue(&bw, idr_pic_id);
	}
	bw_put_bits(&bw, poc_lsb, 6u); /* log2_max_poc_lsb = 6 */
	size_t rlen = bw_finish(&bw);

	out[0] = is_idr ? 0x65u : 0x41u;
	if (1u + rlen > cap) return 0u;
	memcpy(out + 1u, rbsp, rlen);
	return 1u + rlen;
}

/* =========================================================================
 * Test 1: Strict meizu_vdec=0 Gate (ZERO MMIO reads, ZERO MMIO writes!)
 * ========================================================================= */

static void
test_disabled_zero_mmio_gate(void)
{
	sim_mt6757_vdec_t sim;
	mtk_vdec_ctx_t ctx;
	mtk_vdec_hal_t hal;
	meizu_vdec_caps_t caps;
	meizu_vdec_stats_t st;
	meizu_vdec_session_cfg_t cfg;
	meizu_vdec_decode_req_t req;
	meizu_vdec_wait_isr_t w;

	sim_reset(&sim, true);
	hal = sim_make_hal(&sim);

	CHECK_EQ(mtk_vdec_ctx_init(&ctx, &hal, false, 0x80000000ULL, 64ULL * 1024u * 1024u, 100u),
	         MTK_VDEC_OK, "ctx init disabled");
	CHECK_EQ(mtk_vdec_power_on(&ctx), MTK_VDEC_ERR_DISABLED, "power_on blocked when disabled");
	CHECK_EQ(mtk_vdec_power_off(&ctx), MTK_VDEC_ERR_DISABLED, "power_off blocked when disabled");
	CHECK_EQ(mtk_vdec_soft_reset(&ctx), MTK_VDEC_ERR_DISABLED, "soft_reset blocked when disabled");
	CHECK_EQ(mtk_vdec_config_smi_larb1_pa_bypass(&ctx), MTK_VDEC_ERR_DISABLED, "larb1 blocked");
	CHECK_EQ(mtk_vdec_wait_isr(&ctx, 10u, &w), MTK_VDEC_ERR_DISABLED, "wait_isr blocked");

	memset(&cfg, 0, sizeof(cfg));
	cfg.codec      = MEIZU_VDEC_CODEC_H264;
	cfg.pixfmt     = MEIZU_VDEC_FMT_NV12;
	cfg.max_width  = 1920u;
	cfg.max_height = 1080u;
	cfg.dpb_slots  = 8u;
	CHECK_EQ(mtk_vdec_create_session(&ctx, &cfg), MTK_VDEC_ERR_DISABLED, "create_session blocked");

	memset(&req, 0, sizeof(req));
	req.session_id     = 1u;
	req.bitstream_pa   = 0x90000000ULL;
	req.bitstream_size = 4096u;
	CHECK_EQ(mtk_vdec_decode_frame(&ctx, &req), MTK_VDEC_ERR_DISABLED, "decode_frame blocked");
	CHECK_EQ(mtk_vdec_flush_session(&ctx, 1u), MTK_VDEC_ERR_DISABLED, "flush blocked");
	CHECK(!mtk_vdec_handle_isr(&ctx), "isr ignored when disabled");
	mtk_vdec_quiesce(&ctx);

	mtk_vdec_fill_caps(&ctx, &caps);
	CHECK_EQ(caps.hw_enabled, 0u, "caps hw_enabled=0");
	CHECK_EQ(caps.hw_powered, 0u, "caps hw_powered=0");
	CHECK_EQ(caps.irq_gic_id, 251u, "caps irq_gic_id=251");
	CHECK_EQ(caps.larb1_port_count, 7u, "caps larb1_port_count=7");

	mtk_vdec_fill_stats(&ctx, &st);
	CHECK_EQ(st.read_count, 0u, "disabled: logic read_count == 0");
	CHECK_EQ(st.write_count, 0u, "disabled: logic write_count == 0");
	CHECK(st.blocked_ops >= 8u, "disabled: blocked_ops counted");
	CHECK_EQ(sim.total_reads, 0u, "disabled: ZERO hardware MMIO reads!");
	CHECK_EQ(sim.total_writes, 0u, "disabled: ZERO hardware MMIO writes!");
	CHECK_EQ(sim.bus_hang_faults, 0u, "disabled: zero bus hangs");
}

/* =========================================================================
 * Test 2: Exact Power-On / Power-Off Ordering, SMI_LARB1 PA-Bypass & Timeouts
 * ========================================================================= */

static void
test_power_fsm_and_larb1(void)
{
	sim_mt6757_vdec_t sim;
	mtk_vdec_ctx_t ctx;
	mtk_vdec_hal_t hal;

	/* 2a: Normal power-on with LK SYS_DIS already ON */
	sim_reset(&sim, true);
	hal = sim_make_hal(&sim);
	CHECK_EQ(mtk_vdec_ctx_init(&ctx, &hal, true, 0x80000000ULL, 64ULL * 1024u * 1024u, 50u),
	         MTK_VDEC_OK, "ctx init enabled");
	CHECK_EQ(mtk_vdec_power_on(&ctx), MTK_VDEC_OK, "power_on succeeds");
	CHECK(ctx.powered, "ctx.powered == true");
	CHECK_EQ(ctx.hw_state, MTK_VDEC_HW_IDLE, "hw_state == IDLE");
	CHECK(!ctx.dis_powered_by_us, "did not re-power LK SYS_DIS");
	CHECK_EQ(sim.bus_hang_faults, 0u, "zero bus-hang faults during power_on!");

	/* Verify TOPCKGEN CLK_CFG_1 mux = SYSPLL1_D2 (3 << 8) and PDN bit 15 = 0 */
	uint32_t cfg1 = sim.regs[MTK_VDEC_REG_TOPCKGEN][MT6757_VDEC_CLK_CFG_1 >> 2];
	CHECK_EQ((cfg1 & MT6757_VDEC_TOP_PDN_BIT), 0u, "TOP_MUX_VDEC ungated");
	CHECK_EQ((cfg1 & MT6757_VDEC_TOP_MUX_MASK) >> MT6757_VDEC_TOP_MUX_SHIFT,
	         MT6757_VDEC_MUX_SYSPLL1_D2, "TOP_MUX_VDEC = SYSPLL1_D2");

	/* Verify SYS_VDE MTCMOS final state */
	uint32_t vde_con = sim.regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_VDE_PWR_CON >> 2];
	CHECK((vde_con & MT6757_VDEC_PWR_ON) != 0u, "VDE PWR_ON=1");
	CHECK((vde_con & MT6757_VDEC_PWR_ON_2ND) != 0u, "VDE PWR_ON_2ND=1");
	CHECK((vde_con & MT6757_VDEC_PWR_RST_B) != 0u, "VDE PWR_RST_B=1");
	CHECK((vde_con & MT6757_VDEC_PWR_ISO) == 0u, "VDE PWR_ISO=0");
	CHECK((vde_con & MT6757_VDEC_PWR_CLK_DIS) == 0u, "VDE PWR_CLK_DIS=0");
	CHECK((vde_con & MT6757_VDEC_VDE_SRAM_PDN) == 0u, "VDE SRAM_PDN=0");
	CHECK((vde_con & MT6757_VDEC_VDE_SRAM_PDN_ACK) == 0u, "VDE SRAM_PDN_ACK=0");

	/* Verify VDEC_GCON INVERSE clocks both ON (bit 0 == 1) */
	CHECK_EQ(sim.regs[MTK_VDEC_REG_GCON][MT6757_VDEC_GCON_VDEC_CKEN_SET >> 2] & 1u, 1u,
	         "VDEC_GCON VDEC_CKEN=1");
	CHECK_EQ(sim.regs[MTK_VDEC_REG_GCON][MT6757_VDEC_GCON_LARB_CKEN_SET >> 2] & 1u, 1u,
	         "VDEC_GCON LARB_CKEN=1");

	/* Verify ALL 7 SMI_LARB1 ports have PA-bypass (MMU_EN bit 0 == 0, upper bits preserved) */
	for (uint32_t p = 0u; p < MT6757_SMI_LARB1_PORT_COUNT; p++) {
		uint32_t nsec = sim.regs[MTK_VDEC_REG_SMI_LARB1][MT6757_SMI_LARB1_NON_SEC_CON(p) >> 2];
		CHECK_EQ(nsec & MT6757_SMI_LARB1_MMU_EN_BIT, 0u, "SMI_LARB1 port MMU_EN cleared");
		CHECK_EQ(nsec, 0x2u, "SMI_LARB1 port upper bits preserved");
	}

	/* Verify strict write ordering: SYS_VDE before VDEC_GCON before SMI_LARB1 before VDEC_CORE */
	int idx_vde = -1, idx_gcon = -1, idx_larb1 = -1, idx_core = -1;
	for (uint32_t i = 0u; i < sim.trace_len; i++) {
		if (!sim.trace[i].is_write) continue;
		if (idx_vde < 0 && sim.trace[i].reg == MTK_VDEC_REG_SCPSYS &&
		    sim.trace[i].off == MT6757_VDEC_SPM_VDE_PWR_CON) idx_vde = (int)i;
		if (idx_gcon < 0 && sim.trace[i].reg == MTK_VDEC_REG_GCON) idx_gcon = (int)i;
		if (idx_larb1 < 0 && sim.trace[i].reg == MTK_VDEC_REG_SMI_LARB1) idx_larb1 = (int)i;
		if (idx_core < 0 && sim.trace[i].reg == MTK_VDEC_REG_CORE) idx_core = (int)i;
	}
	CHECK(idx_vde >= 0 && idx_gcon > idx_vde && idx_larb1 > idx_gcon && idx_core > idx_larb1,
	      "strict power-on order: SYS_VDE -> VDEC_GCON -> SMI_LARB1 -> VDEC_CORE");

	/* Power-off and verify LK's SYS_DIS stays untouched */
	CHECK_EQ(mtk_vdec_power_off(&ctx), MTK_VDEC_OK, "power_off succeeds");
	CHECK(!ctx.powered, "ctx.powered == false");
	CHECK_EQ(ctx.hw_state, MTK_VDEC_HW_OFF, "hw_state == OFF");
	CHECK_EQ(sim.regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_PWR_STATUS >> 2] & MT6757_VDEC_STA_VDE_MASK,
	         0u, "VDE PWR_STATUS cleared");
	CHECK_EQ(sim.regs[MTK_VDEC_REG_SCPSYS][MT6757_VDEC_SPM_PWR_STATUS >> 2] & MT6757_VDEC_STA_DIS_MASK,
	         MT6757_VDEC_STA_DIS_MASK, "LK SYS_DIS preserved ON!");
	CHECK_EQ(sim.regs[MTK_VDEC_REG_TOPCKGEN][MT6757_VDEC_CLK_CFG_1 >> 2] & MT6757_VDEC_TOP_PDN_BIT,
	         MT6757_VDEC_TOP_PDN_BIT, "TOP_MUX_VDEC gated on power-off");
	CHECK_EQ(sim.bus_hang_faults, 0u, "zero bus hangs after power_off");

	/* 2b: Cold boot where SYS_DIS + TOPAXI + SMI_COMMON were OFF */
	sim_reset(&sim, false);
	CHECK_EQ(mtk_vdec_ctx_init(&ctx, &hal, true, 0x80000000ULL, 64ULL * 1024u * 1024u, 50u),
	         MTK_VDEC_OK, "ctx init cold");
	CHECK_EQ(mtk_vdec_power_on(&ctx), MTK_VDEC_OK, "cold power_on brings up SYS_DIS + TOPAXI + SMI_COMMON + SYS_VDE");
	CHECK(ctx.dis_powered_by_us, "recorded dis_powered_by_us");
	CHECK(ctx.smi_common_by_us, "recorded smi_common_by_us");
	CHECK_EQ(sim.regs[MTK_VDEC_REG_INFRACFG][MT6757_VDEC_TOPAXI_PROT_STA1 >> 2] & MT6757_VDEC_PROT_DIS_MASK,
	         0u, "TOPAXI DIS protection released");
	CHECK_EQ(sim.regs[MTK_VDEC_REG_MMSYS][MT6757_VDEC_MMSYS_CG_CON0 >> 2] & 1u, 0u,
	         "SMI_COMMON ungated");
	CHECK_EQ(sim.bus_hang_faults, 0u, "zero bus hangs on cold bringup");

	/* 2c: Timeout paths (PWR ACK, SRAM ACK, VDEC_GCON ACK, LARB1 busy) */
	sim_reset(&sim, true);
	sim.fail_vde_pwr_ack = true;
	(void)mtk_vdec_ctx_init(&ctx, &hal, true, 0x80000000ULL, 64ULL * 1024u * 1024u, 10u);
	CHECK_EQ(mtk_vdec_power_on(&ctx), MTK_VDEC_ERR_TIMEOUT_PWR, "VDE PWR_STATUS timeout detected");

	sim_reset(&sim, true);
	sim.fail_vde_sram_ack = true;
	(void)mtk_vdec_ctx_init(&ctx, &hal, true, 0x80000000ULL, 64ULL * 1024u * 1024u, 10u);
	CHECK_EQ(mtk_vdec_power_on(&ctx), MTK_VDEC_ERR_TIMEOUT_SRAM, "VDE SRAM_PDN_ACK timeout detected");

	sim_reset(&sim, true);
	sim.fail_gcon_ack = true;
	(void)mtk_vdec_ctx_init(&ctx, &hal, true, 0x80000000ULL, 64ULL * 1024u * 1024u, 10u);
	CHECK_EQ(mtk_vdec_power_on(&ctx), MTK_VDEC_ERR_TIMEOUT_CG, "VDEC_GCON CG ACK timeout detected");

	sim_reset(&sim, true);
	sim.stall_larb1_busy = true;
	(void)mtk_vdec_ctx_init(&ctx, &hal, true, 0x80000000ULL, 64ULL * 1024u * 1024u, 10u);
	CHECK_EQ(mtk_vdec_power_on(&ctx), MTK_VDEC_ERR_TIMEOUT_LARB, "SMI_LARB1 busy timeout detected");
}

/* =========================================================================
 * Test 3: H.264 Annex-B, AVCC (avcC), Emulation-Prevention & HEVC/VP9 Parsers
 * ========================================================================= */

static void
test_bitstream_parsers(void)
{
	/* 3a: Emulation-prevention 0x00 0x00 0x03 unescaping */
	const uint8_t epb_src[] = { 0x64u, 0x00u, 0x00u, 0x03u, 0x00u, 0x28u, 0x00u, 0x00u, 0x03u, 0x01u, 0xFFu };
	uint8_t epb_dst[16];
	size_t ulen = mtk_vdec_rbsp_unescape(epb_src, sizeof(epb_src), epb_dst, sizeof(epb_dst));
	CHECK_EQ(ulen, 9u, "EPB unescape removes two 0x03 bytes");
	CHECK_EQ(epb_dst[0], 0x64u, "EPB byte 0");
	CHECK_EQ(epb_dst[1], 0x00u, "EPB byte 1");
	CHECK_EQ(epb_dst[2], 0x00u, "EPB byte 2");
	CHECK_EQ(epb_dst[3], 0x00u, "EPB byte 3 (0x03 removed)");
	CHECK_EQ(epb_dst[4], 0x28u, "EPB byte 4");
	CHECK_EQ(epb_dst[7], 0x01u, "EPB byte 7 (second 0x03 removed)");
	CHECK_EQ(epb_dst[8], 0xFFu, "EPB byte 8");

	/* 3b: Real valid H.264 High Profile 1920x1080 Annex-B stream (SPS + PPS + IDR + P-slice) */
	uint8_t sps_nal[64], pps_nal[32], idr_nal[32], p_nal[32];
	size_t sps_len = build_h264_sps_nal(sps_nal, sizeof(sps_nal), 100u, 41u, 1920u, 1080u, 4u, true, true);
	size_t pps_len = build_h264_pps_nal(pps_nal, sizeof(pps_nal), true);
	size_t idr_len = build_h264_slice_nal(idr_nal, sizeof(idr_nal), true, 7u, 0u, 1u, 0u);
	size_t p_len   = build_h264_slice_nal(p_nal, sizeof(p_nal), false, 5u, 1u, 0u, 2u);
	CHECK(sps_len >= 8u && pps_len >= 4u && idr_len >= 3u && p_len >= 3u, "valid H.264 NALs built");

	uint8_t annexb[256];
	size_t pos = 0u;
	/* 4-byte start code + SPS */
	annexb[pos++] = 0u; annexb[pos++] = 0u; annexb[pos++] = 0u; annexb[pos++] = 1u;
	memcpy(annexb + pos, sps_nal, sps_len); pos += sps_len;
	/* 3-byte start code + PPS */
	annexb[pos++] = 0u; annexb[pos++] = 0u; annexb[pos++] = 1u;
	memcpy(annexb + pos, pps_nal, pps_len); pos += pps_len;
	/* 4-byte start code + IDR */
	annexb[pos++] = 0u; annexb[pos++] = 0u; annexb[pos++] = 0u; annexb[pos++] = 1u;
	memcpy(annexb + pos, idr_nal, idr_len); pos += idr_len;
	/* 3-byte start code + non-IDR P-slice */
	annexb[pos++] = 0u; annexb[pos++] = 0u; annexb[pos++] = 1u;
	memcpy(annexb + pos, p_nal, p_len); pos += p_len;

	size_t cur = 0u;
	const uint8_t *nal = NULL;
	size_t nlen = 0u;
	mtk_vdec_h264_sps_t sps;
	mtk_vdec_h264_pps_t pps;
	mtk_vdec_h264_slice_t sl_idr, sl_p;

	CHECK(mtk_vdec_annexb_next_nal(annexb, pos, &cur, &nal, &nlen), "Annex-B NAL 1 (SPS)");
	CHECK_EQ(mtk_vdec_h264_parse_sps(nal, nlen, &sps), MTK_VDEC_OK, "parse High 1080p SPS");
	CHECK(sps.valid, "sps.valid");
	CHECK_EQ(sps.profile_idc, 100u, "SPS High profile_idc=100");
	CHECK_EQ(sps.level_idc, 41u, "SPS level_idc=41 (L4.1)");
	CHECK_EQ(sps.chroma_format_idc, 1u, "SPS chroma 4:2:0");
	CHECK_EQ(sps.max_num_ref_frames, 4u, "SPS max_num_ref_frames=4");
	CHECK_EQ(sps.width, 1920u, "SPS cropped width=1920");
	CHECK_EQ(sps.height, 1080u, "SPS cropped height=1080 (1088-8)");

	CHECK(mtk_vdec_annexb_next_nal(annexb, pos, &cur, &nal, &nlen), "Annex-B NAL 2 (PPS)");
	CHECK_EQ(mtk_vdec_h264_parse_pps(nal, nlen, &pps), MTK_VDEC_OK, "parse PPS");
	CHECK(pps.valid && pps.cabac, "PPS valid & CABAC=1");
	CHECK_EQ(pps.num_ref_idx_l0_active, 4u, "PPS L0 ref_idx=4");
	CHECK_EQ(pps.pic_init_qp, 24, "PPS pic_init_qp=24");

	CHECK(mtk_vdec_annexb_next_nal(annexb, pos, &cur, &nal, &nlen), "Annex-B NAL 3 (IDR)");
	CHECK_EQ(mtk_vdec_h264_parse_slice_hdr(nal, nlen, &sps, &sl_idr), MTK_VDEC_OK, "parse IDR slice");
	CHECK(sl_idr.valid && sl_idr.is_idr, "IDR detected");
	CHECK_EQ(sl_idr.slice_type, 2u, "IDR slice_type=I (2)");
	CHECK_EQ(sl_idr.idr_pic_id, 1u, "IDR idr_pic_id=1");
	CHECK_EQ(sl_idr.poc_lsb, 0u, "IDR poc_lsb=0");

	CHECK(mtk_vdec_annexb_next_nal(annexb, pos, &cur, &nal, &nlen), "Annex-B NAL 4 (P-slice)");
	CHECK_EQ(mtk_vdec_h264_parse_slice_hdr(nal, nlen, &sps, &sl_p), MTK_VDEC_OK, "parse P slice");
	CHECK(sl_p.valid && !sl_p.is_idr, "non-IDR detected");
	CHECK_EQ(sl_p.slice_type, 0u, "P slice_type=0");
	CHECK_EQ(sl_p.frame_num, 1u, "P frame_num=1");
	CHECK_EQ(sl_p.poc_lsb, 2u, "P poc_lsb=2");
	CHECK(!mtk_vdec_annexb_next_nal(annexb, pos, &cur, &nal, &nlen), "Annex-B EOF");

	/* 3c: Baseline 320x240 SPS without High profile fields */
	uint8_t base_sps[64];
	size_t base_len = build_h264_sps_nal(base_sps, sizeof(base_sps), 66u, 20u, 320u, 240u, 2u, false, false);
	mtk_vdec_h264_sps_t bsps;
	CHECK_EQ(mtk_vdec_h264_parse_sps(base_sps, base_len, &bsps), MTK_VDEC_OK, "parse Baseline 320x240 SPS");
	CHECK_EQ(bsps.profile_idc, 66u, "Baseline profile=66");
	CHECK_EQ(bsps.width, 320u, "Baseline width=320");
	CHECK_EQ(bsps.height, 240u, "Baseline height=240");
	CHECK_EQ(bsps.max_num_ref_frames, 2u, "Baseline max_refs=2");

	/* 3d: Real valid ISO/IEC 14496-15 AVCC (`avcC`) extradata box + 4-byte length-prefixed NALU */
	uint8_t avcc_box[128];
	size_t ap = 0u;
	avcc_box[ap++] = 0x01u; /* configurationVersion */
	avcc_box[ap++] = 100u;  /* AVCProfileIndication */
	avcc_box[ap++] = 0x00u; /* profile_compatibility */
	avcc_box[ap++] = 41u;   /* AVCLevelIndication */
	avcc_box[ap++] = 0xFFu; /* 6 reserved 1s + lengthSizeMinusOne=3 -> 4 bytes */
	avcc_box[ap++] = 0xE1u; /* 3 reserved 1s + numOfSequenceParameterSets=1 */
	avcc_box[ap++] = (uint8_t)(sps_len >> 8u);
	avcc_box[ap++] = (uint8_t)(sps_len & 0xFFu);
	memcpy(avcc_box + ap, sps_nal, sps_len); ap += sps_len;
	avcc_box[ap++] = 0x01u; /* numOfPictureParameterSets=1 */
	avcc_box[ap++] = (uint8_t)(pps_len >> 8u);
	avcc_box[ap++] = (uint8_t)(pps_len & 0xFFu);
	memcpy(avcc_box + ap, pps_nal, pps_len); ap += pps_len;

	uint32_t nal_len_sz = 0u;
	mtk_vdec_h264_sps_t avcc_sps;
	mtk_vdec_h264_pps_t avcc_pps;
	CHECK_EQ(mtk_vdec_parse_avcc_config(avcc_box, ap, &nal_len_sz, &avcc_sps, &avcc_pps),
	         MTK_VDEC_OK, "parse avcC configuration record");
	CHECK_EQ(nal_len_sz, 4u, "avcC nal_len_sz=4");
	CHECK_EQ(avcc_sps.width, 1920u, "avcC SPS width=1920");
	CHECK_EQ(avcc_sps.height, 1080u, "avcC SPS height=1080");
	CHECK(avcc_pps.valid && avcc_pps.cabac, "avcC PPS valid");

	/* Length-prefixed AVCC IDR frame */
	uint8_t avcc_frm[64];
	avcc_frm[0] = 0u; avcc_frm[1] = 0u; avcc_frm[2] = 0u; avcc_frm[3] = (uint8_t)idr_len;
	memcpy(avcc_frm + 4u, idr_nal, idr_len);
	cur = 0u;
	CHECK(mtk_vdec_avcc_next_nal(avcc_frm, 4u + idr_len, 4u, &cur, &nal, &nlen), "AVCC 4-byte NALU");
	CHECK_EQ(nlen, idr_len, "AVCC NALU length exact");
	CHECK_EQ(nal[0] & 0x1Fu, H264_NAL_IDR_SLICE, "AVCC NALU type IDR");

	/* Malformed/truncated SPS rejection (zero UB/overflow) */
	const uint8_t bad_sps[] = { 0x67u, 0x64u, 0x00u, 0x00u };
	CHECK_EQ(mtk_vdec_h264_parse_sps(bad_sps, sizeof(bad_sps), &bsps), MTK_VDEC_ERR_PARSE,
	         "truncated SPS rejected");
	const uint8_t bad_forbid[] = { 0xE7u, 0x42u, 0x00u, 0x1Eu, 0x80u };
	CHECK_EQ(mtk_vdec_h264_parse_sps(bad_forbid, sizeof(bad_forbid), &bsps), MTK_VDEC_ERR_PARSE,
	         "forbidden_zero_bit=1 rejected");
	const uint8_t bad_avcc[] = { 0x02u, 0x64u, 0x00u, 0x29u, 0xFFu, 0xE1u, 0x00u };
	CHECK_EQ(mtk_vdec_parse_avcc_config(bad_avcc, sizeof(bad_avcc), &nal_len_sz, &avcc_sps, &avcc_pps),
	         MTK_VDEC_ERR_PARSE, "bad avcC version rejected");

	/* 3e: HEVC NAL header classifier */
	mtk_vdec_hevc_nal_t hn;
	const uint8_t hevc_vps[2]   = { (uint8_t)(HEVC_NAL_VPS << 1u), 0x01u };
	const uint8_t hevc_sps[2]   = { (uint8_t)(HEVC_NAL_SPS << 1u), 0x01u };
	const uint8_t hevc_pps[2]   = { (uint8_t)(HEVC_NAL_PPS << 1u), 0x01u };
	const uint8_t hevc_idr[2]   = { (uint8_t)(HEVC_NAL_IDR_W_RADL << 1u), 0x01u };
	const uint8_t hevc_cra[2]   = { (uint8_t)(HEVC_NAL_CRA_NUT << 1u), 0x01u };
	const uint8_t hevc_trail[2] = { (uint8_t)(HEVC_NAL_TRAIL_R << 1u), 0x02u };
	const uint8_t hevc_sei[2]   = { (uint8_t)(HEVC_NAL_SEI_PREFIX << 1u), 0x01u };
	const uint8_t hevc_bad1[2]  = { 0x80u | (HEVC_NAL_SPS << 1u), 0x01u }; /* forbidden=1 */
	const uint8_t hevc_bad2[2]  = { (uint8_t)(HEVC_NAL_SPS << 1u), 0x00u }; /* tid=0 */

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_vps, 2u, &hn), MTK_VDEC_OK, "HEVC VPS");
	CHECK_EQ(hn.cls, MTK_HEVC_CLASS_VPS, "HEVC class VPS");
	CHECK(!hn.is_vcl, "VPS non-VCL");

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_sps, 2u, &hn), MTK_VDEC_OK, "HEVC SPS");
	CHECK_EQ(hn.cls, MTK_HEVC_CLASS_SPS, "HEVC class SPS");

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_pps, 2u, &hn), MTK_VDEC_OK, "HEVC PPS");
	CHECK_EQ(hn.cls, MTK_HEVC_CLASS_PPS, "HEVC class PPS");

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_idr, 2u, &hn), MTK_VDEC_OK, "HEVC IDR_W_RADL");
	CHECK_EQ(hn.cls, MTK_HEVC_CLASS_IRAP_IDR, "HEVC class IRAP_IDR");
	CHECK(hn.is_vcl && hn.is_irap && hn.is_idr, "HEVC IDR flags");

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_cra, 2u, &hn), MTK_VDEC_OK, "HEVC CRA");
	CHECK_EQ(hn.cls, MTK_HEVC_CLASS_IRAP_CRA_BLA, "HEVC class CRA");
	CHECK(hn.is_irap && !hn.is_idr, "HEVC CRA irap & !idr");

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_trail, 2u, &hn), MTK_VDEC_OK, "HEVC TRAIL_R");
	CHECK_EQ(hn.cls, MTK_HEVC_CLASS_VCL_NON_IRAP, "HEVC class VCL_NON_IRAP");
	CHECK_EQ(hn.temporal_id, 2u, "HEVC temporal_id=2");

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_sei, 2u, &hn), MTK_VDEC_OK, "HEVC SEI");
	CHECK_EQ(hn.cls, MTK_HEVC_CLASS_SEI_META, "HEVC class SEI");

	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_bad1, 2u, &hn), MTK_VDEC_ERR_PARSE, "HEVC forbidden=1 rejected");
	CHECK_EQ(mtk_vdec_hevc_parse_nal_hdr(hevc_bad2, 2u, &hn), MTK_VDEC_ERR_PARSE, "HEVC tid=0 rejected");

	/* 3f: VP9 uncompressed header classifier */
	mtk_vdec_vp9_hdr_t vh;
	const uint8_t vp9_kf[2]    = { 0x82u, 0x49u }; /* marker=10, prof=0, show_ex=0, frame_type=0 (KF), show=1 */
	const uint8_t vp9_inter[2] = { 0x86u, 0x00u }; /* marker=10, prof=0, show_ex=0, frame_type=1 (inter), show=1 */
	const uint8_t vp9_bad[2]   = { 0x00u, 0x00u };
	CHECK_EQ(mtk_vdec_vp9_parse_hdr(vp9_kf, 2u, &vh), MTK_VDEC_OK, "VP9 keyframe");
	CHECK(vh.valid && vh.is_keyframe && vh.profile == 0u, "VP9 KF flags");
	CHECK_EQ(mtk_vdec_vp9_parse_hdr(vp9_inter, 2u, &vh), MTK_VDEC_OK, "VP9 interframe");
	CHECK(vh.valid && !vh.is_keyframe, "VP9 inter flags");
	CHECK_EQ(mtk_vdec_vp9_parse_hdr(vp9_bad, 2u, &vh), MTK_VDEC_ERR_PARSE, "VP9 bad marker rejected");
}

/* =========================================================================
 * Test 4: Bounded 16-Slot DPB Physical DMA Manager (MT21 & NV12)
 * ========================================================================= */

static void
test_dpb_manager(void)
{
	mtk_vdec_dpb_t dpb;
	uint32_t ys = 0u, cs = 0u;
	uint64_t yb = 0ULL, cb = 0ULL, tot = 0ULL;

	/* Plane layout checks: MT21 16x32 tiled vs linear NV12 */
	CHECK_EQ(mtk_vdec_calc_plane_layout(1920u, 1080u, MEIZU_VDEC_FMT_MT21, false,
	                                    &ys, &cs, &yb, &cb, &tot),
	         MTK_VDEC_OK, "MT21 1920x1080 layout");
	CHECK_EQ(ys, 1920u, "MT21 1080p y_stride=1920");
	CHECK_EQ(yb, 1920ULL * 1088ULL, "MT21 1080p aligns H to 32 -> 1088");
	CHECK_EQ(cb, 1920ULL * 544ULL, "MT21 chroma half height");
	CHECK_EQ(tot % MTK_VDEC_PA_ALIGN, 0u, "MT21 total 32B aligned");

	CHECK_EQ(mtk_vdec_calc_plane_layout(1280u, 720u, MEIZU_VDEC_FMT_NV12, false,
	                                    &ys, &cs, &yb, &cb, &tot),
	         MTK_VDEC_OK, "NV12 1280x720 layout");
	CHECK_EQ(yb, 1280ULL * 720ULL, "NV12 720p y_bytes");
	CHECK_EQ(cb, 1280ULL * 360ULL, "NV12 720p c_bytes");

	/* Bounds checks: FHD limit, UHD limit, overflow/zero dims */
	CHECK_EQ(mtk_vdec_calc_plane_layout(3840u, 2160u, MEIZU_VDEC_FMT_NV12, false,
	                                    &ys, &cs, &yb, &cb, &tot),
	         MTK_VDEC_ERR_BOUNDS, "4K rejected when allow_uhd=false");
	CHECK_EQ(mtk_vdec_calc_plane_layout(3840u, 2160u, MEIZU_VDEC_FMT_NV12, true,
	                                    &ys, &cs, &yb, &cb, &tot),
	         MTK_VDEC_OK, "4K accepted when allow_uhd=true");
	CHECK_EQ(mtk_vdec_calc_plane_layout(4096u, 2160u, MEIZU_VDEC_FMT_NV12, true,
	                                    &ys, &cs, &yb, &cb, &tot),
	         MTK_VDEC_ERR_BOUNDS, "width>3840 rejected");
	CHECK_EQ(mtk_vdec_calc_plane_layout(0u, 1080u, MEIZU_VDEC_FMT_NV12, true,
	                                    &ys, &cs, &yb, &cb, &tot),
	         MTK_VDEC_ERR_BOUNDS, "zero width rejected");
	CHECK_EQ(mtk_vdec_calc_plane_layout(65535u, 65535u, MEIZU_VDEC_FMT_MT21, true,
	                                    &ys, &cs, &yb, &cb, &tot),
	         MTK_VDEC_ERR_BOUNDS, "overflow dimensions rejected");

	/* Pool init alignment & bounds validation */
	CHECK_EQ(mtk_vdec_dpb_init(&dpb, 0x80000004ULL, 64ULL * 1024u * 1024u, 16u),
	         MTK_VDEC_ERR_BOUNDS, "unaligned PA rejected");
	CHECK_EQ(mtk_vdec_dpb_init(&dpb, 0x80000000ULL, 64ULL * 1024u * 1024u, 17u),
	         MTK_VDEC_ERR_BOUNDS, ">16 DPB slots rejected");
	CHECK_EQ(mtk_vdec_dpb_init(&dpb, 0x80000000ULL, 64ULL * 1024u * 1024u, 16u),
	         MTK_VDEC_OK, "16-slot 64MiB DPB pool init");

	/* Fill all 16 slots, verify 32B PA alignment and non-overlapping PAs */
	uint32_t ids[16];
	for (uint32_t i = 0u; i < 16u; i++) {
		CHECK_EQ(mtk_vdec_dpb_alloc(&dpb, 1u, 1920u, 1080u, MEIZU_VDEC_FMT_MT21, false, &ids[i]),
		         MTK_VDEC_OK, "alloc DPB slot");
		CHECK_EQ(dpb.slots[ids[i]].y_pa % MTK_VDEC_PA_ALIGN, 0u, "Y PA 32B aligned");
		CHECK_EQ(dpb.slots[ids[i]].c_pa % MTK_VDEC_PA_ALIGN, 0u, "C PA 32B aligned");
	}
	CHECK_EQ(mtk_vdec_dpb_active_count(&dpb), 16u, "16 active DPB slots");

	/* 17th allocation must fail cleanly with NO_SLOT */
	uint32_t extra = 99u;
	CHECK_EQ(mtk_vdec_dpb_alloc(&dpb, 1u, 1920u, 1080u, MEIZU_VDEC_FMT_MT21, false, &extra),
	         MTK_VDEC_ERR_NO_SLOT, "17th slot rejected");

	/* Mark slot 0 as reference -> release blocked until unmarked */
	CHECK_EQ(mtk_vdec_dpb_mark_ref(&dpb, ids[0], 0, 0u, false), MTK_VDEC_OK, "mark ref");
	CHECK_EQ(mtk_vdec_dpb_release(&dpb, ids[0]), MTK_VDEC_ERR_BUSY, "release ref slot blocked");
	CHECK_EQ(mtk_vdec_dpb_unmark_ref(&dpb, ids[0]), MTK_VDEC_OK, "unmark ref");
	CHECK_EQ(mtk_vdec_dpb_release(&dpb, ids[0]), MTK_VDEC_OK, "release unmarked slot succeeds");
	CHECK_EQ(mtk_vdec_dpb_active_count(&dpb), 15u, "15 active after release");

	/* Flush session frees all remaining 15 slots */
	CHECK_EQ(mtk_vdec_dpb_flush_session(&dpb, 1u), 15u, "flush freed 15 slots");
	CHECK_EQ(mtk_vdec_dpb_active_count(&dpb), 0u, "0 active after flush");
}

/* =========================================================================
 * Test 5: End-to-End Decode, IRQ Completion, Spurious ISR & Timeout Recovery
 * ========================================================================= */

static void
test_decode_irq_and_timeout_recovery(void)
{
	sim_mt6757_vdec_t sim;
	mtk_vdec_ctx_t ctx;
	mtk_vdec_hal_t hal;
	meizu_vdec_session_cfg_t cfg;
	meizu_vdec_decode_req_t req;
	meizu_vdec_wait_isr_t w;
	meizu_vdec_stats_t st;

	sim_reset(&sim, true);
	sim.decode_irq_after_delays = 3u; /* IRQ arrives after 3 poll cycles */
	hal = sim_make_hal(&sim);

	CHECK_EQ(mtk_vdec_ctx_init(&ctx, &hal, true, 0x80000000ULL, 64ULL * 1024u * 1024u, 50u),
	         MTK_VDEC_OK, "ctx init");

	/* Create H.264 1080p MT21 session -> auto powers ON SYS_VDE */
	memset(&cfg, 0, sizeof(cfg));
	cfg.codec      = MEIZU_VDEC_CODEC_H264;
	cfg.pixfmt     = MEIZU_VDEC_FMT_MT21;
	cfg.max_width  = 1920u;
	cfg.max_height = 1088u;
	cfg.dpb_slots  = 8u;
	cfg.bs_mode    = MEIZU_VDEC_BS_ANNEXB;
	CHECK_EQ(mtk_vdec_create_session(&ctx, &cfg), MTK_VDEC_OK, "create H.264 session");
	CHECK_EQ(cfg.session_id, 1u, "session_id == 1");
	CHECK(ctx.powered, "create_session powered on VDEC");

	/* Spurious ISR guard 1: VDEC_GCON bit 4 != 0 -> ignored */
	sim.regs[MTK_VDEC_REG_GCON][MT6757_VDEC_GCON_VDEC_CKEN_SET >> 2] |= MT6757_VDEC_GCON_ACTIVE_ERR_BIT;
	CHECK(!mtk_vdec_handle_isr(&ctx), "spurious ISR ignored when GCON active_err=1");
	sim.regs[MTK_VDEC_REG_GCON][MT6757_VDEC_GCON_VDEC_CKEN_SET >> 2] &= ~MT6757_VDEC_GCON_ACTIVE_ERR_BIT;

	/* Spurious ISR guard 2: VDEC_MISC[0xA4] bit 16 == 0 -> ignored */
	CHECK(!mtk_vdec_handle_isr(&ctx), "spurious ISR ignored when DEC_DONE=0");
	CHECK_EQ(ctx.spurious_irq_count, 2u, "2 spurious IRQs counted");

	/* Build valid Annex-B SPS+PPS+IDR inline header and decode frame */
	uint8_t sps_nal[64], pps_nal[32], idr_nal[32];
	size_t sps_len = build_h264_sps_nal(sps_nal, sizeof(sps_nal), 100u, 41u, 1920u, 1080u, 4u, true, true);
	size_t pps_len = build_h264_pps_nal(pps_nal, sizeof(pps_nal), true);
	size_t idr_len = build_h264_slice_nal(idr_nal, sizeof(idr_nal), true, 7u, 0u, 0u, 0u);

	memset(&req, 0, sizeof(req));
	req.session_id     = cfg.session_id;
	req.bitstream_pa   = 0x90000000ULL;
	req.bitstream_size = 65536u;
	req.timeout_ms     = 50u;
	size_t p = 0u;
	req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 1u;
	memcpy(req.inline_hdr + p, sps_nal, sps_len); p += sps_len;
	req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 1u;
	memcpy(req.inline_hdr + p, pps_nal, pps_len); p += pps_len;
	req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 0u; req.inline_hdr[p++] = 1u;
	memcpy(req.inline_hdr + p, idr_nal, idr_len); p += idr_len;
	req.inline_len = (uint32_t)p;

	sim.irq_clear_pulse_seen    = false;
	sim.irq_clear_deassert_seen = false;
	CHECK_EQ(mtk_vdec_decode_frame(&ctx, &req), MTK_VDEC_OK, "synchronous H.264 IDR decode succeeds");
	CHECK_EQ(req.width, 1920u, "decoded width=1920 from SPS");
	CHECK_EQ(req.height, 1080u, "decoded height=1080 from SPS");
	CHECK_EQ(req.is_idr, 1u, "decoded is_idr=1");
	CHECK_EQ(req.nal_type, H264_NAL_IDR_SLICE, "decoded nal_type=5");
	CHECK((req.irq_status & MT6757_VDEC_IRQ_DEC_DONE_BIT) != 0u, "IRQ DEC_DONE captured");
	CHECK(sim.irq_clear_pulse_seen && sim.irq_clear_deassert_seen,
	      "exact MT6757 IRQ clear handshake (|0x11 then &~0x10) verified");
	CHECK_EQ(ctx.frames_decoded, 1u, "frames_decoded == 1");
	CHECK_EQ(ctx.irq_count, 1u, "irq_count == 1");

	/* Reject unaligned bitstream PA & oversized bitstream */
	meizu_vdec_decode_req_t bad_req = req;
	bad_req.bitstream_pa = 0x90000010ULL; /* not 32-byte aligned */
	CHECK_EQ(mtk_vdec_decode_frame(&ctx, &bad_req), MTK_VDEC_ERR_BOUNDS, "unaligned bitstream_pa rejected");
	bad_req.bitstream_pa   = 0x90000000ULL;
	bad_req.bitstream_size = MTK_VDEC_MAX_BS_BYTES + 1u;
	CHECK_EQ(mtk_vdec_decode_frame(&ctx, &bad_req), MTK_VDEC_ERR_BOUNDS, "oversized bitstream rejected");

	/* Watchdog timeout -> soft-reset recovery -> subsequent frame succeeds! */
	sim.stall_decode_irq = true;
	req.timeout_ms       = 2u; /* 20 bounded polls */
	CHECK_EQ(mtk_vdec_decode_frame(&ctx, &req), MTK_VDEC_ERR_TIMEOUT, "stalled job times out");
	CHECK_EQ(req.recovered, 1u, "soft-reset recovery ran on timeout");
	CHECK_EQ(ctx.timeout_count, 1u, "timeout_count == 1");
	CHECK_EQ(ctx.reset_recoveries, 1u, "reset_recoveries == 1");
	CHECK_EQ(ctx.hw_state, MTK_VDEC_HW_IDLE, "hw_state restored to IDLE after recovery");

	/* Async submit + explicit WAIT_ISR succeeds after recovery */
	sim.stall_decode_irq        = false;
	sim.decode_irq_after_delays = 2u;
	req.flags                   = MEIZU_VDEC_DEC_FLAG_ASYNC;
	req.timeout_ms              = 20u;
	CHECK_EQ(mtk_vdec_decode_frame(&ctx, &req), MTK_VDEC_OK, "async submit succeeds after recovery");
	CHECK_EQ(ctx.hw_state, MTK_VDEC_HW_RUNNING, "hw_state == RUNNING before WAIT_ISR");
	CHECK_EQ(mtk_vdec_wait_isr(&ctx, 20u, &w), MTK_VDEC_OK, "explicit WAIT_ISR completes");
	CHECK_EQ(w.done, 1u, "WAIT_ISR done=1");
	CHECK_EQ(w.timed_out, 0u, "WAIT_ISR timed_out=0");
	CHECK_EQ(ctx.hw_state, MTK_VDEC_HW_IDLE, "hw_state == IDLE after WAIT_ISR");

	/* Flush & destroy session -> auto powers OFF SYS_VDE cleanly */
	CHECK_EQ(mtk_vdec_flush_session(&ctx, cfg.session_id), MTK_VDEC_OK, "flush session");
	CHECK_EQ(mtk_vdec_dpb_active_count(&ctx.dpb), 0u, "DPB empty after flush");
	CHECK_EQ(mtk_vdec_destroy_session(&ctx, cfg.session_id), MTK_VDEC_OK, "destroy session");
	CHECK(!ctx.powered, "destroying last session powers off SYS_VDE");
	CHECK_EQ(ctx.power_off_count, 1u, "power_off_count == 1");

	/* HEVC 4K session + quiesce test */
	memset(&cfg, 0, sizeof(cfg));
	cfg.codec      = MEIZU_VDEC_CODEC_HEVC;
	cfg.pixfmt     = MEIZU_VDEC_FMT_NV12;
	cfg.max_width  = 3840u;
	cfg.max_height = 2160u;
	cfg.dpb_slots  = 4u;
	CHECK_EQ(mtk_vdec_create_session(&ctx, &cfg), MTK_VDEC_OK, "create HEVC 4K session");
	CHECK(ctx.powered, "re-powered ON for HEVC session");
	mtk_vdec_quiesce(&ctx);
	CHECK(!ctx.powered, "quiesce powered off VDEC");
	CHECK_EQ(mtk_vdec_active_session_count(&ctx), 0u, "quiesce cleared active sessions");

	mtk_vdec_fill_stats(&ctx, &st);
	CHECK_EQ(st.power_on_count, 2u, "stats power_on_count=2");
	CHECK_EQ(st.power_off_count, 2u, "stats power_off_count=2");
	CHECK_EQ(st.frames_decoded, 2u, "stats frames_decoded=2");
	CHECK_EQ(st.reset_recoveries, 1u, "stats reset_recoveries=1");
	CHECK_EQ(sim.bus_hang_faults, 0u, "ZERO bus-hang faults across entire lifecycle!");
}

int
main(void)
{
	test_disabled_zero_mmio_gate();
	test_power_fsm_and_larb1();
	test_bitstream_parsers();
	test_dpb_manager();
	test_decode_irq_and_timeout_recovery();

	printf("P7W4-06 VDEC Test Suite: %u passed, %u failed\n", g_pass, g_fail);
	return (g_fail == 0u) ? 0 : 1;
}

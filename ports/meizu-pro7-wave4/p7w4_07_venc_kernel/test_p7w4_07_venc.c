/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * test_p7w4_07_venc.c — Host C11 ASan/UBSan verification suite for the
 * Meizu PRO 7 (MT6757CD) hardware H.264 VENC driver (`mtk_pro7_venc_logic.h`).
 *
 * Build & run:
 *   gcc   -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined test_p7w4_07_venc.c -o test_venc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined test_p7w4_07_venc.c -o test_venc
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_venc_logic.h"

/* ==========================================================================
 * Minimal Assertion Harness
 * ========================================================================== */

static uint32_t g_assert_pass = 0u;
static uint32_t g_assert_fail = 0u;
static uint32_t g_suites_run  = 0u;

#define EXPECT_TRUE(cond) do { \
    if (cond) { \
        g_assert_pass++; \
    } else { \
        g_assert_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

#define EXPECT_EQ_U32(actual, expected) do { \
    uint32_t _a = (uint32_t)(actual); \
    uint32_t _e = (uint32_t)(expected); \
    if (_a == _e) { \
        g_assert_pass++; \
    } else { \
        g_assert_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s == 0x%x (%u), expected 0x%x (%u)\n", \
                __FILE__, __LINE__, #actual, _a, _a, _e, _e); \
    } \
} while (0)

#define EXPECT_EQ_S32(actual, expected) do { \
    int32_t _a = (int32_t)(actual); \
    int32_t _e = (int32_t)(expected); \
    if (_a == _e) { \
        g_assert_pass++; \
    } else { \
        g_assert_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s == %d, expected %d\n", \
                __FILE__, __LINE__, #actual, _a, _e); \
    } \
} while (0)

/* ==========================================================================
 * Simulated MT6757CD Multi-Block MMIO Bank (TOPCKGEN/INFRA/SPM/MMSYS/VENC)
 * ========================================================================== */

#define SIM_LOG_CAP 512u

typedef struct {
    bool                   is_write;
    mtk_pro7_venc_region_t region;
    uint32_t               offset;
    uint32_t               val;
} sim_mmio_ev_t;

typedef enum {
    SIM_VENC_MODE_NORMAL   = 0,
    SIM_VENC_MODE_TIMEOUT  = 1,
    SIM_VENC_MODE_OVERFLOW = 2
} sim_venc_fault_t;

typedef struct {
    uint32_t         regs[MTK_VENC_REG_COUNT][MTK_PRO7_VENC_MMIO_SIZE / 4u];
    uint32_t         rd_count;
    uint32_t         wr_count;
    uint32_t         udelay_total_us;
    uint32_t         log_len;
    sim_mmio_ev_t    log[SIM_LOG_CAP];

    /* Hardware behavior knobs */
    bool             tz_sec_touched;
    bool             dis_turned_off;
    uint32_t         encode_delay_polls;
    uint32_t         encode_polls_remaining;
    bool             encode_running;
    sim_venc_fault_t fault_mode;
    uint32_t         forced_bs_bytes; /* 0 = compute realistic bytes from QP/IDR */
} sim_mt6757_t;

static void
sim_init(sim_mt6757_t *s, bool dis_initially_on)
{
    memset(s, 0, sizeof(*s));
    s->encode_delay_polls = 2u;

    /* Initial cold-boot state matching MT6757CD after Linux bootup PDN */
    s->regs[MTK_VENC_REG_TOPCKGEN][MTK_TOPCK_CLK_CFG_1 >> 2] = MTK_TOP_MUX_VENC_PDN_BIT;
    s->regs[MTK_VENC_REG_MMSYS][MTK_MMSYS_CG_CON0 >> 2] = MTK_MMSYS_CG0_SMI_COMMON_BIT;

    if (dis_initially_on) {
        s->regs[MTK_VENC_REG_SPM][MTK_SPM_PWR_STATUS >> 2]     = MTK_SPM_STA_DIS_MASK;
        s->regs[MTK_VENC_REG_SPM][MTK_SPM_PWR_STATUS_2ND >> 2] = MTK_SPM_STA_DIS_MASK;
        s->regs[MTK_VENC_REG_SPM][MTK_SPM_DIS_PWR_CON >> 2]    =
            MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND | MTK_SPM_PWR_RST_B;
    } else {
        s->regs[MTK_VENC_REG_SPM][MTK_SPM_DIS_PWR_CON >> 2] =
            MTK_SPM_PWR_ISO | MTK_SPM_PWR_CLK_DIS | MTK_SPM_DIS_SRAM_PDN | MTK_SPM_DIS_SRAM_PDN_ACK;
        s->regs[MTK_VENC_REG_INFRACFG_AO][MTK_INFRA_TOPAXI_PROTECTEN >> 2]   = MTK_DIS_PROT_BIT_MASK;
        s->regs[MTK_VENC_REG_INFRACFG_AO][MTK_INFRA_TOPAXI_PROTECTSTA1 >> 2] = MTK_DIS_PROT_BIT_MASK;
    }

    /* SYS_VEN initially OFF with all 4 SRAM banks powered down */
    s->regs[MTK_VENC_REG_SPM][MTK_SPM_VEN_PWR_CON >> 2] =
        MTK_SPM_PWR_ISO | MTK_SPM_PWR_CLK_DIS |
        MTK_SPM_VEN_SRAM_PDN_ALL | MTK_SPM_VEN_SRAM_PDN_ACK_ALL;

    /* VENC_GCON initially GATED (0 = gated in INVERSE polarity!) */
    s->regs[MTK_VENC_REG_VENC_GCON][MTK_VENC_GCON_CG_CON >> 2] = 0u;

    /* Pre-seed SMI_LARB3 non-sec ports with MMU_EN=1 to prove driver clears them to PA-bypass */
    for (uint32_t p = 0u; p < MTK_LARB3_PORT_COUNT; p++) {
        s->regs[MTK_VENC_REG_SMI_LARB3][MTK_SMI_LARB_NON_SEC_CON(p) >> 2] =
            MTK_SMI_LARB_NON_SEC_MMU_EN;
    }
}

static void
sim_record(sim_mt6757_t *s, bool is_write, mtk_pro7_venc_region_t reg, uint32_t off, uint32_t val)
{
    if (s->log_len < SIM_LOG_CAP) {
        s->log[s->log_len].is_write = is_write;
        s->log[s->log_len].region   = reg;
        s->log[s->log_len].offset   = off;
        s->log[s->log_len].val      = val;
        s->log_len++;
    }
}

static uint32_t
sim_estimate_frame_bytes(uint32_t qp, bool is_idr)
{
    /* Monotonically decreasing size with higher QP so CBR/VBR convergence is realistic */
    uint32_t base = is_idr ? 36000u : 18000u;
    int32_t diff = (int32_t)qp - 26;
    if (diff > 0) {
        uint32_t div = 1u + ((uint32_t)diff / 3u);
        return base / div;
    }
    uint32_t mul = 1u + ((uint32_t)(-diff) / 4u);
    return base * mul;
}

static bool
sim_rd32(void *opaque, mtk_pro7_venc_region_t reg, uint32_t off, uint32_t *out)
{
    sim_mt6757_t *s = (sim_mt6757_t *)opaque;
    s->rd_count++;

    if (reg == MTK_VENC_REG_VENC && off == MTK_VENC_REG_IRQ_STATUS && s->encode_running) {
        if (s->encode_polls_remaining > 0u) {
            s->encode_polls_remaining--;
        }
        if (s->encode_polls_remaining == 0u) {
            if (s->fault_mode == SIM_VENC_MODE_NORMAL) {
                uint32_t qp_cfg = s->regs[MTK_VENC_REG_VENC][MTK_VENC_REG_QP_CFG >> 2];
                uint32_t mode   = s->regs[MTK_VENC_REG_VENC][MTK_VENC_REG_ENC_MODE >> 2];
                uint32_t bs_cap = s->regs[MTK_VENC_REG_VENC][MTK_VENC_REG_BS_SIZE >> 2];
                uint32_t bytes  = s->forced_bs_bytes ? s->forced_bs_bytes
                    : sim_estimate_frame_bytes(qp_cfg & 0x3Fu, (mode & MTK_VENC_MODE_IDR_BIT) != 0u);
                if (bytes > bs_cap) {
                    bytes = bs_cap;
                }
                s->regs[MTK_VENC_REG_VENC][MTK_VENC_REG_BS_DMA_COUNT >> 2] = bytes;
                s->regs[MTK_VENC_REG_VENC][MTK_VENC_REG_IRQ_STATUS >> 2] |= MTK_VENC_IRQ_FRM;
                s->regs[MTK_VENC_REG_VENC][MTK_VENC_REG_HW_STATUS >> 2] &= ~MTK_VENC_HW_STATUS_BUSY;
                s->encode_running = false;
            } else if (s->fault_mode == SIM_VENC_MODE_OVERFLOW) {
                s->regs[MTK_VENC_REG_VENC][MTK_VENC_REG_IRQ_STATUS >> 2] |= MTK_VENC_IRQ_DRAM;
                s->encode_running = false;
            }
            /* SIM_VENC_MODE_TIMEOUT: leaves IRQ_STATUS == 0 and HW_STATUS BUSY! */
        }
    }

    *out = s->regs[reg][off >> 2];
    sim_record(s, false, reg, off, *out);
    return true;
}

static bool
sim_wr32(void *opaque, mtk_pro7_venc_region_t reg, uint32_t off, uint32_t val)
{
    sim_mt6757_t *s = (sim_mt6757_t *)opaque;
    s->wr_count++;
    sim_record(s, true, reg, off, val);

    if (reg == MTK_VENC_REG_SMI_LARB3 && off >= 0x0F80u) {
        s->tz_sec_touched = true;
    }

    if (reg == MTK_VENC_REG_TOPCKGEN) {
        if (off == MTK_TOPCK_CLK_CFG_1_SET) {
            s->regs[reg][MTK_TOPCK_CLK_CFG_1 >> 2] |= val;
        } else if (off == MTK_TOPCK_CLK_CFG_1_CLR) {
            s->regs[reg][MTK_TOPCK_CLK_CFG_1 >> 2] &= ~val;
        }
        s->regs[reg][off >> 2] = val;
        return true;
    }

    if (reg == MTK_VENC_REG_INFRACFG_AO) {
        s->regs[reg][off >> 2] = val;
        if (off == MTK_INFRA_TOPAXI_PROTECTEN) {
            s->regs[reg][MTK_INFRA_TOPAXI_PROTECTSTA1 >> 2] = val;
        }
        return true;
    }

    if (reg == MTK_VENC_REG_SPM) {
        s->regs[reg][off >> 2] = val;
        if (off == MTK_SPM_DIS_PWR_CON) {
            bool was_on = (s->regs[reg][MTK_SPM_PWR_STATUS >> 2] & MTK_SPM_STA_DIS_MASK) != 0u;
            uint32_t on = (val & (MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND)) ==
                          (MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND);
            if (on) {
                s->regs[reg][MTK_SPM_PWR_STATUS >> 2]     |= MTK_SPM_STA_DIS_MASK;
                s->regs[reg][MTK_SPM_PWR_STATUS_2ND >> 2] |= MTK_SPM_STA_DIS_MASK;
            } else if (was_on) {
                s->dis_turned_off = true;
                s->regs[reg][MTK_SPM_PWR_STATUS >> 2]     &= ~MTK_SPM_STA_DIS_MASK;
                s->regs[reg][MTK_SPM_PWR_STATUS_2ND >> 2] &= ~MTK_SPM_STA_DIS_MASK;
            }
            /* Mirror DIS_SRAM_PDN bit 8 to ACK bit 12 */
            uint32_t pdn = (val & MTK_SPM_DIS_SRAM_PDN) ? MTK_SPM_DIS_SRAM_PDN_ACK : 0u;
            s->regs[reg][off >> 2] = (val & ~MTK_SPM_DIS_SRAM_PDN_ACK) | pdn;
        } else if (off == MTK_SPM_VEN_PWR_CON) {
            uint32_t on = (val & (MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND)) ==
                          (MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND);
            if (on) {
                s->regs[reg][MTK_SPM_PWR_STATUS >> 2]     |= MTK_SPM_STA_VEN_MASK;
                s->regs[reg][MTK_SPM_PWR_STATUS_2ND >> 2] |= MTK_SPM_STA_VEN_MASK;
            } else {
                s->regs[reg][MTK_SPM_PWR_STATUS >> 2]     &= ~MTK_SPM_STA_VEN_MASK;
                s->regs[reg][MTK_SPM_PWR_STATUS_2ND >> 2] &= ~MTK_SPM_STA_VEN_MASK;
            }
            /* Mirror VEN_SRAM_PDN bits [11:8] to ACK bits [15:12] */
            uint32_t ack = ((val >> 8) & 0xFu) << 12;
            s->regs[reg][off >> 2] = (val & ~MTK_SPM_VEN_SRAM_PDN_ACK_ALL) | ack;
        }
        return true;
    }

    if (reg == MTK_VENC_REG_MMSYS) {
        if (off == MTK_MMSYS_CG_SET0) {
            s->regs[reg][MTK_MMSYS_CG_CON0 >> 2] |= val;
        } else if (off == MTK_MMSYS_CG_CLR0) {
            s->regs[reg][MTK_MMSYS_CG_CON0 >> 2] &= ~val;
        }
        s->regs[reg][off >> 2] = val;
        return true;
    }

    if (reg == MTK_VENC_REG_VENC_GCON) {
        /* INVERSE polarity [K2:1158-1165, 1317]: SET enables (1), CLR disables (0) */
        if (off == MTK_VENC_GCON_CG_SET) {
            s->regs[reg][MTK_VENC_GCON_CG_CON >> 2] |= (val & MTK_VENC_CG_ALL_MASK);
        } else if (off == MTK_VENC_GCON_CG_CLR) {
            s->regs[reg][MTK_VENC_GCON_CG_CON >> 2] &= ~(val & MTK_VENC_CG_ALL_MASK);
        }
        s->regs[reg][off >> 2] = val;
        return true;
    }

    if (reg == MTK_VENC_REG_VENC) {
        if (off == MTK_VENC_REG_IRQ_ACK) {
            s->regs[reg][MTK_VENC_REG_IRQ_STATUS >> 2] &= ~val;
            s->regs[reg][off >> 2] = val;
            return true;
        }
        if (off == MTK_VENC_REG_SW_RESET) {
            s->regs[reg][off >> 2] = val;
            if ((val & MTK_VENC_SW_RESET_ASSERT) != 0u) {
                s->encode_running = false;
                s->encode_polls_remaining = 0u;
                s->regs[reg][MTK_VENC_REG_HW_STATUS >> 2] &= ~MTK_VENC_HW_STATUS_BUSY;
                s->regs[reg][MTK_VENC_REG_IRQ_STATUS >> 2] = 0u;
            }
            return true;
        }
        if (off == MTK_VENC_REG_CTRL && (val & MTK_VENC_CTRL_START) != 0u) {
            s->regs[reg][off >> 2] = val;
            s->regs[reg][MTK_VENC_REG_HW_STATUS >> 2] |= MTK_VENC_HW_STATUS_BUSY;
            s->encode_running = true;
            s->encode_polls_remaining = (s->encode_delay_polls > 0u) ? s->encode_delay_polls : 1u;
            return true;
        }
    }

    s->regs[reg][off >> 2] = val;
    return true;
}

static void
sim_udelay(void *opaque, uint32_t us)
{
    sim_mt6757_t *s = (sim_mt6757_t *)opaque;
    s->udelay_total_us += us;
}

static mtk_pro7_venc_hal_t
sim_make_hal(sim_mt6757_t *s)
{
    mtk_pro7_venc_hal_t h = {
        .opaque = s,
        .rd32   = sim_rd32,
        .wr32   = sim_wr32,
        .udelay = sim_udelay
    };
    return h;
}

/* ==========================================================================
 * Independent ITU-T H.264 RBSP / Exp-Golomb / SPS / PPS / avcC Verifier
 * ========================================================================== */

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         bit_pos;
    bool           err;
} h264_br_t;

static size_t
ebsp_to_rbsp(const uint8_t *nal, size_t nal_len, uint8_t *rbsp_out, size_t rbsp_cap)
{
    if (nal_len < 2u) {
        return 0u;
    }
    size_t pos = 0u;
    uint32_t zeros = 0u;
    /* Skip 1-byte NAL header */
    for (size_t i = 1u; i < nal_len; i++) {
        uint8_t b = nal[i];
        if (zeros >= 2u && b == 0x03u) {
            zeros = 0u;
            continue;
        }
        if (pos >= rbsp_cap) {
            return 0u;
        }
        rbsp_out[pos++] = b;
        zeros = (b == 0u) ? (zeros + 1u) : 0u;
    }
    return pos;
}

static uint32_t
br_get_bit(h264_br_t *br)
{
    if (br->err || (br->bit_pos / 8u) >= br->len) {
        br->err = true;
        return 0u;
    }
    uint8_t b = br->buf[br->bit_pos / 8u];
    uint32_t bit = (b >> (7u - (br->bit_pos % 8u))) & 1u;
    br->bit_pos++;
    return bit;
}

static uint32_t
br_get_bits(h264_br_t *br, uint32_t n)
{
    uint32_t v = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        v = (v << 1) | br_get_bit(br);
    }
    return v;
}

static uint32_t
br_get_ue(h264_br_t *br)
{
    uint32_t zeros = 0u;
    while (!br->err && br_get_bit(br) == 0u) {
        zeros++;
        if (zeros > 31u) {
            br->err = true;
            return 0u;
        }
    }
    if (zeros == 0u) {
        return 0u;
    }
    uint32_t suffix = br_get_bits(br, zeros);
    return ((1u << zeros) - 1u) + suffix;
}

static int32_t
br_get_se(h264_br_t *br)
{
    uint32_t code = br_get_ue(br);
    if (code == 0u) {
        return 0;
    }
    if ((code & 1u) != 0u) {
        return (int32_t)((code + 1u) >> 1);
    }
    return -(int32_t)(code >> 1);
}

typedef struct {
    uint8_t  nal_header;
    uint8_t  profile_idc;
    uint8_t  constraint_flags;
    uint8_t  level_idc;
    uint32_t sps_id;
    uint32_t chroma_format_idc;
    uint32_t log2_max_frame_num_minus4;
    uint32_t poc_type;
    uint32_t max_num_ref_frames;
    uint32_t pic_width_in_mbs;
    uint32_t pic_height_in_mbs;
    uint32_t frame_cropping_flag;
    uint32_t crop_left, crop_right, crop_top, crop_bottom;
    uint32_t decoded_width;
    uint32_t decoded_height;
    uint32_t num_units_in_tick;
    uint32_t time_scale;
    uint32_t max_num_reorder_frames;
    bool     ok;
} parsed_sps_t;

static parsed_sps_t
parse_sps_nalu(const uint8_t *nal, size_t nal_len)
{
    parsed_sps_t r;
    uint8_t rbsp[96];
    memset(&r, 0, sizeof(r));
    if (nal_len < 5u) {
        return r;
    }
    /* Verify zero forbidden 00 00 00 / 00 00 01 / 00 00 02 inside NAL payload */
    for (size_t i = 1u; i + 2u < nal_len; i++) {
        if (nal[i] == 0x00u && nal[i + 1u] == 0x00u && nal[i + 2u] <= 0x02u) {
            return r;
        }
    }
    r.nal_header = nal[0];
    size_t rbsp_len = ebsp_to_rbsp(nal, nal_len, rbsp, sizeof(rbsp));
    h264_br_t br = { rbsp, rbsp_len, 0u, false };

    r.profile_idc      = (uint8_t)br_get_bits(&br, 8u);
    r.constraint_flags = (uint8_t)br_get_bits(&br, 8u);
    r.level_idc        = (uint8_t)br_get_bits(&br, 8u);
    r.sps_id           = br_get_ue(&br);
    r.chroma_format_idc = 1u;
    if (r.profile_idc == 100u) {
        r.chroma_format_idc = br_get_ue(&br);
        (void)br_get_ue(&br); /* bit_depth_luma_minus8 */
        (void)br_get_ue(&br); /* bit_depth_chroma_minus8 */
        (void)br_get_bit(&br); /* qpprime_y_zero_transform_bypass_flag */
        (void)br_get_bit(&br); /* seq_scaling_matrix_present_flag */
    }
    r.log2_max_frame_num_minus4 = br_get_ue(&br);
    r.poc_type                  = br_get_ue(&br);
    r.max_num_ref_frames        = br_get_ue(&br);
    (void)br_get_bit(&br); /* gaps_in_frame_num_value_allowed_flag */
    r.pic_width_in_mbs          = br_get_ue(&br) + 1u;
    r.pic_height_in_mbs         = br_get_ue(&br) + 1u;
    uint32_t frame_mbs_only     = br_get_bit(&br);
    (void)br_get_bit(&br); /* direct_8x8_inference_flag */
    r.frame_cropping_flag       = br_get_bit(&br);
    if (r.frame_cropping_flag != 0u) {
        r.crop_left   = br_get_ue(&br);
        r.crop_right  = br_get_ue(&br);
        r.crop_top    = br_get_ue(&br);
        r.crop_bottom = br_get_ue(&br);
    }
    uint32_t vui_present = br_get_bit(&br);
    if (vui_present != 0u) {
        if (br_get_bit(&br)) { (void)br_get_bits(&br, 8u); }
        if (br_get_bit(&br)) { (void)br_get_bit(&br); }
        if (br_get_bit(&br)) {
            (void)br_get_bits(&br, 3u);
            (void)br_get_bit(&br);
            if (br_get_bit(&br)) {
                (void)br_get_bits(&br, 24u);
            }
        }
        if (br_get_bit(&br)) { (void)br_get_ue(&br); (void)br_get_ue(&br); }
        if (br_get_bit(&br)) {
            r.num_units_in_tick = br_get_bits(&br, 32u);
            r.time_scale        = br_get_bits(&br, 32u);
            (void)br_get_bit(&br); /* fixed_frame_rate_flag */
        }
        (void)br_get_bit(&br); /* nal_hrd */
        (void)br_get_bit(&br); /* vcl_hrd */
        (void)br_get_bit(&br); /* pic_struct */
        if (br_get_bit(&br)) {
            (void)br_get_bit(&br);
            (void)br_get_ue(&br);
            (void)br_get_ue(&br);
            (void)br_get_ue(&br);
            (void)br_get_ue(&br);
            r.max_num_reorder_frames = br_get_ue(&br);
            (void)br_get_ue(&br);
        }
    }
    uint32_t stop_bit = br_get_bit(&br);
    r.decoded_width  = r.pic_width_in_mbs * 16u - 2u * (r.crop_left + r.crop_right);
    r.decoded_height = r.pic_height_in_mbs * 16u - 2u * (r.crop_top + r.crop_bottom);
    r.ok = (!br.err && frame_mbs_only == 1u && stop_bit == 1u);
    return r;
}

typedef struct {
    uint8_t  nal_header;
    uint32_t cabac;
    int32_t  init_qp_minus26;
    uint32_t deblocking_ctrl;
    uint32_t transform_8x8;
    bool     ok;
} parsed_pps_t;

static parsed_pps_t
parse_pps_nalu(const uint8_t *nal, size_t nal_len, bool is_high)
{
    parsed_pps_t r;
    uint8_t rbsp[32];
    memset(&r, 0, sizeof(r));
    if (nal_len < 2u) {
        return r;
    }
    r.nal_header = nal[0];
    size_t rbsp_len = ebsp_to_rbsp(nal, nal_len, rbsp, sizeof(rbsp));
    h264_br_t br = { rbsp, rbsp_len, 0u, false };
    (void)br_get_ue(&br); /* pps_id */
    (void)br_get_ue(&br); /* sps_id */
    r.cabac = br_get_bit(&br);
    (void)br_get_bit(&br); /* bottom_field */
    (void)br_get_ue(&br);  /* num_slice_groups_minus1 */
    (void)br_get_ue(&br);  /* l0 */
    (void)br_get_ue(&br);  /* l1 */
    (void)br_get_bit(&br); /* weighted_pred */
    (void)br_get_bits(&br, 2u); /* weighted_bipred */
    r.init_qp_minus26 = br_get_se(&br);
    (void)br_get_se(&br);  /* qs */
    (void)br_get_se(&br);  /* chroma_qp */
    r.deblocking_ctrl = br_get_bit(&br);
    (void)br_get_bit(&br); /* constrained_intra */
    (void)br_get_bit(&br); /* redundant_pic */
    if (is_high) {
        r.transform_8x8 = br_get_bit(&br);
        (void)br_get_bit(&br); /* pic_scaling_matrix */
        (void)br_get_se(&br);  /* second_chroma_qp */
    }
    uint32_t stop_bit = br_get_bit(&br);
    r.ok = (!br.err && stop_bit == 1u);
    return r;
}

/* ==========================================================================
 * Suite 1: Verified Register Constants & ioctl ABI Integrity
 * ========================================================================== */

static void
test_suite_1_constants_and_abi(void)
{
    g_suites_run++;
    EXPECT_EQ_U32((uint32_t)MTK_PRO7_VENC_GCON_PA, 0x17000000u);
    EXPECT_EQ_U32((uint32_t)MTK_PRO7_SMI_LARB3_PA, 0x17001000u);
    EXPECT_EQ_U32((uint32_t)MTK_PRO7_VENC_PA, 0x17002000u);
    EXPECT_EQ_U32(MTK_PRO7_VENC_GIC_SPI, 0xD7u);
    EXPECT_EQ_U32(MTK_PRO7_VENC_GIC_INTID, 247u);
    EXPECT_EQ_U32(MTK_PRO7_SMI_LARB3_GIC_SPI, 0xD8u);
    EXPECT_EQ_U32(MTK_PRO7_SMI_LARB3_GIC_INTID, 248u);
    EXPECT_EQ_U32(MTK_SPM_VEN_PWR_CON, 0x0304u);
    EXPECT_EQ_U32(MTK_SPM_STA_VEN_MASK, (1u << 21));
    EXPECT_EQ_U32(MTK_VENC_CG_H264_MASK, 0x0011u);
    EXPECT_EQ_U32(MTK_VENC_REG_IRQ_STATUS, 0x005Cu);
    EXPECT_EQ_U32(MTK_VENC_REG_IRQ_ACK, 0x0060u);
    EXPECT_EQ_U32(MTK_SMI_LARB_NON_SEC_CON(0u), 0x0380u);
    EXPECT_EQ_U32(MTK_SMI_LARB_NON_SEC_CON(12u), 0x03B0u);

    /* Ensure all 7 ioctl commands are distinct */
    unsigned long cmds[7] = {
        MEIZU_VENC_IOC_GET_CAPS,
        MEIZU_VENC_IOC_CREATE_SESSION,
        MEIZU_VENC_IOC_DESTROY_SESSION,
        MEIZU_VENC_IOC_GET_HEADERS,
        MEIZU_VENC_IOC_ENCODE_FRAME,
        MEIZU_VENC_IOC_REQUEST_IDR,
        MEIZU_VENC_IOC_GET_STATS
    };
    for (size_t i = 0u; i < 7u; i++) {
        EXPECT_TRUE(cmds[i] != 0UL);
        for (size_t j = i + 1u; j < 7u; j++) {
            EXPECT_TRUE(cmds[i] != cmds[j]);
        }
    }
}

/* ==========================================================================
 * Suite 2: Strict meizu_venc=0 Zero-MMIO Safety Gate
 * ========================================================================== */

static void
test_suite_2_zero_mmio_gate(void)
{
    g_suites_run++;
    sim_mt6757_t sim;
    sim_init(&sim, true);
    mtk_pro7_venc_hal_t hal = sim_make_hal(&sim);
    mtk_pro7_venc_mgr_t mgr;
    mtk_pro7_venc_mgr_init(&mgr, false /* meizu_venc=0! */, &hal);

    /* Attempt every hardware operation while disabled */
    EXPECT_EQ_S32(mtk_pro7_venc_power_on(&mgr.hw), MTK_VENC_ERR_DISABLED);
    EXPECT_EQ_S32(mtk_pro7_venc_power_off(&mgr.hw, true), MTK_VENC_ERR_DISABLED);
    EXPECT_EQ_S32(mtk_pro7_venc_soft_reset(&mgr.hw), MTK_VENC_ERR_DISABLED);

    meizu_venc_session_cfg_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.width = 540u;
    scfg.height = 960u;
    scfg.fps = 30u;
    scfg.bitrate_bps = 3000000u;
    scfg.profile_idc = MTK_H264_PROFILE_HIGH;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_create_session(&mgr, &scfg), MTK_VENC_ERR_DISABLED);

    meizu_venc_encode_req_t ereq;
    memset(&ereq, 0, sizeof(ereq));
    ereq.session_id = 1u;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &ereq), MTK_VENC_ERR_DISABLED);

    /* Quiesce when disabled must succeed with 0 MMIO */
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_quiesce(&mgr), MTK_VENC_OK);

    /* STRICT INVARIANT: ZERO reads and ZERO writes touched hardware! */
    EXPECT_EQ_U32(sim.rd_count, 0u);
    EXPECT_EQ_U32(sim.wr_count, 0u);
    EXPECT_TRUE(mgr.hw.blocked_mmio_ops >= 5u);
    EXPECT_EQ_U32(mgr.hw.power_state, MTK_VENC_PWR_OFF);
}

/* ==========================================================================
 * Suite 3: Power-On / Power-Off Ordering, Inverse VENC_GCON & LARB3 Bypass
 * ========================================================================== */

static int
find_write_idx(const sim_mt6757_t *s, mtk_pro7_venc_region_t reg, uint32_t off, uint32_t mask)
{
    for (uint32_t i = 0u; i < s->log_len; i++) {
        if (s->log[i].is_write && s->log[i].region == reg &&
            s->log[i].offset == off && ((s->log[i].val & mask) == mask)) {
            return (int)i;
        }
    }
    return -1;
}

static void
test_suite_3_power_fsm_ordering(void)
{
    g_suites_run++;
    sim_mt6757_t sim;
    /* Start with DIS off & TOPAXI protected to exercise the full bring-up chain */
    sim_init(&sim, false);
    mtk_pro7_venc_hal_t hal = sim_make_hal(&sim);
    mtk_pro7_venc_hw_t hw;
    mtk_pro7_venc_hw_init(&hw, true, &hal);

    EXPECT_EQ_S32(mtk_pro7_venc_power_on(&hw), MTK_VENC_OK);
    EXPECT_EQ_U32(hw.power_state, MTK_VENC_PWR_ON);
    EXPECT_EQ_U32(hw.power_refcount, 1u);
    EXPECT_TRUE(hw.larb3_pa_bypass_ok);
    EXPECT_TRUE(!sim.tz_sec_touched);

    /* Verify exact causal ordering in MMIO write log */
    int idx_spm_en    = find_write_idx(&sim, MTK_VENC_REG_SPM, MTK_SPM_POWERON_CONFIG_EN, MTK_SPM_PWR_ENABLE_VAL);
    int idx_topaxi    = find_write_idx(&sim, MTK_VENC_REG_INFRACFG_AO, MTK_INFRA_TOPAXI_PROTECTEN, 0u);
    int idx_ven_on    = find_write_idx(&sim, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, MTK_SPM_PWR_ON);
    int idx_topck     = find_write_idx(&sim, MTK_VENC_REG_TOPCKGEN, MTK_TOPCK_CLK_CFG_1_CLR, MTK_TOP_MUX_VENC_PDN_BIT);
    int idx_gcon_set  = find_write_idx(&sim, MTK_VENC_REG_VENC_GCON, MTK_VENC_GCON_CG_SET, MTK_VENC_CG_H264_MASK);
    int idx_larb3_p0  = find_write_idx(&sim, MTK_VENC_REG_SMI_LARB3, MTK_SMI_LARB_NON_SEC_CON(0u), 0u);
    int idx_sw_reset  = find_write_idx(&sim, MTK_VENC_REG_VENC, MTK_VENC_REG_SW_RESET, MTK_VENC_SW_RESET_ASSERT);

    EXPECT_TRUE(idx_spm_en >= 0);
    EXPECT_TRUE(idx_topaxi > idx_spm_en);
    EXPECT_TRUE(idx_ven_on > idx_topaxi);
    EXPECT_TRUE(idx_topck > idx_ven_on);
    EXPECT_TRUE(idx_gcon_set > idx_topck);
    EXPECT_TRUE(idx_larb3_p0 > idx_gcon_set);
    EXPECT_TRUE(idx_sw_reset > idx_larb3_p0);

    /* Verify hardware register end-states after power-on */
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_SPM][MTK_SPM_PWR_STATUS >> 2] & MTK_SPM_STA_VEN_MASK,
                  MTK_SPM_STA_VEN_MASK);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_SPM][MTK_SPM_VEN_PWR_CON >> 2] & MTK_SPM_VEN_SRAM_PDN_ACK_ALL, 0u);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_VENC_GCON][MTK_VENC_GCON_CG_CON >> 2] & MTK_VENC_CG_H264_MASK,
                  MTK_VENC_CG_H264_MASK);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_TOPCKGEN][MTK_TOPCK_CLK_CFG_1 >> 2] & MTK_TOP_MUX_VENC_PDN_BIT, 0u);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_INFRACFG_AO][MTK_INFRA_TOPAXI_PROTECTSTA1 >> 2] & MTK_DIS_PROT_BIT_MASK, 0u);

    /* All 9 H.264 VENC ports on SMI_LARB3 must have MMU_EN == 0 (PA bypass), JPEG ports untouched (1) */
    for (uint32_t p = 0u; p < MTK_LARB3_PORT_COUNT; p++) {
        uint32_t v = sim.regs[MTK_VENC_REG_SMI_LARB3][MTK_SMI_LARB_NON_SEC_CON(p) >> 2];
        if ((MTK_LARB3_H264_PORT_MASK & MTK_VENC_BIT(p)) != 0u) {
            EXPECT_EQ_U32(v & MTK_SMI_LARB_NON_SEC_MMU_EN, 0u);
        } else {
            EXPECT_EQ_U32(v & MTK_SMI_LARB_NON_SEC_MMU_EN, 1u);
        }
    }

    /* Refcounting: second power_on increments refcount without touching HW */
    uint32_t wr_before = sim.wr_count;
    EXPECT_EQ_S32(mtk_pro7_venc_power_on(&hw), MTK_VENC_OK);
    EXPECT_EQ_U32(hw.power_refcount, 2u);
    EXPECT_EQ_U32(sim.wr_count, wr_before);

    /* First power_off decrements refcount only */
    EXPECT_EQ_S32(mtk_pro7_venc_power_off(&hw, false), MTK_VENC_OK);
    EXPECT_EQ_U32(hw.power_refcount, 1u);
    EXPECT_EQ_U32(hw.power_state, MTK_VENC_PWR_ON);

    /* Second power_off powers down SYS_VEN, gates VENC_GCON via CLR, preserves SYS_DIS! */
    EXPECT_EQ_S32(mtk_pro7_venc_power_off(&hw, false), MTK_VENC_OK);
    EXPECT_EQ_U32(hw.power_state, MTK_VENC_PWR_OFF);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_VENC_GCON][MTK_VENC_GCON_CG_CON >> 2] & MTK_VENC_CG_H264_MASK, 0u);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_SPM][MTK_SPM_PWR_STATUS >> 2] & MTK_SPM_STA_VEN_MASK, 0u);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_SPM][MTK_SPM_VEN_PWR_CON >> 2] & MTK_SPM_VEN_SRAM_PDN_ACK_ALL,
                  MTK_SPM_VEN_SRAM_PDN_ACK_ALL);
    /* CRITICAL: SYS_DIS must NEVER be powered off during VENC shutdown! */
    EXPECT_TRUE(!sim.dis_turned_off);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_SPM][MTK_SPM_PWR_STATUS >> 2] & MTK_SPM_STA_DIS_MASK,
                  MTK_SPM_STA_DIS_MASK);
    EXPECT_TRUE(!sim.tz_sec_touched);
}

/* ==========================================================================
 * Suite 4: H.264 Exp-Golomb UE/SE, SPS/PPS & avcC Conformance + Cropping
 * ========================================================================== */

static void
verify_res_and_profile(uint32_t w, uint32_t h, uint32_t fps,
                       uint8_t profile, uint8_t req_level, uint8_t exp_level,
                       uint32_t exp_crop_flag, uint32_t exp_crop_r, uint32_t exp_crop_b,
                       uint8_t init_qp)
{
    mtk_h264_param_cfg_t cfg = {
        .width       = w,
        .height      = h,
        .fps         = fps,
        .profile_idc = profile,
        .level_idc   = req_level,
        .init_qp     = init_qp,
        .full_range  = 0u
    };
    uint8_t annexb[MEIZU_VENC_MAX_ANNEXB_BYTES];
    uint8_t avcc[MEIZU_VENC_MAX_AVCC_BYTES];
    uint32_t ab_len = 0u, avcc_len = 0u, sps_len = 0u, pps_len = 0u;

    EXPECT_EQ_S32(mtk_pro7_venc_build_headers(&cfg, annexb, sizeof(annexb), &ab_len,
                                              avcc, sizeof(avcc), &avcc_len,
                                              &sps_len, &pps_len), MTK_VENC_OK);
    EXPECT_EQ_U32(ab_len, 4u + sps_len + 4u + pps_len);

    /* Verify Annex-B 4-byte start codes */
    EXPECT_EQ_U32(annexb[0], 0x00u);
    EXPECT_EQ_U32(annexb[1], 0x00u);
    EXPECT_EQ_U32(annexb[2], 0x00u);
    EXPECT_EQ_U32(annexb[3], 0x01u);
    EXPECT_EQ_U32(annexb[4u + sps_len + 0u], 0x00u);
    EXPECT_EQ_U32(annexb[4u + sps_len + 1u], 0x00u);
    EXPECT_EQ_U32(annexb[4u + sps_len + 2u], 0x00u);
    EXPECT_EQ_U32(annexb[4u + sps_len + 3u], 0x01u);

    const uint8_t *sps = annexb + 4u;
    const uint8_t *pps = annexb + 8u + sps_len;

    /* Independent RBSP decode & verification of SPS */
    parsed_sps_t ps = parse_sps_nalu(sps, sps_len);
    EXPECT_TRUE(ps.ok);
    EXPECT_EQ_U32(ps.nal_header, 0x67u);
    EXPECT_EQ_U32(ps.profile_idc, profile);
    EXPECT_EQ_U32(ps.level_idc, exp_level);
    EXPECT_EQ_U32(ps.poc_type, 2u);
    EXPECT_EQ_U32(ps.max_num_ref_frames, 1u);
    EXPECT_EQ_U32(ps.pic_width_in_mbs * 16u, mtk_venc_align16(w));
    EXPECT_EQ_U32(ps.pic_height_in_mbs * 16u, mtk_venc_align16(h));
    EXPECT_EQ_U32(ps.frame_cropping_flag, exp_crop_flag);
    EXPECT_EQ_U32(ps.crop_left, 0u);
    EXPECT_EQ_U32(ps.crop_right, exp_crop_r);
    EXPECT_EQ_U32(ps.crop_top, 0u);
    EXPECT_EQ_U32(ps.crop_bottom, exp_crop_b);
    EXPECT_EQ_U32(ps.decoded_width, w);
    EXPECT_EQ_U32(ps.decoded_height, h);
    EXPECT_EQ_U32(ps.num_units_in_tick, 1u);
    EXPECT_EQ_U32(ps.time_scale, fps * 2u);
    EXPECT_EQ_U32(ps.max_num_reorder_frames, 0u);

    /* Independent RBSP decode & verification of PPS */
    parsed_pps_t pp = parse_pps_nalu(pps, pps_len, profile == MTK_H264_PROFILE_HIGH);
    EXPECT_TRUE(pp.ok);
    EXPECT_EQ_U32(pp.nal_header, 0x68u);
    EXPECT_EQ_U32(pp.cabac, (profile == MTK_H264_PROFILE_BASELINE) ? 0u : 1u);
    EXPECT_EQ_S32(pp.init_qp_minus26, (int32_t)init_qp - 26);
    EXPECT_EQ_U32(pp.deblocking_ctrl, 1u);
    if (profile == MTK_H264_PROFILE_HIGH) {
        EXPECT_EQ_U32(pp.transform_8x8, 1u);
    }

    /* Verify ISO/IEC 14496-15 avcC configuration record */
    EXPECT_EQ_U32(avcc[0], 0x01u);
    EXPECT_EQ_U32(avcc[1], profile);
    EXPECT_EQ_U32(avcc[2], sps[2]);
    EXPECT_EQ_U32(avcc[3], exp_level);
    EXPECT_EQ_U32(avcc[4], 0xFFu);
    EXPECT_EQ_U32(avcc[5], 0xE1u);
    uint32_t avcc_sps_len = ((uint32_t)avcc[6] << 8) | avcc[7];
    EXPECT_EQ_U32(avcc_sps_len, sps_len);
    EXPECT_TRUE(memcmp(avcc + 8u, sps, sps_len) == 0);
    size_t pps_off = 8u + sps_len;
    EXPECT_EQ_U32(avcc[pps_off], 0x01u);
    uint32_t avcc_pps_len = ((uint32_t)avcc[pps_off + 1u] << 8) | avcc[pps_off + 2u];
    EXPECT_EQ_U32(avcc_pps_len, pps_len);
    EXPECT_TRUE(memcmp(avcc + pps_off + 3u, pps, pps_len) == 0);
    if (profile == MTK_H264_PROFILE_HIGH) {
        size_t ext_off = pps_off + 3u + pps_len;
        EXPECT_EQ_U32(avcc_len, (uint32_t)(ext_off + 4u));
        EXPECT_EQ_U32(avcc[ext_off + 0u], 0xFDu);
        EXPECT_EQ_U32(avcc[ext_off + 1u], 0xF8u);
        EXPECT_EQ_U32(avcc[ext_off + 2u], 0xF8u);
        EXPECT_EQ_U32(avcc[ext_off + 3u], 0x00u);
    } else {
        EXPECT_EQ_U32(avcc_len, (uint32_t)(pps_off + 3u + pps_len));
    }
}

static void
test_suite_4_h264_sps_pps_avcc(void)
{
    g_suites_run++;

    /* 1. Half-res Screen Recording: 540x960 (coded 544x960 -> crop_right=2, crop_bottom=0) */
    verify_res_and_profile(540u, 960u, 30u, MTK_H264_PROFILE_BASELINE, 0u,
                           MTK_H264_LEVEL_31, 1u, 2u, 0u, 26u);

    /* 2. Full-res Portrait Screen Recording: 1080x1920 (coded 1088x1920 -> crop_right=4, crop_bottom=0) */
    verify_res_and_profile(1080u, 1920u, 30u, MTK_H264_PROFILE_HIGH, 0u,
                           MTK_H264_LEVEL_40, 1u, 4u, 0u, 24u);

    /* 3. HD 720p30: 1280x720 (exact multiple of 16 -> frame_cropping_flag=0) */
    verify_res_and_profile(1280u, 720u, 30u, MTK_H264_PROFILE_MAIN, MTK_H264_LEVEL_31,
                           MTK_H264_LEVEL_31, 0u, 0u, 0u, 28u);

    /* 4. Camera 1080p30: 1920x1080 (coded 1920x1088 -> crop_right=0, crop_bottom=4) */
    verify_res_and_profile(1920u, 1080u, 30u, MTK_H264_PROFILE_HIGH, MTK_H264_LEVEL_41,
                           MTK_H264_LEVEL_41, 1u, 0u, 4u, 20u);

    /* Verify extreme signed Exp-Golomb QP offsets (18 -> -8, 46 -> +20) */
    verify_res_and_profile(540u, 960u, 30u, MTK_H264_PROFILE_MAIN, MTK_H264_LEVEL_31,
                           MTK_H264_LEVEL_31, 1u, 2u, 0u, 18u);
    verify_res_and_profile(540u, 960u, 30u, MTK_H264_PROFILE_BASELINE, MTK_H264_LEVEL_31,
                           MTK_H264_LEVEL_31, 1u, 2u, 0u, 46u);

    /* Emulation prevention stress test: 00 00 00, 00 00 01, 00 00 02, 00 00 03 */
    const uint8_t evil_rbsp[12] = {
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u,
        0x00u, 0x00u, 0x02u, 0x00u, 0x00u, 0x03u
    };
    uint8_t packed[32];
    uint8_t unpacked[32];
    size_t plen = mtk_h264_pack_nalu(0x67u, evil_rbsp, sizeof(evil_rbsp), packed, sizeof(packed));
    EXPECT_TRUE(plen > sizeof(evil_rbsp) + 1u);
    size_t ulen = ebsp_to_rbsp(packed, plen, unpacked, sizeof(unpacked));
    EXPECT_EQ_U32((uint32_t)ulen, (uint32_t)sizeof(evil_rbsp));
    EXPECT_TRUE(memcmp(evil_rbsp, unpacked, sizeof(evil_rbsp)) == 0);

    /* Invalid dimensions rejected cleanly */
    EXPECT_TRUE(!mtk_venc_validate_dims(0u, 720u));
    EXPECT_TRUE(!mtk_venc_validate_dims(541u, 960u));  /* odd width */
    EXPECT_TRUE(!mtk_venc_validate_dims(1920u, 1920u)); /* > 8160 MBs */
}

/* ==========================================================================
 * Suite 5: CBR/VBR QP Rate Control Convergence, Clamps & Zero Div-by-Zero
 * ========================================================================== */

static void
test_suite_5_rate_control(void)
{
    g_suites_run++;
    mtk_pro7_venc_rc_t rc;

    /* Zero / pathological inputs must never divide by zero or escape [18..46] */
    mtk_pro7_venc_rc_init(&rc, MTK_VENC_RC_CBR, 0u, 0u, 0u, 5u, 99u, 10u);
    EXPECT_EQ_U32(rc.fps, 30u);
    EXPECT_EQ_U32(rc.min_qp, MTK_VENC_QP_MIN);
    EXPECT_EQ_U32(rc.max_qp, MTK_VENC_QP_MAX);
    EXPECT_EQ_U32(rc.current_qp, MTK_VENC_QP_MIN);
    EXPECT_EQ_U32(mtk_pro7_venc_rc_avg_bitrate(&rc), 0u);

    /* Swapped min/max QP handled safely */
    mtk_pro7_venc_rc_init(&rc, MTK_VENC_RC_CBR, 3000000u, 30u, 30u, 40u, 22u, 30u);
    EXPECT_EQ_U32(rc.min_qp, 22u);
    EXPECT_EQ_U32(rc.max_qp, 40u);

    /* CBR overshoot convergence: large frames must push QP up smoothly & clamp at max_qp */
    mtk_pro7_venc_rc_init(&rc, MTK_VENC_RC_CBR, 3000000u, 30u, 30u, 18u, 46u, 26u);
    uint32_t prev_qp = rc.current_qp;
    for (uint32_t f = 0u; f < 45u; f++) {
        bool is_idr = false;
        uint32_t qp = 0u, fn = 0u, idr_id = 0u;
        mtk_pro7_venc_rc_prepare_frame(&rc, false, &is_idr, &qp, &fn, &idr_id);
        EXPECT_TRUE(qp >= 18u && qp <= 46u);
        if (f == 0u || f == 30u) {
            EXPECT_TRUE(is_idr);
            EXPECT_EQ_U32(fn, 0u);
        } else {
            EXPECT_TRUE(!is_idr);
        }
        /* Feed 3x budget bytes initially to force QP rise */
        mtk_pro7_venc_rc_update(&rc, 40000u, is_idr);
        EXPECT_TRUE(rc.current_qp >= prev_qp);
        EXPECT_TRUE(rc.current_qp <= 46u);
        prev_qp = rc.current_qp;
    }
    EXPECT_EQ_U32(rc.current_qp, 46u);
    EXPECT_EQ_U32(rc.idr_count, 2u);
    EXPECT_EQ_U32(rc.p_frame_count, 43u);
    EXPECT_TRUE(rc.scene_change_count > 0u);

    /* CBR undershoot convergence: tiny frames must pull QP down smoothly & clamp at min_qp */
    for (uint32_t f = 0u; f < 40u; f++) {
        bool is_idr = false;
        uint32_t qp = 0u;
        mtk_pro7_venc_rc_prepare_frame(&rc, false, &is_idr, &qp, NULL, NULL);
        mtk_pro7_venc_rc_update(&rc, 500u, is_idr);
        EXPECT_TRUE(rc.current_qp >= 18u && rc.current_qp <= 46u);
    }
    EXPECT_EQ_U32(rc.current_qp, 18u);

    /* VBR deadband stability: steady target-sized frames keep QP rock-solid */
    mtk_pro7_venc_rc_init(&rc, MTK_VENC_RC_VBR, 4800000u, 30u, 60u, 18u, 46u, 26u);
    for (uint32_t f = 0u; f < 30u; f++) {
        bool is_idr = false;
        uint32_t qp = 0u;
        mtk_pro7_venc_rc_prepare_frame(&rc, false, &is_idr, &qp, NULL, NULL);
        mtk_pro7_venc_rc_update(&rc, 20000u /* exact 4.8 Mbps @ 30fps */, is_idr);
    }
    EXPECT_EQ_U32(rc.current_qp, 26u);
    uint32_t avg = mtk_pro7_venc_rc_avg_bitrate(&rc);
    EXPECT_EQ_U32(avg, 4800000u);

    /* Manual IDR request triggers immediate IDR on next frame */
    mtk_pro7_venc_rc_request_idr(&rc);
    bool is_idr = false;
    uint32_t qp = 0u;
    mtk_pro7_venc_rc_prepare_frame(&rc, false, &is_idr, &qp, NULL, NULL);
    EXPECT_TRUE(is_idr);
    EXPECT_EQ_U32(qp, 24u); /* current_qp(26) - 2 */
}

/* ==========================================================================
 * Suite 6: End-to-End ScreenRec (540x960 / 1080x1920) & Camera 1080p30
 * ========================================================================== */

static void
test_suite_6_e2e_sessions(void)
{
    g_suites_run++;
    sim_mt6757_t sim;
    sim_init(&sim, true);
    mtk_pro7_venc_hal_t hal = sim_make_hal(&sim);
    mtk_pro7_venc_mgr_t mgr;
    mtk_pro7_venc_mgr_init(&mgr, true, &hal);

    meizu_venc_caps_t caps;
    mtk_pro7_venc_mgr_get_caps(&mgr, &caps);
    EXPECT_EQ_U32(caps.abi_version, MEIZU_VENC_ABI_VERSION);
    EXPECT_EQ_U32(caps.hw_base_pa, 0x17002000u);
    EXPECT_EQ_U32(caps.irq_intid, 247u);
    EXPECT_EQ_U32(caps.max_sessions, 4u);

    /* Session 1: Screen Recording 540x960 @ 30fps CBR */
    meizu_venc_session_cfg_t sr_cfg;
    memset(&sr_cfg, 0, sizeof(sr_cfg));
    sr_cfg.width = 540u;
    sr_cfg.height = 960u;
    sr_cfg.fps = 30u;
    sr_cfg.bitrate_bps = 3500000u;
    sr_cfg.gop_size = 30u;
    sr_cfg.pixfmt = MTK_VENC_PIXFMT_NV12;
    sr_cfg.rc_mode = MTK_VENC_RC_CBR;
    sr_cfg.profile_idc = MTK_H264_PROFILE_HIGH;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_create_session(&mgr, &sr_cfg), MTK_VENC_OK);
    EXPECT_EQ_U32(sr_cfg.session_id, 1u);
    EXPECT_EQ_U32(sr_cfg.aligned_width, 544u);
    EXPECT_EQ_U32(sr_cfg.aligned_height, 960u);
    EXPECT_EQ_U32(sr_cfg.negotiated_level, MTK_H264_LEVEL_31);

    /* Session 2: Camera 1920x1080 @ 30fps VBR concurrently */
    meizu_venc_session_cfg_t cam_cfg;
    memset(&cam_cfg, 0, sizeof(cam_cfg));
    cam_cfg.width = 1920u;
    cam_cfg.height = 1080u;
    cam_cfg.fps = 30u;
    cam_cfg.bitrate_bps = 12000000u;
    cam_cfg.gop_size = 30u;
    cam_cfg.pixfmt = MTK_VENC_PIXFMT_NV21;
    cam_cfg.rc_mode = MTK_VENC_RC_VBR;
    cam_cfg.profile_idc = MTK_H264_PROFILE_HIGH;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_create_session(&mgr, &cam_cfg), MTK_VENC_OK);
    EXPECT_EQ_U32(cam_cfg.session_id, 2u);
    EXPECT_EQ_U32(cam_cfg.aligned_width, 1920u);
    EXPECT_EQ_U32(cam_cfg.aligned_height, 1088u);
    EXPECT_EQ_U32(cam_cfg.negotiated_level, MTK_H264_LEVEL_40);
    EXPECT_EQ_U32(mgr.hw.power_refcount, 2u);

    /* Fetch headers for session 1 and verify cropped SPS inside avcC */
    meizu_venc_headers_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.session_id = sr_cfg.session_id;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_get_headers(&mgr, &hdr), MTK_VENC_OK);
    EXPECT_TRUE(hdr.annexb_len > 16u && hdr.avcc_len > 16u);
    parsed_sps_t ps = parse_sps_nalu(hdr.annexb + 4u, hdr.sps_len);
    EXPECT_TRUE(ps.ok);
    EXPECT_EQ_U32(ps.decoded_width, 540u);
    EXPECT_EQ_U32(ps.decoded_height, 960u);

    /* Encode 5 frames on ScreenRec: frame 0 IDR, frames 1..3 P, frame 4 manual IDR */
    for (uint32_t f = 0u; f < 5u; f++) {
        if (f == 4u) {
            EXPECT_EQ_S32(mtk_pro7_venc_mgr_request_idr(&mgr, sr_cfg.session_id), MTK_VENC_OK);
        }
        meizu_venc_encode_req_t req;
        memset(&req, 0, sizeof(req));
        req.session_id  = sr_cfg.session_id;
        req.src_y_pa    = 0x60000000u + f * 0x100000u;
        req.src_c_pa    = req.src_y_pa + 544u * 960u;
        req.y_stride    = 544u;
        req.c_stride    = 544u;
        req.bs_pa       = 0x62000000u;
        req.bs_capacity = 512u * 1024u;
        req.rec_y_pa    = 0x63000000u;
        req.rec_c_pa    = 0x63100000u;
        req.ref_y_pa    = 0x63200000u;
        req.ref_c_pa    = 0x63300000u;
        req.rcpu_pa     = 0x63400000u;
        req.sv_comv_pa  = 0x63500000u;
        req.rd_comv_pa  = 0x63600000u;
        req.timeout_polls = 20u;

        EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &req), MTK_VENC_OK);
        EXPECT_EQ_S32(req.status, MTK_VENC_OK);
        EXPECT_EQ_U32(req.is_idr, (f == 0u || f == 4u) ? 1u : 0u);
        EXPECT_TRUE(req.bytes_used > 0u);
        EXPECT_EQ_U32(req.irq_status, MTK_VENC_IRQ_FRM);
        /* Verify IRQ status was ACK'd cleanly */
        EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_VENC][MTK_VENC_REG_IRQ_STATUS >> 2], 0u);
    }

    meizu_venc_stats_t st;
    memset(&st, 0, sizeof(st));
    st.session_id = sr_cfg.session_id;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_get_stats(&mgr, &st), MTK_VENC_OK);
    EXPECT_EQ_U32(st.hw_frames_done, 5u);
    EXPECT_EQ_U32(st.idr_count, 2u);
    EXPECT_EQ_U32(st.p_frame_count, 3u);
    EXPECT_EQ_U32(st.active_sessions, 2u);
    EXPECT_TRUE(st.avg_bitrate_bps > 0u);

    /* Destroy session 1 -> hardware stays ON for session 2 */
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_destroy_session(&mgr, sr_cfg.session_id), MTK_VENC_OK);
    EXPECT_EQ_U32(mgr.hw.power_state, MTK_VENC_PWR_ON);
    EXPECT_EQ_U32(mgr.active_sessions, 1u);

    /* Destroy session 2 -> hardware powers OFF cleanly */
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_destroy_session(&mgr, cam_cfg.session_id), MTK_VENC_OK);
    EXPECT_EQ_U32(mgr.hw.power_state, MTK_VENC_PWR_OFF);
    EXPECT_EQ_U32(mgr.active_sessions, 0u);
}

/* ==========================================================================
 * Suite 7: Hardware Fault Injection — Timeout Soft-Reset & Overflow Recovery
 * ========================================================================== */

static void
test_suite_7_timeout_and_overflow_recovery(void)
{
    g_suites_run++;
    sim_mt6757_t sim;
    sim_init(&sim, true);
    mtk_pro7_venc_hal_t hal = sim_make_hal(&sim);
    mtk_pro7_venc_mgr_t mgr;
    mtk_pro7_venc_mgr_init(&mgr, true, &hal);

    meizu_venc_session_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.width = 1080u;
    cfg.height = 1920u;
    cfg.fps = 30u;
    cfg.bitrate_bps = 8000000u;
    cfg.gop_size = 60u;
    cfg.profile_idc = MTK_H264_PROFILE_HIGH;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_create_session(&mgr, &cfg), MTK_VENC_OK);

    meizu_venc_encode_req_t req;
    memset(&req, 0, sizeof(req));
    req.session_id    = cfg.session_id;
    req.src_y_pa      = 0x64000000u;
    req.src_c_pa      = 0x64200000u;
    req.y_stride      = 1088u;
    req.c_stride      = 1088u;
    req.bs_pa         = 0x65000000u;
    req.bs_capacity   = 1024u * 1024u;
    req.timeout_polls = 10u;

    /* Frame 0: Normal IDR succeeds */
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &req), MTK_VENC_OK);
    EXPECT_EQ_U32(req.is_idr, 1u);

    /* Frame 1: Inject hardware hang -> TIMEOUT -> soft-reset recovery -> requests IDR! */
    uint32_t resets_before = mgr.hw.soft_reset_count;
    sim.fault_mode = SIM_VENC_MODE_TIMEOUT;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &req), MTK_VENC_ERR_TIMEOUT);
    EXPECT_EQ_U32(mgr.hw.timeout_count, 1u);
    EXPECT_EQ_U32(mgr.hw.soft_reset_count, resets_before + 1u);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_VENC][MTK_VENC_REG_HW_STATUS >> 2] & MTK_VENC_HW_STATUS_BUSY, 0u);

    /* Frame 2: Recover cleanly -> MUST automatically emit IDR after timeout! */
    sim.fault_mode = SIM_VENC_MODE_NORMAL;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &req), MTK_VENC_OK);
    EXPECT_EQ_U32(req.is_idr, 1u);

    /* Frame 3: Inject DRAM bitstream overflow -> OVERFLOW -> soft-reset -> next frame IDR */
    resets_before = mgr.hw.soft_reset_count;
    sim.fault_mode = SIM_VENC_MODE_OVERFLOW;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &req), MTK_VENC_ERR_OVERFLOW);
    EXPECT_EQ_U32(mgr.hw.overflow_count, 1u);
    EXPECT_EQ_U32(mgr.hw.soft_reset_count, resets_before + 1u);

    sim.fault_mode = SIM_VENC_MODE_NORMAL;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &req), MTK_VENC_OK);
    EXPECT_EQ_U32(req.is_idr, 1u);
    EXPECT_EQ_U32(mgr.hw.hw_frames_done, 3u);
}

/* ==========================================================================
 * Suite 8: Clean Warm-Return Quiesce Under Active Load
 * ========================================================================== */

static void
test_suite_8_quiesce(void)
{
    g_suites_run++;
    sim_mt6757_t sim;
    sim_init(&sim, true);
    mtk_pro7_venc_hal_t hal = sim_make_hal(&sim);
    mtk_pro7_venc_mgr_t mgr;
    mtk_pro7_venc_mgr_init(&mgr, true, &hal);

    /* Open 2 active sessions */
    meizu_venc_session_cfg_t c1 = { .width = 540u, .height = 960u, .fps = 30u, .bitrate_bps = 3000000u };
    meizu_venc_session_cfg_t c2 = { .width = 1280u, .height = 720u, .fps = 30u, .bitrate_bps = 5000000u };
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_create_session(&mgr, &c1), MTK_VENC_OK);
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_create_session(&mgr, &c2), MTK_VENC_OK);
    EXPECT_EQ_U32(mgr.active_sessions, 2u);
    EXPECT_EQ_U32(mgr.hw.power_state, MTK_VENC_PWR_ON);

    /* Quiesce must tear down both sessions, soft-reset VENC, gate VENC_GCON, power down SYS_VEN */
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_quiesce(&mgr), MTK_VENC_OK);
    EXPECT_EQ_U32(mgr.active_sessions, 0u);
    EXPECT_EQ_U32(mgr.hw.power_state, MTK_VENC_PWR_OFF);
    EXPECT_EQ_U32(mgr.hw.power_refcount, 0u);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_VENC_GCON][MTK_VENC_GCON_CG_CON >> 2] & MTK_VENC_CG_H264_MASK, 0u);
    EXPECT_EQ_U32(sim.regs[MTK_VENC_REG_SPM][MTK_SPM_PWR_STATUS >> 2] & MTK_SPM_STA_VEN_MASK, 0u);
    EXPECT_TRUE(!sim.dis_turned_off);
    EXPECT_TRUE(!sim.tz_sec_touched);

    /* Subsequent encode on old session ID returns NOSESS */
    meizu_venc_encode_req_t req;
    memset(&req, 0, sizeof(req));
    req.session_id = c1.session_id;
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_encode_frame(&mgr, &req), MTK_VENC_ERR_NOSESS);

    /* Idempotent second quiesce */
    EXPECT_EQ_S32(mtk_pro7_venc_mgr_quiesce(&mgr), MTK_VENC_OK);
}

int
main(void)
{
    test_suite_1_constants_and_abi();
    test_suite_2_zero_mmio_gate();
    test_suite_3_power_fsm_ordering();
    test_suite_4_h264_sps_pps_avcc();
    test_suite_5_rate_control();
    test_suite_6_e2e_sessions();
    test_suite_7_timeout_and_overflow_recovery();
    test_suite_8_quiesce();

    printf("p7w4_07_venc_tests: suites=%u assertions=%u passed=%u failed=%u\n",
           g_suites_run, g_assert_pass + g_assert_fail, g_assert_pass, g_assert_fail);
    return (g_assert_fail == 0u) ? EXIT_SUCCESS : EXIT_FAILURE;
}

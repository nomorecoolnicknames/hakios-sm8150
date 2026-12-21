/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * test_p7w4_05_vcodec_defs.c — C11 static-assert & runtime behavioral test
 * for mtk_pro7_vcodec_hw_defs.h (Meizu PRO 7 / MT6757CD VDEC/VENC/SMI/M4U).
 */

#include "mtk_pro7_vcodec_hw_defs.h"

#ifndef KERNEL
#include <assert.h>
#include <stdio.h>
#include <string.h>
#endif

/* ==========================================================================
 * 1. Compile-Time Alignment, Disjointness, & Constant Checks
 * ========================================================================== */
_Static_assert((MT6757_VDEC_GCON_PA & 0xFFFFULL) == 0ULL, "VDEC_GCON 64KiB align");
_Static_assert((MT6757_SMI_LARB1_PA & 0xFFFFULL) == 0ULL, "SMI_LARB1 64KiB align");
_Static_assert((MT6757_VDEC_SYS_PA & 0xFFFFULL) == 0ULL, "VDEC_SYS 64KiB align");
_Static_assert((MT6757_VENC_GCON_PA & 0xFFFULL) == 0ULL, "VENC_GCON 4KiB align");
_Static_assert((MT6757_SMI_LARB3_PA & 0xFFFULL) == 0ULL, "SMI_LARB3 4KiB align");
_Static_assert((MT6757_VENC_SYS_PA & 0xFFFULL) == 0ULL, "VENC_SYS 4KiB align");
_Static_assert((MT6757_JPGENC_PA & 0xFFFULL) == 0ULL, "JPGENC 4KiB align");
_Static_assert((MT6757_JPGDEC_PA & 0xFFFULL) == 0ULL, "JPGDEC 4KiB align");
_Static_assert((MT6757_VC_SMI_COMMON_PA & 0xFFFULL) == 0ULL, "SMI_COMMON 4KiB align");
_Static_assert((MT6757_VC_M4U_PA & 0xFFFULL) == 0ULL, "M4U 4KiB align");

/* Non-overlapping physical regions inside VDEC & VENC subsystems */
_Static_assert(MT6757_VDEC_GCON_PA + MT6757_VDEC_GCON_SIZE <= MT6757_SMI_LARB1_PA,
               "VDEC_GCON overlaps SMI_LARB1");
_Static_assert(MT6757_SMI_LARB1_PA + MT6757_SMI_LARB1_SIZE <= MT6757_VDEC_SYS_PA,
               "SMI_LARB1 overlaps VDEC_SYS");
_Static_assert(MT6757_VENC_GCON_PA + MT6757_VENC_GCON_SIZE <= MT6757_SMI_LARB3_PA,
               "VENC_GCON overlaps SMI_LARB3");
_Static_assert(MT6757_SMI_LARB3_PA + MT6757_SMI_LARB3_SIZE <= MT6757_VENC_SYS_PA,
               "SMI_LARB3 overlaps VENC_SYS");
_Static_assert(MT6757_VENC_SYS_PA + MT6757_VENC_SYS_SIZE <= MT6757_JPGENC_PA,
               "VENC_SYS overlaps JPGENC");
_Static_assert(MT6757_JPGENC_PA + MT6757_JPGENC_SIZE <= MT6757_JPGDEC_PA,
               "JPGENC overlaps JPGDEC");

/* Clock mux bitfields & GCON bit masks */
_Static_assert((MT6757_MUX_MM_MASK & MT6757_MUX_MM_PDN) == 0U, "MM mux/gate overlap");
_Static_assert((MT6757_MUX_VDEC_MASK & MT6757_MUX_VDEC_PDN) == 0U, "VDEC mux/gate overlap");
_Static_assert((MT6757_MUX_VENC_MASK & MT6757_MUX_VENC_PDN) == 0U, "VENC mux/gate overlap");
_Static_assert((MT6757_MUX_VDEC_UPD & MT6757_MUX_VENC_UPD) == 0U, "VDEC/VENC upd bit overlap");
_Static_assert((MT6757_VENC_GCON_CG_LARB3 | MT6757_VENC_GCON_CG_VENC |
                MT6757_VENC_GCON_CG_JPGENC | MT6757_VENC_GCON_CG_JPGDEC) ==
               MT6757_VENC_GCON_CG_ALL_MASK, "VENC GCON CG mask mismatch");

/* Power domain bit disjointness & 4-bank VEN SRAM PDN/ACK layout */
_Static_assert((MT6757_SPM_STA_DIS & MT6757_SPM_STA_VDE) == 0U, "DIS/VDE STA overlap");
_Static_assert((MT6757_SPM_STA_VDE & MT6757_SPM_STA_VEN) == 0U, "VDE/VEN STA overlap");
_Static_assert((MT6757_VEN_SRAM_PDN_ALL & MT6757_VEN_SRAM_PDN_ACK_ALL) == 0U,
               "VEN SRAM PDN/ACK overlap");
_Static_assert((MT6757_VEN_SRAM_PDN_BANK(0U) | MT6757_VEN_SRAM_PDN_BANK(1U) |
                MT6757_VEN_SRAM_PDN_BANK(2U) | MT6757_VEN_SRAM_PDN_BANK(3U)) ==
               MT6757_VEN_SRAM_PDN_ALL, "VEN SRAM PDN bank sum mismatch");
_Static_assert((MT6757_VEN_SRAM_PDN_ACK_BANK(0U) | MT6757_VEN_SRAM_PDN_ACK_BANK(1U) |
                MT6757_VEN_SRAM_PDN_ACK_BANK(2U) | MT6757_VEN_SRAM_PDN_ACK_BANK(3U)) ==
               MT6757_VEN_SRAM_PDN_ACK_ALL, "VEN SRAM ACK bank sum mismatch");

/* M4U port ID encoding check: ((larb << 7) | (port << 2)) */
_Static_assert(MT6757_M4U_PORT_TF_ID(MT6757_LARB1_ID, MT6757_LARB1_PORT_VDEC_MC) == 0x80U,
               "LARB1 port 0 TF ID");
_Static_assert(MT6757_M4U_PORT_TF_ID(MT6757_LARB3_ID, MT6757_LARB3_PORT_VENC_RCPU) == 0x180U,
               "LARB3 port 0 TF ID");

#ifndef KERNEL

/* ==========================================================================
 * 2. Mock MMIO Harnesses & Runtime Sequence Verification
 * ========================================================================== */
typedef struct {
    uint32_t regs[0x400]; /* covers 0x000..0xFFC */
    bool     auto_ack;
    uint32_t ven_sram_seq_mask;
    uint32_t ven_sram_seq_steps;
    uint32_t vdec_int_wr_hist[4];
    uint32_t vdec_int_wr_cnt;
} mock_mmio_t;

static uint32_t mock_rd32(void *ctx, uint32_t off) {
    mock_mmio_t *m = (mock_mmio_t *)ctx;
    assert((off & 3U) == 0U && (off >> 2) < 0x400U);
    return m->regs[off >> 2];
}

static void mock_spm_wr32(void *ctx, uint32_t off, uint32_t val) {
    mock_mmio_t *m = (mock_mmio_t *)ctx;
    assert((off & 3U) == 0U && (off >> 2) < 0x400U);
    m->regs[off >> 2] = val;

    if (!m->auto_ack) {
        return;
    }

    if (off == MT6757_SPM_VDE_PWR_CON) {
        if ((val & (MT6757_SPM_PWR_ON | MT6757_SPM_PWR_ON_2ND)) ==
            (MT6757_SPM_PWR_ON | MT6757_SPM_PWR_ON_2ND)) {
            m->regs[MT6757_SPM_PWR_STATUS >> 2] |= MT6757_SPM_STA_VDE;
            m->regs[MT6757_SPM_PWR_STATUS_2ND >> 2] |= MT6757_SPM_STA_VDE;
        } else if ((val & (MT6757_SPM_PWR_ON | MT6757_SPM_PWR_ON_2ND)) == 0U) {
            m->regs[MT6757_SPM_PWR_STATUS >> 2] &= ~MT6757_SPM_STA_VDE;
            m->regs[MT6757_SPM_PWR_STATUS_2ND >> 2] &= ~MT6757_SPM_STA_VDE;
        }
        /* Mirror VDE SRAM PDN bit 8 to ACK bit 12 */
        if (val & MT6757_VDE_SRAM_PDN) {
            m->regs[off >> 2] |= MT6757_VDE_SRAM_PDN_ACK;
        } else {
            m->regs[off >> 2] &= ~MT6757_VDE_SRAM_PDN_ACK;
        }
    } else if (off == MT6757_SPM_VEN_PWR_CON) {
        if ((val & (MT6757_SPM_PWR_ON | MT6757_SPM_PWR_ON_2ND)) ==
            (MT6757_SPM_PWR_ON | MT6757_SPM_PWR_ON_2ND)) {
            m->regs[MT6757_SPM_PWR_STATUS >> 2] |= MT6757_SPM_STA_VEN;
            m->regs[MT6757_SPM_PWR_STATUS_2ND >> 2] |= MT6757_SPM_STA_VEN;
        } else if ((val & (MT6757_SPM_PWR_ON | MT6757_SPM_PWR_ON_2ND)) == 0U) {
            m->regs[MT6757_SPM_PWR_STATUS >> 2] &= ~MT6757_SPM_STA_VEN;
            m->regs[MT6757_SPM_PWR_STATUS_2ND >> 2] &= ~MT6757_SPM_STA_VEN;
        }
        /* Track sequential 4-bank SRAM PDN release on power-on */
        uint32_t pdn = (val >> 8) & 0xFU;
        if (pdn != m->ven_sram_seq_mask && (val & MT6757_SPM_PWR_RST_B)) {
            m->ven_sram_seq_mask = pdn;
            m->ven_sram_seq_steps++;
        }
        m->regs[off >> 2] = (m->regs[off >> 2] & ~MT6757_VEN_SRAM_PDN_ACK_ALL) | (pdn << 12);
    }
}

static void mock_plain_wr32(void *ctx, uint32_t off, uint32_t val) {
    mock_mmio_t *m = (mock_mmio_t *)ctx;
    assert((off & 3U) == 0U && (off >> 2) < 0x400U);
    if (off == MT6757_VDEC_MISC_INT_CFG && m->vdec_int_wr_cnt < 4U) {
        m->vdec_int_wr_hist[m->vdec_int_wr_cnt++] = val;
    }
    if (off == MT6757_VENC_IRQ_ACK) {
        m->regs[MT6757_VENC_IRQ_STATUS >> 2] &= ~val;
    }
    m->regs[off >> 2] = val;
}

static void test_mtcmos_vde_and_ven(void) {
    mock_mmio_t spm;
    memset(&spm, 0, sizeof(spm));
    spm.auto_ack = true;
    /* Start powered down: ISO=1, CLK_DIS=1, SRAM_PDN=all 1, SRAM_ACK=all 1 */
    spm.regs[MT6757_SPM_VDE_PWR_CON >> 2] =
        MT6757_SPM_PWR_ISO | MT6757_SPM_PWR_CLK_DIS |
        MT6757_VDE_SRAM_PDN | MT6757_VDE_SRAM_PDN_ACK;
    spm.regs[MT6757_SPM_VEN_PWR_CON >> 2] =
        MT6757_SPM_PWR_ISO | MT6757_SPM_PWR_CLK_DIS |
        MT6757_VEN_SRAM_PDN_ALL | MT6757_VEN_SRAM_PDN_ACK_ALL;
    spm.ven_sram_seq_mask = 0xFU;

    mtk_vcodec_mmio_ops_t ops = { mock_rd32, mock_spm_wr32, &spm };

    /* SYS_VDE power on & off */
    assert(mt6757_vde_mtcmos_power_on(&ops, 16U));
    assert(spm.regs[MT6757_SPM_POWERON_CONFIG_EN >> 2] == MT6757_SPM_PWR_ENABLE_KEY);
    assert((spm.regs[MT6757_SPM_PWR_STATUS >> 2] & MT6757_SPM_STA_VDE) != 0U);
    assert((spm.regs[MT6757_SPM_VDE_PWR_CON >> 2] &
            (MT6757_SPM_PWR_ISO | MT6757_SPM_PWR_CLK_DIS | MT6757_VDE_SRAM_PDN)) == 0U);
    assert((spm.regs[MT6757_SPM_VDE_PWR_CON >> 2] & MT6757_SPM_PWR_RST_B) != 0U);

    assert(mt6757_vde_mtcmos_power_off(&ops, 16U));
    assert((spm.regs[MT6757_SPM_PWR_STATUS >> 2] & MT6757_SPM_STA_VDE) == 0U);
    assert((spm.regs[MT6757_SPM_VDE_PWR_CON >> 2] & MT6757_VDE_SRAM_PDN_ACK) != 0U);

    /* SYS_VEN power on (verify 4 sequential SRAM bank steps!) & off */
    assert(mt6757_ven_mtcmos_power_on(&ops, 16U));
    assert(spm.ven_sram_seq_steps == MT6757_VEN_SRAM_BANK_COUNT);
    assert((spm.regs[MT6757_SPM_PWR_STATUS >> 2] & MT6757_SPM_STA_VEN) != 0U);
    assert((spm.regs[MT6757_SPM_VEN_PWR_CON >> 2] & MT6757_VEN_SRAM_PDN_ACK_ALL) == 0U);

    assert(mt6757_ven_mtcmos_power_off(&ops, 16U));
    assert((spm.regs[MT6757_SPM_PWR_STATUS >> 2] & MT6757_SPM_STA_VEN) == 0U);
    assert((spm.regs[MT6757_SPM_VEN_PWR_CON >> 2] & MT6757_VEN_SRAM_PDN_ACK_ALL) ==
           MT6757_VEN_SRAM_PDN_ACK_ALL);

    /* Timeout guard test (auto_ack = false -> must cleanly return false) */
    spm.auto_ack = false;
    assert(!mt6757_vde_mtcmos_power_on(&ops, 4U));
    assert(!mt6757_ven_mtcmos_power_on(&ops, 4U));
}

static void test_smi_larb_pa_bypass(void) {
    mock_mmio_t larb1, larb3;
    memset(&larb1, 0, sizeof(larb1));
    memset(&larb3, 0, sizeof(larb3));

    /* Simulate MT6757 SMI_OLY hardware reset default: MMU_EN (bit 0) = 1! */
    for (uint32_t p = 0U; p < MT6757_LARB1_PORT_COUNT; p++) {
        larb1.regs[MT6757_SMI_LARB_NON_SEC_CON(p) >> 2] = MT6757_SMI_NON_SEC_MMU_EN;
    }
    for (uint32_t p = 0U; p < MT6757_LARB3_PORT_COUNT; p++) {
        larb3.regs[MT6757_SMI_LARB_NON_SEC_CON(p) >> 2] = MT6757_SMI_NON_SEC_MMU_EN;
    }

    mtk_vcodec_mmio_ops_t ops1 = { mock_rd32, mock_plain_wr32, &larb1 };
    mtk_vcodec_mmio_ops_t ops3 = { mock_rd32, mock_plain_wr32, &larb3 };

    assert(mt6757_smi_larb_set_pa_bypass(&ops1, MT6757_LARB1_PORT_COUNT, true));
    for (uint32_t p = 0U; p < MT6757_LARB1_PORT_COUNT; p++) {
        assert(larb1.regs[MT6757_SMI_LARB_NON_SEC_CON(p) >> 2] == MT6757_SMI_NON_SEC_CMD_GRP_EN);
    }

    assert(mt6757_smi_larb_set_pa_bypass(&ops3, MT6757_LARB3_PORT_COUNT, false));
    for (uint32_t p = 0U; p < MT6757_LARB3_PORT_COUNT; p++) {
        assert(larb3.regs[MT6757_SMI_LARB_NON_SEC_CON(p) >> 2] == 0U);
    }

    /* Invalid args must fail cleanly */
    assert(!mt6757_smi_larb_set_pa_bypass(&ops1, 0U, false));
    assert(!mt6757_smi_larb_set_pa_bypass(&ops1, 33U, false));
}

static void test_vdec_and_venc_isr_ack(void) {
    mock_mmio_t vdec_gcon, vdec_misc, venc;
    memset(&vdec_gcon, 0, sizeof(vdec_gcon));
    memset(&vdec_misc, 0, sizeof(vdec_misc));
    memset(&venc, 0, sizeof(venc));

    mtk_vcodec_mmio_ops_t gcon_ops = { mock_rd32, mock_plain_wr32, &vdec_gcon };
    mtk_vcodec_mmio_ops_t misc_ops = { mock_rd32, mock_plain_wr32, &vdec_misc };
    mtk_vcodec_mmio_ops_t venc_ops = { mock_rd32, mock_plain_wr32, &venc };

    /* VDEC active bit set (0x10) -> ISR must reject */
    vdec_gcon.regs[MT6757_VDEC_GCON_CKEN_STA >> 2] =
        MT6757_VDEC_GCON_VDEC_EN | MT6757_VDEC_GCON_VDEC_ACTIVE;
    vdec_misc.regs[MT6757_VDEC_MISC_INT_CFG >> 2] = MT6757_VDEC_INT_DEC_DONE_STA;
    assert(!mt6757_vdec_isr_ack(&gcon_ops, &misc_ops));

    /* Clear active bit -> ISR accepts and pulses |=0x11 then &=~0x10 */
    vdec_gcon.regs[MT6757_VDEC_GCON_CKEN_STA >> 2] = MT6757_VDEC_GCON_VDEC_EN;
    assert(mt6757_vdec_isr_ack(&gcon_ops, &misc_ops));
    assert(vdec_misc.vdec_int_wr_cnt == 2U);
    assert((vdec_misc.vdec_int_wr_hist[0] & MT6757_VDEC_INT_CLR_ASSERT_MASK) == 0x11U);
    assert((vdec_misc.vdec_int_wr_hist[1] & MT6757_VDEC_INT_CLR_DEASSERT) == 0U);
    assert((vdec_misc.vdec_int_wr_hist[1] & MT6757_VDEC_INT_ACK_BIT) == 1U);

    /* VENC H.264 W1C IRQ ack */
    venc.regs[MT6757_VENC_IRQ_STATUS >> 2] = MT6757_VENC_IRQ_SPS | MT6757_VENC_IRQ_FRM;
    uint32_t acked = mt6757_venc_isr_ack(&venc_ops);
    assert(acked == (MT6757_VENC_IRQ_SPS | MT6757_VENC_IRQ_FRM));
    assert(venc.regs[MT6757_VENC_IRQ_STATUS >> 2] == 0U);
    assert(mt6757_venc_isr_ack(&venc_ops) == 0U);
}

int main(void) {
    test_mtcmos_vde_and_ven();
    test_smi_larb_pa_bypass();
    test_vdec_and_venc_isr_ack();
    puts("P7W4-05 MT6757CD VDEC/VENC/SMI/M4U silicon audit tests: ALL PASSED");
    return 0;
}

#endif /* !KERNEL */

/*
 * meizu_ovl_dsi.h
 *
 * MediaTek DISP_OVL0 + DISP_MUTEX + DSI0 Command-Mode vs Video-Mode handoff
 * for Meizu PRO 7 (MT6757CD, Samsung AMOLED CMD mode) and Meizu MX6 (MT6797,
 * Sharp TDDI LCD VDO mode).
 *
 * Key verified register bases (stock DTBs):
 *   - DISP_OVL0 : 0x1400b000 (both PRO 7 & MX6)
 *   - DISP_MUTEX: 0x14025000 (PRO 7), 0x1401f000 (MX6)
 *   - DSI0      : 0x14022000 (PRO 7, CMD mode), 0x1401c000 (MX6, VDO mode)
 *
 * Safety:
 *   - Command-Mode DSI0_START flush is STRICTLY gated on live hardware readback
 *     of DSI_CON_CTRL.DSI_EN == 1 AND (DSI_MODE_CTRL & 0x3) == 0 (CMD_MODE),
 *     so Video-Mode panels (MX6) are never disturbed!
 *   - All busy waits are bounded so a gated display clock cannot hang the loader.
 */

#ifndef MEIZU_OVL_DSI_H
#define MEIZU_OVL_DSI_H

#include "meizu_mtkloader.h"

/* DISP_OVL0 registers (drivers/gpu/drm/mediatek/mtk_disp_ovl.c). */
#define MZ_OVL_SRC_CON              0x002CU /* Layer enable mask (bit 3 = Orange State) */
#define MZ_OVL_L0_CON               0x0030U /* Layer 0 config */
#define MZ_OVL_L0_PITCH             0x0044U /* Layer 0 stride (bits 15:0) */
#define MZ_OVL_L0_ADDR              0x0F40U /* Layer 0 physical base (MT8173+ layout) */
#define MZ_OVL_CON_AEN              (1U << 8)

/* DISP_MUTEX registers (MT6757/MT6797/MT6768 mutex channel 0). */
#define MZ_MUTEX0_EN                0x0020U
#define MZ_MUTEX0_RUN               0x0024U /* MUTEX0_GET / RUN */
#define MZ_MUTEX0_RST               0x0028U

/* MediaTek DSI registers (drivers/gpu/drm/mediatek/mtk_dsi.c). */
#define MZ_DSI_START                0x0000U
#define MZ_DSI_START_BIT            (1U << 0)
#define MZ_DSI_INTSTA               0x000CU
#define MZ_DSI_INTSTA_FRAME_DONE    (1U << 4)
#define MZ_DSI_INTSTA_BUSY          (1U << 31)
#define MZ_DSI_CON_CTRL             0x0010U
#define MZ_DSI_CON_EN               (1U << 1)
#define MZ_DSI_MODE_CTRL            0x0014U
#define MZ_DSI_MODE_MASK            0x00000003U
#define MZ_DSI_MODE_CMD             0x00000000U /* Command Mode (GRAM panel) */
#define MZ_DSI_MODE_SYNC_PULSE_VDO  0x00000001U
#define MZ_DSI_MODE_SYNC_EVENT_VDO  0x00000002U
#define MZ_DSI_MODE_BURST_VDO       0x00000003U

#define MZ_DSI_POLL_LIMIT           200000U

/*
 * Probe LK's active OVL0 layer 0 address/pitch and DSI0 operating mode
 * without mutating any hardware register.
 */
static inline void mz_display_probe(struct mz_display_state *d,
                                    uintptr_t ovl0_va,
                                    uintptr_t mutex_va,
                                    uintptr_t dsi0_va,
                                    uint64_t dtb_fb_pa,
                                    uint32_t dtb_fb_size)
{
    mz_memset(d, 0, sizeof(*d));
    d->ovl0_va = ovl0_va;
    d->mutex_va = mutex_va;
    d->dsi0_va = dsi0_va;
    d->width = MZ_PANEL_W;
    d->height = MZ_PANEL_H;
    d->pitch = MZ_PANEL_PITCH;
    d->fb_pa = (dtb_fb_pa != 0ULL) ? dtb_fb_pa : MZ_LK_FB_BASE_HINT;
    d->fb_size = (dtb_fb_size != 0U) ? dtb_fb_size : MZ_LK_FB_SIZE_HINT;

    if (ovl0_va != 0U) {
        uint32_t addr = mz_rd32(ovl0_va + MZ_OVL_L0_ADDR);
        uint32_t pitch = mz_rd32(ovl0_va + MZ_OVL_L0_PITCH) & 0xFFFFU;
        d->ovl_con_before = mz_rd32(ovl0_va + MZ_OVL_L0_CON);
        d->ovl_src_before = mz_rd32(ovl0_va + MZ_OVL_SRC_CON);
        if (addr >= MZ_DRAM_BASE && pitch >= (MZ_PANEL_W * 4U) && pitch <= 8192U) {
            d->fb_pa = (uint64_t)addr;
            d->pitch = pitch;
        }
    }

    if (dsi0_va != 0U) {
        d->dsi_con_reg = mz_rd32(dsi0_va + MZ_DSI_CON_CTRL);
        d->dsi_mode_reg = mz_rd32(dsi0_va + MZ_DSI_MODE_CTRL);
        d->dsi_enabled = ((d->dsi_con_reg & MZ_DSI_CON_EN) != 0U);
        /* Live DSI_MODE_CTRL readback decides CMD vs VDO mode safely. */
        d->is_cmd_mode = d->dsi_enabled &&
                         ((d->dsi_mode_reg & MZ_DSI_MODE_MASK) == MZ_DSI_MODE_CMD);
    }

    d->fb_va = (uintptr_t)d->fb_pa;
}

/*
 * Latch DISP_MUTEX0 shadow registers and, ONLY if live DSI_MODE_CTRL indicates
 * Command Mode with DSI enabled, trigger a single DSI0 frame transfer.
 * Returns true if Video Mode (no DSI trigger needed) or CMD flush completed.
 */
static inline bool mz_display_commit(struct mz_display_state *d)
{
    if (d->mutex_va != 0U) {
        mz_wr32(d->mutex_va + MZ_MUTEX0_EN, 1U);
        mz_wr32(d->mutex_va + MZ_MUTEX0_RUN, 1U);
        mz_dsb_sy();
    }

    if (!d->is_cmd_mode || d->dsi0_va == 0U) {
        /* Video Mode (e.g. MX6 Sharp LCD): OVL0 scans continuously; do NOT touch DSI0! */
        d->cmd_flush_triggered = false;
        d->cmd_flush_ok = true;
        return true;
    }

    /* Command Mode (e.g. PRO 7 Samsung AMOLED): wait idle, pulse DSI_START 0 -> 1. */
    uint32_t spin = 0U;
    while ((mz_rd32(d->dsi0_va + MZ_DSI_INTSTA) & MZ_DSI_INTSTA_BUSY) != 0U) {
        if (++spin >= MZ_DSI_POLL_LIMIT) {
            d->cmd_flush_triggered = false;
            d->cmd_flush_ok = false;
            return false;
        }
    }

    mz_wr32(d->dsi0_va + MZ_DSI_START, 0U);
    mz_dsb_sy();
    mz_wr32(d->dsi0_va + MZ_DSI_START, MZ_DSI_START_BIT);
    mz_dsb_sy();
    d->cmd_flush_triggered = true;

    spin = 0U;
    while ((mz_rd32(d->dsi0_va + MZ_DSI_INTSTA) & MZ_DSI_INTSTA_BUSY) != 0U) {
        if (++spin >= MZ_DSI_POLL_LIMIT) {
            d->cmd_flush_ok = false;
            return false;
        }
    }
    d->cmd_flush_ok = true;
    return true;
}

/*
 * Prepare DISP_OVL0 for XNU / iOS scanout:
 *   1. Clear OVL_CON_AEN (bit 8) so alpha=0 XNU console pixels are opaque.
 *   2. Mask OVL_SRC_CON to bit 0 (layer 0 only), hiding LK's layer-3
 *      "Orange State" unlocked bootloader warning overlay.
 *   3. Commit via DISP_MUTEX + Command-Mode DSI0_START (if live CMD mode).
 */
static inline bool mz_display_prepare_for_xnu(struct mz_display_state *d)
{
    if (d->ovl0_va != 0U) {
        uint32_t con = mz_rd32(d->ovl0_va + MZ_OVL_L0_CON);
        uint32_t src = mz_rd32(d->ovl0_va + MZ_OVL_SRC_CON);
        d->ovl_con_before = con;
        d->ovl_src_before = src;
        mz_wr32(d->ovl0_va + MZ_OVL_L0_CON, con & ~MZ_OVL_CON_AEN);
        mz_wr32(d->ovl0_va + MZ_OVL_SRC_CON, src & 1U);
        mz_dsb_sy();
        d->alpha_cleared = true;
    }
    return mz_display_commit(d);
}

#endif /* MEIZU_OVL_DSI_H */

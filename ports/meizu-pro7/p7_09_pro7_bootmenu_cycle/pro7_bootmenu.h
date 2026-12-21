/*
 * pro7_bootmenu.h
 *
 * Task P7-09: Interactive Hardware-Key Boot Menu on Meizu PRO 7 (MT6757CD)
 * 1080x1920 Samsung Command-Mode AMOLED (OVL0 + DISP_MUTEX + DSI0).
 *
 * HARDWARE VERIFICATION:
 *   - KPD   (0x10010000): KP_MEM1 (+0x04), active-low matrix:
 *       bit 0 = KEY_VOLUMEDOWN (0x72), bit 1 = KEY_VOLUMEUP (0x73)
 *   - PWRAP (0x1000D000): MT6757 V1 WACS2 offsets (MZ07 verified!):
 *       WACS2_EN=0x98, INIT_DONE2=0x9C, WACS2_CMD=0xA0, RDATA=0xA4, VLDCLR=0xA8
 *   - MT6355 PMIC:
 *       HWCID=0x0000, TOPSTATUS=0x0216 (bit 1 = PWRKEY_DEB active-low,
 *       bit 2 = HOMEKEY_DEB / mBack dome switch active-low; 0 TEE!)
 *   - Display pipeline (MZ03/MZ04 verified):
 *       DISP_OVL0=0x1400B000, MM_MUTEX=0x14025000, DSI0=0x14022000 (CMD mode!)
 *
 * SAFETY INVARIANTS:
 *   1. PWRAP key polling is 100% READ-ONLY (WACS2_CMD bit 31 is NEVER set;
 *      ZERO PMIC writes exist anywhere in this header).
 *   2. Default boot on inactivity timeout (3 s) ALWAYS returns
 *      PRO7_MENU_BOOT_ANDROID regardless of which menu item is highlighted —
 *      impossible to bootloop PRO 7!
 *   3. Freestanding C11, zero heap, zero libc, zero SIMD/FP, strict alignment.
 */

#ifndef PRO7_BOOTMENU_H
#define PRO7_BOOTMENU_H

#include "meizu_mtkloader.h"
#include "meizu_ovl_dsi.h"

/* =========================================================================
 * 1. Verified MT6757CD KPD + PWRAP V1 + MT6355 Constants (Read-Only!)
 * ========================================================================= */

#define PRO7_KPD_BASE               0x10010000ULL
#define PRO7_KPD_MEM1               0x0004U   /* active-low: bit0=VOL-, bit1=VOL+ */
#define PRO7_KPD_BIT_VOL_DOWN       (1U << 0)
#define PRO7_KPD_BIT_VOL_UP         (1U << 1)

#define PRO7_PWRAP_BASE             0x1000D000ULL
#define PRO7_PWRAP_WACS2_EN         0x0098U
#define PRO7_PWRAP_INIT_DONE2       0x009CU
#define PRO7_PWRAP_WACS2_CMD        0x00A0U
#define PRO7_PWRAP_WACS2_RDATA      0x00A4U
#define PRO7_PWRAP_WACS2_VLDCLR     0x00A8U

#define PRO7_PWRAP_FSM_SHIFT        16U
#define PRO7_PWRAP_FSM_MASK         0x7U
#define PRO7_PWRAP_FSM_IDLE         0x0U
#define PRO7_PWRAP_FSM_WFVLDCLR     0x6U
#define PRO7_PWRAP_CMD_WRITE_BIT    (1U << 31) /* FORBIDDEN: NEVER SET! */
#define PRO7_PWRAP_POLL_LIMIT       100000U

/* MT6355 PMIC registers (verified in pro7s-kernel-lts44 mt6355_hw.h). */
#define PRO7_MT6355_HWCID           0x0000U
#define PRO7_MT6355_TOPSTATUS       0x0216U
#define PRO7_MT6355_CHR_CON0        0x2200U
#define PRO7_MT6355_PWRKEY_BIT      (1U << 1) /* active-low: 0 = POWER pressed */
#define PRO7_MT6355_HOMEKEY_BIT     (1U << 2) /* active-low: 0 = mBack pressed */
#define PRO7_MT6355_CHRDET_BIT      (1U << 5) /* active-high: 1 = USB/charger */

/* Logical key bitmask */
#define PRO7_KEY_VOL_UP             (1U << 0)
#define PRO7_KEY_VOL_DOWN           (1U << 1)
#define PRO7_KEY_POWER              (1U << 2)
#define PRO7_KEY_MBACK              (1U << 3)

/* Boot Menu Choices */
#define PRO7_MENU_ITEM_COUNT        4U
#define PRO7_MENU_TIMEOUT_MS        3000U

enum pro7_menu_choice {
    PRO7_MENU_BOOT_ANDROID = 0, /* [1] Default — auto in 3s */
    PRO7_MENU_BOOT_XNU     = 1, /* [2] Boot iOS 16.5 (XNU-8796 ARMv8.0) */
    PRO7_MENU_SELFTEST     = 2, /* [3] Hardware Self-Test -> ramoops -> Android */
    PRO7_MENU_RESCUE_LOG   = 3  /* [4] Rescue Last XNU Log -> ramoops -> Android */
};

/* =========================================================================
 * 2. Hardware Ops Abstraction (Bare-Metal AArch64 + Host Unit Test Mock)
 * ========================================================================= */

struct pro7_hw_ops {
    void     *ctx;
    uint32_t (*rd32)(void *ctx, uint64_t phys_addr);
    void     (*wr32)(void *ctx, uint64_t phys_addr, uint32_t val);
    uint16_t (*rd16)(void *ctx, uint64_t phys_addr);
    void     (*wr16)(void *ctx, uint64_t phys_addr, uint16_t val);
    uint64_t (*now_ms)(void *ctx);
    void     (*delay_ms)(void *ctx, uint32_t ms);
    void     (*dsb)(void *ctx);
    /* Optional AArch64 system register provider for pro7_selftest.h */
    void     (*read_sysregs)(void *ctx, uint64_t *el, uint64_t *mpidr,
                             uint64_t *cntfrq, uint64_t *cntpct);
};

static inline uint32_t pro7_hw_rd32(const struct pro7_hw_ops *ops, uint64_t addr)
{
    return (ops != NULL && ops->rd32 != NULL) ? ops->rd32(ops->ctx, addr) : 0U;
}

static inline void pro7_hw_wr32(const struct pro7_hw_ops *ops, uint64_t addr, uint32_t val)
{
    if (ops != NULL && ops->wr32 != NULL) {
        ops->wr32(ops->ctx, addr, val);
    }
}

static inline void pro7_hw_dsb(const struct pro7_hw_ops *ops)
{
    if (ops != NULL && ops->dsb != NULL) {
        ops->dsb(ops->ctx);
    }
}

static inline uint64_t pro7_hw_now_ms(const struct pro7_hw_ops *ops)
{
    return (ops != NULL && ops->now_ms != NULL) ? ops->now_ms(ops->ctx) : 0ULL;
}

static inline void pro7_hw_delay_ms(const struct pro7_hw_ops *ops, uint32_t ms)
{
    if (ops != NULL && ops->delay_ms != NULL) {
        ops->delay_ms(ops->ctx, ms);
    }
}

/* =========================================================================
 * 3. 100% READ-ONLY PWRAP WACS2 Reader & Hardware Key Sampler
 * ========================================================================= */

/*
 * Read a single 16-bit aligned MT6355 PMIC register over PWRAP WACS2.
 * STRICTLY READ-ONLY: bit 31 (PRO7_PWRAP_CMD_WRITE_BIT) is ALWAYS 0.
 * Returns true on success; returns false on unaligned addr, PWRAP not ready,
 * or bounded poll timeout (never hangs).
 */
static inline bool pro7_pwrap_read_only(const struct pro7_hw_ops *ops,
                                        uint64_t pwrap_base,
                                        uint16_t pmic_reg,
                                        uint16_t *out_val)
{
    if (ops == NULL || out_val == NULL || (pmic_reg & 1U) != 0U) {
        return false;
    }
    *out_val = 0U;

    if ((pro7_hw_rd32(ops, pwrap_base + PRO7_PWRAP_INIT_DONE2) & 1U) == 0U) {
        return false;
    }

    uint32_t spin = 0U;
    while (((pro7_hw_rd32(ops, pwrap_base + PRO7_PWRAP_WACS2_RDATA) >> PRO7_PWRAP_FSM_SHIFT)
            & PRO7_PWRAP_FSM_MASK) != PRO7_PWRAP_FSM_IDLE) {
        if (++spin >= PRO7_PWRAP_POLL_LIMIT) {
            return false;
        }
    }

    /* READ-ONLY command: bit 31 is unconditionally masked to 0! */
    uint32_t cmd = ((((uint32_t)pmic_reg >> 1) & 0x7FFFU) << 16) & ~PRO7_PWRAP_CMD_WRITE_BIT;
    pro7_hw_wr32(ops, pwrap_base + PRO7_PWRAP_WACS2_CMD, cmd);
    pro7_hw_dsb(ops);

    spin = 0U;
    uint32_t rdata = 0U;
    for (;;) {
        rdata = pro7_hw_rd32(ops, pwrap_base + PRO7_PWRAP_WACS2_RDATA);
        if (((rdata >> PRO7_PWRAP_FSM_SHIFT) & PRO7_PWRAP_FSM_MASK) == PRO7_PWRAP_FSM_WFVLDCLR) {
            break;
        }
        if (++spin >= PRO7_PWRAP_POLL_LIMIT) {
            return false;
        }
    }

    *out_val = (uint16_t)(rdata & 0xFFFFU);
    pro7_hw_wr32(ops, pwrap_base + PRO7_PWRAP_WACS2_VLDCLR, 1U);
    pro7_hw_dsb(ops);
    return true;
}

struct pro7_key_sample {
    uint32_t mask;           /* PRO7_KEY_* bitmask */
    uint16_t kp_mem1;        /* raw KPD KP_MEM1 */
    uint16_t pmic_topstatus; /* raw MT6355 TOPSTATUS */
    bool     pwrap_ok;       /* true if PWRAP read succeeded */
};

static inline void pro7_keys_sample(const struct pro7_hw_ops *ops,
                                    uint64_t kpd_base,
                                    uint64_t pwrap_base,
                                    struct pro7_key_sample *out)
{
    mz_memset(out, 0, sizeof(*out));
    uint32_t mem1 = pro7_hw_rd32(ops, kpd_base + PRO7_KPD_MEM1);
    out->kp_mem1 = (uint16_t)(mem1 & 0xFFFFU);

    if ((out->kp_mem1 & PRO7_KPD_BIT_VOL_DOWN) == 0U) {
        out->mask |= PRO7_KEY_VOL_DOWN;
    }
    if ((out->kp_mem1 & PRO7_KPD_BIT_VOL_UP) == 0U) {
        out->mask |= PRO7_KEY_VOL_UP;
    }

    uint16_t top = 0xFFFFU;
    out->pwrap_ok = pro7_pwrap_read_only(ops, pwrap_base, PRO7_MT6355_TOPSTATUS, &top);
    out->pmic_topstatus = top;
    if (out->pwrap_ok) {
        if ((top & PRO7_MT6355_PWRKEY_BIT) == 0U) {
            out->mask |= PRO7_KEY_POWER;
        }
        if ((top & PRO7_MT6355_HOMEKEY_BIT) == 0U) {
            out->mask |= PRO7_KEY_MBACK;
        }
    }
}

/* Check whether VOL_UP is cleanly held at boot (2 consecutive samples, 15 ms apart). */
static inline bool pro7_bootmenu_vol_up_held(const struct pro7_hw_ops *ops,
                                             uint64_t kpd_base)
{
    uint32_t s1 = pro7_hw_rd32(ops, kpd_base + PRO7_KPD_MEM1);
    if ((s1 & PRO7_KPD_BIT_VOL_UP) != 0U) {
        return false;
    }
    pro7_hw_delay_ms(ops, 15U);
    uint32_t s2 = pro7_hw_rd32(ops, kpd_base + PRO7_KPD_MEM1);
    return (s2 & PRO7_KPD_BIT_VOL_UP) == 0U;
}

/* Two-sample debouncer returning rising-edge newly pressed key bits. */
struct pro7_key_debouncer {
    uint32_t prev_raw;
    uint32_t stable;
};

static inline void pro7_debouncer_init(struct pro7_key_debouncer *db, uint32_t initial_mask)
{
    db->prev_raw = initial_mask;
    db->stable = initial_mask;
}

static inline uint32_t pro7_debouncer_update(struct pro7_key_debouncer *db, uint32_t raw)
{
    uint32_t newly_pressed = 0U;
    for (uint32_t bit = 1U; bit <= PRO7_KEY_MBACK; bit <<= 1) {
        bool r = (raw & bit) != 0U;
        bool p = (db->prev_raw & bit) != 0U;
        bool s = (db->stable & bit) != 0U;
        if (r == p && r != s) {
            if (r) {
                db->stable |= bit;
                newly_pressed |= bit;
            } else {
                db->stable &= ~bit;
            }
        }
    }
    db->prev_raw = raw;
    return newly_pressed;
}

/* =========================================================================
 * 4. Compact 8x8 ASCII Bitmap Font (0x20..0x7E, 760 B, Zero Libc/FP)
 * ========================================================================= */

static const uint8_t pro7_font8x8[95][8] = {
    /* 0x20 ' ' */ {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    /* 0x21 '!' */ {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00},
    /* 0x22 '"' */ {0x66,0x66,0x24,0x00,0x00,0x00,0x00,0x00},
    /* 0x23 '#' */ {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00},
    /* 0x24 '$' */ {0x18,0x7E,0xC0,0x7C,0x06,0xFC,0x18,0x00},
    /* 0x25 '%' */ {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00},
    /* 0x26 '&' */ {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00},
    /* 0x27 ''' */ {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00},
    /* 0x28 '(' */ {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00},
    /* 0x29 ')' */ {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00},
    /* 0x2A '*' */ {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00},
    /* 0x2B '+' */ {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00},
    /* 0x2C ',' */ {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30},
    /* 0x2D '-' */ {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00},
    /* 0x2E '.' */ {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00},
    /* 0x2F '/' */ {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00},
    /* 0x30 '0' */ {0x7C,0xC6,0xCE,0xDE,0xF6,0xE6,0x7C,0x00},
    /* 0x31 '1' */ {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00},
    /* 0x32 '2' */ {0x7C,0xC6,0x06,0x1C,0x30,0x60,0xFE,0x00},
    /* 0x33 '3' */ {0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0x00},
    /* 0x34 '4' */ {0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x0C,0x00},
    /* 0x35 '5' */ {0xFE,0xC0,0xFC,0x06,0x06,0xC6,0x7C,0x00},
    /* 0x36 '6' */ {0x3C,0x60,0xC0,0xFC,0xC6,0xC6,0x7C,0x00},
    /* 0x37 '7' */ {0xFE,0xC6,0x0C,0x18,0x30,0x30,0x30,0x00},
    /* 0x38 '8' */ {0x7C,0xC6,0xC6,0x7C,0xC6,0xC6,0x7C,0x00},
    /* 0x39 '9' */ {0x7C,0xC6,0xC6,0x7E,0x06,0x0C,0x78,0x00},
    /* 0x3A ':' */ {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00},
    /* 0x3B ';' */ {0x00,0x18,0x18,0x00,0x18,0x18,0x30,0x00},
    /* 0x3C '<' */ {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00},
    /* 0x3D '=' */ {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00},
    /* 0x3E '>' */ {0x60,0x30,0x18,0x0C,0x18,0x30,0x60,0x00},
    /* 0x3F '?' */ {0x7C,0xC6,0x0C,0x18,0x18,0x00,0x18,0x00},
    /* 0x40 '@' */ {0x7C,0xC6,0xDE,0xDE,0xDC,0xC0,0x7C,0x00},
    /* 0x41 'A' */ {0x38,0x6C,0xC6,0xFE,0xC6,0xC6,0xC6,0x00},
    /* 0x42 'B' */ {0xFC,0xC6,0xC6,0xFC,0xC6,0xC6,0xFC,0x00},
    /* 0x43 'C' */ {0x7C,0xC6,0xC0,0xC0,0xC0,0xC6,0x7C,0x00},
    /* 0x44 'D' */ {0xF8,0xCC,0xC6,0xC6,0xC6,0xCC,0xF8,0x00},
    /* 0x45 'E' */ {0xFE,0xC0,0xC0,0xF8,0xC0,0xC0,0xFE,0x00},
    /* 0x46 'F' */ {0xFE,0xC0,0xC0,0xF8,0xC0,0xC0,0xC0,0x00},
    /* 0x47 'G' */ {0x7C,0xC6,0xC0,0xCE,0xC6,0xC6,0x7E,0x00},
    /* 0x48 'H' */ {0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0x00},
    /* 0x49 'I' */ {0x7E,0x18,0x18,0x18,0x18,0x18,0x7E,0x00},
    /* 0x4A 'J' */ {0x1E,0x06,0x06,0x06,0xC6,0xC6,0x7C,0x00},
    /* 0x4B 'K' */ {0xC6,0xCC,0xD8,0xF0,0xD8,0xCC,0xC6,0x00},
    /* 0x4C 'L' */ {0xC0,0xC0,0xC0,0xC0,0xC0,0xC0,0xFE,0x00},
    /* 0x4D 'M' */ {0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00},
    /* 0x4E 'N' */ {0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00},
    /* 0x4F 'O' */ {0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00},
    /* 0x50 'P' */ {0xFC,0xC6,0xC6,0xFC,0xC0,0xC0,0xC0,0x00},
    /* 0x51 'Q' */ {0x7C,0xC6,0xC6,0xC6,0xD6,0xCC,0x76,0x00},
    /* 0x52 'R' */ {0xFC,0xC6,0xC6,0xFC,0xD8,0xCC,0xC6,0x00},
    /* 0x53 'S' */ {0x7C,0xC6,0xC0,0x7C,0x06,0xC6,0x7C,0x00},
    /* 0x54 'T' */ {0xFE,0x18,0x18,0x18,0x18,0x18,0x18,0x00},
    /* 0x55 'U' */ {0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00},
    /* 0x56 'V' */ {0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x10,0x00},
    /* 0x57 'W' */ {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00},
    /* 0x58 'X' */ {0xC6,0x6C,0x38,0x38,0x6C,0xC6,0xC6,0x00},
    /* 0x59 'Y' */ {0xC6,0xC6,0x6C,0x38,0x18,0x18,0x18,0x00},
    /* 0x5A 'Z' */ {0xFE,0x06,0x0C,0x18,0x30,0x60,0xFE,0x00},
    /* 0x5B '[' */ {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00},
    /* 0x5C '\' */ {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00},
    /* 0x5D ']' */ {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00},
    /* 0x5E '^' */ {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00},
    /* 0x5F '_' */ {0x00,0x00,0x00,0x00,0x00,0x00,0xFE,0x00},
    /* 0x60 '`' */ {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00},
    /* 0x61 'a' */ {0x00,0x00,0x7C,0x06,0x7E,0xC6,0x7E,0x00},
    /* 0x62 'b' */ {0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xFC,0x00},
    /* 0x63 'c' */ {0x00,0x00,0x7C,0xC6,0xC0,0xC6,0x7C,0x00},
    /* 0x64 'd' */ {0x06,0x06,0x7E,0xC6,0xC6,0xC6,0x7E,0x00},
    /* 0x65 'e' */ {0x00,0x00,0x7C,0xC6,0xFE,0xC0,0x7C,0x00},
    /* 0x66 'f' */ {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00},
    /* 0x67 'g' */ {0x00,0x00,0x7E,0xC6,0xC6,0x7E,0x06,0x7C},
    /* 0x68 'h' */ {0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xC6,0x00},
    /* 0x69 'i' */ {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00},
    /* 0x6A 'j' */ {0x0C,0x00,0x1C,0x0C,0x0C,0x0C,0xCC,0x78},
    /* 0x6B 'k' */ {0xC0,0xC0,0xCC,0xD8,0xF0,0xD8,0xCC,0x00},
    /* 0x6C 'l' */ {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00},
    /* 0x6D 'm' */ {0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00},
    /* 0x6E 'n' */ {0x00,0x00,0xFC,0xC6,0xC6,0xC6,0xC6,0x00},
    /* 0x6F 'o' */ {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0x00},
    /* 0x70 'p' */ {0x00,0x00,0xFC,0xC6,0xC6,0xFC,0xC0,0xC0},
    /* 0x71 'q' */ {0x00,0x00,0x7E,0xC6,0xC6,0x7E,0x06,0x06},
    /* 0x72 'r' */ {0x00,0x00,0xDC,0xE0,0xC0,0xC0,0xC0,0x00},
    /* 0x73 's' */ {0x00,0x00,0x7E,0xC0,0x7C,0x06,0xFC,0x00},
    /* 0x74 't' */ {0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00},
    /* 0x75 'u' */ {0x00,0x00,0xC6,0xC6,0xC6,0xC6,0x7E,0x00},
    /* 0x76 'v' */ {0x00,0x00,0xC6,0xC6,0x6C,0x38,0x10,0x00},
    /* 0x77 'w' */ {0x00,0x00,0xC6,0xD6,0xFE,0xEE,0xC6,0x00},
    /* 0x78 'x' */ {0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00},
    /* 0x79 'y' */ {0x00,0x00,0xC6,0xC6,0xC6,0x7E,0x06,0x7C},
    /* 0x7A 'z' */ {0x00,0x00,0xFE,0x0C,0x38,0x60,0xFE,0x00},
    /* 0x7B '{' */ {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00},
    /* 0x7C '|' */ {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00},
    /* 0x7D '}' */ {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00},
    /* 0x7E '~' */ {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}
};

/* =========================================================================
 * 5. High-Contrast 1080x1920 AMOLED Drawing & Command-Mode Flush Helpers
 * ========================================================================= */

/* BGRA8888 (0xAARRGGBB little-endian in memory: B, G, R, A) */
#define PRO7_COL_BG                 0xFF070B12U /* Deep AMOLED black-navy */
#define PRO7_COL_HEADER_BG          0xFF0E1B2EU
#define PRO7_COL_CARD_BG            0xFF131A26U
#define PRO7_COL_CARD_BORDER        0xFF334763U
#define PRO7_COL_SEL_BG             0xFF0B4F8AU /* High-contrast cobalt */
#define PRO7_COL_SEL_BORDER         0xFF38BDF8U /* Crisp cyan accent */
#define PRO7_COL_WHITE              0xFFF8FAFCU
#define PRO7_COL_CYAN               0xFF38BDF8U
#define PRO7_COL_GREEN              0xFF22C55EU
#define PRO7_COL_AMBER              0xFFF59E0BU
#define PRO7_COL_RED                0xFFEF4444U
#define PRO7_COL_MUTED              0xFF94A3B8U
#define PRO7_COL_BAR_TRACK          0xFF1E293BU

struct pro7_fb {
    uintptr_t base;
    uint32_t  width;
    uint32_t  height;
    uint32_t  pitch; /* bytes per row (4352 on PRO 7 = 1088*4) */
};

static inline void pro7_fb_fill_rect(const struct pro7_fb *fb,
                                     uint32_t x, uint32_t y,
                                     uint32_t w, uint32_t h,
                                     uint32_t argb)
{
    if (fb == NULL || fb->base == 0U || (fb->pitch & 3U) != 0U) {
        return;
    }
    if (x >= fb->width || y >= fb->height) {
        return;
    }
    if (w > fb->width - x) {
        w = fb->width - x;
    }
    if (h > fb->height - y) {
        h = fb->height - y;
    }
    uint32_t stride_px = fb->pitch >> 2;
    volatile uint32_t *pix = (volatile uint32_t *)fb->base;
    for (uint32_t row = 0U; row < h; row++) {
        volatile uint32_t *line = pix + (size_t)(y + row) * (size_t)stride_px + x;
        for (uint32_t col = 0U; col < w; col++) {
            line[col] = argb;
        }
    }
}

static inline void pro7_fb_draw_border(const struct pro7_fb *fb,
                                       uint32_t x, uint32_t y,
                                       uint32_t w, uint32_t h,
                                       uint32_t thick, uint32_t argb)
{
    if (w < thick * 2U || h < thick * 2U) {
        pro7_fb_fill_rect(fb, x, y, w, h, argb);
        return;
    }
    pro7_fb_fill_rect(fb, x, y, w, thick, argb);
    pro7_fb_fill_rect(fb, x, y + h - thick, w, thick, argb);
    pro7_fb_fill_rect(fb, x, y + thick, thick, h - thick * 2U, argb);
    pro7_fb_fill_rect(fb, x + w - thick, y + thick, thick, h - thick * 2U, argb);
}

static inline void pro7_fb_draw_char(const struct pro7_fb *fb,
                                     uint32_t x, uint32_t y,
                                     char ch, uint32_t scale,
                                     uint32_t fg)
{
    if (fb == NULL || fb->base == 0U || scale == 0U) {
        return;
    }
    unsigned char uc = (unsigned char)ch;
    if (uc < 0x20U || uc > 0x7EU) {
        uc = (unsigned char)'?';
    }
    const uint8_t *glyph = pro7_font8x8[uc - 0x20U];
    for (uint32_t row = 0U; row < 8U; row++) {
        uint8_t bits = glyph[row];
        if (bits == 0U) {
            continue;
        }
        for (uint32_t col = 0U; col < 8U; col++) {
            if ((bits & (0x80U >> col)) != 0U) {
                pro7_fb_fill_rect(fb,
                                  x + col * scale,
                                  y + row * scale,
                                  scale, scale, fg);
            }
        }
    }
}

static inline void pro7_fb_draw_str(const struct pro7_fb *fb,
                                    uint32_t x, uint32_t y,
                                    const char *s, uint32_t scale,
                                    uint32_t fg)
{
    if (s == NULL) {
        return;
    }
    uint32_t step = 8U * scale;
    uint32_t cx = x;
    while (*s != '\0') {
        if (cx + step > fb->width) {
            break;
        }
        pro7_fb_draw_char(fb, cx, y, *s++, scale, fg);
        cx += step;
    }
}

/*
 * Prepare OVL0 (clear OVL_CON_AEN & Orange-State layer 3) and flush one frame
 * via DISP_MUTEX + live-gated Command-Mode DSI0_START through pro7_hw_ops.
 */
static inline bool pro7_disp_flush_ops(const struct pro7_hw_ops *ops,
                                       struct mz_display_state *d,
                                       uint64_t ovl0_pa,
                                       uint64_t mutex_pa,
                                       uint64_t dsi0_pa)
{
    if (ops == NULL || d == NULL) {
        return false;
    }
    if (!d->alpha_cleared && ovl0_pa != 0ULL) {
        uint32_t con = pro7_hw_rd32(ops, ovl0_pa + MZ_OVL_L0_CON);
        uint32_t src = pro7_hw_rd32(ops, ovl0_pa + MZ_OVL_SRC_CON);
        d->ovl_con_before = con;
        d->ovl_src_before = src;
        pro7_hw_wr32(ops, ovl0_pa + MZ_OVL_L0_CON, con & ~MZ_OVL_CON_AEN);
        pro7_hw_wr32(ops, ovl0_pa + MZ_OVL_SRC_CON, src & 1U);
        pro7_hw_dsb(ops);
        d->alpha_cleared = true;
    }

    if (mutex_pa != 0ULL) {
        pro7_hw_wr32(ops, mutex_pa + MZ_MUTEX0_EN, 1U);
        pro7_hw_wr32(ops, mutex_pa + MZ_MUTEX0_RUN, 1U);
        pro7_hw_dsb(ops);
    }

    if (dsi0_pa != 0ULL) {
        uint32_t dcon = pro7_hw_rd32(ops, dsi0_pa + MZ_DSI_CON_CTRL);
        uint32_t dmode = pro7_hw_rd32(ops, dsi0_pa + MZ_DSI_MODE_CTRL);
        d->dsi_con_reg = dcon;
        d->dsi_mode_reg = dmode;
        d->dsi_enabled = ((dcon & MZ_DSI_CON_EN) != 0U);
        d->is_cmd_mode = d->dsi_enabled &&
                         ((dmode & MZ_DSI_MODE_MASK) == MZ_DSI_MODE_CMD);
    }

    if (!d->is_cmd_mode || dsi0_pa == 0ULL) {
        d->cmd_flush_triggered = false;
        d->cmd_flush_ok = true;
        return true;
    }

    uint32_t spin = 0U;
    while ((pro7_hw_rd32(ops, dsi0_pa + MZ_DSI_INTSTA) & MZ_DSI_INTSTA_BUSY) != 0U) {
        if (++spin >= MZ_DSI_POLL_LIMIT) {
            d->cmd_flush_triggered = false;
            d->cmd_flush_ok = false;
            return false;
        }
    }

    pro7_hw_wr32(ops, dsi0_pa + MZ_DSI_START, 0U);
    pro7_hw_dsb(ops);
    pro7_hw_wr32(ops, dsi0_pa + MZ_DSI_START, MZ_DSI_START_BIT);
    pro7_hw_dsb(ops);
    d->cmd_flush_triggered = true;

    spin = 0U;
    while ((pro7_hw_rd32(ops, dsi0_pa + MZ_DSI_INTSTA) & MZ_DSI_INTSTA_BUSY) != 0U) {
        if (++spin >= MZ_DSI_POLL_LIMIT) {
            d->cmd_flush_ok = false;
            return false;
        }
    }
    d->cmd_flush_ok = true;
    return true;
}

/* =========================================================================
 * 6. Interactive Boot Menu Renderer & Event Loop
 * ========================================================================= */

struct pro7_menu_result {
    enum pro7_menu_choice choice;
    bool                  timed_out;
    bool                  selected_by_power;
    bool                  selected_by_mback;
    uint32_t              highlighted_at_exit;
    uint32_t              frames_rendered;
    uint32_t              dsi_flushes;
    uint32_t              key_events;
    bool                  pwrap_seen_ok;
};

static inline void pro7_menu_render_frame(const struct pro7_hw_ops *ops,
                                          struct mz_display_state *disp,
                                          uint64_t ovl0_pa,
                                          uint64_t mutex_pa,
                                          uint64_t dsi0_pa,
                                          uint32_t selected_idx,
                                          uint32_t remain_ms,
                                          uint32_t timeout_ms,
                                          bool pwrap_ok)
{
    static const char *const subtitles[PRO7_MENU_ITEM_COUNT] = {
        "Safe default chain-boot to stock Android Image (+0x40000)",
        "Relocate Mach-O64 kernel + ADT + boot_args (EL1h)",
        "WDT+GICv3+MSDC0 GPT+PWRAP+I2C+Rear AMOLED -> ramoops -> Android",
        "Dump DRAM loader_log & panic_log -> ramoops -> Android"
    };

    struct pro7_fb fb;
    fb.base = disp->fb_va;
    fb.width = disp->width;
    fb.height = disp->height;
    fb.pitch = disp->pitch;

    /* 1. Clear AMOLED background */
    pro7_fb_fill_rect(&fb, 0U, 0U, fb.width, fb.height, PRO7_COL_BG);

    /* 2. Top header banner */
    pro7_fb_fill_rect(&fb, 0U, 0U, fb.width, 210U, PRO7_COL_HEADER_BG);
    pro7_fb_fill_rect(&fb, 0U, 206U, fb.width, 4U, PRO7_COL_CYAN);
    pro7_fb_draw_str(&fb, 48U, 44U, "HakiOS Meizu PRO 7 Boot Menu", 4U, PRO7_COL_WHITE);
    pro7_fb_draw_str(&fb, 48U, 108U, "mtkloader v3 | MT6757CD pro7s | 1080x1920 CMD-AMOLED", 2U, PRO7_COL_CYAN);
    pro7_fb_draw_str(&fb, 48U, 148U,
                     pwrap_ok ? "PWRAP MT6355: READ-ONLY OK (0 PMIC writes)"
                              : "PWRAP MT6355: OFFLINE (KPD VOL+/VOL- active)",
                     2U, pwrap_ok ? PRO7_COL_GREEN : PRO7_COL_AMBER);

    /* 3. Dynamic item [1] title with countdown seconds (1..3) */
    uint32_t secs_left = (remain_ms + 999U) / 1000U;
    if (secs_left > 9U) {
        secs_left = 9U;
    }
    char item0_title[48] = "[1] Boot Android (Default - auto in 3s)";
    item0_title[36] = (char)('0' + secs_left);

    const char *titles[PRO7_MENU_ITEM_COUNT] = {
        item0_title,
        "[2] Boot iOS 16.5 (XNU-8796 ARMv8.0)",
        "[3] Hardware Self-Test -> ramoops",
        "[4] Rescue Last XNU Log -> Android"
    };

    /* 4. Render 4 high-contrast cards */
    for (uint32_t i = 0U; i < PRO7_MENU_ITEM_COUNT; i++) {
        uint32_t cy = 270U + i * 260U;
        bool is_sel = (i == selected_idx);
        uint32_t bg = is_sel ? PRO7_COL_SEL_BG : PRO7_COL_CARD_BG;
        uint32_t bd = is_sel ? PRO7_COL_SEL_BORDER : PRO7_COL_CARD_BORDER;

        pro7_fb_fill_rect(&fb, 48U, cy, fb.width - 96U, 216U, bg);
        pro7_fb_draw_border(&fb, 48U, cy, fb.width - 96U, 216U, is_sel ? 6U : 2U, bd);

        if (is_sel) {
            pro7_fb_draw_str(&fb, 72U, cy + 44U, ">", 3U, PRO7_COL_CYAN);
        }
        pro7_fb_draw_str(&fb, 112U, cy + 44U, titles[i], 3U, PRO7_COL_WHITE);
        pro7_fb_draw_str(&fb, 112U, cy + 124U, subtitles[i], 2U,
                         is_sel ? PRO7_COL_WHITE : PRO7_COL_MUTED);
    }

    /* 5. Countdown progress bar + safety invariant banner */
    uint32_t bar_x = 48U;
    uint32_t bar_y = 1400U;
    uint32_t bar_w = fb.width - 96U;
    uint32_t bar_h = 28U;
    pro7_fb_fill_rect(&fb, bar_x, bar_y, bar_w, bar_h, PRO7_COL_BAR_TRACK);
    uint32_t fill_w = (timeout_ms > 0U)
        ? (uint32_t)(((uint64_t)bar_w * (uint64_t)remain_ms) / (uint64_t)timeout_ms)
        : 0U;
    if (fill_w > bar_w) {
        fill_w = bar_w;
    }
    if (fill_w > 0U) {
        pro7_fb_fill_rect(&fb, bar_x, bar_y, fill_w, bar_h, PRO7_COL_GREEN);
    }
    pro7_fb_draw_str(&fb, 48U, 1456U,
                     "SAFETY: 3s inactivity timeout ALWAYS boots Android",
                     2U, PRO7_COL_GREEN);

    /* 6. Key legend footer */
    pro7_fb_fill_rect(&fb, 0U, 1680U, fb.width, 240U, PRO7_COL_HEADER_BG);
    pro7_fb_fill_rect(&fb, 0U, 1680U, fb.width, 3U, PRO7_COL_CARD_BORDER);
    pro7_fb_draw_str(&fb, 48U, 1730U, "VOL+ / VOL-  : Move selection", 2U, PRO7_COL_WHITE);
    pro7_fb_draw_str(&fb, 48U, 1786U, "POWER / mBack: Confirm selection", 2U, PRO7_COL_WHITE);
    pro7_fb_draw_str(&fb, 48U, 1842U, "Serial: " XNU_SERIAL " | Default: Android", 2U, PRO7_COL_MUTED);

    /* 7. Command-Mode OVL0 / MUTEX / DSI0 flush EVERY frame! */
    pro7_hw_dsb(ops);
    (void)pro7_disp_flush_ops(ops, disp, ovl0_pa, mutex_pa, dsi0_pa);
}

/*
 * Run interactive hardware-key boot menu.
 *
 * SAFETY INVARIANT:
 *   - Default selection starts at [1] Boot Android.
 *   - On inactivity timeout (timeout_ms, default 3000 ms), ALWAYS returns
 *     PRO7_MENU_BOOT_ANDROID regardless of highlighted item!
 *   - Every poll reads PWRAP strictly READ-ONLY (zero PMIC writes).
 *   - Flushes OVL0/MUTEX/DSI0 Command Mode on every rendered frame.
 */
static inline struct pro7_menu_result pro7_bootmenu_run(const struct pro7_hw_ops *ops,
                                                        struct mz_display_state *disp,
                                                        uint64_t kpd_base,
                                                        uint64_t pwrap_base,
                                                        uint64_t ovl0_pa,
                                                        uint64_t mutex_pa,
                                                        uint64_t dsi0_pa,
                                                        uint32_t timeout_ms)
{
    struct pro7_menu_result res;
    mz_memset(&res, 0, sizeof(res));
    res.choice = PRO7_MENU_BOOT_ANDROID;

    if (timeout_ms == 0U) {
        timeout_ms = PRO7_MENU_TIMEOUT_MS;
    }

    struct pro7_key_sample ks;
    pro7_keys_sample(ops, kpd_base, pwrap_base, &ks);
    res.pwrap_seen_ok = ks.pwrap_ok;

    struct pro7_key_debouncer db;
    /* Seed debouncer with initial held keys (e.g. VOL_UP used to enter menu)
     * so holding VOL_UP into the menu does not spuriously skip item 0. */
    pro7_debouncer_init(&db, ks.mask);

    uint32_t sel = 0U;
    uint64_t last_activity_ms = pro7_hw_now_ms(ops);
    uint32_t last_shown_sec = 0xFFFFFFFFU;
    bool need_redraw = true;

    for (;;) {
        uint64_t now = pro7_hw_now_ms(ops);
        uint64_t elapsed = (now >= last_activity_ms) ? (now - last_activity_ms) : 0ULL;
        uint32_t remain = (elapsed < (uint64_t)timeout_ms)
            ? (uint32_t)((uint64_t)timeout_ms - elapsed)
            : 0U;

        uint32_t secs_bucket = (remain + 999U) / 1000U;
        if (need_redraw || secs_bucket != last_shown_sec) {
            pro7_menu_render_frame(ops, disp, ovl0_pa, mutex_pa, dsi0_pa,
                                   sel, remain, timeout_ms, ks.pwrap_ok);
            res.frames_rendered++;
            if (disp != NULL && disp->cmd_flush_triggered) {
                res.dsi_flushes++;
            }
            last_shown_sec = secs_bucket;
            need_redraw = false;
        }

        if (elapsed >= (uint64_t)timeout_ms) {
            /* SAFETY INVARIANT: timeout ALWAYS boots Android! */
            res.choice = PRO7_MENU_BOOT_ANDROID;
            res.timed_out = true;
            res.highlighted_at_exit = sel;
            return res;
        }

        pro7_hw_delay_ms(ops, 20U);
        pro7_keys_sample(ops, kpd_base, pwrap_base, &ks);
        if (ks.pwrap_ok) {
            res.pwrap_seen_ok = true;
        }

        uint32_t edges = pro7_debouncer_update(&db, ks.mask);
        if (edges != 0U) {
            res.key_events++;
            last_activity_ms = pro7_hw_now_ms(ops);

            if ((edges & PRO7_KEY_POWER) != 0U || (edges & PRO7_KEY_MBACK) != 0U) {
                res.choice = (enum pro7_menu_choice)sel;
                res.timed_out = false;
                res.selected_by_power = ((edges & PRO7_KEY_POWER) != 0U);
                res.selected_by_mback = ((edges & PRO7_KEY_MBACK) != 0U);
                res.highlighted_at_exit = sel;
                return res;
            }
            if ((edges & PRO7_KEY_VOL_DOWN) != 0U) {
                sel = (sel + 1U) % PRO7_MENU_ITEM_COUNT;
                need_redraw = true;
            } else if ((edges & PRO7_KEY_VOL_UP) != 0U) {
                sel = (sel + PRO7_MENU_ITEM_COUNT - 1U) % PRO7_MENU_ITEM_COUNT;
                need_redraw = true;
            }
        }
    }
}

#endif /* PRO7_BOOTMENU_H */

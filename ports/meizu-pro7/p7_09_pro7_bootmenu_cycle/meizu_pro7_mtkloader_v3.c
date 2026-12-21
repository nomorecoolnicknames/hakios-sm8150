/*
 * meizu_pro7_mtkloader_v3.c
 *
 * Task P7-09: Upgraded freestanding AArch64 v3 HakiOS mtkloader for
 * Meizu PRO 7 Standard (pro7s / M1792L, MT6757CD).
 *
 * Extends Wave-1 v2 (meizu-ios-work/mz03_mtkloader_xnu) cleanly with:
 *   1. Read-Only Hardware Key Boot Menu on 1080x1920 Samsung Command-Mode
 *      AMOLED (pro7_bootmenu.h), entered when VOL_UP is held at boot:
 *        [1] Boot Android (Default - auto in 3s)
 *        [2] Boot iOS 16.5 (XNU-8796 ARMv8.0)
 *        [3] Hardware Self-Test -> console-ramoops-0 -> Android
 *        [4] Rescue Last XNU Log -> console-ramoops-0 -> Android
 *      Command-Mode OVL0/MUTEX/DSI0 flushed every frame; PWRAP WACS2 is 100%
 *      READ-ONLY (zero PMIC writes); 3 s inactivity timeout ALWAYS boots Android!
 *   2. Built-in Read-Only Hardware Self-Test (pro7_selftest.h):
 *      CurrentEL, MPIDR, CNTFRQ_EL0, TOPRGU, GICD/GICR_TYPER, MSDC0 GPT
 *      partition scan (boot/system/userdata/xnusys), PWRAP MT6355 HWCID,
 *      I2C presence (CS43130@0x30, ST FTS@0x49, FocalTech@0x38, BQ27532@0x55,
 *      DRV2604@0x5A), and DSI1 Rear AMOLED status + safe live-gated 240x536 bars.
 *   3. Preserves verified v2 double-console MTK ramoops (cprz=0x4445f000,
 *      mprz=0x444e0000), one-shot pmsg ("DARWIN-REDWOOD:BOOT-XNU"), 3-copy
 *      MARKER_PA (NXRN/NXDN), DRAM hole carver, Mach-O64 relocator & patcher,
 *      ADT builder, boot_args, and warm-return stub.
 *
 * Build flags (bare-metal AArch64):
 *   -DTARGET_MEIZU_PRO7 -std=c11 -ffreestanding -nostdlib -fno-builtin
 *   -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -Werror
 */

#include "meizu_mtkloader.h"
#include "meizu_adt_builder.h"
#include "meizu_ovl_dsi.h"
#include "meizu_msdc_pio.h"
#include "pro7_bootmenu.h"
#include "pro7_selftest.h"

/* Optional v3 compile-time switches (safe defaults!). */
#ifndef PRO7_BOOTMENU_ENABLED
#define PRO7_BOOTMENU_ENABLED       1
#endif

#ifndef PRO7_BOOTMENU_ALWAYS
#define PRO7_BOOTMENU_ALWAYS        0
#endif

/* 1: run self-test -> console-ramoops-0 -> Android automatically (for RAM probes). */
#ifndef PRO7_SELFTEST_ONESHOT
#define PRO7_SELFTEST_ONESHOT       0
#endif

/* =========================================================================
 * 1. Freestanding Memory / String Primitives (Device-Memory Safe)
 * ========================================================================= */

void *mz_memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    if (v == 0U && (((uintptr_t)d & 7U) == 0U)) {
        while (n >= 8U) {
            *(volatile uint64_t *)d = 0ULL;
            d += 8;
            n -= 8U;
        }
    }
    while (n-- > 0U) {
        *(volatile uint8_t *)d++ = v;
    }
    return dst;
}

void *mz_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 7U) == 0U) {
        while (n >= 8U) {
            *(volatile uint64_t *)d = *(const volatile uint64_t *)s;
            d += 8;
            s += 8;
            n -= 8U;
        }
    }
    while (n-- > 0U) {
        *(volatile uint8_t *)d++ = *(const volatile uint8_t *)s++;
    }
    return dst;
}

size_t mz_strlen(const char *s)
{
    size_t len = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (s[len] != '\0') {
        len++;
    }
    return len;
}

int mz_strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int mz_strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0U; i < n; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
    }
    return 0;
}

int mz_memcmp_vol(const volatile void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = (const volatile uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    for (size_t i = 0U; i < n; i++) {
        if (x[i] != y[i]) {
            return (int)x[i] - (int)y[i];
        }
    }
    return 0;
}

static void mz_strlcpy(char *dst, const char *src, size_t cap)
{
    if (cap == 0U) {
        return;
    }
    size_t i = 0U;
    while (i + 1U < cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

#if !defined(MEIZU_HOST_TEST)
void *memset(void *dst, int c, size_t n) { return mz_memset(dst, c, n); }
void *memcpy(void *dst, const void *src, size_t n) { return mz_memcpy(dst, src, n); }
#endif

/* =========================================================================
 * 2. TOPRGU Watchdog & 3-Copy Majority-Voted Run Marker
 * ========================================================================= */

uint32_t mz_wdt_disarm(uintptr_t wdt_base)
{
    if (wdt_base == 0U) {
        return 0U;
    }
    uint32_t st = mz_rd32(wdt_base + MZ_WDT_STATUS);
    uint32_t mode = mz_rd32(wdt_base + MZ_WDT_MODE);
    mode &= ~(MZ_WDT_MODE_EN | MZ_WDT_MODE_IRQ_EN | MZ_WDT_MODE_DUAL_EN);
    mz_wr32(wdt_base + MZ_WDT_MODE, mode | MZ_WDT_MODE_KEY);
    mz_wr32(wdt_base + MZ_WDT_RESTART, MZ_WDT_RESTART_KEY);
    mz_dsb_sy();
    return st;
}

void mz_wdt_arm_seconds(uintptr_t wdt_base, uint32_t seconds)
{
    if (wdt_base == 0U) {
        return;
    }
    if (seconds == 0U) {
        (void)mz_wdt_disarm(wdt_base);
        return;
    }
    if (seconds > 31U) {
        seconds = 31U;
    }
    mz_wr32(wdt_base + MZ_WDT_LENGTH, ((seconds * 32768U / 512U) << 5) | MZ_WDT_LENGTH_KEY);
    mz_wr32(wdt_base + MZ_WDT_RESTART, MZ_WDT_RESTART_KEY);
    uint32_t mode = mz_rd32(wdt_base + MZ_WDT_MODE);
    mode &= ~(MZ_WDT_MODE_IRQ_EN | MZ_WDT_MODE_DUAL_EN);
    mode |= MZ_WDT_MODE_EN | MZ_WDT_MODE_EXT_POL_HIGH;
    mz_wr32(wdt_base + MZ_WDT_MODE, mode | MZ_WDT_MODE_KEY);
    mz_dsb_sy();
}

void mz_marker_set(uintptr_t marker_va, uint32_t val)
{
    if (marker_va == 0U) {
        return;
    }
    for (uint32_t i = 0U; i < 3U; i++) {
        mz_wr32(marker_va + (uintptr_t)(i * MZ_MARKER_STRIDE), val);
    }
    mz_dsb_sy();
}

uint32_t mz_marker_get(uintptr_t marker_va)
{
    if (marker_va == 0U) {
        return MZ_MARK_NONE;
    }
    uint32_t a = mz_rd32(marker_va);
    uint32_t b = mz_rd32(marker_va + MZ_MARKER_STRIDE);
    uint32_t c = mz_rd32(marker_va + 2U * MZ_MARKER_STRIDE);
    if (a == b || a == c) {
        return a;
    }
    if (b == c) {
        return b;
    }
    return MZ_MARK_NONE;
}

/* =========================================================================
 * 3. ramoops Console ("DBGC") & One-Shot pmsg Trigger
 * ========================================================================= */

void mz_plog_setup(struct mz_plog *pl,
                   uintptr_t console_va, uint64_t console_pa, uint32_t console_size,
                   uintptr_t pmsg_va, uint64_t pmsg_pa, uint32_t pmsg_size)
{
    mz_memset(pl, 0, sizeof(*pl));
    if (console_va != 0U && console_size > sizeof(struct mz_ramoops_hdr)) {
        pl->console_va = console_va;
        pl->console_pa = console_pa;
        pl->console_size = console_size;
        pl->console_cap = console_size - (uint32_t)sizeof(struct mz_ramoops_hdr);
        pl->active = true;
    }
    if (pmsg_va != 0U && pmsg_size > sizeof(struct mz_ramoops_hdr)) {
        pl->pmsg_va = pmsg_va;
        pl->pmsg_pa = pmsg_pa;
        pl->pmsg_size = pmsg_size;
    }
}

void mz_plog_reset(struct mz_plog *pl)
{
    if (pl == NULL || !pl->active) {
        return;
    }
    volatile struct mz_ramoops_hdr *h = (volatile struct mz_ramoops_hdr *)pl->console_va;
    h->sig = MZ_RAMOOPS_SIG;
    h->start = 0U;
    h->size = 0U;
    mz_dsb_sy();
}

void mz_plog_putc(struct mz_plog *pl, char c)
{
    if (pl == NULL || !pl->active || pl->console_cap == 0U) {
        return;
    }
    volatile struct mz_ramoops_hdr *h = (volatile struct mz_ramoops_hdr *)pl->console_va;
    volatile char *data = (volatile char *)(pl->console_va + sizeof(struct mz_ramoops_hdr));
    uint32_t at = h->start;
    uint32_t sz = h->size;

    if (h->sig != MZ_RAMOOPS_SIG || at >= pl->console_cap || sz > pl->console_cap) {
        h->sig = MZ_RAMOOPS_SIG;
        at = 0U;
        sz = 0U;
    }
    data[at] = c;
    at++;
    if (at >= pl->console_cap) {
        at = 0U;
    }
    if (sz < pl->console_cap) {
        sz++;
    }
    h->start = at;
    h->size = sz;
}

void mz_plog_puts(struct mz_plog *pl, const char *s)
{
    if (s == NULL) {
        return;
    }
    while (*s != '\0') {
        mz_plog_putc(pl, *s++);
    }
}

static void mz_plog_hex(struct mz_plog *pl, uint64_t v)
{
    static const char hex[] = "0123456789abcdef";
    int shift = 60;
    mz_plog_puts(pl, "0x");
    while (shift > 0 && ((v >> shift) & 0xFULL) == 0ULL) {
        shift -= 4;
    }
    for (; shift >= 0; shift -= 4) {
        mz_plog_putc(pl, hex[(v >> shift) & 0xFULL]);
    }
}

static void mz_plog_dec(struct mz_plog *pl, uint64_t v)
{
    char buf[24];
    uint32_t n = 0U;
    do {
        buf[n++] = (char)('0' + (v % 10ULL));
        v /= 10ULL;
    } while (v != 0ULL);
    while (n > 0U) {
        mz_plog_putc(pl, buf[--n]);
    }
}

void mz_plog_write_span(struct mz_plog *pl, const volatile char *buf, uint64_t len)
{
    if (pl == NULL || !pl->active || buf == NULL || len == 0ULL) {
        return;
    }
    volatile struct mz_ramoops_hdr *h = (volatile struct mz_ramoops_hdr *)pl->console_va;
    uint32_t used = (h->sig == MZ_RAMOOPS_SIG && h->size <= pl->console_cap) ? h->size : 0U;
    uint32_t room = (pl->console_cap > used + 512U) ? (pl->console_cap - used - 512U) : 0U;
    if (room == 0U) {
        return;
    }
    uint64_t head = (len <= room) ? len : (room / 4U);
    uint64_t tail = (len <= room) ? 0ULL : (room - head);
    uint64_t skip_to = len - tail;

    for (uint64_t i = 0ULL; i < len; i++) {
        if (i < head || i >= skip_to) {
            char c = buf[i];
            mz_plog_putc(pl, (c != '\0') ? c : ' ');
        } else if (i == head) {
            mz_plog_puts(pl, "\n[... truncated ");
            mz_plog_dec(pl, skip_to - head);
            mz_plog_puts(pl, " bytes ...]\n");
        }
    }
    mz_plog_putc(pl, '\n');
}

bool mz_pmsg_take_flag(uintptr_t pmsg_va, uint32_t pmsg_size,
                       const char *flag, uint32_t flag_len)
{
    if (pmsg_va == 0U || pmsg_size <= sizeof(struct mz_ramoops_hdr) ||
        flag == NULL || flag_len == 0U) {
        return false;
    }
    volatile struct mz_ramoops_hdr *h = (volatile struct mz_ramoops_hdr *)pmsg_va;
    volatile char *d = (volatile char *)(pmsg_va + sizeof(struct mz_ramoops_hdr));
    uint32_t cap = pmsg_size - (uint32_t)sizeof(struct mz_ramoops_hdr);

    if (h->sig != MZ_RAMOOPS_SIG || h->size > cap || flag_len > cap) {
        return false;
    }

    bool found = false;
    for (uint32_t at = 0U; at + flag_len <= cap; at++) {
        uint32_t k = 0U;
        while (k < flag_len && d[at + k] == flag[k]) {
            k++;
        }
        if (k == flag_len) {
            for (k = 0U; k < flag_len; k++) {
                d[at + k] = '-';
            }
            found = true;
        }
    }
    if (found) {
        mz_dsb_sy();
    }
    return found;
}

enum mz_boot_action mz_decide_boot_action(uintptr_t marker_va,
                                          uintptr_t pmsg_va,
                                          uint32_t pmsg_size,
                                          bool force_xnu_ramboot,
                                          bool msdc_test_mode)
{
    uint32_t mark = mz_marker_get(marker_va);
    if (mark == MZ_MARK_DONE) {
        mz_marker_set(marker_va, MZ_MARK_NONE);
        return MZ_ACTION_DONE_RETURN_TO_ANDROID;
    }
    if (mark == MZ_MARK_RUNNING) {
        return MZ_ACTION_RESCUE_HUNG_XNU_AND_ANDROID;
    }
    if (msdc_test_mode) {
        return MZ_ACTION_MSDC_TEST_AND_ANDROID;
    }
    if (mz_pmsg_take_flag(pmsg_va, pmsg_size,
                          MZ_BOOT_XNU_PMSG_FLAG, MZ_BOOT_XNU_PMSG_LEN)) {
        return MZ_ACTION_BOOT_XNU;
    }
    if (force_xnu_ramboot) {
        return MZ_ACTION_BOOT_XNU;
    }
    return MZ_ACTION_CHAIN_ANDROID;
}

/* =========================================================================
 * 4. Bounds-Checked Flattened Device Tree (FDT) Parser
 * ========================================================================= */

#define MZ_FDT_BEGIN_NODE           1U
#define MZ_FDT_END_NODE             2U
#define MZ_FDT_PROP                 3U
#define MZ_FDT_NOP                  4U
#define MZ_FDT_END                  9U
#define MZ_FDT_MAX_DEPTH            16U

static uint32_t mz_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint64_t mz_be_cells(const uint8_t *p, uint32_t cells)
{
    if (cells == 1U) {
        return (uint64_t)mz_be32(p);
    }
    if (cells == 2U) {
        return ((uint64_t)mz_be32(p) << 32) | (uint64_t)mz_be32(p + 4);
    }
    return 0ULL;
}

struct mz_fdt_frame {
    char     name[64];
    uint32_t acells;
    uint32_t scells;
    uint32_t parent_acells;
    uint32_t parent_scells;
    bool     in_rsv;
    bool     in_cpus;
    char     compat[64];
    char     devtype[32];
    uint64_t reg_base[2];
    uint64_t reg_size[2];
    uint32_t reg_pairs;
    uint32_t console_sz;
    uint32_t ftrace_sz;
    uint32_t pmsg_sz;
};

static void mz_fdt_commit_frame(const struct mz_fdt_frame *f, struct mz_fdt_info *out)
{
    if (mz_strcmp(f->devtype, "memory") == 0 ||
        mz_strncmp(f->name, "memory", 6U) == 0) {
        for (uint32_t i = 0U; i < f->reg_pairs && out->mem_count < MZ_MAX_MEM_REGIONS; i++) {
            if (f->reg_size[i] == 0ULL) {
                continue;
            }
            bool dup = false;
            for (uint32_t j = 0U; j < out->mem_count; j++) {
                if (out->mem[j].base == f->reg_base[i] && out->mem[j].size == f->reg_size[i]) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                out->mem[out->mem_count].base = f->reg_base[i];
                out->mem[out->mem_count].size = f->reg_size[i];
                out->mem_count++;
                out->total_ram += f->reg_size[i];
            }
        }
    }

    if (f->in_rsv && f->reg_pairs > 0U && f->reg_size[0] > 0ULL) {
        if (out->rsv_count < MZ_MAX_RSV_REGIONS) {
            out->rsv[out->rsv_count].base = f->reg_base[0];
            out->rsv[out->rsv_count].size = f->reg_size[0];
            out->rsv_count++;
        }
        if (mz_strncmp(f->name, "pstore", 6U) == 0 ||
            mz_strncmp(f->name, "ramoops", 7U) == 0 ||
            mz_strcmp(f->compat, "mediatek,pstore") == 0 ||
            mz_strcmp(f->compat, "ramoops") == 0) {
            out->has_pstore = true;
            out->pstore_base = f->reg_base[0];
            out->pstore_size = f->reg_size[0];
            if (f->console_sz != 0U) {
                out->ramoops_console_size = f->console_sz;
            }
            if (f->ftrace_sz != 0U) {
                out->ramoops_ftrace_size = f->ftrace_sz;
            }
            if (f->pmsg_sz != 0U) {
                out->ramoops_pmsg_size = f->pmsg_sz;
            }
        }
    }

    if (f->in_cpus && mz_strcmp(f->devtype, "cpu") == 0 && f->reg_pairs > 0U) {
        if (out->cpu_count < MZ_MAX_PROBED_CPUS) {
            out->cpu_mpidr[out->cpu_count++] = (uint32_t)f->reg_base[0];
        }
    }

    if (mz_strcmp(f->compat, "arm,gic-v3") == 0 && f->reg_pairs >= 2U) {
        out->has_gic = true;
        mz_strlcpy(out->gic_compat, f->compat, sizeof(out->gic_compat));
        out->gicd_base = f->reg_base[0];
        out->gicd_size = f->reg_size[0];
        out->gicr_base = f->reg_base[1];
        out->gicr_size = f->reg_size[1];
    }

    if (mz_strncmp(f->name, "apuart0", 7U) == 0 && f->reg_pairs > 0U) {
        out->has_uart = true;
        out->uart_base = f->reg_base[0];
    }
    if (mz_strncmp(f->name, "disp_ovl0@", 10U) == 0 && f->reg_pairs > 0U) {
        out->has_ovl0 = true;
        out->ovl0_base = f->reg_base[0];
    }
    if (mz_strncmp(f->name, "mm_mutex@", 9U) == 0 && f->reg_pairs > 0U) {
        out->has_mutex = true;
        out->mutex_base = f->reg_base[0];
    }
    if (mz_strncmp(f->name, "dsi0@", 5U) == 0 && f->reg_pairs > 0U) {
        out->has_dsi0 = true;
        out->dsi0_base = f->reg_base[0];
    }
    if (mz_strncmp(f->name, "msdc0@", 6U) == 0 && f->reg_pairs > 0U) {
        out->has_msdc0 = true;
        out->msdc0_base = f->reg_base[0];
    }
    if (mz_strncmp(f->name, "toprgu@", 7U) == 0 && f->reg_pairs > 0U) {
        out->has_wdt = true;
        out->wdt_base = f->reg_base[0];
    }
}

bool mz_fdt_parse(const void *dtb, uint64_t dtb_pa, struct mz_fdt_info *out)
{
    static struct mz_fdt_frame stk[MZ_FDT_MAX_DEPTH];
    mz_memset(out, 0, sizeof(*out));
    out->dtb_pa = dtb_pa;

    if (dtb == NULL) {
        return false;
    }
    const uint8_t *b = (const uint8_t *)dtb;
    if (mz_be32(b) != MZ_FDT_MAGIC) {
        return false;
    }
    uint32_t totalsize = mz_be32(b + 4U);
    uint32_t off_struct = mz_be32(b + 8U);
    uint32_t off_strings = mz_be32(b + 12U);
    uint32_t size_strings = mz_be32(b + 32U);
    uint32_t size_struct = mz_be32(b + 36U);

    if (totalsize < 40U || totalsize > (8U * 1024U * 1024U)) {
        return false;
    }
    if (off_struct < 40U || off_struct >= totalsize ||
        size_struct > totalsize - off_struct ||
        off_strings >= totalsize || size_strings > totalsize - off_strings) {
        return false;
    }

    uint32_t pos = off_struct;
    uint32_t end = off_struct + size_struct;
    uint32_t depth = 0U;
    uint64_t fb_hi = 0ULL;
    uint64_t fb_lo = 0ULL;
    bool got_fb_lo = false;

    while (pos + 4U <= end) {
        uint32_t tok = mz_be32(b + pos);
        pos += 4U;

        if (tok == MZ_FDT_NOP) {
            continue;
        }
        if (tok == MZ_FDT_END) {
            out->valid = (depth == 0U);
            out->totalsize = totalsize;
            if (got_fb_lo) {
                out->has_videolfb = true;
                out->videolfb_base = (fb_hi << 32) | fb_lo;
            }
            return out->valid;
        }
        if (tok == MZ_FDT_BEGIN_NODE) {
            uint32_t nstart = pos;
            while (pos < end && b[pos] != 0U) {
                pos++;
            }
            if (pos >= end) {
                return false;
            }
            const char *nname = (const char *)(b + nstart);
            pos = (pos + 4U) & ~3U;

            if (depth >= MZ_FDT_MAX_DEPTH) {
                return false;
            }
            struct mz_fdt_frame *f = &stk[depth];
            mz_memset(f, 0, sizeof(*f));
            mz_strlcpy(f->name, nname, sizeof(f->name));
            f->acells = 2U;
            f->scells = 2U;
            if (depth > 0U) {
                f->parent_acells = stk[depth - 1U].acells;
                f->parent_scells = stk[depth - 1U].scells;
                f->in_rsv = stk[depth - 1U].in_rsv ||
                            (mz_strcmp(stk[depth - 1U].name, "reserved-memory") == 0);
                f->in_cpus = stk[depth - 1U].in_cpus ||
                             (mz_strcmp(stk[depth - 1U].name, "cpus") == 0);
            } else {
                f->parent_acells = 2U;
                f->parent_scells = 2U;
            }
            depth++;
            continue;
        }
        if (tok == MZ_FDT_END_NODE) {
            if (depth == 0U) {
                return false;
            }
            depth--;
            mz_fdt_commit_frame(&stk[depth], out);
            continue;
        }
        if (tok == MZ_FDT_PROP) {
            if (depth == 0U || pos + 8U > end) {
                return false;
            }
            uint32_t plen = mz_be32(b + pos);
            uint32_t nameoff = mz_be32(b + pos + 4U);
            pos += 8U;
            uint32_t aligned_len = (plen + 3U) & ~3U;
            if (aligned_len < plen || pos + aligned_len > end || nameoff >= size_strings) {
                return false;
            }
            const char *pname = (const char *)(b + off_strings + nameoff);
            const uint8_t *pval = b + pos;
            pos += aligned_len;

            struct mz_fdt_frame *f = &stk[depth - 1U];

            if (mz_strcmp(pname, "#address-cells") == 0 && plen == 4U) {
                f->acells = mz_be32(pval);
            } else if (mz_strcmp(pname, "#size-cells") == 0 && plen == 4U) {
                f->scells = mz_be32(pval);
            } else if (mz_strcmp(pname, "compatible") == 0 && plen > 0U) {
                mz_strlcpy(f->compat, (const char *)pval, sizeof(f->compat));
            } else if (mz_strcmp(pname, "device_type") == 0 && plen > 0U) {
                mz_strlcpy(f->devtype, (const char *)pval, sizeof(f->devtype));
            } else if (mz_strcmp(pname, "reg") == 0 && plen >= 4U) {
                uint32_t ac = f->parent_acells;
                uint32_t sc = f->parent_scells;
                uint32_t stride = (ac + sc) * 4U;
                if (ac >= 1U && ac <= 2U && sc <= 2U && stride > 0U) {
                    uint32_t off = 0U;
                    f->reg_pairs = 0U;
                    while (off + stride <= plen && f->reg_pairs < 2U) {
                        f->reg_base[f->reg_pairs] = mz_be_cells(pval + off, ac);
                        f->reg_size[f->reg_pairs] = (sc > 0U) ? mz_be_cells(pval + off + ac * 4U, sc) : 0ULL;
                        f->reg_pairs++;
                        off += stride;
                    }
                }
            } else if (mz_strcmp(pname, "console-size") == 0 && plen == 4U) {
                f->console_sz = mz_be32(pval);
            } else if (mz_strcmp(pname, "ftrace-size") == 0 && plen == 4U) {
                f->ftrace_sz = mz_be32(pval);
            } else if (mz_strcmp(pname, "pmsg-size") == 0 && plen == 4U) {
                f->pmsg_sz = mz_be32(pval);
            } else if (mz_strcmp(f->name, "chosen") == 0) {
                if (mz_strcmp(pname, "bootargs") == 0 && plen > 0U) {
                    mz_strlcpy(out->bootargs, (const char *)pval, sizeof(out->bootargs));
                } else if (mz_strcmp(pname, "atag,videolfb-fb_base_h") == 0 && plen == 4U) {
                    fb_hi = (uint64_t)mz_be32(pval);
                } else if (mz_strcmp(pname, "atag,videolfb-fb_base_l") == 0 && plen == 4U) {
                    fb_lo = (uint64_t)mz_be32(pval);
                    got_fb_lo = true;
                } else if (mz_strcmp(pname, "atag,videolfb-vramSize") == 0 && plen == 4U) {
                    out->videolfb_size = mz_be32(pval);
                } else if (mz_strcmp(pname, "atag,videolfb-lcmname") == 0 && plen > 0U) {
                    mz_strlcpy(out->videolfb_lcm, (const char *)pval, sizeof(out->videolfb_lcm));
                }
            }
            continue;
        }
        return false;
    }
    return false;
}

/* =========================================================================
 * 5. Largest 32 MiB-Aligned DRAM Hole Carver
 * ========================================================================= */

#define MZ_MAX_HOLES                48U

static uint64_t mz_align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1ULL) & ~(a - 1ULL);
}

static uint64_t mz_align_down(uint64_t v, uint64_t a)
{
    return v & ~(a - 1ULL);
}

static void mz_subtract_region(struct mz_mem_range *holes, uint32_t *count,
                               uint64_t r_lo, uint64_t r_hi)
{
    if (r_hi <= r_lo) {
        return;
    }
    uint32_t n = *count;
    for (uint32_t i = 0U; i < n; ) {
        uint64_t h_lo = holes[i].base;
        uint64_t h_hi = holes[i].base + holes[i].size;
        if (r_hi <= h_lo || r_lo >= h_hi) {
            i++;
            continue;
        }
        if (r_lo <= h_lo && r_hi >= h_hi) {
            holes[i] = holes[--n];
            continue;
        }
        if (r_lo <= h_lo) {
            holes[i].base = r_hi;
            holes[i].size = h_hi - r_hi;
            i++;
            continue;
        }
        if (r_hi >= h_hi) {
            holes[i].size = r_lo - h_lo;
            i++;
            continue;
        }
        holes[i].size = r_lo - h_lo;
        if (n < MZ_MAX_HOLES) {
            holes[n].base = r_hi;
            holes[n].size = h_hi - r_hi;
            n++;
        }
        i++;
    }
    *count = n;
}

bool mz_carve_xnu_dram(const struct mz_fdt_info *fdt,
                       uint64_t loader_lo, uint64_t loader_hi,
                       uint64_t extra_rsv_lo, uint64_t extra_rsv_hi,
                       uint64_t *out_phys_base, uint64_t *out_mem_size)
{
    struct mz_mem_range holes[MZ_MAX_HOLES];
    uint32_t hcount = 0U;

    if (fdt == NULL || out_phys_base == NULL || out_mem_size == NULL) {
        return false;
    }
    *out_phys_base = 0ULL;
    *out_mem_size = 0ULL;

    for (uint32_t i = 0U; i < fdt->mem_count && hcount < MZ_MAX_HOLES; i++) {
        if (fdt->mem[i].size > 0ULL) {
            holes[hcount++] = fdt->mem[i];
        }
    }
    if (hcount == 0U) {
        return false;
    }

    for (uint32_t i = 0U; i < fdt->rsv_count; i++) {
        uint64_t lo = fdt->rsv[i].base;
        uint64_t hi = lo + fdt->rsv[i].size;
        if (hi > lo) {
            mz_subtract_region(holes, &hcount, lo, hi);
        }
    }

    if (loader_hi > loader_lo) {
        mz_subtract_region(holes, &hcount, loader_lo, loader_hi);
    }

    mz_subtract_region(holes, &hcount, MZ_RAM_CONSOLE_BASE,
                       MZ_RAM_CONSOLE_BASE + MZ_RAM_CONSOLE_SIZE);
    mz_subtract_region(holes, &hcount,
                       fdt->has_pstore ? fdt->pstore_base : MZ_PSTORE_DEFAULT_BASE,
                       (fdt->has_pstore ? fdt->pstore_base : MZ_PSTORE_DEFAULT_BASE) +
                       (fdt->has_pstore ? fdt->pstore_size : MZ_PSTORE_DEFAULT_SIZE));
    mz_subtract_region(holes, &hcount, MZ_MARKER_PA, MZ_MARKER_PA + 0x1000ULL);
    mz_subtract_region(holes, &hcount, MZ_PANIC_LOG_PA, MZ_PANIC_LOG_PA + MZ_PANIC_LOG_SIZE);

    if (fdt->has_videolfb && fdt->videolfb_base != 0ULL) {
        uint64_t fb_sz = (fdt->videolfb_size != 0U) ? (uint64_t)fdt->videolfb_size : MZ_LK_FB_SIZE_HINT;
        mz_subtract_region(holes, &hcount, fdt->videolfb_base, fdt->videolfb_base + fb_sz);
    }

    if (extra_rsv_hi > extra_rsv_lo) {
        mz_subtract_region(holes, &hcount, extra_rsv_lo, extra_rsv_hi);
    }

    uint64_t best_base = 0ULL;
    uint64_t best_size = 0ULL;
    for (uint32_t i = 0U; i < hcount; i++) {
        uint64_t lo = mz_align_up(holes[i].base, MZ_XNU_BASE_ALIGN);
        uint64_t hi = mz_align_down(holes[i].base + holes[i].size, MZ_PAGE_SIZE_VM);
        if (hi > lo) {
            uint64_t sz = hi - lo;
            if (sz > MZ_XNU_MAX_MEM_SIZE) {
                sz = MZ_XNU_MAX_MEM_SIZE;
            }
            if (sz > best_size) {
                best_base = lo;
                best_size = sz;
            }
        }
    }

    if (best_size < MZ_XNU_MIN_MEM_SIZE) {
        return false;
    }
    *out_phys_base = best_base;
    *out_mem_size = best_size;
    return true;
}

/* =========================================================================
 * 6. XNUP Payload, Mach-O 64-Bit Relocator, Symbol Patcher & boot_args
 * ========================================================================= */

bool mz_payload_parse(const uint8_t *buf, uint32_t max_len,
                      struct mz_payload_info *out)
{
    mz_memset(out, 0, sizeof(*out));
    if (buf == NULL || max_len < sizeof(struct mz_payload_header)) {
        return false;
    }
    const struct mz_payload_header *ph = (const struct mz_payload_header *)buf;
    if (ph->magic != MZ_PAYLOAD_MAGIC) {
        return false;
    }
    if (ph->size > max_len - (uint32_t)sizeof(*ph)) {
        return false;
    }

    const uint8_t *p = buf + sizeof(*ph);
    const uint8_t *pend = p + ph->size;
    while (p + sizeof(struct mz_payload_entry) <= pend) {
        const struct mz_payload_entry *e = (const struct mz_payload_entry *)p;
        if (e->name[0] == '\0') {
            break;
        }
        uint32_t aligned = (e->size + 15U) & ~15U;
        if (aligned < e->size || (size_t)(pend - (p + sizeof(*e))) < (size_t)aligned) {
            return false;
        }
        if (mz_strcmp(e->name, "kernel") == 0) {
            out->kernel = p + sizeof(*e);
            out->kernel_size = e->size;
        } else if (mz_strcmp(e->name, "ramdisk") == 0) {
            out->ramdisk = p + sizeof(*e);
            out->ramdisk_size = e->size;
        }
        p += sizeof(*e) + aligned;
    }
    if (out->kernel == NULL || out->kernel_size < sizeof(struct mz_mach_header_64)) {
        return false;
    }
    const struct mz_mach_header_64 *mh = (const struct mz_mach_header_64 *)out->kernel;
    if (mh->magic != MZ_MH_MAGIC_64) {
        return false;
    }
    out->found = true;
    return true;
}

void mz_find_xnu_syms(const uint8_t *kernel, uint32_t kernel_size,
                      struct mz_xnu_syms *out)
{
    static const char *const names[12] = {
        "_loader_stub_slot",
        "_vc_colors",
        "_loader_log",
        "_loader_log_len",
        "_loader_log_ring_at",
        "_loader_log_wrapped",
        "_debugger_panic_str",
        "_vmapple_uart_transmit_ready",
        "_vmapple_uart_transmit_data",
        "_vmapple_uart_receive_ready",
        "_loader_log_putc",
        "_gic_v3_irq_cpu_init"
    };
    _Static_assert(sizeof(struct mz_xnu_syms) == sizeof(names),
                   "mz_xnu_syms field count must match names[]");

    mz_memset(out, 0, sizeof(*out));
    if (kernel == NULL || kernel_size < sizeof(struct mz_mach_header_64)) {
        return;
    }
    const struct mz_mach_header_64 *mh = (const struct mz_mach_header_64 *)kernel;
    if (mh->magic != MZ_MH_MAGIC_64 ||
        sizeof(*mh) + mh->sizeofcmds > kernel_size) {
        return;
    }

    uint32_t off = (uint32_t)sizeof(*mh);
    const struct mz_symtab_command *st = NULL;
    for (uint32_t i = 0U; i < mh->ncmds; i++) {
        if (off + sizeof(struct mz_load_command) > kernel_size) {
            return;
        }
        const struct mz_load_command *lc = (const struct mz_load_command *)(kernel + off);
        if (lc->cmdsize < sizeof(*lc) || off + lc->cmdsize > kernel_size) {
            return;
        }
        if (lc->cmd == MZ_LC_SYMTAB && lc->cmdsize >= sizeof(struct mz_symtab_command)) {
            st = (const struct mz_symtab_command *)lc;
            break;
        }
        off += lc->cmdsize;
    }
    if (st == NULL) {
        return;
    }
    if ((uint64_t)st->symoff + (uint64_t)st->nsyms * sizeof(struct mz_nlist_64) > kernel_size ||
        (uint64_t)st->stroff + (uint64_t)st->strsize > kernel_size) {
        return;
    }

    uint64_t *slots = (uint64_t *)out;
    const struct mz_nlist_64 *sym = (const struct mz_nlist_64 *)(kernel + st->symoff);
    const char *strs = (const char *)(kernel + st->stroff);

    for (uint32_t i = 0U; i < st->nsyms; i++) {
        uint32_t sx = sym[i].n_strx;
        if (sx >= st->strsize) {
            continue;
        }
        const char *n = strs + sx;
        if (n[0] != '_') {
            continue;
        }
        for (uint32_t k = 0U; k < 12U; k++) {
            if (slots[k] == 0ULL && mz_strcmp(n, names[k]) == 0) {
                slots[k] = sym[i].n_value;
            }
        }
    }
}

static bool mz_kva_to_host_ptr(uint64_t va, uint64_t xnu_phys_base, uint64_t xnu_mem_size,
                               uintptr_t dram_host_base, uint64_t access_len,
                               uintptr_t *out_ptr)
{
    if (va < MZ_KERNEL_VIRT_BASE) {
        return false;
    }
    uint64_t rel = va - MZ_KERNEL_VIRT_BASE;
    if (rel > xnu_mem_size || access_len > (xnu_mem_size - rel)) {
        return false;
    }
    if (dram_host_base != 0U) {
        *out_ptr = dram_host_base + (uintptr_t)rel;
    } else {
        *out_ptr = (uintptr_t)(xnu_phys_base + rel);
    }
    return true;
}

bool mz_relocate_macho64(const uint8_t *kernel, uint32_t kernel_size,
                         uint64_t xnu_phys_base, uint64_t xnu_mem_size,
                         uintptr_t dram_host_base,
                         uint64_t return_stub_pa, uint64_t checkpoint,
                         struct mz_reloc_result *out)
{
    mz_memset(out, 0, sizeof(*out));
    if (kernel == NULL || kernel_size < sizeof(struct mz_mach_header_64) ||
        xnu_mem_size == 0ULL) {
        return false;
    }

    const struct mz_mach_header_64 *mh = (const struct mz_mach_header_64 *)kernel;
    if (mh->magic != MZ_MH_MAGIC_64 ||
        sizeof(*mh) + mh->sizeofcmds > kernel_size) {
        return false;
    }

    uint64_t vm_lo = ~0ULL;
    uint64_t vm_hi = 0ULL;
    uint64_t entry_va = 0ULL;
    uint32_t off = (uint32_t)sizeof(*mh);

    for (uint32_t i = 0U; i < mh->ncmds; i++) {
        if (off + sizeof(struct mz_load_command) > kernel_size) {
            return false;
        }
        const struct mz_load_command *lc = (const struct mz_load_command *)(kernel + off);
        if (lc->cmdsize < sizeof(*lc) || off + lc->cmdsize > kernel_size) {
            return false;
        }

        if (lc->cmd == MZ_LC_SEGMENT_64) {
            if (lc->cmdsize < sizeof(struct mz_segment_command_64)) {
                return false;
            }
            const struct mz_segment_command_64 *sg = (const struct mz_segment_command_64 *)lc;
            if (sg->vmsize > 0ULL) {
                if (sg->filesize > sg->vmsize ||
                    sg->fileoff > kernel_size ||
                    sg->filesize > kernel_size - sg->fileoff) {
                    return false;
                }
                uintptr_t dst = 0U;
                if (!mz_kva_to_host_ptr(sg->vmaddr, xnu_phys_base, xnu_mem_size,
                                        dram_host_base, sg->vmsize, &dst)) {
                    return false;
                }
                mz_memset((void *)dst, 0, (size_t)sg->vmsize);
                if (sg->filesize > 0ULL) {
                    mz_memcpy((void *)dst, kernel + sg->fileoff, (size_t)sg->filesize);
                }
                if (sg->vmaddr < vm_lo) {
                    vm_lo = sg->vmaddr;
                }
                if (sg->vmaddr + sg->vmsize > vm_hi) {
                    vm_hi = sg->vmaddr + sg->vmsize;
                }
                out->segments_loaded++;
            }
        } else if (lc->cmd == MZ_LC_UNIXTHREAD) {
            if (lc->cmdsize < 16U + 33U * 8U) {
                return false;
            }
            const uint8_t *pc_ptr = ((const uint8_t *)lc) + 16U + 32U * 8U;
            uint64_t pc = 0ULL;
            mz_memcpy(&pc, pc_ptr, sizeof(pc));
            entry_va = pc;
        }
        off += lc->cmdsize;
    }

    if (out->segments_loaded == 0U || entry_va == 0ULL || vm_hi <= MZ_KERNEL_VIRT_BASE) {
        return false;
    }

    uintptr_t dummy_entry = 0U;
    if (!mz_kva_to_host_ptr(entry_va, xnu_phys_base, xnu_mem_size,
                            dram_host_base, 4U, &dummy_entry)) {
        return false;
    }

    uint64_t slide = xnu_phys_base - MZ_KERNEL_VIRT_BASE;
    out->entry_va = entry_va;
    out->entry_pa = entry_va + slide;
    out->vm_lo = vm_lo;
    out->vm_hi = vm_hi;
    out->kern_hi_pa = mz_align_up(vm_hi + slide, MZ_PAGE_SIZE_VM);

    mz_find_xnu_syms(kernel, kernel_size, &out->syms);

    if (out->syms.stub_slot != 0ULL) {
        uintptr_t p = 0U;
        if (mz_kva_to_host_ptr(out->syms.stub_slot, xnu_phys_base, xnu_mem_size,
                               dram_host_base, 32U, &p)) {
            volatile uint64_t *slot = (volatile uint64_t *)p;
            if (slot[0] == MZ_STUB_SLOT_MAGIC) {
                slot[1] = return_stub_pa;
                slot[2] = checkpoint;
                slot[3] = slide;
                out->stub_installed = true;
            }
        }
    }

    if (out->syms.vc_colors != 0ULL) {
        uintptr_t p = 0U;
        if (mz_kva_to_host_ptr(out->syms.vc_colors, xnu_phys_base, xnu_mem_size,
                               dram_host_base, 8U * 4U * 4U, &p)) {
            volatile uint32_t *c = (volatile uint32_t *)p;
            for (uint32_t i = 0U; i < 8U; i++) {
                c[i * 4U + 2U] |= 0xFF000000U;
            }
            out->vc_colors_patched = true;
        }
    }

    if (out->syms.uart_tx_ready != 0ULL && out->syms.uart_tx_data != 0ULL) {
        uintptr_t pr = 0U, pd = 0U;
        if (mz_kva_to_host_ptr(out->syms.uart_tx_ready, xnu_phys_base, xnu_mem_size,
                               dram_host_base, 8U, &pr) &&
            mz_kva_to_host_ptr(out->syms.uart_tx_data, xnu_phys_base, xnu_mem_size,
                               dram_host_base, 4U, &pd)) {
            volatile uint32_t *r = (volatile uint32_t *)pr;
            volatile uint32_t *d = (volatile uint32_t *)pd;
            r[0] = 0x52800020U;
            r[1] = 0xD65F03C0U;
            d[0] = 0xD65F03C0U;
            if (out->syms.log_putc != 0ULL) {
                int64_t rel = (int64_t)(out->syms.log_putc - out->syms.uart_tx_data) >> 2;
                if (rel >= -(1 << 25) && rel < (1 << 25)) {
                    d[0] = 0x14000000U | ((uint32_t)rel & 0x03FFFFFFU);
                }
            }
            if (out->syms.uart_rx_ready != 0ULL) {
                uintptr_t prx = 0U;
                if (mz_kva_to_host_ptr(out->syms.uart_rx_ready, xnu_phys_base, xnu_mem_size,
                                       dram_host_base, 8U, &prx)) {
                    volatile uint32_t *rx = (volatile uint32_t *)prx;
                    rx[0] = 0x52800000U;
                    rx[1] = 0xD65F03C0U;
                }
            }
            out->uart_patched = true;
        }
    }

    if (out->syms.gic_cpu_init != 0ULL) {
        uintptr_t pg = 0U;
        if (mz_kva_to_host_ptr(out->syms.gic_cpu_init, xnu_phys_base, xnu_mem_size,
                               dram_host_base, 256U * 4U, &pg)) {
            volatile uint32_t *at = (volatile uint32_t *)pg;
            for (uint32_t i = 0U; i < 256U; i++) {
                if (at[i] == 0xD518CC7FU) {
                    at[i] = 0xD518CC9FU;
                    out->eoimode_patched = true;
                    break;
                }
            }
        }
    }

    out->ok = true;
    return true;
}

void mz_rescue_hung_xnu_log(struct mz_plog *pl,
                            const struct mz_xnu_syms *syms,
                            uint64_t xnu_phys_base, uint64_t xnu_mem_size,
                            uintptr_t dram_host_base)
{
    const uint64_t head_sz = 256ULL * 1024ULL;
    const uint64_t ring_sz = 1024ULL * 1024ULL;

    mz_plog_puts(pl, "\n=== p7-09 mtkloader v3: rescuing XNU log ===\n");
    if (syms == NULL || syms->log == 0ULL || syms->log_len == 0ULL) {
        mz_plog_puts(pl, "rescue: loader_log symbols absent\n");
        return;
    }

    uintptr_t p_log = 0U, p_len = 0U, p_ring = 0U, p_wrap = 0U;
    if (!mz_kva_to_host_ptr(syms->log, xnu_phys_base, xnu_mem_size,
                            dram_host_base, head_sz + ring_sz, &p_log) ||
        !mz_kva_to_host_ptr(syms->log_len, xnu_phys_base, xnu_mem_size,
                            dram_host_base, 4U, &p_len)) {
        mz_plog_puts(pl, "rescue: loader_log outside XNU DRAM window\n");
        return;
    }

    uint32_t len = mz_rd32(p_len);
    uint32_t ring_at = 0U;
    uint8_t wrapped = 0U;
    if (syms->log_ring_at != 0ULL &&
        mz_kva_to_host_ptr(syms->log_ring_at, xnu_phys_base, xnu_mem_size,
                           dram_host_base, 4U, &p_ring)) {
        ring_at = mz_rd32(p_ring);
    }
    if (syms->log_wrapped != 0ULL &&
        mz_kva_to_host_ptr(syms->log_wrapped, xnu_phys_base, xnu_mem_size,
                           dram_host_base, 1U, &p_wrap)) {
        wrapped = *(const volatile uint8_t *)p_wrap;
    }

    if (ring_at > ring_sz) {
        ring_at = 0U;
    }
    const volatile char *log = (const volatile char *)p_log;
    if (wrapped == 0U) {
        if (len > head_sz + ring_sz) {
            len = (uint32_t)(head_sz + ring_sz);
        }
        mz_plog_write_span(pl, log, len);
    } else {
        mz_plog_write_span(pl, log, head_sz);
        mz_plog_write_span(pl, log + head_sz + ring_at, ring_sz - ring_at);
        mz_plog_write_span(pl, log + head_sz, ring_at);
    }
    mz_plog_puts(pl, "=== end rescued XNU log ===\n");
}

void mz_build_boot_args(struct mz_boot_args *ba,
                        uint64_t xnu_phys_base, uint64_t xnu_mem_size,
                        uint64_t top_of_kernel_data,
                        uint64_t dt_pa, uint32_t dt_len,
                        const struct mz_display_state *disp,
                        bool verbose_console,
                        const char *cmdline)
{
    uint64_t slide = xnu_phys_base - MZ_KERNEL_VIRT_BASE;

    mz_memset(ba, 0, sizeof(*ba));
    ba->revision = MZ_BOOT_ARGS_REV;
    ba->version = MZ_BOOT_ARGS_VER;
    ba->virtBase = MZ_KERNEL_VIRT_BASE;
    ba->physBase = xnu_phys_base;
    ba->memSize = xnu_mem_size;
    ba->memSizeActual = xnu_mem_size;
    ba->topOfKernelData = top_of_kernel_data;
    ba->deviceTreeP = dt_pa - slide;
    ba->deviceTreeLength = dt_len;
    if (disp != NULL) {
        ba->video.v_baseAddr = disp->fb_pa;
        ba->video.v_display = verbose_console ? 0ULL : 1ULL;
        ba->video.v_rowBytes = disp->pitch;
        ba->video.v_width = disp->width;
        ba->video.v_height = disp->height;
        ba->video.v_depth = 32ULL;
    }
    if (cmdline != NULL) {
        mz_strlcpy(ba->commandLine, cmdline, sizeof(ba->commandLine));
    }
}

void mz_handle_xnu_return(struct mz_plog *pl, uintptr_t marker_va,
                          const volatile char *log_buf, uint64_t log_len,
                          uint64_t reason, uint64_t code,
                          uint64_t elr, uint64_t far)
{
    mz_marker_set(marker_va, MZ_MARK_DONE);
    mz_plog_puts(pl, "\n=== XNU returned to p7-09 mtkloader v3: reason=");
    mz_plog_dec(pl, reason);
    mz_plog_puts(pl, " code=");
    mz_plog_hex(pl, code);
    if (reason == 1ULL) {
        mz_plog_puts(pl, " ELR=");
        mz_plog_hex(pl, elr);
        mz_plog_puts(pl, " FAR=");
        mz_plog_hex(pl, far);
    }
    mz_plog_puts(pl, " len=");
    mz_plog_dec(pl, log_len);
    mz_plog_puts(pl, " ===\n");
    if (log_buf != NULL && log_len > 0ULL && log_len <= (4ULL * 1024ULL * 1024ULL)) {
        mz_plog_write_span(pl, log_buf, log_len);
    }
    mz_plog_puts(pl, "=== end XNU return log ===\n");
}

/* =========================================================================
 * 7. Bare-Metal AArch64 Runtime (Boot Menu v3, Self-Test, Chain, XNU)
 * ========================================================================= */

#if !defined(MEIZU_HOST_TEST)

uint64_t mz_xnu_fp[4];
static uint64_t g_lk_dtb;
static uintptr_t g_uart_base = (uintptr_t)MZ_UART0_BASE;
static uintptr_t g_wdt_base = (uintptr_t)MZ_TOPRGU_BASE;
static struct mz_plog g_plog;
static struct mz_fdt_info g_fdt;
static struct mz_display_state g_disp;
static uint8_t g_nvram_scratch[MZ_ADT_NVRAM_BANK_SIZE] __attribute__((aligned(16)));

static uint64_t mz_cntpct(void)
{
    uint64_t v;
    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
    return v;
}

static uint64_t mz_cntfrq(void)
{
    uint64_t f;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return (f != 0ULL) ? f : MZ_TIMER_FREQ_HZ;
}

static void mz_delay_ms(uint32_t ms)
{
    uint64_t end = mz_cntpct() + (mz_cntfrq() / 1000ULL) * (uint64_t)ms;
    while (mz_cntpct() < end) {
    }
}

/* Bare-metal pro7_hw_ops vtable for pro7_bootmenu.h & pro7_selftest.h */
static uint32_t bm_rd32(void *ctx, uint64_t addr)
{
    (void)ctx;
    return mz_rd32((uintptr_t)addr);
}

static void bm_wr32(void *ctx, uint64_t addr, uint32_t val)
{
    (void)ctx;
    mz_wr32((uintptr_t)addr, val);
}

static uint16_t bm_rd16(void *ctx, uint64_t addr)
{
    (void)ctx;
    return *(volatile uint16_t *)(uintptr_t)addr;
}

static void bm_wr16(void *ctx, uint64_t addr, uint16_t val)
{
    (void)ctx;
    *(volatile uint16_t *)(uintptr_t)addr = val;
}

static uint64_t bm_now_ms(void *ctx)
{
    (void)ctx;
    uint64_t freq_khz = mz_cntfrq() / 1000ULL;
    return (freq_khz != 0ULL) ? (mz_cntpct() / freq_khz) : 0ULL;
}

static void bm_delay_ms(void *ctx, uint32_t ms)
{
    (void)ctx;
    mz_delay_ms(ms);
}

static void bm_dsb(void *ctx)
{
    (void)ctx;
    mz_dsb_sy();
}

static void bm_read_sysregs(void *ctx, uint64_t *el, uint64_t *mpidr,
                            uint64_t *cntfrq, uint64_t *cntpct)
{
    (void)ctx;
    uint64_t v_el = 0ULL, v_mp = 0ULL, v_frq = 0ULL;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(v_el));
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v_mp));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v_frq));
    if (el)     *el = v_el;
    if (mpidr)  *mpidr = v_mp;
    if (cntfrq) *cntfrq = v_frq;
    if (cntpct) *cntpct = mz_cntpct();
}

static const struct pro7_hw_ops g_bm_ops = {
    .ctx          = NULL,
    .rd32         = bm_rd32,
    .wr32         = bm_wr32,
    .rd16         = bm_rd16,
    .wr16         = bm_wr16,
    .now_ms       = bm_now_ms,
    .delay_ms     = bm_delay_ms,
    .dsb          = bm_dsb,
    .read_sysregs = bm_read_sysregs,
};

static void mz_uart_putc(char c)
{
    uint32_t tmo = 20000U;
    if (g_uart_base == 0U) {
        return;
    }
    if (c == '\n') {
        while ((mz_rd32(g_uart_base + MZ_UART_LSR) & MZ_UART_LSR_THRE) == 0U && --tmo > 0U) {
        }
        if (tmo > 0U) {
            mz_wr32(g_uart_base + MZ_UART_THR, (uint32_t)'\r');
        }
        tmo = 20000U;
    }
    while ((mz_rd32(g_uart_base + MZ_UART_LSR) & MZ_UART_LSR_THRE) == 0U && --tmo > 0U) {
    }
    if (tmo > 0U) {
        mz_wr32(g_uart_base + MZ_UART_THR, (uint32_t)(uint8_t)c);
    }
}

static void mz_uart_puts_cb(void *ctx, const char *s)
{
    (void)ctx;
    while (s != NULL && *s != '\0') {
        mz_uart_putc(*s++);
    }
}

static void mz_out(const char *s)
{
    while (s != NULL && *s != '\0') {
        mz_uart_putc(*s);
        mz_plog_putc(&g_plog, *s);
        s++;
    }
}

static void mz_out_hex(uint64_t v)
{
    static const char hex[] = "0123456789abcdef";
    int shift = 60;
    mz_out("0x");
    while (shift > 0 && ((v >> shift) & 0xFULL) == 0ULL) {
        shift -= 4;
    }
    for (; shift >= 0; shift -= 4) {
        char ch[2] = { hex[(v >> shift) & 0xFULL], '\0' };
        mz_out(ch);
    }
}

static void __attribute__((noreturn)) mz_warm_reset(void)
{
    if (g_plog.active) {
        meizu_dcache_clean_range(g_plog.console_pa, g_plog.console_size);
    }
    meizu_dcache_clean_range(MZ_MARKER_PA, 256ULL);
    meizu_psci_system_reset();
    uint32_t mode = mz_rd32(g_wdt_base + MZ_WDT_MODE);
    mode &= ~(MZ_WDT_MODE_IRQ_EN | MZ_WDT_MODE_DUAL_EN);
    mz_wr32(g_wdt_base + MZ_WDT_MODE, mode | MZ_WDT_MODE_KEY);
    mz_dsb_sy();
    mz_wr32(g_wdt_base + MZ_WDT_SWRST, MZ_WDT_SWRST_KEY);
    for (;;) {
        __asm__ volatile("wfe");
    }
}

static void __attribute__((noreturn)) mz_chain_android(void)
{
    const volatile uint64_t *hdr = (const volatile uint64_t *)_start;
    const volatile uint32_t *img = (const volatile uint32_t *)((uintptr_t)_start + MZ_CHAIN_OFFSET);
    uint64_t image_size = (hdr[5] + 7ULL) & ~7ULL; /* res2 */

    mz_marker_set((uintptr_t)MZ_MARKER_PA, MZ_MARK_NONE);
    if (image_size == 0ULL || img[14] != MZ_ARM64_IMAGE_MAGIC) {
        mz_out("p7-09: no Android Image at +0x40000 -> warm reset\n");
        mz_delay_ms(2000U);
        mz_warm_reset();
    }
    mz_out("p7-09: chaining stock Android Image...\n");
    volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)MZ_CHAIN_STUB_PA;
    const volatile uint32_t *src = (const volatile uint32_t *)meizu_chain_stub;
    uint64_t words = (uint64_t)(meizu_chain_stub_end - meizu_chain_stub) / 4ULL;
    for (uint64_t i = 0ULL; i < words; i++) {
        dst[i] = src[i];
    }
    __asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
    void (*stub)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) =
        (void (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))(uintptr_t)MZ_CHAIN_STUB_PA;
    stub(g_lk_dtb, MZ_KERNEL_PA, (uint64_t)(uintptr_t)img, image_size, MZ_KERNEL_PA);
    __builtin_unreachable();
}

static void mz_gic_clear_eoimode(void)
{
    uint64_t el;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    if (((el >> 2) & 3ULL) == 1ULL) {
        uint64_t ctlr;
        __asm__ volatile("mrs %0, ICC_CTLR_EL1" : "=r"(ctlr));
        if ((ctlr & 2ULL) != 0ULL) {
            __asm__ volatile("msr ICC_CTLR_EL1, %0; isb" :: "r"(ctlr & ~2ULL));
        }
    }
}

static void mz_configure_pstore(void)
{
    uint64_t base = g_fdt.has_pstore ? g_fdt.pstore_base : MZ_PSTORE_DEFAULT_BASE;
    uint64_t size = g_fdt.has_pstore ? g_fdt.pstore_size : MZ_PSTORE_DEFAULT_SIZE;
    uint32_t pmsg_sz = g_fdt.ramoops_pmsg_size ? g_fdt.ramoops_pmsg_size : MZ_RAMOOPS_PMSG_DEFAULT;
    uint32_t cons_sz = g_fdt.ramoops_console_size ? g_fdt.ramoops_console_size : MZ_RAMOOPS_CONSOLE_DEFAULT;
    uint32_t ftr_sz  = g_fdt.ramoops_ftrace_size ? g_fdt.ramoops_ftrace_size : MZ_RAMOOPS_FTRACE_DEFAULT;

    if (size < (uint64_t)pmsg_sz + (uint64_t)cons_sz + (uint64_t)ftr_sz) {
        base = MZ_PSTORE_DEFAULT_BASE;
        size = MZ_PSTORE_DEFAULT_SIZE;
        pmsg_sz = MZ_RAMOOPS_PMSG_DEFAULT;
        cons_sz = MZ_RAMOOPS_CONSOLE_DEFAULT;
        ftr_sz = MZ_RAMOOPS_FTRACE_DEFAULT;
    }

    uint64_t pmsg_pa = base + size - (uint64_t)pmsg_sz;
    uint64_t cons_span = (uint64_t)cons_sz * (MZ_RAMOOPS_DOUBLE_CONSOLE ? 2ULL : 1ULL);
    uint64_t cons_pa = (pmsg_pa >= base + (uint64_t)ftr_sz + cons_span)
        ? (pmsg_pa - (uint64_t)ftr_sz - cons_span)
        : (pmsg_pa - (uint64_t)ftr_sz - (uint64_t)cons_sz);

    /* Probe existing Android "DBGC" header across MTK double-console (cprz=0x4445f000),
     * single-console (bprz), and ftrace-0 variants so console-ramoops-0 always hits. */
    if (mz_rd32((uintptr_t)cons_pa) != MZ_RAMOOPS_SIG) {
        uint64_t cand[3] = {
            pmsg_pa - (uint64_t)ftr_sz - (uint64_t)cons_sz,
            pmsg_pa - (uint64_t)cons_sz,
            (pmsg_pa >= base + 2ULL * (uint64_t)cons_sz) ? (pmsg_pa - 2ULL * (uint64_t)cons_sz) : cons_pa,
        };
        for (uint32_t i = 0U; i < 3U; i++) {
            if (cand[i] >= base && cand[i] < pmsg_pa && mz_rd32((uintptr_t)cand[i]) == MZ_RAMOOPS_SIG) {
                cons_pa = cand[i];
                break;
            }
        }
    }

    mz_plog_setup(&g_plog, (uintptr_t)cons_pa, cons_pa, cons_sz,
                  (uintptr_t)pmsg_pa, pmsg_pa, pmsg_sz);
}

static const uint8_t *mz_find_xnup_blob(uint32_t *out_max_len)
{
    const volatile uint64_t *hdr = (const volatile uint64_t *)_start;
    uint64_t off = hdr[6];
    uint64_t img_span = hdr[2];
    if (off == 0ULL || (off & 15ULL) != 0ULL) {
        return NULL;
    }
    if (img_span <= off || (img_span - off) > (64ULL * 1024ULL * 1024ULL)) {
        *out_max_len = 32U * 1024U * 1024U;
    } else {
        *out_max_len = (uint32_t)(img_span - off);
    }
    return (const uint8_t *)((uintptr_t)_start + (uintptr_t)off);
}

static void mz_rescue_last_xnu_log_and_pram(void)
{
    uint32_t blob_max = 0U;
    const uint8_t *blob = mz_find_xnup_blob(&blob_max);
    struct mz_payload_info pi;
    uint64_t xnu_phys = 0ULL, xnu_size = 0ULL;

    mz_out("p7-09: rescuing last XNU log & /pram into console-ramoops-0\n");
    if (mz_payload_parse(blob, blob_max, &pi) &&
        mz_carve_xnu_dram(&g_fdt, MZ_DRAM_BASE, MZ_DRAM_BASE + 0x0C000000ULL,
                          0ULL, 0ULL, &xnu_phys, &xnu_size)) {
        struct mz_xnu_syms syms;
        mz_find_xnu_syms(pi.kernel, pi.kernel_size, &syms);
        mz_rescue_hung_xnu_log(&g_plog, &syms, xnu_phys, xnu_size, 0U);
    } else {
        mz_out("p7-09: no XNUP payload for symbol rescue\n");
    }

    /* Also dump printable leading bytes from /pram panic buffer if non-zero */
    const volatile char *pram = (const volatile char *)(uintptr_t)MZ_PANIC_LOG_PA;
    uint64_t plen = 0ULL;
    while (plen < 4096ULL && pram[plen] != '\0') {
        plen++;
    }
    if (plen > 0ULL) {
        mz_plog_puts(&g_plog, "\n=== rescued /pram panic buffer ===\n");
        mz_plog_write_span(&g_plog, pram, plen);
    }
}

static void mz_run_selftest_and_android(void)
{
    struct pro7_selftest_cfg scfg;
    struct pro7_selftest_report rep;
    struct pro7_st_logger lg = { &g_plog, mz_uart_puts_cb, NULL };

    pro7_selftest_cfg_defaults(&scfg);
    scfg.wdt_base = (uint64_t)g_wdt_base;
    if (g_fdt.has_gic && g_fdt.gicd_base != 0ULL) {
        scfg.gicd_base = g_fdt.gicd_base;
        scfg.gicr_base = g_fdt.gicr_base;
    }
    if (g_fdt.has_msdc0 && g_fdt.msdc0_base != 0ULL) {
        scfg.msdc0_base = g_fdt.msdc0_base;
    }
    if (g_fdt.has_mutex && g_fdt.mutex_base != 0ULL) {
        scfg.mutex_base = g_fdt.mutex_base;
    }

    pro7_selftest_run(&g_bm_ops, &scfg, &lg, &rep);

    uint64_t ovl0_pa = g_fdt.has_ovl0 ? g_fdt.ovl0_base : MZ_DISP_OVL0_BASE;
    uint64_t mutex_pa = g_fdt.has_mutex ? g_fdt.mutex_base : MZ_DISP_MUTEX_BASE;
    uint64_t dsi0_pa = g_fdt.has_dsi0 ? g_fdt.dsi0_base : MZ_DSI0_BASE;
    pro7_selftest_render_summary(&g_bm_ops, &g_disp, ovl0_pa, mutex_pa, dsi0_pa, &rep);
    mz_delay_ms(1500U);
    mz_chain_android();
}

static void __attribute__((noreturn)) mz_run_xnu(void)
{
    uint32_t blob_max = 0U;
    const uint8_t *blob = mz_find_xnup_blob(&blob_max);
    struct mz_payload_info pi;
    uint64_t xnu_phys = 0ULL, xnu_size = 0ULL;
    struct mz_reloc_result rel;

    if (!mz_payload_parse(blob, blob_max, &pi)) {
        mz_out("p7-09: no valid XNUP payload -> fallback Android\n");
        mz_delay_ms(2000U);
        mz_chain_android();
    }

    if (!mz_carve_xnu_dram(&g_fdt, MZ_DRAM_BASE, MZ_DRAM_BASE + 0x0C000000ULL,
                           0ULL, 0ULL, &xnu_phys, &xnu_size)) {
        mz_out("p7-09: DRAM carver failed -> fallback Android\n");
        mz_delay_ms(2000U);
        mz_chain_android();
    }

    mz_out("p7-09: XNU DRAM ");
    mz_out_hex(xnu_phys);
    mz_out(" + ");
    mz_out_hex(xnu_size);
    mz_out("\n");

    if (!mz_relocate_macho64(pi.kernel, pi.kernel_size, xnu_phys, xnu_size, 0U,
                             (uint64_t)(uintptr_t)meizu_xnu_return_stub,
                             (uint64_t)XNU_CHECKPOINT, &rel)) {
        mz_out("p7-09: Mach-O64 relocation failed -> fallback Android\n");
        mz_delay_ms(2000U);
        mz_chain_android();
    }

    uint64_t rd_pa = rel.kern_hi_pa;
    uint64_t rd_span = mz_align_up((uint64_t)pi.ramdisk_size, MZ_PAGE_SIZE_VM);
    if (pi.ramdisk != NULL && pi.ramdisk_size > 0U) {
        mz_memset((void *)(uintptr_t)rd_pa, 0, (size_t)rd_span);
        mz_memcpy((void *)(uintptr_t)rd_pa, pi.ramdisk, pi.ramdisk_size);
    }

    uint64_t dt_pa = rd_pa + rd_span;
    struct mz_adt_params adtp;
    mz_memset(&adtp, 0, sizeof(adtp));
    adtp.dram_base = xnu_phys;
    adtp.dram_size = xnu_size;
    adtp.rd_pa = rd_pa;
    adtp.rd_size = rd_span;
    adtp.root_emmc = (XNU_ROOT_EMMC != 0);
    adtp.panic_log_base = MZ_PANIC_LOG_PA;
    adtp.panic_log_size = MZ_PANIC_LOG_SIZE;
    adtp.timebase_hz = mz_cntfrq();
    adtp.num_cpus_offer = XNU_CORES;
    adtp.exclude_watcher = (XNU_WATCHER_ENABLED != 0);
    adtp.watcher_mpidr = MZ_WATCHER_CORE_MPIDR;
    adtp.gicd_base = g_fdt.has_gic ? g_fdt.gicd_base : MZ_GICD_BASE;
    adtp.gicd_size = g_fdt.has_gic ? g_fdt.gicd_size : MZ_GICD_SIZE;
    adtp.gicr_base = g_fdt.has_gic ? g_fdt.gicr_base : MZ_GICR_BASE;
    adtp.gicr_size = g_fdt.has_gic ? g_fdt.gicr_size : MZ_GICR_SIZE;
    adtp.uart0_base = g_fdt.has_uart ? g_fdt.uart_base : MZ_UART0_BASE;
    adtp.ovl0_base = g_fdt.has_ovl0 ? g_fdt.ovl0_base : MZ_DISP_OVL0_BASE;
    adtp.mutex_base = g_fdt.has_mutex ? g_fdt.mutex_base : MZ_DISP_MUTEX_BASE;
    adtp.dsi0_base = g_fdt.has_dsi0 ? g_fdt.dsi0_base : MZ_DSI0_BASE;
    adtp.msdc0_base = g_fdt.has_msdc0 ? g_fdt.msdc0_base : MZ_MSDC0_BASE;
    adtp.fb_pa = g_disp.fb_pa;
    adtp.fb_size = g_disp.fb_size;
    adtp.panel_w = g_disp.width;
    adtp.panel_h = g_disp.height;
    adtp.panel_pitch = g_disp.pitch;
    adtp.panel_cmd_mode = g_disp.is_cmd_mode;
    adtp.seed_entropy = mz_cntpct();

    mz_memset((void *)(uintptr_t)MZ_PANIC_LOG_PA, 0, MZ_PANIC_LOG_SIZE);
    uint32_t dt_len = mz_adt_build((uint8_t *)(uintptr_t)dt_pa, 65536U,
                                   g_nvram_scratch, &adtp);
    if (dt_len == 0U) {
        mz_out("p7-09: ADT build failed -> fallback Android\n");
        mz_delay_ms(2000U);
        mz_chain_android();
    }

    uint64_t ba_pa = mz_align_up(dt_pa + (uint64_t)dt_len, MZ_PAGE_SIZE_VM);
    uint64_t top = ba_pa + MZ_PAGE_SIZE_VM;
    struct mz_boot_args *ba = (struct mz_boot_args *)(uintptr_t)ba_pa;
    mz_build_boot_args(ba, xnu_phys, xnu_size, top, dt_pa, dt_len,
                       &g_disp, (XNU_VERBOSE != 0), MEIZU_XNU_BOOT_ARGS);

    (void)mz_display_prepare_for_xnu(&g_disp);
    mz_gic_clear_eoimode();

    if (XNU_WDT_SECONDS > 0) {
        mz_marker_set((uintptr_t)MZ_MARKER_PA, MZ_MARK_RUNNING);
        mz_wdt_arm_seconds(g_wdt_base, (uint32_t)XNU_WDT_SECONDS);
    } else {
        mz_marker_set((uintptr_t)MZ_MARKER_PA, MZ_MARK_NONE);
    }

    mz_out("p7-09: jumping to XNU entry=");
    mz_out_hex(rel.entry_pa);
    mz_out(" ba=");
    mz_out_hex(ba_pa);
    mz_out(" dt_len=");
    mz_out_hex(dt_len);
    mz_out("\n");

    meizu_jump_to_xnu(rel.entry_pa, ba_pa);
}

void meizu_xnu_returned(uint64_t log_pa, uint64_t log_len,
                        uint64_t reason, uint64_t code,
                        uint64_t elr, uint64_t far)
{
    (void)mz_wdt_disarm(g_wdt_base);
    mz_handle_xnu_return(&g_plog, (uintptr_t)MZ_MARKER_PA,
                         (const volatile char *)(uintptr_t)log_pa, log_len,
                         reason, code, elr, far);
    mz_delay_ms(1000U);
    mz_warm_reset();
}

void meizu_loader_fault(uint64_t vec, uint64_t esr, uint64_t elr, uint64_t far)
{
    mz_out("\n*** p7-09 fault vec=");
    mz_out_hex(vec);
    mz_out(" ESR=");
    mz_out_hex(esr);
    mz_out(" ELR=");
    mz_out_hex(elr);
    mz_out(" FAR=");
    mz_out_hex(far);
    mz_out("\n");
    mz_delay_ms(2000U);
    mz_chain_android();
}

void meizu_mtkloader_main(uint64_t dtb_pa)
{
    g_lk_dtb = dtb_pa;
    (void)mz_wdt_disarm(g_wdt_base);

    (void)mz_fdt_parse((const void *)(uintptr_t)dtb_pa, dtb_pa, &g_fdt);
    if (g_fdt.has_wdt && g_fdt.wdt_base != 0ULL) {
        g_wdt_base = (uintptr_t)g_fdt.wdt_base;
        (void)mz_wdt_disarm(g_wdt_base);
    }
    if (g_fdt.has_uart && g_fdt.uart_base != 0ULL) {
        g_uart_base = (uintptr_t)g_fdt.uart_base;
    }

    mz_configure_pstore();

    uint64_t ovl0_pa = g_fdt.has_ovl0 ? g_fdt.ovl0_base : MZ_DISP_OVL0_BASE;
    uint64_t mutex_pa = g_fdt.has_mutex ? g_fdt.mutex_base : MZ_DISP_MUTEX_BASE;
    uint64_t dsi0_pa = g_fdt.has_dsi0 ? g_fdt.dsi0_base : MZ_DSI0_BASE;

    mz_display_probe(&g_disp,
                     (uintptr_t)ovl0_pa, (uintptr_t)mutex_pa, (uintptr_t)dsi0_pa,
                     g_fdt.has_videolfb ? g_fdt.videolfb_base : 0ULL,
                     g_fdt.videolfb_size);

    /* 1. Interactive Hardware-Key Boot Menu when VOL_UP is held at boot. */
#if PRO7_BOOTMENU_ENABLED
    bool want_menu = (PRO7_BOOTMENU_ALWAYS != 0) ||
                     pro7_bootmenu_vol_up_held(&g_bm_ops, PRO7_KPD_BASE);
    if (want_menu) {
        struct pro7_menu_result mr = pro7_bootmenu_run(
            &g_bm_ops, &g_disp,
            PRO7_KPD_BASE, PRO7_PWRAP_BASE,
            ovl0_pa, mutex_pa, dsi0_pa,
            PRO7_MENU_TIMEOUT_MS);

        mz_plog_reset(&g_plog);
        mz_out("== p7-09 mtkloader v3 (" MZ_BOARD_NAME " / " MZ_SOC_NAME ") ==\n");
        mz_out("p7-09: MENU choice=");
        mz_out_hex((uint64_t)mr.choice);
        mz_out(mr.timed_out ? " (timeout->ANDROID)\n" : " (key-selected)\n");

        if (mr.choice == PRO7_MENU_BOOT_XNU) {
            mz_run_xnu();
        }
        if (mr.choice == PRO7_MENU_SELFTEST) {
            mz_run_selftest_and_android();
        }
        if (mr.choice == PRO7_MENU_RESCUE_LOG) {
            mz_rescue_last_xnu_log_and_pram();
            mz_marker_set((uintptr_t)MZ_MARKER_PA, MZ_MARK_NONE);
            mz_chain_android();
        }
        /* Default & timeout: ALWAYS Android! */
        mz_chain_android();
    }
#endif

    /* 2. Standard Default-Android Safe One-Shot State Machine (v2 compatible). */
    enum mz_boot_action act = mz_decide_boot_action(
        (uintptr_t)MZ_MARKER_PA,
        g_plog.pmsg_va, g_plog.pmsg_size,
        (MEIZU_FORCE_XNU_RAMBOOT != 0),
        (MSDC_TEST != 0));

    if (act == MZ_ACTION_DONE_RETURN_TO_ANDROID) {
        mz_chain_android();
    }

    if (act == MZ_ACTION_RESCUE_HUNG_XNU_AND_ANDROID) {
        mz_rescue_last_xnu_log_and_pram();
        mz_marker_set((uintptr_t)MZ_MARKER_PA, MZ_MARK_NONE);
        mz_chain_android();
    }

    mz_plog_reset(&g_plog);
    mz_out("== p7-09 mtkloader v3 (" MZ_BOARD_NAME " / " MZ_SOC_NAME ") ==\n");

#if PRO7_SELFTEST_ONESHOT
    mz_run_selftest_and_android();
#endif

    if (act == MZ_ACTION_MSDC_TEST_AND_ANDROID) {
        mz_run_selftest_and_android();
    }

    if (act == MZ_ACTION_BOOT_XNU) {
        mz_run_xnu();
    }

    /* SAFETY INVARIANT: Unattended default ALWAYS chains stock Android! */
    mz_chain_android();
}

#endif /* !MEIZU_HOST_TEST */

/*
 * meizu_stage1_loader.c
 *
 * Freestanding AArch64 Stage-1 bare-metal mtkloader prototype for:
 *   - TARGET_MEIZU_PRO7 : Meizu PRO 7 Standard (M1792L / pro7s, MT6757CD)
 *   - TARGET_MEIZU_MX6  : Meizu MX6 (m95 / M685, MT6797)
 *
 * Build flags (bare-metal AArch64):
 *   -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align
 *   -Os -Wall -Wextra -Werror -DTARGET_MEIZU_PRO7 (or -DTARGET_MEIZU_MX6)
 *
 * Host unit-test build:
 *   Compile with -DMEIZU_STAGE1_HOST_TEST alongside test_meizu_stage1_host.c.
 *
 * Safety:
 *   - Disarms MTK TOPRGU WDT immediately (WDT_MODE_KEY = 0x22000000).
 *   - Zero PMIC, pinmux, or flash writes.
 *   - All memory accesses are strictly aligned (safe with MMU/caches OFF).
 */

#include "meizu_stage1.h"

/* =========================================================================
 * 1. Freestanding Memory, Byte-Order & String Primitives (Strict Alignment)
 * ========================================================================= */

#if !defined(MEIZU_STAGE1_HOST_TEST)
void *
memset(void *dst, int c, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    while (n--) {
        *p++ = v;
    }
    return dst;
}

void *
memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) {
        *d++ = *s++;
    }
    return dst;
}
#endif

static void
s1_zero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    while (n--) {
        *p++ = 0U;
    }
}

static size_t
s1_strnlen(const char *s, size_t max_len)
{
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (n < max_len && s[n] != '\0') {
        n++;
    }
    return n;
}

static size_t
s1_strlen(const char *s)
{
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static int
s1_strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

static int
s1_strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0U; i < n; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
        }
    }
    return 0;
}

static bool
s1_str_contains(const char *haystack, const char *needle)
{
    size_t nlen = s1_strlen(needle);
    if (nlen == 0U) {
        return true;
    }
    if (haystack == NULL) {
        return false;
    }
    for (size_t i = 0U; haystack[i] != '\0'; i++) {
        if (s1_strncmp(haystack + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static void
s1_strlcpy(char *dst, const char *src, size_t dst_size)
{
    if (dst == NULL || dst_size == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0U;
    while (i + 1U < dst_size && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Search a NUL-separated DT compatible stringlist for a substring match. */
static bool
s1_compat_list_has(const uint8_t *prop, uint32_t prop_len, const char *sub)
{
    uint32_t off = 0U;
    while (off < prop_len) {
        const char *s = (const char *)(prop + off);
        uint32_t max_rem = prop_len - off;
        uint32_t slen = (uint32_t)s1_strnlen(s, max_rem);
        if (slen == 0U) {
            off++;
            continue;
        }
        /* Temporary NUL-terminated copy to safely inspect non-terminated tail. */
        char tmp[MEIZU_COMPAT_MAX];
        uint32_t copy_len = (slen < (MEIZU_COMPAT_MAX - 1U))
                                ? slen
                                : (MEIZU_COMPAT_MAX - 1U);
        for (uint32_t i = 0U; i < copy_len; i++) {
            tmp[i] = s[i];
        }
        tmp[copy_len] = '\0';
        if (s1_str_contains(tmp, sub)) {
            return true;
        }
        off += slen + 1U;
    }
    return false;
}

static void
s1_copy_first_str(char *dst, size_t dst_size, const uint8_t *prop, uint32_t len)
{
    if (dst_size == 0U) {
        return;
    }
    uint32_t n = (uint32_t)s1_strnlen((const char *)prop, len);
    if (n >= dst_size) {
        n = (uint32_t)(dst_size - 1U);
    }
    for (uint32_t i = 0U; i < n; i++) {
        dst[i] = (char)prop[i];
    }
    dst[n] = '\0';
}

static inline uint32_t
rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | ((uint32_t)p[3]);
}

static inline uint64_t
rd_be64(const uint8_t *p)
{
    return ((uint64_t)rd_be32(p) << 32) | (uint64_t)rd_be32(p + 4);
}

static inline uint32_t
rd_le32(const uint8_t *p)
{
    return ((uint32_t)p[0])       | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t
rd_le64(const uint8_t *p)
{
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static inline uint64_t
align_up_u64(uint64_t v, uint64_t a)
{
    return (v + a - 1ULL) & ~(a - 1ULL);
}

static inline uint64_t
align_down_u64(uint64_t v, uint64_t a)
{
    return v & ~(a - 1ULL);
}

/* =========================================================================
 * 2. Architecture System Register Readout (AArch64 + Host Test Fallback)
 * ========================================================================= */

static void
s1_read_sysregs(struct meizu_sysregs *r)
{
    s1_zero(r, sizeof(*r));
#if defined(__aarch64__) && !defined(MEIZU_STAGE1_HOST_TEST)
    uint64_t el = 0U;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    r->current_el = (el >> 2) & 3ULL;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(r->mpidr_el1));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(r->cntfrq_el0));
    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(r->cntpct_el0));
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(r->cntvct_el0));
    if (r->current_el == 2ULL) {
        __asm__ volatile("mrs %0, sctlr_el2" : "=r"(r->sctlr));
    } else {
        __asm__ volatile("mrs %0, sctlr_el1" : "=r"(r->sctlr));
    }
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(r->id_aa64mmfr0));
    __asm__ volatile("mrs %0, id_aa64isar0_el1" : "=r"(r->id_aa64isar0));
#else
    /* Deterministic synthetic values for host unit testing. */
    r->current_el    = 1ULL;
    r->mpidr_el1     = 0x80000000ULL | (uint64_t)mtk_cpu_mpidr[mtk_core_order[0]];
    r->cntfrq_el0    = MTK_ARCH_TIMER_FREQ_HZ;
    r->cntpct_el0    = 13000000ULL;
    r->cntvct_el0    = 13000000ULL;
    r->sctlr         = 0x00C50838ULL;
    r->id_aa64mmfr0  = 0x0000000000001122ULL;
    r->id_aa64isar0  = 0x0000000000011120ULL;
#endif
}

/* =========================================================================
 * 3. RAM plog Ring Buffer (Android / TWRP ramoops "DBGC" Compatible)
 * ========================================================================= */

static uint8_t s1_fallback_plog_buf[MEIZU_FALLBACK_PLOG_SIZE]
    __attribute__((aligned(8)));

static void
plog_reset_hdr(struct meizu_plog *plog)
{
    volatile struct meizu_ramoops_hdr *hdr =
        (volatile struct meizu_ramoops_hdr *)plog->base;
    hdr->sig   = MEIZU_RAMOOPS_SIG;
    hdr->start = 0U;
    hdr->size  = 0U;
    mtk_dsb_sy();
}

void
meizu_plog_init(struct meizu_plog *plog, uintptr_t base,
                uint32_t total_size, bool from_dtb)
{
    s1_zero(plog, sizeof(*plog));
    if (base == 0U || total_size <= (uint32_t)sizeof(struct meizu_ramoops_hdr) + 16U) {
        base       = (uintptr_t)s1_fallback_plog_buf;
        total_size = MEIZU_FALLBACK_PLOG_SIZE;
        from_dtb   = false;
    }
    plog->base       = base;
    plog->total_size = total_size;
    plog->cap        = total_size - (uint32_t)sizeof(struct meizu_ramoops_hdr);
    plog->from_dtb   = from_dtb;

    volatile struct meizu_ramoops_hdr *hdr =
        (volatile struct meizu_ramoops_hdr *)plog->base;
    if (hdr->sig != MEIZU_RAMOOPS_SIG ||
        hdr->start >= plog->cap ||
        hdr->size > plog->cap) {
        plog_reset_hdr(plog);
    }
}

void
meizu_plog_putc(struct meizu_plog *plog, char c)
{
    if (plog == NULL || plog->base == 0U || plog->cap == 0U) {
        return;
    }
    volatile struct meizu_ramoops_hdr *hdr =
        (volatile struct meizu_ramoops_hdr *)plog->base;
    volatile uint8_t *data =
        (volatile uint8_t *)(plog->base + sizeof(struct meizu_ramoops_hdr));

    uint32_t at   = hdr->start;
    uint32_t size = hdr->size;
    if (hdr->sig != MEIZU_RAMOOPS_SIG || at >= plog->cap || size > plog->cap) {
        plog_reset_hdr(plog);
        at   = 0U;
        size = 0U;
    }

    data[at] = (uint8_t)c;
    at++;
    if (at >= plog->cap) {
        at = 0U;
    }
    if (size < plog->cap) {
        size++;
    }
    hdr->start = at;
    hdr->size  = size;
}

void
meizu_plog_puts(struct meizu_plog *plog, const char *s)
{
    if (s == NULL) {
        return;
    }
    while (*s != '\0') {
        meizu_plog_putc(plog, *s++);
    }
}

/* =========================================================================
 * 4. Bounded UART0 + Unified Logger (UART0 + RAM plog)
 * ========================================================================= */

#define S1_UART_TX_TIMEOUT 20000U

static void
s1_uart_putc_bounded(uintptr_t uart_base, char c)
{
    if (uart_base == 0U) {
        return;
    }
    if (c == '\n') {
        uint32_t t = S1_UART_TX_TIMEOUT;
        while (!mtk_uart_tx_ready(uart_base) && --t != 0U) {
        }
        if (t != 0U) {
            mtk_mmio_w32(uart_base, MTK_UART_THR, (uint32_t)'\r');
        }
    }
    uint32_t t = S1_UART_TX_TIMEOUT;
    while (!mtk_uart_tx_ready(uart_base) && --t != 0U) {
    }
    if (t != 0U) {
        mtk_mmio_w32(uart_base, MTK_UART_THR, (uint32_t)(uint8_t)c);
    }
}

struct s1_log_sink {
    uintptr_t          uart_base;
    struct meizu_plog *plog;
};

static void
log_putc(const struct s1_log_sink *sink, char c)
{
    if (sink->plog != NULL) {
        meizu_plog_putc(sink->plog, c);
    }
    if (sink->uart_base != 0U) {
        s1_uart_putc_bounded(sink->uart_base, c);
    }
}

static void
log_puts(const struct s1_log_sink *sink, const char *s)
{
    if (s == NULL) {
        return;
    }
    while (*s != '\0') {
        log_putc(sink, *s++);
    }
}

static void
log_hex(const struct s1_log_sink *sink, uint64_t val, int digits)
{
    static const char hex[] = "0123456789abcdef";
    log_puts(sink, "0x");
    for (int i = (digits - 1) * 4; i >= 0; i -= 4) {
        log_putc(sink, hex[(val >> (unsigned)i) & 0xFU]);
    }
}

static void
log_dec(const struct s1_log_sink *sink, uint64_t val)
{
    char buf[24];
    int n = 0;
    do {
        buf[n++] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    } while (val != 0ULL && n < 23);
    while (n > 0) {
        log_putc(sink, buf[--n]);
    }
}

/* =========================================================================
 * 5. Bounds-Checked Flattened Device Tree (FDT / DTB) Parser
 * ========================================================================= */

#define FDT_MAX_DEPTH 16

struct fdt_node_frame {
    char     name[48];
    uint32_t addr_cells;
    uint32_t size_cells;
    uint32_t child_addr_cells;
    uint32_t child_size_cells;

    /* Deferred per-node property scratch (evaluated at FDT_END_NODE). */
    bool     is_memory;
    bool     is_chosen;
    bool     is_rsv_child;
    bool     is_cpu;
    bool     is_simplefb;
    bool     is_ramoops;
    bool     is_gic;
    bool     is_sysirq;
    bool     is_uart;
    bool     is_wdt;
    bool     is_pmic;

    char     compat[MEIZU_COMPAT_MAX];
    uint32_t reg_count;
    uint64_t reg_base[4];
    uint64_t reg_size[4];
    uint32_t irq_type;
    uint32_t irq_num;
    uint32_t irq_flags;
    bool     has_irq;
    uint32_t clock_hz;

    /* simplefb / ramoops scratch */
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    char     format[32];
    uint32_t record_size;
    uint32_t console_size;
    uint32_t pmsg_size;

    /* videolfb scratch */
    uint32_t vfb_base_l;
    uint32_t vfb_base_h;
    bool     has_vfb_l;
};

static uint32_t
fdt_parse_reg_pairs(const uint8_t *prop, uint32_t len,
                    uint32_t addr_cells, uint32_t size_cells,
                    uint64_t *bases, uint64_t *sizes, uint32_t max_pairs)
{
    if (addr_cells == 0U || addr_cells > 2U || size_cells > 2U) {
        return 0U;
    }
    uint32_t entry_bytes = (addr_cells + size_cells) * 4U;
    if (entry_bytes == 0U) {
        return 0U;
    }
    uint32_t count = 0U;
    for (uint32_t off = 0U; off + entry_bytes <= len && count < max_pairs;
         off += entry_bytes) {
        uint64_t b = (addr_cells == 2U) ? rd_be64(prop + off)
                                        : (uint64_t)rd_be32(prop + off);
        uint64_t s = 0ULL;
        if (size_cells == 2U) {
            s = rd_be64(prop + off + addr_cells * 4U);
        } else if (size_cells == 1U) {
            s = (uint64_t)rd_be32(prop + off + addr_cells * 4U);
        }
        bases[count] = b;
        sizes[count] = s;
        count++;
    }
    return count;
}

static void
fdt_commit_node(const struct fdt_node_frame *f, struct meizu_fdt_info *out)
{
    if (f->is_memory && f->reg_count > 0U) {
        for (uint32_t i = 0U; i < f->reg_count && out->mem_count < MEIZU_MAX_MEM_REGIONS; i++) {
            if (f->reg_size[i] == 0ULL) {
                continue;
            }
            out->mem[out->mem_count].base = f->reg_base[i];
            out->mem[out->mem_count].size = f->reg_size[i];
            out->total_ram_bytes += f->reg_size[i];
            out->mem_count++;
        }
    }

    if (f->is_rsv_child && f->reg_count > 0U) {
        if (out->rsv_count < MEIZU_MAX_RSV_REGIONS && f->reg_size[0] != 0ULL) {
            out->rsv[out->rsv_count].base = f->reg_base[0];
            out->rsv[out->rsv_count].size = f->reg_size[0];
            out->rsv_count++;
        }
        if (f->is_ramoops && f->reg_size[0] != 0ULL) {
            out->has_ramoops          = true;
            out->ramoops_base         = f->reg_base[0];
            out->ramoops_size         = f->reg_size[0];
            out->ramoops_record_size  = f->record_size;
            out->ramoops_console_size = f->console_size;
            out->ramoops_pmsg_size    = f->pmsg_size;
        }
    }

    if (f->is_chosen && f->has_vfb_l) {
        out->has_videolfb  = true;
        out->videolfb_base = ((uint64_t)f->vfb_base_h << 32) | (uint64_t)f->vfb_base_l;
    }

    if (f->is_simplefb && f->reg_count > 0U && f->reg_base[0] != 0ULL) {
        out->has_simplefb    = true;
        out->simplefb_base   = f->reg_base[0];
        out->simplefb_size   = f->reg_size[0];
        out->simplefb_width  = f->width;
        out->simplefb_height = f->height;
        out->simplefb_stride = f->stride;
        s1_strlcpy(out->simplefb_format, f->format, sizeof(out->simplefb_format));
    }

    if (f->is_gic && f->reg_count > 0U && !out->has_gic) {
        out->has_gic       = true;
        out->gic_reg0_base = f->reg_base[0];
        out->gic_reg0_size = f->reg_size[0];
        if (f->reg_count > 1U) {
            out->gic_reg1_base = f->reg_base[1];
            out->gic_reg1_size = f->reg_size[1];
        }
        s1_strlcpy(out->gic_compat, f->compat, sizeof(out->gic_compat));
    }

    if (f->is_sysirq && f->reg_count > 0U && !out->has_sysirq) {
        out->has_sysirq        = true;
        out->sysirq_bank0_base = f->reg_base[0];
        out->sysirq_bank0_size = f->reg_size[0];
        if (f->reg_count > 1U) {
            out->sysirq_bank1_base = f->reg_base[1];
            out->sysirq_bank1_size = f->reg_size[1];
        }
    }

    if (f->is_uart && f->reg_count > 0U) {
        /* Prefer UART0 at MTK_UART0_BASE (0x11002000), or take first UART. */
        if (!out->has_uart || f->reg_base[0] == MTK_UART0_BASE) {
            out->has_uart       = true;
            out->uart_base      = f->reg_base[0];
            out->uart_clock_hz  = f->clock_hz;
            if (f->has_irq) {
                out->uart_spi       = f->irq_num;
                out->uart_irq_flags = f->irq_flags;
            }
            s1_strlcpy(out->uart_compat, f->compat, sizeof(out->uart_compat));
        }
    }

    if (f->is_wdt && f->reg_count > 0U && !out->has_wdt) {
        out->has_wdt  = true;
        out->wdt_base = f->reg_base[0];
    }

    if (f->is_pmic && !out->has_pmic) {
        out->has_pmic = true;
        if (f->reg_count > 0U) {
            out->pwrap_base = f->reg_base[0];
        }
        if (f->has_irq) {
            out->pwrap_spi = f->irq_num;
        }
        s1_strlcpy(out->pmic_compat, f->compat, sizeof(out->pmic_compat));
    }

    if (f->is_cpu && f->reg_count > 0U && out->cpu_count < MEIZU_MAX_PROBED_CPUS) {
        out->cpu_mpidr[out->cpu_count++] = f->reg_base[0];
    }
}

bool
meizu_fdt_parse(const void *dtb, uint64_t dtb_pa, struct meizu_fdt_info *out)
{
    s1_zero(out, sizeof(*out));
    out->dtb_pa = dtb_pa;

    if (dtb == NULL) {
        return false;
    }

    const uint8_t *base = (const uint8_t *)dtb;
    if (rd_be32(base + 0U) != MEIZU_FDT_MAGIC) {
        return false;
    }

    uint32_t totalsize       = rd_be32(base + 4U);
    uint32_t off_dt_struct   = rd_be32(base + 8U);
    uint32_t off_dt_strings  = rd_be32(base + 12U);
    uint32_t version         = rd_be32(base + 20U);
    uint32_t size_dt_strings = rd_be32(base + 32U);
    uint32_t size_dt_struct  = rd_be32(base + 36U);

    if (totalsize < 40U || totalsize > (16U * 1024U * 1024U)) {
        return false;
    }
    if (off_dt_struct >= totalsize || off_dt_strings >= totalsize) {
        return false;
    }
    if (size_dt_struct == 0U || size_dt_struct > totalsize - off_dt_struct) {
        return false;
    }
    if (size_dt_strings > totalsize - off_dt_strings) {
        return false;
    }
    if ((off_dt_struct & 3U) != 0U) {
        return false;
    }

    out->totalsize = totalsize;
    out->version   = version;

    static struct fdt_node_frame stack[FDT_MAX_DEPTH];
    int depth = -1;

    uint32_t cur = off_dt_struct;
    uint32_t end = off_dt_struct + size_dt_struct;

    while (cur + 4U <= end) {
        uint32_t tok = rd_be32(base + cur);
        cur += 4U;

        if (tok == MEIZU_FDT_NOP) {
            continue;
        }
        if (tok == MEIZU_FDT_END) {
            out->valid = true;
            return true;
        }
        if (tok == MEIZU_FDT_BEGIN_NODE) {
            const char *name = (const char *)(base + cur);
            uint32_t rem = end - cur;
            uint32_t nlen = (uint32_t)s1_strnlen(name, rem);
            if (nlen == rem) {
                return false; /* Unterminated node name */
            }
            cur += (nlen + 1U + 3U) & ~3U;
            if (cur > end) {
                return false;
            }

            depth++;
            if (depth < FDT_MAX_DEPTH) {
                struct fdt_node_frame *f = &stack[depth];
                s1_zero(f, sizeof(*f));
                s1_strlcpy(f->name, name, sizeof(f->name));
                if (depth == 0) {
                    f->addr_cells       = 2U;
                    f->size_cells       = 2U;
                    f->child_addr_cells = 2U;
                    f->child_size_cells = 2U;
                } else {
                    f->addr_cells       = stack[depth - 1].child_addr_cells;
                    f->size_cells       = stack[depth - 1].child_size_cells;
                    f->child_addr_cells = f->addr_cells;
                    f->child_size_cells = f->size_cells;
                }

                /* Classify well-known nodes by path/name. */
                if (depth == 1 && (s1_strcmp(f->name, "memory") == 0 ||
                                   s1_strncmp(f->name, "memory@", 7U) == 0)) {
                    f->is_memory = true;
                }
                if (depth == 1 && s1_strcmp(f->name, "chosen") == 0) {
                    f->is_chosen = true;
                }
                if (depth == 2 && s1_strcmp(stack[1].name, "reserved-memory") == 0) {
                    f->is_rsv_child = true;
                    if (s1_str_contains(f->name, "ramoops")) {
                        f->is_ramoops = true;
                    }
                }
                if (depth == 2 && s1_strcmp(stack[1].name, "cpus") == 0 &&
                    s1_strncmp(f->name, "cpu@", 4U) == 0) {
                    f->is_cpu = true;
                }
            }
            continue;
        }
        if (tok == MEIZU_FDT_END_NODE) {
            if (depth < 0) {
                return false;
            }
            if (depth < FDT_MAX_DEPTH) {
                fdt_commit_node(&stack[depth], out);
            }
            depth--;
            continue;
        }
        if (tok == MEIZU_FDT_PROP) {
            if (cur + 8U > end) {
                return false;
            }
            uint32_t plen    = rd_be32(base + cur);
            uint32_t nameoff = rd_be32(base + cur + 4U);
            cur += 8U;

            uint32_t padded = (plen + 3U) & ~3U;
            if (padded < plen || plen > end - cur || padded > end - cur) {
                return false;
            }
            if (nameoff >= size_dt_strings) {
                return false;
            }

            const char *pname = (const char *)(base + off_dt_strings + nameoff);
            uint32_t srem = size_dt_strings - nameoff;
            if (s1_strnlen(pname, srem) == srem) {
                return false; /* Unterminated property name */
            }
            const uint8_t *pval = base + cur;
            cur += padded;

            if (depth < 0 || depth >= FDT_MAX_DEPTH) {
                continue;
            }
            struct fdt_node_frame *f = &stack[depth];

            if (s1_strcmp(pname, "#address-cells") == 0 && plen >= 4U) {
                f->child_addr_cells = rd_be32(pval);
            } else if (s1_strcmp(pname, "#size-cells") == 0 && plen >= 4U) {
                f->child_size_cells = rd_be32(pval);
            } else if (s1_strcmp(pname, "device_type") == 0) {
                if (s1_compat_list_has(pval, plen, "memory")) {
                    f->is_memory = true;
                } else if (s1_compat_list_has(pval, plen, "cpu")) {
                    f->is_cpu = true;
                }
            } else if (s1_strcmp(pname, "compatible") == 0) {
                s1_copy_first_str(f->compat, sizeof(f->compat), pval, plen);
                if (s1_compat_list_has(pval, plen, "simple-framebuffer")) {
                    f->is_simplefb = true;
                }
                if (s1_compat_list_has(pval, plen, "ramoops")) {
                    f->is_ramoops = true;
                }
                if (s1_compat_list_has(pval, plen, "arm,gic-v3") ||
                    s1_compat_list_has(pval, plen, "arm,gic-400") ||
                    s1_compat_list_has(pval, plen, "arm,cortex-a15-gic")) {
                    f->is_gic = true;
                }
                if (s1_compat_list_has(pval, plen, "sysirq") ||
                    s1_compat_list_has(pval, plen, "intpol")) {
                    f->is_sysirq = true;
                }
                if (s1_compat_list_has(pval, plen, "mt6577-uart") ||
                    s1_compat_list_has(pval, plen, "mt6797-uart") ||
                    s1_compat_list_has(pval, plen, "mt6757-uart")) {
                    f->is_uart = true;
                }
                if (s1_compat_list_has(pval, plen, "mt6589-wdt") ||
                    s1_compat_list_has(pval, plen, "mt6797-wdt") ||
                    s1_compat_list_has(pval, plen, "mt6757-wdt") ||
                    s1_compat_list_has(pval, plen, "toprgu")) {
                    f->is_wdt = true;
                }
                if (s1_compat_list_has(pval, plen, "pwrap") ||
                    s1_compat_list_has(pval, plen, "mt6351") ||
                    s1_compat_list_has(pval, plen, "mt6355")) {
                    f->is_pmic = true;
                }
            } else if (s1_strcmp(pname, "reg") == 0) {
                f->reg_count = fdt_parse_reg_pairs(pval, plen,
                                                   f->addr_cells, f->size_cells,
                                                   f->reg_base, f->reg_size, 4U);
            } else if (s1_strcmp(pname, "interrupts") == 0 && plen >= 12U) {
                f->irq_type  = rd_be32(pval + 0U);
                f->irq_num   = rd_be32(pval + 4U);
                f->irq_flags = rd_be32(pval + 8U);
                f->has_irq   = true;
            } else if (s1_strcmp(pname, "clock-frequency") == 0 && plen >= 4U) {
                f->clock_hz = rd_be32(pval);
            } else if (f->is_chosen) {
                if (s1_strcmp(pname, "bootargs") == 0) {
                    s1_copy_first_str(out->bootargs, sizeof(out->bootargs), pval, plen);
                    out->has_bootargs = true;
                } else if (s1_strcmp(pname, "atag,videolfb-fb_base_l") == 0 && plen >= 4U) {
                    f->vfb_base_l = rd_be32(pval);
                    f->has_vfb_l  = true;
                } else if (s1_strcmp(pname, "atag,videolfb-fb_base_h") == 0 && plen >= 4U) {
                    f->vfb_base_h = rd_be32(pval);
                } else if (s1_strcmp(pname, "atag,videolfb-vramSize") == 0 && plen >= 4U) {
                    out->videolfb_size = rd_be32(pval);
                } else if (s1_strcmp(pname, "atag,videolfb-fps") == 0 && plen >= 4U) {
                    out->videolfb_fps = rd_be32(pval);
                } else if (s1_strcmp(pname, "atag,videolfb-lcmname") == 0) {
                    s1_copy_first_str(out->videolfb_lcm, sizeof(out->videolfb_lcm),
                                      pval, plen);
                }
            } else {
                if (s1_strcmp(pname, "width") == 0 && plen >= 4U) {
                    f->width = rd_be32(pval);
                } else if (s1_strcmp(pname, "height") == 0 && plen >= 4U) {
                    f->height = rd_be32(pval);
                } else if (s1_strcmp(pname, "stride") == 0 && plen >= 4U) {
                    f->stride = rd_be32(pval);
                } else if (s1_strcmp(pname, "format") == 0) {
                    s1_copy_first_str(f->format, sizeof(f->format), pval, plen);
                } else if (s1_strcmp(pname, "record-size") == 0 && plen >= 4U) {
                    f->record_size = rd_be32(pval);
                } else if (s1_strcmp(pname, "console-size") == 0 && plen >= 4U) {
                    f->console_size = rd_be32(pval);
                } else if (s1_strcmp(pname, "pmsg-size") == 0 && plen >= 4U) {
                    f->pmsg_size = rd_be32(pval);
                }
            }
            continue;
        }
        return false; /* Unknown FDT token */
    }
    return false;
}

/* =========================================================================
 * 6. Compact 8x8 Bitmap Font (ASCII 0x20..0x7E) & Framebuffer Renderer
 * ========================================================================= */

/* Crisp 8x8 monochrome glyphs (row-major, bit 7 = leftmost pixel). */
static const uint8_t s1_font8x8[96][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, /* '!' */
    {0x6C,0x6C,0x48,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, /* '#' */
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* '$' */
    {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, /* '%' */
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* '&' */
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* '\'' */
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* '(' */
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* ')' */
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* '*' */
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* ',' */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* '.' */
    {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, /* '/' */
    {0x7C,0xC6,0xCE,0xDE,0xF6,0xE6,0x7C,0x00}, /* '0' */
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* '1' */
    {0x7C,0xC6,0x06,0x1C,0x30,0x60,0xFE,0x00}, /* '2' */
    {0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0x00}, /* '3' */
    {0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x0C,0x00}, /* '4' */
    {0xFE,0xC0,0xFC,0x06,0x06,0xC6,0x7C,0x00}, /* '5' */
    {0x38,0x60,0xC0,0xFC,0xC6,0xC6,0x7C,0x00}, /* '6' */
    {0xFE,0xC6,0x0C,0x18,0x30,0x30,0x30,0x00}, /* '7' */
    {0x7C,0xC6,0xC6,0x7C,0xC6,0xC6,0x7C,0x00}, /* '8' */
    {0x7C,0xC6,0xC6,0x7E,0x06,0x0C,0x78,0x00}, /* '9' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}, /* ':' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x30,0x00}, /* ';' */
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, /* '<' */
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, /* '=' */
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, /* '>' */
    {0x7C,0xC6,0x0C,0x18,0x18,0x00,0x18,0x00}, /* '?' */
    {0x7C,0xC6,0xDE,0xDE,0xDE,0xC0,0x78,0x00}, /* '@' */
    {0x38,0x6C,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, /* 'A' */
    {0xFC,0x66,0x66,0x7C,0x66,0x66,0xFC,0x00}, /* 'B' */
    {0x3C,0x66,0xC0,0xC0,0xC0,0x66,0x3C,0x00}, /* 'C' */
    {0xF8,0x6C,0x66,0x66,0x66,0x6C,0xF8,0x00}, /* 'D' */
    {0xFE,0x62,0x68,0x78,0x68,0x62,0xFE,0x00}, /* 'E' */
    {0xFE,0x62,0x68,0x78,0x68,0x60,0xF0,0x00}, /* 'F' */
    {0x3C,0x66,0xC0,0xC0,0xCE,0x66,0x3E,0x00}, /* 'G' */
    {0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, /* 'H' */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'I' */
    {0x1E,0x0C,0x0C,0x0C,0xCC,0xCC,0x78,0x00}, /* 'J' */
    {0xE6,0x66,0x6C,0x78,0x6C,0x66,0xE6,0x00}, /* 'K' */
    {0xF0,0x60,0x60,0x60,0x62,0x66,0xFE,0x00}, /* 'L' */
    {0xC6,0xEE,0xFE,0xFE,0xD6,0xC6,0xC6,0x00}, /* 'M' */
    {0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00}, /* 'N' */
    {0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* 'O' */
    {0xFC,0x66,0x66,0x7C,0x60,0x60,0xF0,0x00}, /* 'P' */
    {0x7C,0xC6,0xC6,0xC6,0xD6,0xDE,0x7C,0x0E}, /* 'Q' */
    {0xFC,0x66,0x66,0x7C,0x6C,0x66,0xE6,0x00}, /* 'R' */
    {0x7C,0xC6,0x60,0x38,0x0C,0xC6,0x7C,0x00}, /* 'S' */
    {0x7E,0x5A,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'T' */
    {0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* 'U' */
    {0xC6,0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x00}, /* 'V' */
    {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, /* 'W' */
    {0xC6,0xC6,0x6C,0x38,0x6C,0xC6,0xC6,0x00}, /* 'X' */
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x3C,0x00}, /* 'Y' */
    {0xFE,0xC6,0x8C,0x18,0x32,0x66,0xFE,0x00}, /* 'Z' */
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* '[' */
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, /* '\\' */
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* ']' */
    {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, /* '_' */
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* '`' */
    {0x00,0x00,0x78,0x0C,0x7C,0xCC,0x76,0x00}, /* 'a' */
    {0xE0,0x60,0x7C,0x66,0x66,0x66,0xDC,0x00}, /* 'b' */
    {0x00,0x00,0x7C,0xC6,0xC0,0xC6,0x7C,0x00}, /* 'c' */
    {0x1C,0x0C,0x7C,0xCC,0xCC,0xCC,0x76,0x00}, /* 'd' */
    {0x00,0x00,0x7C,0xC6,0xFE,0xC0,0x7C,0x00}, /* 'e' */
    {0x38,0x6C,0x60,0xF8,0x60,0x60,0xF0,0x00}, /* 'f' */
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0xF8}, /* 'g' */
    {0xE0,0x60,0x6C,0x76,0x66,0x66,0xE6,0x00}, /* 'h' */
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* 'i' */
    {0x06,0x00,0x0E,0x06,0x06,0x66,0x66,0x3C}, /* 'j' */
    {0xE0,0x60,0x66,0x6C,0x78,0x6C,0xE6,0x00}, /* 'k' */
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'l' */
    {0x00,0x00,0xEC,0xFE,0xD6,0xD6,0xC6,0x00}, /* 'm' */
    {0x00,0x00,0xDC,0x66,0x66,0x66,0x66,0x00}, /* 'n' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0x00}, /* 'o' */
    {0x00,0x00,0xDC,0x66,0x66,0x7C,0x60,0xF0}, /* 'p' */
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0x1E}, /* 'q' */
    {0x00,0x00,0xDC,0x76,0x60,0x60,0xF0,0x00}, /* 'r' */
    {0x00,0x00,0x7C,0xC0,0x7C,0x06,0xFC,0x00}, /* 's' */
    {0x30,0x30,0xFC,0x30,0x30,0x36,0x1C,0x00}, /* 't' */
    {0x00,0x00,0xCC,0xCC,0xCC,0xCC,0x76,0x00}, /* 'u' */
    {0x00,0x00,0xC6,0xC6,0xC6,0x6C,0x38,0x00}, /* 'v' */
    {0x00,0x00,0xC6,0xD6,0xD6,0xFE,0x6C,0x00}, /* 'w' */
    {0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00}, /* 'x' */
    {0x00,0x00,0xC6,0xC6,0xC6,0x7E,0x06,0x7C}, /* 'y' */
    {0x00,0x00,0xFE,0x8C,0x18,0x32,0xFE,0x00}, /* 'z' */
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* '{' */
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, /* '|' */
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* '}' */
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}, /* '~' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}  /* DEL */
};

static void
fb_fill_rect(const struct meizu_fb_state *fb, uint32_t x, uint32_t y,
             uint32_t w, uint32_t h, uint32_t rgb)
{
    if (!fb->active || fb->base == 0U) {
        return;
    }
    if (x >= fb->width || y >= fb->height) {
        return;
    }
    uint32_t x1 = (x + w > fb->width) ? fb->width : (x + w);
    uint32_t y1 = (y + h > fb->height) ? fb->height : (y + h);
    for (uint32_t py = y; py < y1; py++) {
        for (uint32_t px = x; px < x1; px++) {
            mtk_fb_put_pixel_argb(fb->base, fb->pitch, px, py, rgb);
        }
    }
}

static void
fb_draw_char(const struct meizu_fb_state *fb, uint32_t x, uint32_t y,
             char c, uint32_t scale, uint32_t fg, uint32_t bg)
{
    if (!fb->active || fb->base == 0U || scale == 0U) {
        return;
    }
    uint32_t idx = ((uint8_t)c >= 0x20U && (uint8_t)c <= 0x7FU)
                       ? ((uint32_t)(uint8_t)c - 0x20U)
                       : (uint32_t)('?' - 0x20U);
    const uint8_t *glyph = s1_font8x8[idx];
    for (uint32_t row = 0U; row < 8U; row++) {
        uint8_t bits = glyph[row];
        for (uint32_t col = 0U; col < 8U; col++) {
            uint32_t color = (bits & (0x80U >> col)) ? fg : bg;
            for (uint32_t sy = 0U; sy < scale; sy++) {
                uint32_t py = y + row * scale + sy;
                if (py >= fb->height) {
                    continue;
                }
                for (uint32_t sx = 0U; sx < scale; sx++) {
                    uint32_t px = x + col * scale + sx;
                    if (px < fb->width) {
                        mtk_fb_put_pixel_argb(fb->base, fb->pitch, px, py, color);
                    }
                }
            }
        }
    }
}

struct fb_cursor {
    const struct meizu_fb_state *fb;
    uint32_t x;
    uint32_t y;
    uint32_t margin_x;
    uint32_t scale;
    uint32_t fg;
    uint32_t bg;
};

static void
fb_print(struct fb_cursor *cur, const char *s)
{
    if (s == NULL || !cur->fb->active) {
        return;
    }
    uint32_t step_x = 8U * cur->scale;
    uint32_t step_y = 10U * cur->scale;
    while (*s != '\0') {
        char c = *s++;
        if (c == '\n') {
            cur->x = cur->margin_x;
            cur->y += step_y;
            continue;
        }
        if (cur->x + step_x > cur->fb->width - cur->margin_x) {
            cur->x = cur->margin_x;
            cur->y += step_y;
        }
        if (cur->y + step_y > cur->fb->height) {
            return;
        }
        fb_draw_char(cur->fb, cur->x, cur->y, c, cur->scale, cur->fg, cur->bg);
        cur->x += step_x;
    }
}

static void
fb_print_hex(struct fb_cursor *cur, uint64_t val, int digits)
{
    static const char hex[] = "0123456789abcdef";
    char buf[20];
    int p = 0;
    buf[p++] = '0';
    buf[p++] = 'x';
    for (int i = (digits - 1) * 4; i >= 0 && p < 19; i -= 4) {
        buf[p++] = hex[(val >> (unsigned)i) & 0xFU];
    }
    buf[p] = '\0';
    fb_print(cur, buf);
}

static void
fb_print_dec(struct fb_cursor *cur, uint64_t val)
{
    char rev[24];
    char buf[24];
    int n = 0;
    do {
        rev[n++] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    } while (val != 0ULL && n < 22);
    for (int i = 0; i < n; i++) {
        buf[i] = rev[n - 1 - i];
    }
    buf[n] = '\0';
    fb_print(cur, buf);
}

void
meizu_fb_draw_diagnostic_screen(const struct meizu_stage1_ctx *ctx)
{
    const struct meizu_fb_state *fb = &ctx->fb;
    if (!fb->active || fb->base == 0U || fb->width < 240U || fb->height < 240U) {
        return;
    }

    const uint32_t bg_dark    = 0x0B132BU;
    const uint32_t hdr_blue   = 0x1C2541U;
    const uint32_t accent_cyn = 0x5BC0BEU;
    const uint32_t fg_white   = 0xF8FAFCU;
    const uint32_t fg_green   = 0x4ADE80U;
    const uint32_t fg_amber   = 0xFBBF24U;
    const uint32_t fg_muted   = 0xCBD5E1U;

    /* 1. Clear full framebuffer to high-contrast deep navy. */
    fb_fill_rect(fb, 0U, 0U, fb->width, fb->height, bg_dark);

    /* 2. Top Stage-1 Milestone 0 banner. */
    fb_fill_rect(fb, 0U, 0U, fb->width, 128U, hdr_blue);
    fb_fill_rect(fb, 0U, 124U, fb->width, 4U, accent_cyn);

    struct fb_cursor cur = {
        .fb       = fb,
        .x        = 24U,
        .y        = 24U,
        .margin_x = 24U,
        .scale    = 3U,
        .fg       = fg_white,
        .bg       = hdr_blue,
    };
    fb_print(&cur, "HakiOS Stage-1 mtkloader [M0]\n");
    cur.scale = 2U;
    cur.fg    = accent_cyn;
    fb_print(&cur, "Target: Meizu ");
    fb_print(&cur, MTK_BOARD_NAME);
    fb_print(&cur, " (");
    fb_print(&cur, MTK_SOC_NAME);
    fb_print(&cur, ")  BROM=");
    fb_print_hex(&cur, MTK_BROM_HW_CODE, 4);
    fb_print(&cur, "\n");

    /* 3. Six crisp SMPTE-style color verification bars (RGB/CMY + White). */
    static const struct {
        uint32_t    rgb;
        const char *label;
        uint32_t    text_rgb;
    } bars[6] = {
        { 0xE11D48U, "RED",     0xFFFFFFU },
        { 0x16A34AU, "GREEN",   0xFFFFFFU },
        { 0x2563EBU, "BLUE",    0xFFFFFFU },
        { 0x06B6D4U, "CYAN",    0x000000U },
        { 0xC026D3U, "MAGENTA", 0xFFFFFFU },
        { 0xF8FAFCU, "WHITE",   0x000000U },
    };

    uint32_t bar_y = 148U;
    uint32_t bar_h = 76U;
    uint32_t bar_w = fb->width / 6U;
    for (uint32_t i = 0U; i < 6U; i++) {
        uint32_t bx = i * bar_w;
        uint32_t bw = (i == 5U) ? (fb->width - bx) : bar_w;
        fb_fill_rect(fb, bx, bar_y, bw, bar_h, bars[i].rgb);
        struct fb_cursor bc = {
            .fb       = fb,
            .x        = bx + 10U,
            .y        = bar_y + 28U,
            .margin_x = bx + 4U,
            .scale    = 2U,
            .fg       = bars[i].text_rgb,
            .bg       = bars[i].rgb,
        };
        fb_print(&bc, bars[i].label);
    }

    /* 4. Live hardware & DTB status readout. */
    cur.x        = 24U;
    cur.y        = bar_y + bar_h + 28U;
    cur.margin_x = 24U;
    cur.scale    = 2U;
    cur.bg       = bg_dark;

    cur.fg = fg_green;
    fb_print(&cur, "[CPU / SYSREGS]\n");
    cur.fg = fg_white;
    fb_print(&cur, "  CurrentEL = EL");
    fb_print_dec(&cur, ctx->sysregs.current_el);
    fb_print(&cur, "   MPIDR = ");
    fb_print_hex(&cur, ctx->sysregs.mpidr_el1, 8);
    fb_print(&cur, "\n  CNTFRQ    = ");
    fb_print_dec(&cur, ctx->sysregs.cntfrq_el0);
    fb_print(&cur, " Hz   SCTLR = ");
    fb_print_hex(&cur, ctx->sysregs.sctlr, 8);
    fb_print(&cur, "\n  MMFR0     = ");
    fb_print_hex(&cur, ctx->sysregs.id_aa64mmfr0, 16);
    fb_print(&cur, "\n  ISAR0     = ");
    fb_print_hex(&cur, ctx->sysregs.id_aa64isar0, 16);
    fb_print(&cur, "\n\n");

    cur.fg = fg_green;
    fb_print(&cur, "[TOPRGU WATCHDOG]\n");
    cur.fg = ctx->wdt_disarmed ? fg_white : fg_amber;
    fb_print(&cur, "  WDT_BASE  = ");
    fb_print_hex(&cur, (uint64_t)ctx->wdt_base, 8);
    fb_print(&cur, ctx->wdt_disarmed ? "  STATE=DISARMED\n" : "  STATE=CHECK!\n");
    fb_print(&cur, "  STA_PRE   = ");
    fb_print_hex(&cur, ctx->wdt_status_before, 8);
    fb_print(&cur, "  MODE_POST = ");
    fb_print_hex(&cur, ctx->wdt_mode_after, 8);
    fb_print(&cur, "\n\n");

    cur.fg = fg_green;
    fb_print(&cur, "[DTB / MEMORY / PLOG]\n");
    cur.fg = fg_white;
    fb_print(&cur, "  DTB PA    = ");
    fb_print_hex(&cur, ctx->fdt.dtb_pa, 8);
    fb_print(&cur, "  SIZE=");
    fb_print_dec(&cur, ctx->fdt.totalsize);
    fb_print(&cur, ctx->fdt.valid ? " B (OK)\n" : " B (INVALID)\n");
    fb_print(&cur, "  RAM TOTAL = ");
    fb_print_dec(&cur, ctx->fdt.total_ram_bytes / (1024ULL * 1024ULL));
    fb_print(&cur, " MiB (");
    fb_print_dec(&cur, ctx->fdt.mem_count);
    fb_print(&cur, " bank(s), ");
    fb_print_dec(&cur, ctx->fdt.rsv_count);
    fb_print(&cur, " rsv)\n");
    fb_print(&cur, "  PLOG RING = ");
    fb_print_hex(&cur, (uint64_t)ctx->plog.base, 8);
    fb_print(&cur, " cap=");
    fb_print_dec(&cur, ctx->plog.cap);
    fb_print(&cur, ctx->plog.from_dtb ? " (ramoops)\n" : " (bss)\n");
    fb_print(&cur, "  FB        = ");
    fb_print_hex(&cur, fb->pa, 8);
    fb_print(&cur, " ");
    fb_print_dec(&cur, fb->width);
    fb_print(&cur, "x");
    fb_print_dec(&cur, fb->height);
    fb_print(&cur, " pitch=");
    fb_print_dec(&cur, fb->pitch);
    fb_print(&cur, " [");
    fb_print(&cur, fb->source != NULL ? fb->source : "none");
    fb_print(&cur, "]\n  OVL0      = ");
    fb_print(&cur, fb->ovl0_cleared ? "ORANGE-STATE CLEARED (L0 ONLY)\n\n"
                                    : "READ-ONLY\n\n");

    cur.fg = fg_green;
    fb_print(&cur, "[DTB HARDWARE PROBE]\n");
    cur.fg = fg_muted;
    fb_print(&cur, "  GIC       = ");
    if (ctx->fdt.has_gic) {
        fb_print(&cur, ctx->fdt.gic_compat);
        fb_print(&cur, " ");
        fb_print_hex(&cur, ctx->fdt.gic_reg0_base, 8);
        fb_print(&cur, "/");
        fb_print_hex(&cur, ctx->fdt.gic_reg1_base, 8);
    } else {
        fb_print(&cur, "not found");
    }
    fb_print(&cur, "\n  UART0     = ");
    if (ctx->fdt.has_uart) {
        fb_print_hex(&cur, ctx->fdt.uart_base, 8);
        fb_print(&cur, " SPI=");
        fb_print_dec(&cur, ctx->fdt.uart_spi);
    } else {
        fb_print(&cur, "default ");
        fb_print_hex(&cur, MTK_UART0_BASE, 8);
    }
    fb_print(&cur, "\n  PMIC/PWRP = ");
    if (ctx->fdt.has_pmic) {
        fb_print(&cur, ctx->fdt.pmic_compat);
        fb_print(&cur, " @ ");
        fb_print_hex(&cur, ctx->fdt.pwrap_base, 8);
    } else {
        fb_print(&cur, "not found (no writes)");
    }
    fb_print(&cur, "\n  CPUS      = ");
    fb_print_dec(&cur, ctx->fdt.cpu_count);
    fb_print(&cur, " probed / ");
    fb_print_dec(&cur, MTK_NUM_CPUS);
    fb_print(&cur, " target\n");

    if (ctx->fdt.has_bootargs) {
        fb_print(&cur, "  BOOTARGS  = ");
        char snip[96];
        s1_strlcpy(snip, ctx->fdt.bootargs, sizeof(snip));
        fb_print(&cur, snip);
        fb_print(&cur, "\n");
    }

    fb_print(&cur, "\n");
    cur.fg = ctx->payload.found ? fg_green : fg_amber;
    fb_print(&cur, "[XNUP PAYLOAD HANDOFF]\n");
    cur.fg = fg_white;
    if (ctx->payload.found) {
        fb_print(&cur, "  FOUND: kernel=");
        fb_print_dec(&cur, ctx->payload.kernel_size);
        fb_print(&cur, " B (Mach-O64=");
        fb_print(&cur, ctx->payload.kernel_is_macho64 ? "YES" : "NO");
        fb_print(&cur, ") ramdisk=");
        fb_print_dec(&cur, ctx->payload.ramdisk_size);
        fb_print(&cur, " B\n  XNU WIN   = ");
        fb_print_hex(&cur, ctx->boot_args.physBase, 8);
        fb_print(&cur, " size=");
        fb_print_dec(&cur, ctx->boot_args.memSize / (1024ULL * 1024ULL));
        fb_print(&cur, " MiB\n");
    } else {
        fb_print(&cur, "  NONE (Milestone 0 diagnostic banner mode)\n");
    }
    mtk_dsb_sy();
}

/* =========================================================================
 * 7. XNUP Payload Parser & XNU-8796 Milestone 1 Handoff Stub
 * ========================================================================= */

static void
s1_inspect_macho64(const uint8_t *k, uint32_t ksize, struct meizu_payload_info *pi)
{
    if (k == NULL || ksize < 32U) {
        return;
    }
    if (rd_le32(k + 0U) != MEIZU_MH_MAGIC_64) {
        return;
    }
    pi->kernel_is_macho64 = true;
    uint32_t ncmds      = rd_le32(k + 16U);
    uint32_t sizeofcmds = rd_le32(k + 20U);
    pi->macho_ncmds     = ncmds;

    if (sizeofcmds > ksize - 32U) {
        sizeofcmds = ksize - 32U;
    }

    uint32_t off = 32U;
    uint32_t end = 32U + sizeofcmds;
    uint64_t min_va = UINT64_MAX;
    uint64_t max_va = 0ULL;

    for (uint32_t i = 0U; i < ncmds && off + 8U <= end; i++) {
        uint32_t cmd     = rd_le32(k + off + 0U);
        uint32_t cmdsize = rd_le32(k + off + 4U);
        if (cmdsize < 8U || cmdsize > end - off) {
            break;
        }
        if (cmd == MEIZU_LC_SEGMENT_64 && cmdsize >= 72U) {
            uint64_t vmaddr = rd_le64(k + off + 24U);
            uint64_t vmsize = rd_le64(k + off + 32U);
            if (vmsize != 0ULL) {
                if (vmaddr < min_va) {
                    min_va = vmaddr;
                }
                if (vmaddr + vmsize > max_va) {
                    max_va = vmaddr + vmsize;
                }
            }
            pi->macho_seg_count++;
        } else if (cmd == MEIZU_LC_UNIXTHREAD && cmdsize >= 16U + 33U * 8U) {
            /* ARM_THREAD_STATE64: pc is at offset 32*8 inside thread state (+16). */
            pi->macho_entry_va = rd_le64(k + off + 16U + 32U * 8U);
        }
        off += cmdsize;
    }

    if (min_va != UINT64_MAX) {
        pi->macho_min_va = min_va;
        pi->macho_max_va = max_va;
    }
}

bool
meizu_payload_parse_buf(const uint8_t *buf, uint32_t max_len,
                        struct meizu_payload_info *out)
{
    s1_zero(out, sizeof(*out));
    if (buf == NULL || max_len < 8U) {
        return false;
    }
    uint32_t magic = rd_le32(buf + 0U);
    uint32_t psize = rd_le32(buf + 4U);
    if (magic != MTK_XNUP_MAGIC) {
        return false;
    }
    if (psize > max_len - 8U) {
        return false;
    }

    out->found = true;
    uint32_t off = 8U;
    uint32_t end = 8U + psize;
    while (off + 24U <= end) {
        const uint8_t *e = buf + off;
        if (e[0] == 0U) {
            break;
        }
        char ename[17];
        for (uint32_t i = 0U; i < 16U; i++) {
            ename[i] = (char)e[i];
        }
        ename[16] = '\0';

        uint32_t esize = rd_le32(e + 16U);
        uint32_t data_off = off + 24U;
        if (esize > end - data_off) {
            break;
        }
        if (s1_strcmp(ename, "kernel") == 0) {
            out->kernel      = buf + data_off;
            out->kernel_size = esize;
            s1_inspect_macho64(out->kernel, out->kernel_size, out);
        } else if (s1_strcmp(ename, "ramdisk") == 0) {
            out->ramdisk      = buf + data_off;
            out->ramdisk_size = esize;
        }
        uint32_t aligned = (esize + 15U) & ~15U;
        if (aligned < esize || aligned > end - data_off) {
            break;
        }
        off = data_off + aligned;
    }
    return true;
}

/* Pick the largest 32 MiB-aligned DRAM window free of all DTB reserved holes. */
bool
meizu_select_xnu_window(const struct meizu_fdt_info *fdt,
                        uint64_t *out_phys_base, uint64_t *out_mem_size)
{
    *out_phys_base = 0ULL;
    *out_mem_size  = 0ULL;

    uint64_t best_base = 0ULL;
    uint64_t best_size = 0ULL;

    for (uint32_t i = 0U; i < fdt->mem_count; i++) {
        uint64_t cur_lo = fdt->mem[i].base;
        uint64_t cur_hi = cur_lo + fdt->mem[i].size;
        if (cur_hi <= cur_lo) {
            continue;
        }
        /* Stay above Stage-1 loader + Android Image area (first 64 MiB of DRAM). */
        uint64_t safe_floor = MTK_DRAM_BASE + 0x04000000ULL;
        if (cur_lo < safe_floor && cur_hi > safe_floor) {
            cur_lo = safe_floor;
        }

        /* Carve out any reserved holes overlapping [cur_lo, cur_hi). */
        uint64_t sub_lo[MEIZU_MAX_RSV_REGIONS + 1U];
        uint64_t sub_hi[MEIZU_MAX_RSV_REGIONS + 1U];
        uint32_t nsub = 1U;
        sub_lo[0] = cur_lo;
        sub_hi[0] = cur_hi;

        for (uint32_t r = 0U; r < fdt->rsv_count; r++) {
            uint64_t rlo = fdt->rsv[r].base;
            uint64_t rhi = rlo + fdt->rsv[r].size;
            if (rhi <= rlo) {
                continue;
            }
            for (uint32_t s = 0U; s < nsub; s++) {
                if (rhi <= sub_lo[s] || rlo >= sub_hi[s]) {
                    continue;
                }
                if (rlo <= sub_lo[s] && rhi >= sub_hi[s]) {
                    sub_lo[s] = sub_hi[s];
                } else if (rlo <= sub_lo[s]) {
                    sub_lo[s] = rhi;
                } else if (rhi >= sub_hi[s]) {
                    sub_hi[s] = rlo;
                } else {
                    if (nsub < MEIZU_MAX_RSV_REGIONS + 1U) {
                        sub_lo[nsub] = rhi;
                        sub_hi[nsub] = sub_hi[s];
                        nsub++;
                    }
                    sub_hi[s] = rlo;
                }
            }
        }

        for (uint32_t s = 0U; s < nsub; s++) {
            uint64_t alo = align_up_u64(sub_lo[s], MTK_XNU_BASE_ALIGN);
            uint64_t ahi = align_down_u64(sub_hi[s], MTK_XNU_BASE_ALIGN);
            if (ahi > alo) {
                uint64_t sz = ahi - alo;
                if (sz > MTK_XNU_MAX_MEM_SIZE) {
                    sz = MTK_XNU_MAX_MEM_SIZE;
                }
                if (sz > best_size) {
                    best_base = alo;
                    best_size = sz;
                }
            }
        }
    }

    if (best_size < (128ULL * 1024ULL * 1024ULL)) {
        return false;
    }
    *out_phys_base = best_base;
    *out_mem_size  = best_size;
    return true;
}

bool
meizu_xnu_prepare_handoff(const struct meizu_fdt_info *fdt,
                          const struct meizu_fb_state *fb,
                          const struct meizu_payload_info *pi,
                          struct meizu_boot_args *ba,
                          uint64_t *out_entry_pa)
{
    s1_zero(ba, sizeof(*ba));
    if (out_entry_pa != NULL) {
        *out_entry_pa = 0ULL;
    }

    uint64_t phys_base = 0ULL;
    uint64_t mem_size  = 0ULL;
    if (!meizu_select_xnu_window(fdt, &phys_base, &mem_size)) {
        return false;
    }

    ba->revision        = MTK_BOOT_ARGS_REVISION2;
    ba->version         = MTK_BOOT_ARGS_VERSION2;
    ba->virtBase        = MTK_XNU_VIRT_BASE;
    ba->physBase        = phys_base;
    ba->memSize         = mem_size;
    ba->memSizeActual   = mem_size;
    ba->topOfKernelData = align_up_u64(phys_base + MTK_XNU_LINK_OFFSET + 0x02000000ULL,
                                       MTK_XNU_PAGE_SIZE_VM);

    if (fb != NULL && fb->pa != 0ULL) {
        ba->video.v_baseAddr = fb->pa;
        ba->video.v_display  = 0ULL; /* Milestone 1: -v text console */
        ba->video.v_rowBytes = fb->pitch;
        ba->video.v_width    = fb->width;
        ba->video.v_height   = fb->height;
        ba->video.v_depth    = 32ULL;
    }

    s1_strlcpy(ba->commandLine,
               "debug=0x8 serial=3 -v cpus=1 rd=md0",
               sizeof(ba->commandLine));

    if (pi != NULL && pi->kernel_is_macho64 &&
        pi->macho_entry_va >= MTK_XNU_VIRT_BASE &&
        out_entry_pa != NULL) {
        *out_entry_pa = phys_base + (pi->macho_entry_va - MTK_XNU_VIRT_BASE);
    }
    return true;
}

/* =========================================================================
 * 8. Full Stage-1 Pipeline (WDT -> DTB -> plog -> OVL0/FB -> Report -> XNUP)
 * ========================================================================= */

static void
s1_resolve_ramoops_plog(struct meizu_stage1_ctx *ctx)
{
    if (ctx->plog_override_va != 0U && ctx->plog_override_size > 0U) {
        meizu_plog_init(&ctx->plog, ctx->plog_override_va,
                        ctx->plog_override_size, ctx->fdt.has_ramoops);
        return;
    }

#if !defined(MEIZU_STAGE1_HOST_TEST)
    if (ctx->fdt.has_ramoops && ctx->fdt.ramoops_base >= MTK_DRAM_BASE &&
        ctx->fdt.ramoops_size >= 4096ULL) {
        uint64_t csize = (ctx->fdt.ramoops_console_size >= 4096U)
                             ? (uint64_t)ctx->fdt.ramoops_console_size
                             : 0x10000ULL;
        uint64_t rsize = (uint64_t)ctx->fdt.ramoops_record_size;
        uint64_t coff  = (rsize > 0ULL && rsize + csize <= ctx->fdt.ramoops_size)
                             ? rsize
                             : 0ULL;
        if (coff + csize <= ctx->fdt.ramoops_size) {
            meizu_plog_init(&ctx->plog,
                            (uintptr_t)(ctx->fdt.ramoops_base + coff),
                            (uint32_t)csize, true);
            return;
        }
    }
#endif

    meizu_plog_init(&ctx->plog, 0U, 0U, false);
}

static void
s1_setup_framebuffer(struct meizu_stage1_ctx *ctx)
{
    struct meizu_fb_state *fb = &ctx->fb;
    s1_zero(fb, sizeof(*fb));

    if (ctx->ovl0_base != 0U) {
        fb->ovl0_src_before = mtk_mmio_r32(ctx->ovl0_base, MTK_OVL_SRC_CON);
        fb->ovl0_con_before = mtk_mmio_r32(ctx->ovl0_base, MTK_OVL_L0_CON);
        fb->ovl0_pitch_reg  = mtk_mmio_r32(ctx->ovl0_base, MTK_OVL_L0_PITCH) & 0xFFFFU;
        fb->ovl0_addr_reg   = mtk_mmio_r32(ctx->ovl0_base, MTK_OVL_L0_ADDR);
    }

    if (ctx->fdt.has_simplefb && ctx->fdt.simplefb_base != 0ULL) {
        fb->pa     = ctx->fdt.simplefb_base;
        fb->width  = (ctx->fdt.simplefb_width != 0U) ? ctx->fdt.simplefb_width : MTK_PANEL_W;
        fb->height = (ctx->fdt.simplefb_height != 0U) ? ctx->fdt.simplefb_height : MTK_PANEL_H;
        fb->pitch  = (ctx->fdt.simplefb_stride != 0U)
                         ? ctx->fdt.simplefb_stride
                         : ((fb->width == MTK_PANEL_W) ? MTK_FB_PITCH_BYTES : (fb->width * 4U));
        fb->source = "simple-framebuffer";
    } else if (ctx->fdt.has_videolfb && ctx->fdt.videolfb_base != 0ULL) {
        fb->pa     = ctx->fdt.videolfb_base;
        fb->width  = MTK_PANEL_W;
        fb->height = MTK_PANEL_H;
        fb->pitch  = (fb->ovl0_pitch_reg >= MTK_PANEL_W * 4U &&
                      fb->ovl0_pitch_reg <= MTK_PANEL_W * 8U)
                         ? fb->ovl0_pitch_reg
                         : MTK_FB_PITCH_BYTES;
        fb->source = "atag,videolfb";
    } else if (fb->ovl0_addr_reg >= (uint32_t)MTK_DRAM_BASE &&
               fb->ovl0_addr_reg < 0xF0000000U) {
        fb->pa     = (uint64_t)fb->ovl0_addr_reg;
        fb->width  = MTK_PANEL_W;
        fb->height = MTK_PANEL_H;
        fb->pitch  = (fb->ovl0_pitch_reg >= MTK_PANEL_W * 4U)
                         ? fb->ovl0_pitch_reg
                         : MTK_FB_PITCH_BYTES;
        fb->source = "ovl0_l0_addr";
    }
#ifdef MTK_LK_FB_BASE_HINT
    else {
        fb->pa     = MTK_LK_FB_BASE_HINT;
        fb->width  = MTK_PANEL_W;
        fb->height = MTK_PANEL_H;
        fb->pitch  = MTK_FB_PITCH_BYTES;
        fb->source = "board_hint";
    }
#endif

    if (ctx->fb_override_va != 0U) {
        fb->base   = ctx->fb_override_va;
        fb->active = (fb->width > 0U && fb->height > 0U && fb->pitch >= fb->width * 4U);
    }
#if !defined(MEIZU_STAGE1_HOST_TEST)
    else if (fb->pa >= MTK_DRAM_BASE && fb->pa < 0x100000000ULL) {
        fb->base   = (uintptr_t)fb->pa;
        fb->active = (fb->width > 0U && fb->height > 0U && fb->pitch >= fb->width * 4U);
    }
#endif

    /* Clear DISP_OVL0 per-pixel alpha & layer-3 Orange State overlay. */
    if (ctx->ovl0_base != 0U && fb->active) {
        mtk_ovl0_prepare_simplefb(ctx->ovl0_base);
        fb->ovl0_cleared = true;
    }
}

static void
s1_emit_probe_summary(const struct meizu_stage1_ctx *ctx,
                      const struct s1_log_sink *sink)
{
    log_puts(sink, "\n============================================================\n");
    log_puts(sink, "HakiOS Stage-1 mtkloader [M0] - Meizu ");
    log_puts(sink, MTK_BOARD_NAME);
    log_puts(sink, " (");
    log_puts(sink, MTK_SOC_NAME);
    log_puts(sink, ")\n============================================================\n");

    log_puts(sink, "WDT   : base=");
    log_hex(sink, (uint64_t)ctx->wdt_base, 8);
    log_puts(sink, " status_pre=");
    log_hex(sink, ctx->wdt_status_before, 8);
    log_puts(sink, " mode_post=");
    log_hex(sink, ctx->wdt_mode_after, 8);
    log_puts(sink, ctx->wdt_disarmed ? " [DISARMED]\n" : " [CHECK]\n");

    log_puts(sink, "CPU   : EL");
    log_dec(sink, ctx->sysregs.current_el);
    log_puts(sink, " MPIDR=");
    log_hex(sink, ctx->sysregs.mpidr_el1, 8);
    log_puts(sink, " CNTFRQ=");
    log_dec(sink, ctx->sysregs.cntfrq_el0);
    log_puts(sink, " SCTLR=");
    log_hex(sink, ctx->sysregs.sctlr, 8);
    log_puts(sink, "\nIDREG : MMFR0=");
    log_hex(sink, ctx->sysregs.id_aa64mmfr0, 16);
    log_puts(sink, " ISAR0=");
    log_hex(sink, ctx->sysregs.id_aa64isar0, 16);
    log_puts(sink, "\nORDER :");
    for (uint32_t i = 0U; i < MTK_NUM_CPUS; i++) {
        log_puts(sink, " ");
        log_hex(sink, mtk_cpu_mpidr[mtk_core_order[i]], 3);
    }
    log_puts(sink, "\n");

    log_puts(sink, "DTB   : pa=");
    log_hex(sink, ctx->fdt.dtb_pa, 8);
    log_puts(sink, " size=");
    log_dec(sink, ctx->fdt.totalsize);
    log_puts(sink, ctx->fdt.valid ? " [VALID]\n" : " [INVALID]\n");

    for (uint32_t i = 0U; i < ctx->fdt.mem_count; i++) {
        log_puts(sink, "MEM[");
        log_dec(sink, i);
        log_puts(sink, "]: ");
        log_hex(sink, ctx->fdt.mem[i].base, 8);
        log_puts(sink, " + ");
        log_hex(sink, ctx->fdt.mem[i].size, 8);
        log_puts(sink, " (");
        log_dec(sink, ctx->fdt.mem[i].size / (1024ULL * 1024ULL));
        log_puts(sink, " MiB)\n");
    }

    if (ctx->fdt.has_bootargs) {
        log_puts(sink, "ARGS  : ");
        log_puts(sink, ctx->fdt.bootargs);
        log_puts(sink, "\n");
    }

    log_puts(sink, "GIC   : ");
    if (ctx->fdt.has_gic) {
        log_puts(sink, ctx->fdt.gic_compat);
        log_puts(sink, " reg0=");
        log_hex(sink, ctx->fdt.gic_reg0_base, 8);
        log_puts(sink, "(");
        log_hex(sink, ctx->fdt.gic_reg0_size, 6);
        log_puts(sink, ") reg1=");
        log_hex(sink, ctx->fdt.gic_reg1_base, 8);
        log_puts(sink, "(");
        log_hex(sink, ctx->fdt.gic_reg1_size, 6);
        log_puts(sink, ")\n");
    } else {
        log_puts(sink, "not found in DTB\n");
    }

    if (ctx->fdt.has_sysirq) {
        log_puts(sink, "SYSIRQ: bank0=");
        log_hex(sink, ctx->fdt.sysirq_bank0_base, 8);
        if (ctx->fdt.sysirq_bank1_base != 0ULL) {
            log_puts(sink, " bank1=");
            log_hex(sink, ctx->fdt.sysirq_bank1_base, 8);
        }
        log_puts(sink, "\n");
    }

    log_puts(sink, "UART0 : ");
    if (ctx->fdt.has_uart) {
        log_puts(sink, ctx->fdt.uart_compat);
        log_puts(sink, " base=");
        log_hex(sink, ctx->fdt.uart_base, 8);
        log_puts(sink, " spi=");
        log_dec(sink, ctx->fdt.uart_spi);
        log_puts(sink, " clk=");
        log_dec(sink, ctx->fdt.uart_clock_hz);
        log_puts(sink, "\n");
    } else {
        log_puts(sink, "default ");
        log_hex(sink, MTK_UART0_BASE, 8);
        log_puts(sink, "\n");
    }

    log_puts(sink, "PMIC  : ");
    if (ctx->fdt.has_pmic) {
        log_puts(sink, ctx->fdt.pmic_compat);
        log_puts(sink, " pwrap=");
        log_hex(sink, ctx->fdt.pwrap_base, 8);
        log_puts(sink, " spi=");
        log_dec(sink, ctx->fdt.pwrap_spi);
        log_puts(sink, " (read-only probe)\n");
    } else {
        log_puts(sink, "not found (read-only)\n");
    }

    log_puts(sink, "FB    : pa=");
    log_hex(sink, ctx->fb.pa, 8);
    log_puts(sink, " ");
    log_dec(sink, ctx->fb.width);
    log_puts(sink, "x");
    log_dec(sink, ctx->fb.height);
    log_puts(sink, " pitch=");
    log_dec(sink, ctx->fb.pitch);
    log_puts(sink, " src=");
    log_puts(sink, ctx->fb.source != NULL ? ctx->fb.source : "none");
    log_puts(sink, ctx->fb.ovl0_cleared ? " ovl0=CLEARED\n" : " ovl0=RO\n");

    log_puts(sink, "PLOG  : base=");
    log_hex(sink, (uint64_t)ctx->plog.base, 8);
    log_puts(sink, " cap=");
    log_dec(sink, ctx->plog.cap);
    log_puts(sink, ctx->plog.from_dtb ? " (ramoops)\n" : " (fallback)\n");

    if (ctx->payload.found) {
        log_puts(sink, "XNUP  : kernel=");
        log_dec(sink, ctx->payload.kernel_size);
        log_puts(sink, " B macho64=");
        log_puts(sink, ctx->payload.kernel_is_macho64 ? "YES" : "NO");
        log_puts(sink, " segs=");
        log_dec(sink, ctx->payload.macho_seg_count);
        log_puts(sink, " ramdisk=");
        log_dec(sink, ctx->payload.ramdisk_size);
        log_puts(sink, " B ready=");
        log_puts(sink, ctx->xnu_ready ? "YES\n" : "NO\n");
    } else {
        log_puts(sink, "XNUP  : absent (Milestone 0 diagnostic mode)\n");
    }
}

void
meizu_stage1_run(struct meizu_stage1_ctx *ctx, const void *dtb_ptr, uint64_t dtb_pa)
{
    /* Step 1: IMMEDIATELY disarm MTK TOPRGU watchdog before anything else! */
    if (ctx->wdt_base != 0U) {
        ctx->wdt_status_before = mtk_wdt_read_status(ctx->wdt_base);
        mtk_wdt_disable(ctx->wdt_base);
        ctx->wdt_mode_after = mtk_mmio_r32(ctx->wdt_base, MTK_WDT_MODE);
        ctx->wdt_disarmed   = ((ctx->wdt_mode_after & MTK_WDT_MODE_EN) == 0U);
    }

    /* Step 2: Keep LK UART0 baud/pinmux untouched; mask UART IRQs only. */
    if (ctx->uart_base != 0U) {
        mtk_uart_init_keep_baud(ctx->uart_base);
    }

    /* Step 3: Read live CPU/Timer system registers. */
    s1_read_sysregs(&ctx->sysregs);

    /* Step 4: Parse LK's FDT (x0) for /memory, /chosen, ramoops, simplefb, HW. */
    (void)meizu_fdt_parse(dtb_ptr, dtb_pa, &ctx->fdt);

    /* Step 5: Initialize ramoops plog ring buffer (DTB ramoops or BSS fallback). */
    s1_resolve_ramoops_plog(ctx);

    /* Step 6: Resolve LK framebuffer & clear DISP_OVL0 Orange State overlay. */
    s1_setup_framebuffer(ctx);

    /* Step 7: Inspect optional XNUP payload & prepare Milestone 1 boot_args. */
    uint64_t xnu_entry_pa = 0ULL;
    if (ctx->xnup_blob != NULL && ctx->xnup_blob_max >= 8U) {
        if (meizu_payload_parse_buf(ctx->xnup_blob, ctx->xnup_blob_max,
                                    &ctx->payload)) {
            ctx->xnu_ready = meizu_xnu_prepare_handoff(&ctx->fdt, &ctx->fb,
                                                       &ctx->payload,
                                                       &ctx->boot_args,
                                                       &xnu_entry_pa);
        }
    }

    /* Step 8: Emit full DTB + HW probe summary over UART0 and RAM plog. */
    struct s1_log_sink sink = {
        .uart_base = ctx->uart_base,
        .plog      = &ctx->plog,
    };
    s1_emit_probe_summary(ctx, &sink);

    /* Step 9: Render Milestone 0 diagnostic banner & color bars to display. */
    meizu_fb_draw_diagnostic_screen(ctx);

#if MEIZU_ENABLE_XNU_JUMP && !defined(MEIZU_STAGE1_HOST_TEST)
    if (ctx->xnu_ready && xnu_entry_pa != 0ULL) {
        log_puts(&sink, "XNUP  : jumping to XNU entry ");
        log_hex(&sink, xnu_entry_pa, 8);
        log_puts(&sink, "\n");
        meizu_jump_to_xnu(xnu_entry_pa, (uint64_t)(uintptr_t)&ctx->boot_args);
    }
#else
    (void)xnu_entry_pa;
#endif
}

/* =========================================================================
 * 9. Bare-Metal Entry & Exception Handler (AArch64 Only)
 * ========================================================================= */

#if !defined(MEIZU_STAGE1_HOST_TEST)
static struct meizu_stage1_ctx s1_boot_ctx;

static const uint8_t *
s1_locate_embedded_xnup(uint32_t *out_max_len)
{
    const uint8_t *hdr = (const uint8_t *)_start;
    uint64_t img_total = rd_le64(hdr + 0x10U);
    uint64_t xnup_off  = rd_le64(hdr + 0x30U); /* res3 patched by chainboot-meizu.py */

    if (xnup_off == 0ULL || (xnup_off & 15ULL) != 0ULL) {
        *out_max_len = 0U;
        return NULL;
    }
    if (img_total <= xnup_off || (img_total - xnup_off) > (64ULL * 1024ULL * 1024ULL)) {
        *out_max_len = 0U;
        return NULL;
    }
    *out_max_len = (uint32_t)(img_total - xnup_off);
    return (const uint8_t *)((uintptr_t)_start + (uintptr_t)xnup_off);
}

void
meizu_stage1_main(uint64_t dtb_pa)
{
    s1_zero(&s1_boot_ctx, sizeof(s1_boot_ctx));
    s1_boot_ctx.wdt_base  = (uintptr_t)MTK_TOPRGU_BASE;
    s1_boot_ctx.uart_base = (uintptr_t)MTK_UART0_BASE;
    s1_boot_ctx.ovl0_base = (uintptr_t)MTK_DISP_OVL0_BASE;
    s1_boot_ctx.xnup_blob = s1_locate_embedded_xnup(&s1_boot_ctx.xnup_blob_max);

    const void *dtb_ptr = (dtb_pa >= MTK_DRAM_BASE && dtb_pa < 0x100000000ULL)
                              ? (const void *)(uintptr_t)dtb_pa
                              : NULL;

    meizu_stage1_run(&s1_boot_ctx, dtb_ptr, dtb_pa);

    /* Milestone 0: hold diagnostic banner on screen with WDT disarmed. */
    for (;;) {
        mtk_wfe();
    }
}

void
meizu_stage1_fault(uint64_t vec, uint64_t esr, uint64_t elr, uint64_t far)
{
    struct s1_log_sink sink = {
        .uart_base = (uintptr_t)MTK_UART0_BASE,
        .plog      = &s1_boot_ctx.plog,
    };
    log_puts(&sink, "\n*** STAGE-1 FAULT vec=");
    log_hex(&sink, vec, 3);
    log_puts(&sink, " ESR=");
    log_hex(&sink, esr, 8);
    log_puts(&sink, " ELR=");
    log_hex(&sink, elr, 12);
    log_puts(&sink, " FAR=");
    log_hex(&sink, far, 12);
    log_puts(&sink, "\n");

    for (;;) {
        mtk_wfe();
    }
}
#endif /* !MEIZU_STAGE1_HOST_TEST */

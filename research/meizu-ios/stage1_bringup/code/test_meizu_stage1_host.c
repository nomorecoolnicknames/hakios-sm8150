/*
 * test_meizu_stage1_host.c
 *
 * Host unit test suite for meizu_stage1_loader.c (compiled with both GCC and
 * Clang under -fsanitize=address,undefined for BOTH TARGET_MEIZU_PRO7 and
 * TARGET_MEIZU_MX6).
 *
 * Verifies:
 *   1. TOPRGU WDT status preservation + immediate disarm (0x22000000 key + 0x1971 kick)
 *   2. UART0 keep-baud init + bounded TX timeout (never hangs when LSR.THRE == 0)
 *   3. RAM plog ring buffer ("DBGC"): init, append, wrap-around, corrupt-header recovery
 *   4. Bounds-checked FDT parser on rich synthetic PRO 7 & MX6 DTBs + malformed DTBs
 *   5. DISP_OVL0 Orange State clearing (OVL_CON_AEN cleared, OVL_SRC_CON == 1)
 *      + full Stage-1 Milestone 0 diagnostic banner & 6 color bar pixel verification
 *   6. XNUP payload parser, Mach-O 64-bit segment/entry inspection, 32 MiB-aligned
 *      XNU DRAM window carving around reserved holes, and struct boot_args handoff
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "meizu_stage1.h"

/* =========================================================================
 * Minimal Synthetic Flattened Device Tree (FDT) Builder for Tests
 * ========================================================================= */

struct fdt_builder {
    uint8_t  struct_buf[16384];
    uint32_t struct_len;
    char     str_buf[4096];
    uint32_t str_len;
};

static void
fb_u32(struct fdt_builder *b, uint32_t v)
{
    assert(b->struct_len + 4U <= sizeof(b->struct_buf));
    b->struct_buf[b->struct_len + 0U] = (uint8_t)(v >> 24);
    b->struct_buf[b->struct_len + 1U] = (uint8_t)(v >> 16);
    b->struct_buf[b->struct_len + 2U] = (uint8_t)(v >> 8);
    b->struct_buf[b->struct_len + 3U] = (uint8_t)(v);
    b->struct_len += 4U;
}

static uint32_t
fb_add_str(struct fdt_builder *b, const char *s)
{
    uint32_t off = b->str_len;
    size_t len = strlen(s) + 1U;
    assert(b->str_len + len <= sizeof(b->str_buf));
    memcpy(b->str_buf + off, s, len);
    b->str_len += (uint32_t)len;
    return off;
}

static void
fb_begin_node(struct fdt_builder *b, const char *name)
{
    fb_u32(b, MEIZU_FDT_BEGIN_NODE);
    size_t len = strlen(name) + 1U;
    size_t padded = (len + 3U) & ~3U;
    assert(b->struct_len + padded <= sizeof(b->struct_buf));
    memset(b->struct_buf + b->struct_len, 0, padded);
    memcpy(b->struct_buf + b->struct_len, name, len);
    b->struct_len += (uint32_t)padded;
}

static void
fb_end_node(struct fdt_builder *b)
{
    fb_u32(b, MEIZU_FDT_END_NODE);
}

static void
fb_prop_bytes(struct fdt_builder *b, const char *name, const void *val, uint32_t len)
{
    uint32_t nameoff = fb_add_str(b, name);
    fb_u32(b, MEIZU_FDT_PROP);
    fb_u32(b, len);
    fb_u32(b, nameoff);
    uint32_t padded = (len + 3U) & ~3U;
    assert(b->struct_len + padded <= sizeof(b->struct_buf));
    memset(b->struct_buf + b->struct_len, 0, padded);
    if (len > 0U) {
        memcpy(b->struct_buf + b->struct_len, val, len);
    }
    b->struct_len += padded;
}

static void
fb_prop_u32(struct fdt_builder *b, const char *name, uint32_t v)
{
    uint8_t be[4] = {
        (uint8_t)(v >> 24), (uint8_t)(v >> 16),
        (uint8_t)(v >> 8),  (uint8_t)(v)
    };
    fb_prop_bytes(b, name, be, 4U);
}

static void
fb_prop_str(struct fdt_builder *b, const char *name, const char *s)
{
    fb_prop_bytes(b, name, s, (uint32_t)strlen(s) + 1U);
}

static void
fb_prop_u64_pairs(struct fdt_builder *b, const char *name,
                  const uint64_t *vals, uint32_t count)
{
    uint8_t buf[64];
    assert(count * 8U <= sizeof(buf));
    for (uint32_t i = 0U; i < count; i++) {
        uint64_t v = vals[i];
        buf[i * 8U + 0U] = (uint8_t)(v >> 56);
        buf[i * 8U + 1U] = (uint8_t)(v >> 48);
        buf[i * 8U + 2U] = (uint8_t)(v >> 40);
        buf[i * 8U + 3U] = (uint8_t)(v >> 32);
        buf[i * 8U + 4U] = (uint8_t)(v >> 24);
        buf[i * 8U + 5U] = (uint8_t)(v >> 16);
        buf[i * 8U + 6U] = (uint8_t)(v >> 8);
        buf[i * 8U + 7U] = (uint8_t)(v);
    }
    fb_prop_bytes(b, name, buf, count * 8U);
}

static void
fb_prop_u32_arr(struct fdt_builder *b, const char *name,
                const uint32_t *vals, uint32_t count)
{
    uint8_t buf[64];
    assert(count * 4U <= sizeof(buf));
    for (uint32_t i = 0U; i < count; i++) {
        uint32_t v = vals[i];
        buf[i * 4U + 0U] = (uint8_t)(v >> 24);
        buf[i * 4U + 1U] = (uint8_t)(v >> 16);
        buf[i * 4U + 2U] = (uint8_t)(v >> 8);
        buf[i * 4U + 3U] = (uint8_t)(v);
    }
    fb_prop_bytes(b, name, buf, count * 4U);
}

static uint32_t
fb_finalize(struct fdt_builder *b, uint8_t *out, uint32_t out_cap)
{
    fb_u32(b, MEIZU_FDT_END);

    uint32_t off_mem_rsv = 40U;
    uint32_t rsv_size    = 16U; /* terminating {0, 0} */
    uint32_t off_struct  = off_mem_rsv + rsv_size;
    uint32_t off_strings = off_struct + b->struct_len;
    uint32_t totalsize   = (off_strings + b->str_len + 3U) & ~3U;
    assert(totalsize <= out_cap);
    memset(out, 0, totalsize);

    uint32_t hdr[10] = {
        MEIZU_FDT_MAGIC,
        totalsize,
        off_struct,
        off_strings,
        off_mem_rsv,
        17U, /* version */
        16U, /* last_comp_version */
        0U,  /* boot_cpuid_phys */
        b->str_len,
        b->struct_len,
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        out[i * 4U + 0U] = (uint8_t)(hdr[i] >> 24);
        out[i * 4U + 1U] = (uint8_t)(hdr[i] >> 16);
        out[i * 4U + 2U] = (uint8_t)(hdr[i] >> 8);
        out[i * 4U + 3U] = (uint8_t)(hdr[i]);
    }
    memcpy(out + off_struct, b->struct_buf, b->struct_len);
    memcpy(out + off_strings, b->str_buf, b->str_len);
    return totalsize;
}

static uint32_t
build_target_synthetic_dtb(uint8_t *out, uint32_t cap)
{
    struct fdt_builder b;
    memset(&b, 0, sizeof(b));

    fb_begin_node(&b, "");
    fb_prop_u32(&b, "#address-cells", 2U);
    fb_prop_u32(&b, "#size-cells", 2U);

    /* /memory (4 GiB in 2 banks) */
    fb_begin_node(&b, "memory@40000000");
    fb_prop_str(&b, "device_type", "memory");
    uint64_t mem_regs[4] = {
        0x40000000ULL, 0x80000000ULL, /* 2 GiB */
        0xC0000000ULL, 0x80000000ULL, /* 2 GiB */
    };
    fb_prop_u64_pairs(&b, "reg", mem_regs, 4U);
    fb_end_node(&b);

    /* /reserved-memory */
    fb_begin_node(&b, "reserved-memory");
    fb_prop_u32(&b, "#address-cells", 2U);
    fb_prop_u32(&b, "#size-cells", 2U);

    fb_begin_node(&b, "atf@44600000");
    uint64_t atf_reg[2] = { 0x44600000ULL, 0x00400000ULL };
    fb_prop_u64_pairs(&b, "reg", atf_reg, 2U);
    fb_end_node(&b);

    fb_begin_node(&b, "ramoops@4d010000");
    fb_prop_str(&b, "compatible", "ramoops");
    uint64_t ramoops_reg[2] = { 0x4D010000ULL, 0x000E0000ULL };
    fb_prop_u64_pairs(&b, "reg", ramoops_reg, 2U);
    fb_prop_u32(&b, "record-size", 0x00040000U);
    fb_prop_u32(&b, "console-size", 0x00040000U);
    fb_prop_u32(&b, "pmsg-size", 0x00010000U);
    fb_end_node(&b);

    fb_end_node(&b); /* /reserved-memory */

    /* /chosen */
    fb_begin_node(&b, "chosen");
    fb_prop_str(&b, "bootargs",
                "console=ttyMT0,921600n1 androidboot.hardware=meizu_" MTK_BOARD_NAME);
    fb_prop_u32(&b, "atag,videolfb-fb_base_l", 0xBE3A0000U);
    fb_prop_u32(&b, "atag,videolfb-fb_base_h", 0x00000000U);
    fb_prop_u32(&b, "atag,videolfb-vramSize", 0x01BE0000U);
    fb_prop_u32(&b, "atag,videolfb-fps", 6000U);
    fb_prop_str(&b, "atag,videolfb-lcmname", "samsung_amoled_fhd");

    /* simple-framebuffer under /chosen */
    fb_begin_node(&b, "framebuffer@be3a0000");
    fb_prop_str(&b, "compatible", "simple-framebuffer");
    uint64_t fb_reg[2] = { 0xBE3A0000ULL, 0x01000000ULL };
    fb_prop_u64_pairs(&b, "reg", fb_reg, 2U);
    fb_prop_u32(&b, "width", MTK_PANEL_W);
    fb_prop_u32(&b, "height", MTK_PANEL_H);
    fb_prop_u32(&b, "stride", MTK_FB_PITCH_BYTES);
    fb_prop_str(&b, "format", "a8r8g8b8");
    fb_end_node(&b);
    fb_end_node(&b); /* /chosen */

    /* /cpus */
    fb_begin_node(&b, "cpus");
    fb_prop_u32(&b, "#address-cells", 1U);
    fb_prop_u32(&b, "#size-cells", 0U);
    for (uint32_t i = 0U; i < MTK_NUM_CPUS; i++) {
        char cname[24];
        snprintf(cname, sizeof(cname), "cpu@%x", mtk_cpu_mpidr[i]);
        fb_begin_node(&b, cname);
        fb_prop_str(&b, "device_type", "cpu");
        fb_prop_u32(&b, "reg", mtk_cpu_mpidr[i]);
        fb_end_node(&b);
    }
    fb_end_node(&b); /* /cpus */

    /* /soc hardware nodes */
    fb_begin_node(&b, "soc");
    fb_prop_u32(&b, "#address-cells", 2U);
    fb_prop_u32(&b, "#size-cells", 2U);

    fb_begin_node(&b, "interrupt-controller@19000000");
#if defined(TARGET_MEIZU_MX6)
    fb_prop_str(&b, "compatible", "arm,gic-v3");
    uint64_t gic_reg[4] = { 0x19000000ULL, 0x10000ULL, 0x19200000ULL, 0x200000ULL };
#else
    fb_prop_str(&b, "compatible", "arm,gic-v3");
    uint64_t gic_reg[4] = { 0x10231000ULL, 0x10000ULL, 0x10240000ULL, 0x100000ULL };
#endif
    fb_prop_u64_pairs(&b, "reg", gic_reg, 4U);
    fb_end_node(&b);

    fb_begin_node(&b, "sysirq@10220620");
    fb_prop_str(&b, "compatible", "mediatek,mt6577-sysirq");
#if defined(TARGET_MEIZU_MX6)
    uint64_t sysirq_reg[4] = { 0x10220620ULL, 0x20ULL, 0x10220690ULL, 0x10ULL };
    fb_prop_u64_pairs(&b, "reg", sysirq_reg, 4U);
#else
    uint64_t sysirq_reg[2] = { 0x10200620ULL, 0x20ULL };
    fb_prop_u64_pairs(&b, "reg", sysirq_reg, 2U);
#endif
    fb_end_node(&b);

    fb_begin_node(&b, "watchdog@10007000");
    fb_prop_str(&b, "compatible", "mediatek,mt6589-wdt");
    uint64_t wdt_reg[2] = { MTK_TOPRGU_BASE, MTK_TOPRGU_SIZE };
    fb_prop_u64_pairs(&b, "reg", wdt_reg, 2U);
    fb_end_node(&b);

    fb_begin_node(&b, "serial@11002000");
    fb_prop_str(&b, "compatible", "mediatek,mt6577-uart");
    uint64_t uart_reg[2] = { MTK_UART0_BASE, MTK_UART0_SIZE };
    fb_prop_u64_pairs(&b, "reg", uart_reg, 2U);
    uint32_t uart_irq[3] = { 0U, 91U, 8U }; /* GIC_SPI 91, LEVEL_LOW */
    fb_prop_u32_arr(&b, "interrupts", uart_irq, 3U);
    fb_prop_u32(&b, "clock-frequency", MTK_UART_CLK_HZ);
    fb_end_node(&b);

    fb_begin_node(&b, "pwrap@1000d000");
    fb_prop_str(&b, "compatible", "mediatek,pwrap-" MTK_PMIC_NAME);
    uint64_t pwrap_reg[2] = { MTK_PWRAP_BASE, 0x1000ULL };
    fb_prop_u64_pairs(&b, "reg", pwrap_reg, 2U);
    uint32_t pwrap_irq[3] = { 0U, 163U, 4U };
    fb_prop_u32_arr(&b, "interrupts", pwrap_irq, 3U);
    fb_end_node(&b);

    fb_end_node(&b); /* /soc */
    fb_end_node(&b); /* root */

    return fb_finalize(&b, out, cap);
}

/* =========================================================================
 * Synthetic XNUP + Minimal 64-bit Mach-O Builder
 * ========================================================================= */

static void
wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void
wr_le64(uint8_t *p, uint64_t v)
{
    wr_le32(p, (uint32_t)v);
    wr_le32(p + 4U, (uint32_t)(v >> 32));
}

static uint32_t
build_synthetic_xnup(uint8_t *buf, uint32_t cap)
{
    /* Minimal Mach-O 64 with 1 LC_SEGMENT_64 (72 B) + 1 LC_UNIXTHREAD (288 B) */
    uint8_t macho[512];
    memset(macho, 0, sizeof(macho));
    wr_le32(macho + 0U, MEIZU_MH_MAGIC_64);
    wr_le32(macho + 16U, 2U);            /* ncmds */
    wr_le32(macho + 20U, 72U + 288U);    /* sizeofcmds */

    /* LC_SEGMENT_64 */
    uint32_t off = 32U;
    wr_le32(macho + off + 0U, MEIZU_LC_SEGMENT_64);
    wr_le32(macho + off + 4U, 72U);
    memcpy(macho + off + 8U, "__TEXT", 6U);
    wr_le64(macho + off + 24U, MTK_XNU_VIRT_BASE + MTK_XNU_LINK_OFFSET);
    wr_le64(macho + off + 32U, 0x00200000ULL);
    off += 72U;

    /* LC_UNIXTHREAD (ARM_THREAD_STATE64 pc at +16 + 32*8) */
    wr_le32(macho + off + 0U, MEIZU_LC_UNIXTHREAD);
    wr_le32(macho + off + 4U, 288U);
    wr_le64(macho + off + 16U + 32U * 8U, MTK_XNU_VIRT_BASE + MTK_XNU_LINK_OFFSET + 0x1000ULL);

    uint8_t ramdisk[64];
    memset(ramdisk, 0xA5, sizeof(ramdisk));

    uint32_t entries_size = (24U + sizeof(macho)) + (24U + sizeof(ramdisk)) + 24U;
    assert(8U + entries_size <= cap);
    memset(buf, 0, 8U + entries_size);

    wr_le32(buf + 0U, MTK_XNUP_MAGIC);
    wr_le32(buf + 4U, entries_size);

    uint32_t p = 8U;
    memcpy(buf + p, "kernel", 6U);
    wr_le32(buf + p + 16U, (uint32_t)sizeof(macho));
    memcpy(buf + p + 24U, macho, sizeof(macho));
    p += 24U + (uint32_t)sizeof(macho);

    memcpy(buf + p, "ramdisk", 7U);
    wr_le32(buf + p + 16U, (uint32_t)sizeof(ramdisk));
    memcpy(buf + p + 24U, ramdisk, sizeof(ramdisk));
    p += 24U + (uint32_t)sizeof(ramdisk);

    /* Zero terminator entry already zeroed. */
    p += 24U;
    return p;
}

/* =========================================================================
 * Unit Tests
 * ========================================================================= */

static void
test_plog_ring_buffer(void)
{
    uint8_t raw[64];
    memset(raw, 0xEE, sizeof(raw)); /* Simulate uninitialized DRAM */

    struct meizu_plog plog;
    meizu_plog_init(&plog, (uintptr_t)raw, sizeof(raw), true);
    assert(plog.from_dtb);
    assert(plog.cap == sizeof(raw) - sizeof(struct meizu_ramoops_hdr));

    const struct meizu_ramoops_hdr *hdr = (const struct meizu_ramoops_hdr *)raw;
    assert(hdr->sig == MEIZU_RAMOOPS_SIG);
    assert(hdr->start == 0U && hdr->size == 0U);

    meizu_plog_puts(&plog, "HELLO-MEIZU");
    assert(hdr->size == 11U);
    assert(hdr->start == 11U);
    assert(memcmp(raw + sizeof(*hdr), "HELLO-MEIZU", 11U) == 0);

    /* Force wrap-around beyond plog.cap (52 bytes). */
    for (int i = 0; i < 80; i++) {
        meizu_plog_putc(&plog, (char)('A' + (i % 26)));
    }
    assert(hdr->size == plog.cap);
    assert(hdr->start == (11U + 80U) % plog.cap);

    /* Corrupt header recovery test. */
    ((struct meizu_ramoops_hdr *)raw)->start = 0xDEADBEEFU;
    meizu_plog_putc(&plog, 'Z');
    assert(hdr->sig == MEIZU_RAMOOPS_SIG);
    assert(hdr->size == 1U && hdr->start == 1U);
    assert(raw[sizeof(*hdr)] == 'Z');

    printf("[PASS] test_plog_ring_buffer\n");
}

static void
test_fdt_malformed_safety(void)
{
    struct meizu_fdt_info info;

    /* NULL pointer */
    assert(!meizu_fdt_parse(NULL, 0ULL, &info));

    /* Bad magic */
    uint8_t bad[64];
    memset(bad, 0, sizeof(bad));
    assert(!meizu_fdt_parse(bad, 0x48000000ULL, &info));

    /* Valid magic, truncated totalsize */
    bad[0] = 0xD0; bad[1] = 0x0D; bad[2] = 0xFE; bad[3] = 0xED;
    bad[7] = 16; /* totalsize < 40 */
    assert(!meizu_fdt_parse(bad, 0x48000000ULL, &info));

    /* Truncated valid DTB must cleanly fail with zero ASan/UBSan issues */
    uint8_t dtb[16384];
    uint32_t len = build_target_synthetic_dtb(dtb, sizeof(dtb));
    assert(len > 128U);
    /* Corrupt property length to huge value inside struct block */
    uint8_t corrupt[16384];
    memcpy(corrupt, dtb, len);
    uint32_t off_struct = ((uint32_t)corrupt[8] << 24) | ((uint32_t)corrupt[9] << 16) |
                          ((uint32_t)corrupt[10] << 8) | (uint32_t)corrupt[11];
    /* Put FDT_PROP with 0x7FFFFFF0 length right at start of struct block */
    corrupt[off_struct + 0] = 0x00; corrupt[off_struct + 1] = 0x00;
    corrupt[off_struct + 2] = 0x00; corrupt[off_struct + 3] = 0x03;
    corrupt[off_struct + 4] = 0x7F; corrupt[off_struct + 5] = 0xFF;
    corrupt[off_struct + 6] = 0xFF; corrupt[off_struct + 7] = 0xF0;
    assert(!meizu_fdt_parse(corrupt, 0x48000000ULL, &info));

    printf("[PASS] test_fdt_malformed_safety\n");
}

static void
test_full_stage1_pipeline(void)
{
    uint8_t dtb[16384];
    uint32_t dtb_len = build_target_synthetic_dtb(dtb, sizeof(dtb));
    assert(dtb_len >= 128U);

    uint8_t xnup[2048];
    uint32_t xnup_len = build_synthetic_xnup(xnup, sizeof(xnup));

    /* Mock MMIO blocks (aligned 4 KiB each). */
    uint32_t mock_wdt[64];
    uint32_t mock_uart[64];
    uint32_t mock_ovl0[1024];
    memset(mock_wdt, 0, sizeof(mock_wdt));
    memset(mock_uart, 0, sizeof(mock_uart));
    memset(mock_ovl0, 0, sizeof(mock_ovl0));

    /* Simulate LK leaving TOPRGU WDT armed (EN | IRQ_EN | DUAL_EN) + status set. */
    mock_wdt[MTK_WDT_MODE / 4U]   = MTK_WDT_MODE_EN | MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN;
    mock_wdt[MTK_WDT_STATUS / 4U] = 0x00000001U;

    /* Simulate UART0 ready (LSR.THRE = 1) with stale IER enabled. */
    mock_uart[MTK_UART_IER / 4U] = 0x0FU;
    mock_uart[MTK_UART_LSR / 4U] = MTK_UART_LSR_THRE;

    /* Simulate LK OVL0 with per-pixel alpha (AEN) AND layer-3 Orange State ON! */
    mock_ovl0[MTK_OVL_SRC_CON / 4U]  = (1U << 0) | (1U << 3);
    mock_ovl0[MTK_OVL_L0_CON / 4U]   = MTK_OVL_CON_AEN | 0x000000FFU;
    mock_ovl0[MTK_OVL_L0_PITCH / 4U] = MTK_FB_PITCH_BYTES;
    mock_ovl0[MTK_OVL_L0_ADDR / 4U]  = 0xBE3A0000U;

    /* Allocate mock 1080x1920 framebuffer (pitch = 4352 B) & plog buffer. */
    size_t fb_bytes = (size_t)MTK_PANEL_H * (size_t)MTK_FB_PITCH_BYTES;
    uint8_t *mock_fb = (uint8_t *)calloc(1U, fb_bytes);
    assert(mock_fb != NULL);

    uint8_t mock_plog[4096];
    memset(mock_plog, 0, sizeof(mock_plog));

    struct meizu_stage1_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.wdt_base           = (uintptr_t)mock_wdt;
    ctx.uart_base          = (uintptr_t)mock_uart;
    ctx.ovl0_base          = (uintptr_t)mock_ovl0;
    ctx.fb_override_va     = (uintptr_t)mock_fb;
    ctx.plog_override_va   = (uintptr_t)mock_plog;
    ctx.plog_override_size = sizeof(mock_plog);
    ctx.xnup_blob          = xnup;
    ctx.xnup_blob_max      = xnup_len;

    meizu_stage1_run(&ctx, dtb, 0x48000000ULL);

    /* 1. Verify TOPRGU WDT immediately disarmed with key 0x22000000 + kick 0x1971. */
    assert(ctx.wdt_status_before == 0x00000001U);
    assert(ctx.wdt_disarmed);
    assert((mock_wdt[MTK_WDT_MODE / 4U] & 0xFF000000U) == MTK_WDT_MODE_KEY);
    assert((mock_wdt[MTK_WDT_MODE / 4U] &
            (MTK_WDT_MODE_EN | MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN)) == 0U);
    assert(mock_wdt[MTK_WDT_RST / 4U] == MTK_WDT_RST_RELOAD);

    /* 2. Verify UART0 IRQs masked & bytes transmitted. */
    assert(mock_uart[MTK_UART_IER / 4U] == 0U);
    assert(mock_uart[MTK_UART_THR / 4U] != 0U);

    /* 3. Verify DTB parsing results. */
    assert(ctx.fdt.valid);
    assert(ctx.fdt.mem_count == 2U);
    assert(ctx.fdt.total_ram_bytes == 0x100000000ULL);
    assert(ctx.fdt.has_ramoops);
    assert(ctx.fdt.ramoops_base == 0x4D010000ULL);
    assert(ctx.fdt.has_bootargs);
    assert(strstr(ctx.fdt.bootargs, MTK_BOARD_NAME) != NULL);
    assert(ctx.fdt.has_simplefb);
    assert(ctx.fdt.simplefb_base == 0xBE3A0000ULL);
    assert(ctx.fdt.simplefb_stride == MTK_FB_PITCH_BYTES);
    assert(ctx.fdt.has_gic);
    assert(ctx.fdt.has_sysirq);
    assert(ctx.fdt.has_uart && ctx.fdt.uart_spi == 91U);
    assert(ctx.fdt.has_pmic && ctx.fdt.pwrap_base == MTK_PWRAP_BASE);
    assert(ctx.fdt.cpu_count == MTK_NUM_CPUS);

    /* 4. Verify DISP_OVL0 Orange State cleared & AEN disabled. */
    assert(ctx.fb.active);
    assert(ctx.fb.ovl0_cleared);
    assert((mock_ovl0[MTK_OVL_L0_CON / 4U] & MTK_OVL_CON_AEN) == 0U);
    assert(mock_ovl0[MTK_OVL_SRC_CON / 4U] == 1U);

    /* 5. Verify all 6 SMPTE color bars were drawn with alpha=0xFF at y=150. */
    const uint32_t expected_bars[6] = {
        0xFFE11D48U, 0xFF16A34AU, 0xFF2563EBU,
        0xFF06B6D4U, 0xFFC026D3U, 0xFFF8FAFCU
    };
    uint32_t bar_w = MTK_PANEL_W / 6U;
    for (uint32_t i = 0U; i < 6U; i++) {
        uint32_t px = i * bar_w + 4U;
        uint32_t py = 150U; /* Inside color bar, above label text */
        uint32_t pixel = *(const uint32_t *)(mock_fb + py * MTK_FB_PITCH_BYTES + px * 4U);
        assert(pixel == expected_bars[i]);
    }
    /* Verify top banner accent line (y=125) */
    uint32_t accent = *(const uint32_t *)(mock_fb + 125U * MTK_FB_PITCH_BYTES + 10U * 4U);
    assert(accent == 0xFF5BC0BEU);

    /* 6. Verify plog contains full DTB GIC/UART/PMIC probe summary! */
    const struct meizu_ramoops_hdr *phdr = (const struct meizu_ramoops_hdr *)mock_plog;
    assert(phdr->sig == MEIZU_RAMOOPS_SIG);
    assert(phdr->size > 200U);
    char log_copy[4096];
    uint32_t n = phdr->size < (sizeof(log_copy) - 1U) ? phdr->size : (uint32_t)(sizeof(log_copy) - 1U);
    memcpy(log_copy, mock_plog + sizeof(*phdr), n);
    log_copy[n] = '\0';
    assert(strstr(log_copy, MTK_SOC_NAME) != NULL);
    assert(strstr(log_copy, "[DISARMED]") != NULL);
    assert(strstr(log_copy, "GIC   :") != NULL);
    assert(strstr(log_copy, "UART0 :") != NULL);
    assert(strstr(log_copy, "PMIC  :") != NULL);
    assert(strstr(log_copy, "XNUP  :") != NULL);

    /* 7. Verify XNUP payload parsing & XNU-8796 Milestone 1 boot_args handoff! */
    assert(ctx.payload.found);
    assert(ctx.payload.kernel_is_macho64);
    assert(ctx.payload.macho_seg_count == 1U);
    assert(ctx.payload.ramdisk_size == 64U);
    assert(ctx.xnu_ready);
    assert(ctx.boot_args.revision == MTK_BOOT_ARGS_REVISION2);
    assert(ctx.boot_args.version == MTK_BOOT_ARGS_VERSION2);
    assert(ctx.boot_args.virtBase == MTK_XNU_VIRT_BASE);
    assert((ctx.boot_args.physBase & (MTK_XNU_BASE_ALIGN - 1ULL)) == 0ULL);
    assert((ctx.boot_args.memSize & (MTK_XNU_BASE_ALIGN - 1ULL)) == 0ULL);
    assert(ctx.boot_args.memSize >= 0x40000000ULL);
    assert(ctx.boot_args.video.v_baseAddr == 0xBE3A0000ULL);
    assert(ctx.boot_args.video.v_rowBytes == MTK_FB_PITCH_BYTES);

    free(mock_fb);

    /* 8. Verify UART TX timeout safety when LSR.THRE is stuck at 0 (no hang!). */
    mock_uart[MTK_UART_LSR / 4U] = 0U;
    mock_uart[MTK_UART_THR / 4U] = 0xCAFEBABEU;
    ctx.fb_override_va = 0U;
    ctx.ovl0_base      = 0U;
    meizu_stage1_run(&ctx, dtb, 0x48000000ULL);
    assert(mock_uart[MTK_UART_THR / 4U] == 0xCAFEBABEU);

    printf("[PASS] test_full_stage1_pipeline (%s / %s)\n", MTK_BOARD_NAME, MTK_SOC_NAME);
}

int
main(void)
{
    printf("=== Meizu Stage-1 Host Test Suite [%s / %s] ===\n",
           MTK_BOARD_NAME, MTK_SOC_NAME);
    test_plog_ring_buffer();
    test_fdt_malformed_safety();
    test_full_stage1_pipeline();
    printf("ALL HOST C TESTS PASSED [%s / %s]!\n", MTK_BOARD_NAME, MTK_SOC_NAME);
    return 0;
}

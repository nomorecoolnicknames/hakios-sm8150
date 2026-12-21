/*
 * meizu_adt_builder.h
 *
 * Freestanding little-endian Apple DeviceTree (ADT) binary serializer for
 * HakiOS XNU-8796 on Meizu PRO 7 (MT6757CD) and Meizu MX6 (MT6797).
 *
 * Wire format (pexpert/pexpert/device_tree.h):
 *   Node header  : uint32_t n_properties; uint32_t n_children;
 *   Property     : char name[32]; uint32_t length; uint8_t value[align4(length)];
 *   Children     : n_children nested nodes immediately following properties.
 *
 * Rules upheld:
 *   - Strict 4-byte alignment & bounds-checking on every write (safe with MMU off).
 *   - Strictly excludes any watcher core from /cpus (prevents SMP rendezvous hang!).
 *   - Uses verified target MPIDRs, 13 MHz timebase, /arm-io MMIO ranges
 *     (PRO 7: 0x0c000000+0x0c000000; MX6: 0x10000000+0x0a000000), GICv3, UART0,
 *     mtk-fb, mtk-msdc, mtk-usb, CHRP NVRAM bank, /defaults, /pram, /chosen/memory-map.
 *   - Uses XNU_SERIAL placeholder ("HAKIOS0000000000", overridable at build time).
 */

#ifndef MEIZU_ADT_BUILDER_H
#define MEIZU_ADT_BUILDER_H

#include "meizu_mtkloader.h"

#define MZ_ADT_MAX_DEPTH            16U
#define MZ_ADT_NVRAM_BANK_SIZE      0x2000U

struct mz_adt_writer {
    uint8_t  *base;
    uint8_t  *cur;
    uint8_t  *end;
    uint32_t *counts[MZ_ADT_MAX_DEPTH];
    uint32_t  depth;
    bool      overflow;
};

struct mz_adt_params {
    uint64_t dram_base;
    uint64_t dram_size;
    uint64_t rd_pa;
    uint64_t rd_size;
    uint64_t sys_pa;
    uint64_t sys_size;
    bool     root_emmc;
    uint64_t panic_log_base;
    uint32_t panic_log_size;
    uint64_t timebase_hz;
    uint32_t num_cpus_offer;      /* number of cores to emit in /cpus */
    bool     exclude_watcher;     /* if true, never emit watcher_mpidr */
    uint32_t watcher_mpidr;       /* MPIDR of watcher core to exclude */
    uint64_t gicd_base;
    uint64_t gicd_size;
    uint64_t gicr_base;
    uint64_t gicr_size;
    uint64_t uart0_base;
    uint64_t ovl0_base;
    uint64_t mutex_base;
    uint64_t dsi0_base;
    uint64_t msdc0_base;
    uint64_t fb_pa;
    uint32_t fb_size;
    uint32_t panel_w;
    uint32_t panel_h;
    uint32_t panel_pitch;
    bool     panel_cmd_mode;
    uint64_t seed_entropy;        /* CNT(P)CT_EL0 or test seed */
};

static inline void mz_adt_put_u32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline void mz_adt_put_u64(uint8_t *dst, uint64_t v)
{
    mz_adt_put_u32(dst, (uint32_t)(v & 0xFFFFFFFFULL));
    mz_adt_put_u32(dst + 4, (uint32_t)(v >> 32));
}

static inline uint32_t mz_adt_get_u32(const uint8_t *src)
{
    return (uint32_t)src[0] |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static inline void mz_adt_inc_u32(uint32_t *slot)
{
    uint32_t v = mz_adt_get_u32((const uint8_t *)slot);
    mz_adt_put_u32((uint8_t *)slot, v + 1U);
}

static inline void mz_adt_prop(struct mz_adt_writer *w, const char *name,
                               const void *data, uint32_t len)
{
    uint32_t padded = (len + 3U) & ~3U;
    size_t need = 36U + (size_t)padded;

    if (w->overflow || w->depth == 0U || (size_t)(w->end - w->cur) < need) {
        w->overflow = true;
        return;
    }

    size_t nlen = mz_strlen(name);
    if (nlen > 31U) {
        nlen = 31U;
    }
    mz_memset(w->cur, 0, 32U);
    mz_memcpy(w->cur, name, nlen);
    mz_adt_put_u32(w->cur + 32U, len);
    if (padded > 0U) {
        mz_memset(w->cur + 36U, 0, padded);
        if (len > 0U && data != NULL) {
            mz_memcpy(w->cur + 36U, data, len);
        }
    }
    w->cur += need;
    mz_adt_inc_u32(&w->counts[w->depth - 1U][0]);
}

static inline void mz_adt_prop_str(struct mz_adt_writer *w, const char *name,
                                   const char *val)
{
    mz_adt_prop(w, name, val, (uint32_t)mz_strlen(val) + 1U);
}

static inline void mz_adt_prop_u32(struct mz_adt_writer *w, const char *name,
                                   uint32_t val)
{
    uint8_t b[4];
    mz_adt_put_u32(b, val);
    mz_adt_prop(w, name, b, 4U);
}

static inline void mz_adt_prop_u64(struct mz_adt_writer *w, const char *name,
                                   uint64_t val)
{
    uint8_t b[8];
    mz_adt_put_u64(b, val);
    mz_adt_prop(w, name, b, 8U);
}

static inline void mz_adt_prop_u64_arr(struct mz_adt_writer *w, const char *name,
                                       const uint64_t *vals, uint32_t count)
{
    uint8_t buf[64];
    if (count > 8U) {
        w->overflow = true;
        return;
    }
    for (uint32_t i = 0U; i < count; i++) {
        mz_adt_put_u64(buf + (i * 8U), vals[i]);
    }
    mz_adt_prop(w, name, buf, count * 8U);
}

static inline void mz_adt_prop_u32_arr(struct mz_adt_writer *w, const char *name,
                                       const uint32_t *vals, uint32_t count)
{
    uint8_t buf[32];
    if (count > 8U) {
        w->overflow = true;
        return;
    }
    for (uint32_t i = 0U; i < count; i++) {
        mz_adt_put_u32(buf + (i * 4U), vals[i]);
    }
    mz_adt_prop(w, name, buf, count * 4U);
}

static inline void mz_adt_prop_padded(struct mz_adt_writer *w, const char *name,
                                      const char *val, uint32_t size)
{
    uint8_t field[64];
    if (size > sizeof(field)) {
        w->overflow = true;
        return;
    }
    size_t vlen = mz_strlen(val);
    if (vlen >= size) {
        vlen = size - 1U;
    }
    mz_memset(field, 0, size);
    mz_memcpy(field, val, vlen);
    mz_adt_prop(w, name, field, size);
}

static inline void mz_adt_begin(struct mz_adt_writer *w, const char *name)
{
    if (w->overflow || w->depth >= MZ_ADT_MAX_DEPTH || (size_t)(w->end - w->cur) < 8U) {
        w->overflow = true;
        return;
    }
    if (w->depth > 0U) {
        mz_adt_inc_u32(&w->counts[w->depth - 1U][1]);
    }
    w->counts[w->depth++] = (uint32_t *)w->cur;
    mz_memset(w->cur, 0, 8U);
    w->cur += 8U;
    mz_adt_prop_str(w, "name", name);
}

static inline void mz_adt_end(struct mz_adt_writer *w)
{
    if (w->depth == 0U) {
        w->overflow = true;
        return;
    }
    w->depth--;
}

/* Build an empty valid CHRP NVRAM bank with Adler-32 checksum (IONVRAMCHRPHandler). */
static inline void mz_adt_nvram_chrp_hdr(uint8_t *h, uint8_t sig,
                                         uint32_t bytes, const char *name)
{
    uint16_t blocks = (uint16_t)(bytes / 16U);
    uint16_t sum;
    size_t nlen = mz_strlen(name);
    if (nlen > 12U) {
        nlen = 12U;
    }
    mz_memset(h, 0, 16U);
    h[0] = sig;
    h[2] = (uint8_t)(blocks & 0xFFU);
    h[3] = (uint8_t)(blocks >> 8);
    mz_memcpy(h + 4U, name, nlen);
    sum = h[0];
    for (uint32_t i = 2U; i < 16U; i++) {
        sum = (uint16_t)(sum + h[i]);
    }
    while (sum > 0xFFU) {
        sum = (uint16_t)((sum & 0xFFU) + (sum >> 8));
    }
    h[1] = (uint8_t)sum;
}

static inline void mz_adt_build_nvram(uint8_t *image, uint32_t bank_size)
{
    uint32_t lo = 1U;
    uint32_t hi = 0U;

    mz_memset(image, 0, bank_size);
    mz_adt_nvram_chrp_hdr(image, 0x5AU, 0x20U, "nvram");
    mz_adt_nvram_chrp_hdr(image + 0x20U, 0x70U, bank_size - 0x20U, "common");
    mz_adt_put_u32(image + 20U, 1U); /* generation = 1 */
    for (uint32_t i = 20U; i < bank_size; i++) {
        lo = (lo + image[i]) % 65521U;
        hi = (hi + lo) % 65521U;
    }
    mz_adt_put_u32(image + 16U, (hi << 16) | lo);
}

static inline uint64_t mz_arm_io_off(uint64_t pa)
{
    if (pa >= MZ_ARM_IO_BASE && pa < (MZ_ARM_IO_BASE + MZ_ARM_IO_SIZE)) {
        return pa - MZ_ARM_IO_BASE;
    }
    return 0ULL;
}

/*
 * Serialize complete Apple DeviceTree into [dt_buf, dt_buf + dt_cap).
 * Returns exact byte length on success, or 0 on error/overflow.
 */
static inline uint32_t mz_adt_build(uint8_t *dt_buf, uint32_t dt_cap,
                                    uint8_t *nvram_scratch,
                                    const struct mz_adt_params *p)
{
    struct mz_adt_writer w;
    uint8_t seed[64];
    uint64_t tb_hz = (p->timebase_hz != 0ULL) ? p->timebase_hz : MZ_TIMER_FREQ_HZ;

    if (dt_buf == NULL || nvram_scratch == NULL || p == NULL || dt_cap < 16384U) {
        return 0U;
    }

    w.base = dt_buf;
    w.cur = dt_buf;
    w.end = dt_buf + dt_cap;
    w.depth = 0U;
    w.overflow = false;

    for (uint32_t i = 0U; i < 64U; i++) {
        seed[i] = (uint8_t)((p->seed_entropy >> (i & 7U)) ^ (uint64_t)(i * 37U + 0xA5U));
    }

    /* ---- / (root) ---- */
    mz_adt_begin(&w, "device-tree");
    mz_adt_prop_str(&w, "target-type", "D22");
    mz_adt_prop_str(&w, "manufacturer", "Apple Inc.");
    mz_adt_prop_str(&w, "target-sub-type", "D22AP");
    {
        static const char root_compat[] = "D22AP\0iPhone10,3\0AppleARM";
        mz_adt_prop(&w, "compatible", root_compat, (uint32_t)sizeof(root_compat));
    }
    mz_adt_prop_str(&w, "model", "iPhone10,3");
    mz_adt_prop_str(&w, "device_type", "bootrom");
    mz_adt_prop_str(&w, "platform-name", "t8015");
    mz_adt_prop_padded(&w, "serial-number", XNU_SERIAL, 32U);
    mz_adt_prop_padded(&w, "mlb-serial-number", XNU_SERIAL "MLB", 32U);
    mz_adt_prop_padded(&w, "model-number", "MQAC2", 32U);
    mz_adt_prop_padded(&w, "region-info", "LL/A", 32U);
    mz_adt_prop_padded(&w, "regulatory-model-number", "A1865", 32U);
    mz_adt_prop_u32(&w, "#address-cells", 2U);
    mz_adt_prop_u32(&w, "#size-cells", 2U);

    /* ---- /chosen ---- */
    mz_adt_begin(&w, "chosen");
    mz_adt_prop_str(&w, "darwin-board", MZ_BOARD_NAME);
    mz_adt_prop_str(&w, "soc-name", MZ_SOC_NAME);
    mz_adt_prop(&w, "random-seed", seed, (uint32_t)sizeof(seed));
    mz_adt_prop_u64(&w, "dram-base", p->dram_base);
    mz_adt_prop_u64(&w, "dram-size", p->dram_size);
    mz_adt_prop_u32(&w, "debug-enabled", 1U);
    mz_adt_prop_u32(&w, "display-scale", 3U);
    mz_adt_prop_u32(&w, "display-rotation", 0U);
    mz_adt_prop_str(&w, "psci-method", "smc");
    {
        static const uint8_t wifi_mac[6] = { 0x02U, 0x52U, 0x44U, 0x57U, 0x00U, 0x01U };
        static const uint8_t bt_mac[6]   = { 0x02U, 0x52U, 0x44U, 0x57U, 0x00U, 0x02U };
        static const uint8_t manifest_hash[48] = { 'r', 'e', 'd', 'w', 'o', 'o', 'd' };
        static const uint8_t sw_behavior[16] = { 0 };
        mz_adt_prop_u64(&w, "unique-chip-id", 0x000052445730001ULL);
        mz_adt_prop_u32(&w, "chip-id", 0x8015U);
        mz_adt_prop_u32(&w, "board-id", 0x06U);
        mz_adt_prop(&w, "mac-address-wifi0", wifi_mac, 6U);
        mz_adt_prop(&w, "mac-address-bluetooth0", bt_mac, 6U);
        mz_adt_prop(&w, "boot-manifest-hash", manifest_hash, 48U);
        mz_adt_prop(&w, "software-behavior", sw_behavior, 16U);
    }
    mz_adt_prop_str(&w, "firmware-version", "iBoot-8422.100.650");
    mz_adt_prop_u32(&w, "certificate-production-status", 1U);
    mz_adt_prop_u32(&w, "certificate-security-mode", 1U);
    mz_adt_prop_u32(&w, "effective-production-status-ap", 1U);
    mz_adt_prop_u32(&w, "effective-security-mode-ap", 1U);
    mz_adt_prop_u32(&w, "secure-boot", 1U);
    mz_adt_prop_u32(&w, "production-cert", 1U);
    mz_adt_prop_u32(&w, "development-cert", 0U);
    mz_adt_prop_u32(&w, "embedded-panic-log-size", p->panic_log_size);

    mz_adt_build_nvram(nvram_scratch, MZ_ADT_NVRAM_BANK_SIZE);
    mz_adt_prop_u32(&w, "nvram-bank-size", MZ_ADT_NVRAM_BANK_SIZE);
    mz_adt_prop_u32(&w, "nvram-bank-count", 1U);
    mz_adt_prop_u32(&w, "nvram-current-bank", 0U);
    mz_adt_prop(&w, "nvram-proxy-data", nvram_scratch, MZ_ADT_NVRAM_BANK_SIZE);

    /* ---- /chosen/memory-map ---- */
    mz_adt_begin(&w, "memory-map");
    if (p->sys_size != 0ULL) {
        uint64_t sys_reg[2] = { p->sys_pa, p->sys_size };
        mz_adt_prop_u64_arr(&w, "RAMDisk", sys_reg, 2U);
        if (p->rd_size != 0ULL) {
            uint64_t rd_reg[2] = { p->rd_pa, p->rd_size };
            mz_adt_prop_u64_arr(&w, "RAMDisk1", rd_reg, 2U);
        }
    } else if (p->rd_size != 0ULL) {
        uint64_t rd_reg[2] = { p->rd_pa, p->rd_size };
        mz_adt_prop_u64_arr(&w, p->root_emmc ? "RAMDisk1" : "RAMDisk", rd_reg, 2U);
    }
    mz_adt_end(&w); /* memory-map */
    mz_adt_end(&w); /* chosen */

    /* ---- /defaults ---- */
    mz_adt_begin(&w, "defaults");
    mz_adt_prop_u32(&w, "kern.vm_compressor", 2U);
    mz_adt_end(&w);

    /* ---- /product ---- */
    mz_adt_begin(&w, "product");
    mz_adt_prop_str(&w, "product-name", "iPhone X");
    mz_adt_prop_str(&w, "product-description", "iPhone X");
    mz_adt_prop_str(&w, "artwork-device-idiom", "phone");
    mz_adt_prop_str(&w, "artwork-display-gamut", "sRGB");
    mz_adt_prop_u32(&w, "artwork-scale-factor", 3U);
    mz_adt_prop_u32(&w, "artwork-device-subtype", 2436U);
    mz_adt_prop_u32(&w, "oled-display", MZ_PANEL_IS_OLED);
    mz_adt_prop_u32(&w, "device-perf-memory-class", 4U);
    mz_adt_end(&w);

    /* ---- /options ---- */
    mz_adt_begin(&w, "options");
    mz_adt_end(&w);

    /* ---- /pram ---- */
    mz_adt_begin(&w, "pram");
    {
        uint64_t pram_reg[2] = { p->panic_log_base, (uint64_t)p->panic_log_size };
        mz_adt_prop_u64_arr(&w, "reg", pram_reg, 2U);
    }
    mz_adt_end(&w);

    /* ---- /cpus (strictly excluding watcher core!) ---- */
    mz_adt_begin(&w, "cpus");
    {
        uint32_t want = p->num_cpus_offer;
        uint32_t max_allowed = p->exclude_watcher ? MZ_MAX_OFFER_CPUS : MZ_NUM_CPUS;
        uint32_t emitted = 0U;
        if (want == 0U) {
            want = 1U;
        }
        if (want > max_allowed) {
            want = max_allowed;
        }
        for (uint32_t idx = 0U; idx < MZ_NUM_CPUS && emitted < want; idx++) {
            uint32_t mpidr = mz_core_order_mpidr[idx];
            if (p->exclude_watcher && mpidr == p->watcher_mpidr) {
                continue;
            }
            char cname[8];
            cname[0] = 'c';
            cname[1] = 'p';
            cname[2] = 'u';
            if (emitted < 10U) {
                cname[3] = (char)('0' + emitted);
                cname[4] = '\0';
            } else {
                cname[3] = (char)('0' + (emitted / 10U));
                cname[4] = (char)('0' + (emitted % 10U));
                cname[5] = '\0';
            }
            mz_adt_begin(&w, cname);
            mz_adt_prop_str(&w, "device_type", "cpu");
            mz_adt_prop_str(&w, "state", (emitted == 0U) ? "running" : "waiting");
            mz_adt_prop_u32(&w, "reg", mpidr);
            mz_adt_prop_u32(&w, "cpu-id", emitted);
            mz_adt_prop_u64(&w, "timebase-frequency", tb_hz);
            mz_adt_prop_u64(&w, "fixed-frequency", tb_hz);
            mz_adt_prop_u64(&w, "clock-frequency",
                            mz_core_is_small[idx] ? MZ_CPU_LITTLE_FREQ_HZ : MZ_CPU_BIG_FREQ_HZ);
            mz_adt_prop_u64(&w, "bus-frequency", 100000000ULL);
            mz_adt_prop_u64(&w, "memory-frequency", 100000000ULL);
            mz_adt_prop_u64(&w, "peripheral-frequency", 26000000ULL);
            if (mz_core_is_small[idx]) {
                mz_adt_prop_u32(&w, "small-core", 1U);
            }
            mz_adt_end(&w);
            emitted++;
        }
    }
    mz_adt_end(&w); /* cpus */

    /* ---- /arm-io ---- */
    mz_adt_begin(&w, "arm-io");
    mz_adt_prop_str(&w, "device_type", MZ_BOARD_NAME);
    {
        uint64_t ranges[3] = { 0ULL, MZ_ARM_IO_BASE, MZ_ARM_IO_SIZE };
        mz_adt_prop_u64_arr(&w, "ranges", ranges, 3U);
    }
    mz_adt_prop_u32(&w, "#address-cells", 2U);
    mz_adt_prop_u32(&w, "#size-cells", 2U);

    /* /arm-io/gic */
    mz_adt_begin(&w, "gic");
    mz_adt_prop_str(&w, "device_type", "interrupt-controller");
    mz_adt_prop_str(&w, "compatible", "arm,gic-v3");
    {
        uint64_t gicd_b = p->gicd_base ? p->gicd_base : MZ_GICD_BASE;
        uint64_t gicd_s = p->gicd_size ? p->gicd_size : MZ_GICD_SIZE;
        uint64_t gicr_b = p->gicr_base ? p->gicr_base : MZ_GICR_BASE;
        uint64_t gicr_s = p->gicr_size ? p->gicr_size : MZ_GICR_SIZE;
        uint64_t gic_reg[4] = {
            mz_arm_io_off(gicd_b), gicd_s,
            mz_arm_io_off(gicr_b), gicr_s
        };
        uint64_t sysirq_reg[4] = {
            mz_arm_io_off(MZ_SYSIRQ_BANK0_BASE), 0x1000ULL,
            mz_arm_io_off(MZ_SYSIRQ_BANK1_BASE), 0x1000ULL
        };
        mz_adt_prop_u64_arr(&w, "reg", gic_reg, 4U);
        mz_adt_prop_u64_arr(&w, "sysirq-reg", sysirq_reg, 4U);
    }
    mz_adt_end(&w);

    /* /arm-io/uart0 */
    mz_adt_begin(&w, "uart0");
    mz_adt_prop_str(&w, "device_type", "uart");
    mz_adt_prop_str(&w, "compatible", "mediatek,mt6577-uart");
    {
        uint64_t ub = p->uart0_base ? p->uart0_base : MZ_UART0_BASE;
        uint64_t uart_reg[2] = { mz_arm_io_off(ub), MZ_UART0_SIZE };
        uint32_t uart_irq[3] = { 0U, MZ_UART0_SPI, 8U };
        mz_adt_prop_u64_arr(&w, "reg", uart_reg, 2U);
        mz_adt_prop_u32_arr(&w, "interrupts", uart_irq, 3U);
    }
    mz_adt_prop_u32(&w, "boot-console", 1U);
    mz_adt_end(&w);

    /* /arm-io/mtk-fb */
    mz_adt_begin(&w, "mtk-fb");
    mz_adt_prop_str(&w, "device_type", "display");
    mz_adt_prop_str(&w, "compatible", "mediatek,mtk-fb");
    {
        uint64_t ovl_b = p->ovl0_base ? p->ovl0_base : MZ_DISP_OVL0_BASE;
        uint64_t mut_b = p->mutex_base ? p->mutex_base : MZ_DISP_MUTEX_BASE;
        uint64_t dsi_b = p->dsi0_base ? p->dsi0_base : MZ_DSI0_BASE;
        uint64_t fb_regs[6] = {
            mz_arm_io_off(ovl_b), 0x1000ULL,
            mz_arm_io_off(mut_b), 0x1000ULL,
            mz_arm_io_off(dsi_b), 0x1000ULL
        };
        mz_adt_prop_u64_arr(&w, "reg", fb_regs, 6U);
    }
    mz_adt_prop_u64(&w, "fb-base", p->fb_pa);
    mz_adt_prop_u32(&w, "fb-size", p->fb_size);
    mz_adt_prop_u32(&w, "panel-width", p->panel_w ? p->panel_w : MZ_PANEL_W);
    mz_adt_prop_u32(&w, "panel-height", p->panel_h ? p->panel_h : MZ_PANEL_H);
    mz_adt_prop_u32(&w, "panel-pitch", p->panel_pitch ? p->panel_pitch : MZ_PANEL_PITCH);
    mz_adt_prop_u32(&w, "cmd-mode", p->panel_cmd_mode ? 1U : 0U);
    mz_adt_end(&w);

    /* /arm-io/mtk-msdc */
    mz_adt_begin(&w, "mtk-msdc");
    mz_adt_prop_str(&w, "device_type", "storage");
    mz_adt_prop_str(&w, "compatible", "mediatek,mtk-msdc");
    {
        uint64_t mb = p->msdc0_base ? p->msdc0_base : MZ_MSDC0_BASE;
        uint64_t msdc_reg[2] = { mz_arm_io_off(mb), MZ_MSDC0_SIZE };
        uint32_t msdc_irq[3] = { 0U, MZ_MSDC0_SPI, 8U };
        mz_adt_prop_u64_arr(&w, "reg", msdc_reg, 2U);
        mz_adt_prop_u32_arr(&w, "interrupts", msdc_irq, 3U);
    }
    mz_adt_end(&w);

    /* /arm-io/mtk-usb */
    mz_adt_begin(&w, "mtk-usb");
    mz_adt_prop_str(&w, "device_type", "usb");
    mz_adt_prop_str(&w, "compatible", "mediatek,mtk-ssusb");
    {
        uint64_t usb_reg[6] = {
            mz_arm_io_off(MZ_SSUSB_BASE),      MZ_SSUSB_SIZE,
            mz_arm_io_off(MZ_SSUSB_SIF_BASE),  MZ_SSUSB_SIF_SIZE,
            mz_arm_io_off(MZ_SSUSB_SIF2_BASE), MZ_SSUSB_SIF2_SIZE
        };
        mz_adt_prop_u64_arr(&w, "reg", usb_reg, 6U);
    }
    mz_adt_end(&w);

    mz_adt_end(&w); /* arm-io */
    mz_adt_end(&w); /* device-tree */

    if (w.overflow || w.depth != 0U) {
        return 0U;
    }
    return (uint32_t)(w.cur - w.base);
}

#endif /* MEIZU_ADT_BUILDER_H */

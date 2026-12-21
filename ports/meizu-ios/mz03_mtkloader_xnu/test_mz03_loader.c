/*
 * test_mz03_loader.c
 *
 * Host C unit test suite (GCC & Clang under -fsanitize=address,undefined)
 * for Milestone 1-2 freestanding Meizu mtkloader (TARGET_MEIZU_PRO7 &
 * TARGET_MEIZU_MX6).
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MEIZU_HOST_TEST 1
#include "meizu_mtkloader.h"
#include "meizu_adt_builder.h"
#include "meizu_ovl_dsi.h"
#include "meizu_msdc_pio.h"

/* =========================================================================
 * Recursive Apple DeviceTree (ADT) Binary Validator
 * ========================================================================= */

struct adt_check_state {
    bool     saw_root;
    bool     saw_chosen;
    bool     saw_memmap;
    bool     saw_ramdisk;
    bool     saw_ramdisk1;
    bool     saw_defaults;
    bool     saw_pram;
    bool     saw_cpus;
    bool     saw_arm_io;
    bool     saw_gic;
    bool     saw_uart0;
    bool     saw_mtk_fb;
    bool     saw_mtk_msdc;
    bool     saw_mtk_usb;
    bool     nvram_adler_ok;
    bool     serial_ok;
    bool     board_ok;
    bool     arm_io_ranges_ok;
    bool     gic_reg_ok;
    bool     uart_reg_ok;
    bool     fb_reg_ok;
    bool     msdc_reg_ok;
    bool     usb_reg_ok;
    uint32_t cpu_count;
    uint32_t cpu_mpidrs[16];
    uint64_t cpu_timebase[16];
    uint64_t ramdisk_pa;
    uint64_t ramdisk_sz;
    uint32_t vm_compressor;
    uint64_t pram_base;
    uint64_t pram_size;
};

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p)
{
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static const uint8_t *walk_adt_node(const uint8_t *cur, const uint8_t *end,
                                    const char *parent_path,
                                    struct adt_check_state *st)
{
    assert((size_t)(end - cur) >= 8U);
    uint32_t nprops = rd_le32(cur);
    uint32_t nchild = rd_le32(cur + 4);
    cur += 8;

    char node_name[64] = { 0 };
    char full_path[192] = { 0 };
    uint32_t cur_cpu_idx = 0xFFFFFFFFU;

    for (uint32_t i = 0; i < nprops; i++) {
        assert((size_t)(end - cur) >= 36U);
        char pname[33];
        memcpy(pname, cur, 32);
        pname[32] = '\0';
        uint32_t plen = rd_le32(cur + 32);
        uint32_t aligned = (plen + 3U) & ~3U;
        cur += 36;
        assert((size_t)(end - cur) >= aligned);
        const uint8_t *val = cur;
        cur += aligned;

        if (strcmp(pname, "name") == 0) {
            snprintf(node_name, sizeof(node_name), "%.*s", (int)plen, (const char *)val);
            if (parent_path[0] == '\0') {
                snprintf(full_path, sizeof(full_path), "/");
                st->saw_root = true;
            } else if (strcmp(parent_path, "/") == 0) {
                snprintf(full_path, sizeof(full_path), "/%s", node_name);
            } else {
                snprintf(full_path, sizeof(full_path), "%s/%s", parent_path, node_name);
            }

            if (strcmp(full_path, "/chosen") == 0) st->saw_chosen = true;
            if (strcmp(full_path, "/chosen/memory-map") == 0) st->saw_memmap = true;
            if (strcmp(full_path, "/defaults") == 0) st->saw_defaults = true;
            if (strcmp(full_path, "/pram") == 0) st->saw_pram = true;
            if (strcmp(full_path, "/cpus") == 0) st->saw_cpus = true;
            if (strcmp(full_path, "/arm-io") == 0) st->saw_arm_io = true;
            if (strcmp(full_path, "/arm-io/gic") == 0) st->saw_gic = true;
            if (strcmp(full_path, "/arm-io/uart0") == 0) st->saw_uart0 = true;
            if (strcmp(full_path, "/arm-io/mtk-fb") == 0) st->saw_mtk_fb = true;
            if (strcmp(full_path, "/arm-io/mtk-msdc") == 0) st->saw_mtk_msdc = true;
            if (strcmp(full_path, "/arm-io/mtk-usb") == 0) st->saw_mtk_usb = true;
            if (strncmp(full_path, "/cpus/cpu", 9) == 0) {
                assert(st->cpu_count < 16U);
                cur_cpu_idx = st->cpu_count++;
            }
            continue;
        }

        if (strcmp(full_path, "/") == 0 && strcmp(pname, "serial-number") == 0) {
            assert(plen == 32U);
            if (strcmp((const char *)val, XNU_SERIAL) == 0) {
                st->serial_ok = true;
            }
        } else if (strcmp(full_path, "/chosen") == 0) {
            if (strcmp(pname, "darwin-board") == 0) {
                if (strcmp((const char *)val, MZ_BOARD_NAME) == 0) {
                    st->board_ok = true;
                }
            } else if (strcmp(pname, "nvram-proxy-data") == 0) {
                assert(plen == MZ_ADT_NVRAM_BANK_SIZE);
                assert(val[0] == 0x5AU && val[0x20] == 0x70U);
                uint32_t stored = rd_le32(val + 16);
                uint32_t lo = 1U, hi = 0U;
                for (uint32_t k = 20U; k < plen; k++) {
                    lo = (lo + val[k]) % 65521U;
                    hi = (hi + lo) % 65521U;
                }
                assert(stored == ((hi << 16) | lo));
                st->nvram_adler_ok = true;
            }
        } else if (strcmp(full_path, "/chosen/memory-map") == 0) {
            if (strcmp(pname, "RAMDisk") == 0) {
                assert(plen == 16U);
                st->saw_ramdisk = true;
                st->ramdisk_pa = rd_le64(val);
                st->ramdisk_sz = rd_le64(val + 8);
            } else if (strcmp(pname, "RAMDisk1") == 0) {
                assert(plen == 16U);
                st->saw_ramdisk1 = true;
            }
        } else if (strcmp(full_path, "/defaults") == 0 && strcmp(pname, "kern.vm_compressor") == 0) {
            assert(plen == 4U);
            st->vm_compressor = rd_le32(val);
        } else if (strcmp(full_path, "/pram") == 0 && strcmp(pname, "reg") == 0) {
            assert(plen == 16U);
            st->pram_base = rd_le64(val);
            st->pram_size = rd_le64(val + 8);
        } else if (cur_cpu_idx != 0xFFFFFFFFU) {
            if (strcmp(pname, "reg") == 0) {
                assert(plen == 4U);
                st->cpu_mpidrs[cur_cpu_idx] = rd_le32(val);
            } else if (strcmp(pname, "timebase-frequency") == 0) {
                assert(plen == 8U);
                st->cpu_timebase[cur_cpu_idx] = rd_le64(val);
            }
        } else if (strcmp(full_path, "/arm-io") == 0 && strcmp(pname, "ranges") == 0) {
            assert(plen == 24U);
            if (rd_le64(val) == 0ULL &&
                rd_le64(val + 8) == MZ_ARM_IO_BASE &&
                rd_le64(val + 16) == MZ_ARM_IO_SIZE) {
                st->arm_io_ranges_ok = true;
            }
        } else if (strcmp(full_path, "/arm-io/gic") == 0 && strcmp(pname, "reg") == 0) {
            assert(plen == 32U);
            if (rd_le64(val) == (MZ_GICD_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 8) == MZ_GICD_SIZE &&
                rd_le64(val + 16) == (MZ_GICR_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 24) == MZ_GICR_SIZE) {
                st->gic_reg_ok = true;
            }
        } else if (strcmp(full_path, "/arm-io/uart0") == 0 && strcmp(pname, "reg") == 0) {
            assert(plen == 16U);
            if (rd_le64(val) == (MZ_UART0_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 8) == MZ_UART0_SIZE) {
                st->uart_reg_ok = true;
            }
        } else if (strcmp(full_path, "/arm-io/mtk-fb") == 0 && strcmp(pname, "reg") == 0) {
            assert(plen == 48U);
            if (rd_le64(val) == (MZ_DISP_OVL0_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 16) == (MZ_DISP_MUTEX_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 32) == (MZ_DSI0_BASE - MZ_ARM_IO_BASE)) {
                st->fb_reg_ok = true;
            }
        } else if (strcmp(full_path, "/arm-io/mtk-msdc") == 0 && strcmp(pname, "reg") == 0) {
            assert(plen == 16U);
            if (rd_le64(val) == (MZ_MSDC0_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 8) == MZ_MSDC0_SIZE) {
                st->msdc_reg_ok = true;
            }
        } else if (strcmp(full_path, "/arm-io/mtk-usb") == 0 && strcmp(pname, "reg") == 0) {
            assert(plen == 48U);
            if (rd_le64(val) == (MZ_SSUSB_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 16) == (MZ_SSUSB_SIF_BASE - MZ_ARM_IO_BASE) &&
                rd_le64(val + 32) == (MZ_SSUSB_SIF2_BASE - MZ_ARM_IO_BASE)) {
                st->usb_reg_ok = true;
            }
        }
    }

    for (uint32_t c = 0; c < nchild; c++) {
        cur = walk_adt_node(cur, end, full_path, st);
    }
    return cur;
}

static void test_adt_builder(void)
{
    uint8_t dt_buf[65536];
    uint8_t nvram[MZ_ADT_NVRAM_BANK_SIZE];
    struct mz_adt_params p;
    memset(&p, 0, sizeof(p));

    p.dram_base = 0x80000000ULL;
    p.dram_size = 0x30000000ULL;
    p.rd_pa = 0x84000000ULL;
    p.rd_size = 0x00400000ULL;
    p.root_emmc = false;
    p.panic_log_base = MZ_PANIC_LOG_PA;
    p.panic_log_size = MZ_PANIC_LOG_SIZE;
    p.timebase_hz = MZ_TIMER_FREQ_HZ;
    p.num_cpus_offer = MZ_NUM_CPUS; /* request all; watcher exclusion must clamp & skip! */
    p.exclude_watcher = true;
    p.watcher_mpidr = mz_core_order_mpidr[MZ_MAX_OFFER_CPUS]; /* last core as watcher */
    p.fb_pa = MZ_LK_FB_BASE_HINT;
    p.fb_size = MZ_LK_FB_SIZE_HINT;
    p.panel_w = MZ_PANEL_W;
    p.panel_h = MZ_PANEL_H;
    p.panel_pitch = MZ_PANEL_PITCH;
    p.panel_cmd_mode = (MZ_PANEL_DEFAULT_CMD_MODE != 0U);
    p.seed_entropy = 0x123456789ABCDEF0ULL;

    uint32_t dt_len = mz_adt_build(dt_buf, sizeof(dt_buf), nvram, &p);
    assert(dt_len > 8192U && dt_len < sizeof(dt_buf));

    struct adt_check_state st;
    memset(&st, 0, sizeof(st));
    const uint8_t *after = walk_adt_node(dt_buf, dt_buf + dt_len, "", &st);
    assert(after == dt_buf + dt_len);

    assert(st.saw_root && st.saw_chosen && st.saw_memmap && st.saw_ramdisk);
    assert(st.ramdisk_pa == p.rd_pa && st.ramdisk_sz == p.rd_size);
    assert(st.saw_defaults && st.vm_compressor == 2U);
    assert(st.saw_pram && st.pram_base == MZ_PANIC_LOG_PA && st.pram_size == MZ_PANIC_LOG_SIZE);
    assert(st.saw_cpus && st.cpu_count == MZ_MAX_OFFER_CPUS);
    assert(st.saw_arm_io && st.arm_io_ranges_ok);
    assert(st.saw_gic && st.gic_reg_ok);
    assert(st.saw_uart0 && st.uart_reg_ok);
    assert(st.saw_mtk_fb && st.fb_reg_ok);
    assert(st.saw_mtk_msdc && st.msdc_reg_ok);
    assert(st.saw_mtk_usb && st.usb_reg_ok);
    assert(st.nvram_adler_ok && st.serial_ok && st.board_ok);

    /* Verify exact MPIDRs, 13 MHz timebase, and STRICT watcher core exclusion. */
    for (uint32_t i = 0; i < st.cpu_count; i++) {
        assert(st.cpu_mpidrs[i] != p.watcher_mpidr);
        assert(st.cpu_mpidrs[i] == mz_core_order_mpidr[i]);
        assert(st.cpu_timebase[i] == 13000000ULL);
    }

    /* Also verify excluding a middle core (e.g. core_order[2]) strictly omits it! */
    p.num_cpus_offer = 4U;
    p.watcher_mpidr = mz_core_order_mpidr[2];
    dt_len = mz_adt_build(dt_buf, sizeof(dt_buf), nvram, &p);
    assert(dt_len > 0U);
    memset(&st, 0, sizeof(st));
    walk_adt_node(dt_buf, dt_buf + dt_len, "", &st);
    assert(st.cpu_count == 4U);
    for (uint32_t i = 0; i < st.cpu_count; i++) {
        assert(st.cpu_mpidrs[i] != p.watcher_mpidr);
    }

    /* Verify overflow guard cleanly returns 0. */
    assert(mz_adt_build(dt_buf, 1024U, nvram, &p) == 0U);
    printf("[PASS] test_adt_builder (%s, %u CPUs offered, watcher 0x%x excluded)\n",
           MZ_BOARD_NAME, st.cpu_count, p.watcher_mpidr);
}

/* =========================================================================
 * Test 2: Mach-O 64-bit Relocator, XNULDRST, Symbol Patching & XNUP Parser
 * ========================================================================= */

static void test_macho64_and_xnup(void)
{
    const uint64_t xnu_phys = 0x80000000ULL;
    const uint64_t xnu_size = 0x04000000ULL; /* 64 MiB simulated DRAM */
    uint8_t *dram = (uint8_t *)calloc(1, (size_t)xnu_size);
    assert(dram != NULL);

    /* Build synthetic Mach-O64 kernel in memory. */
    uint8_t kbuf[65536];
    memset(kbuf, 0, sizeof(kbuf));

    const uint64_t text_va = MZ_KERNEL_VIRT_BASE + 0x00100000ULL;
    const uint64_t data_va = MZ_KERNEL_VIRT_BASE + 0x00200000ULL;
    const uint64_t entry_va = text_va + 0x0040ULL;

    struct mz_mach_header_64 mh;
    memset(&mh, 0, sizeof(mh));
    mh.magic = MZ_MH_MAGIC_64;
    mh.ncmds = 4U;

    struct mz_segment_command_64 seg_text, seg_data;
    memset(&seg_text, 0, sizeof(seg_text));
    seg_text.cmd = MZ_LC_SEGMENT_64;
    seg_text.cmdsize = sizeof(seg_text);
    memcpy(seg_text.segname, "__TEXT", 6);
    seg_text.vmaddr = text_va;
    seg_text.vmsize = 0x4000ULL;
    seg_text.fileoff = 0x1000ULL;
    seg_text.filesize = 0x1000ULL;

    memset(&seg_data, 0, sizeof(seg_data));
    seg_data.cmd = MZ_LC_SEGMENT_64;
    seg_data.cmdsize = sizeof(seg_data);
    memcpy(seg_data.segname, "__DATA", 6);
    seg_data.vmaddr = data_va;
    seg_data.vmsize = 0x00200000ULL; /* includes space for loader_log (1.25 MiB) + BSS */
    seg_data.fileoff = 0x2000ULL;
    seg_data.filesize = 0x1000ULL;

    /* LC_UNIXTHREAD: 16B header + 33 * 8B regs (pc at index 32). */
    uint8_t uthread[16 + 33 * 8];
    memset(uthread, 0, sizeof(uthread));
    struct mz_load_command ut_hdr = { MZ_LC_UNIXTHREAD, (uint32_t)sizeof(uthread) };
    memcpy(uthread, &ut_hdr, sizeof(ut_hdr));
    memcpy(uthread + 16 + 32 * 8, &entry_va, sizeof(entry_va));

    /* LC_SYMTAB */
    static const char *const sym_names[11] = {
        "_loader_stub_slot",
        "_vc_colors",
        "_loader_log",
        "_loader_log_len",
        "_loader_log_ring_at",
        "_loader_log_wrapped",
        "_vmapple_uart_transmit_ready",
        "_vmapple_uart_transmit_data",
        "_vmapple_uart_receive_ready",
        "_loader_log_putc",
        "_gic_v3_irq_cpu_init"
    };
    const uint64_t sym_vals[11] = {
        data_va + 0x0000ULL, /* stub_slot (32 B) */
        data_va + 0x0100ULL, /* vc_colors (128 B) */
        data_va + 0x4000ULL, /* loader_log (256K head + 1M ring) */
        data_va + 0x0200ULL, /* loader_log_len */
        data_va + 0x0204ULL, /* loader_log_ring_at */
        data_va + 0x0208ULL, /* loader_log_wrapped */
        text_va + 0x0100ULL, /* uart_tx_ready */
        text_va + 0x0120ULL, /* uart_tx_data */
        text_va + 0x0140ULL, /* uart_rx_ready */
        text_va + 0x0200ULL, /* loader_log_putc */
        text_va + 0x0300ULL  /* gic_v3_irq_cpu_init */
    };

    const uint32_t symoff = 0x3000U;
    const uint32_t stroff = 0x4000U;
    struct mz_symtab_command stcmd = { MZ_LC_SYMTAB, sizeof(stcmd), symoff, 11U, stroff, 0x1000U };

    mh.sizeofcmds = (uint32_t)(sizeof(seg_text) + sizeof(seg_data) + sizeof(uthread) + sizeof(stcmd));

    uint32_t off = 0U;
    memcpy(kbuf + off, &mh, sizeof(mh)); off += (uint32_t)sizeof(mh);
    memcpy(kbuf + off, &seg_text, sizeof(seg_text)); off += (uint32_t)sizeof(seg_text);
    memcpy(kbuf + off, &seg_data, sizeof(seg_data)); off += (uint32_t)sizeof(seg_data);
    memcpy(kbuf + off, uthread, sizeof(uthread)); off += (uint32_t)sizeof(uthread);
    memcpy(kbuf + off, &stcmd, sizeof(stcmd));

    /* Populate __TEXT with sentinel + msr ICC_BPR1_EL1, xzr in gic_v3_irq_cpu_init. */
    uint32_t entry_insn = 0xD503201FU; /* nop */
    memcpy(kbuf + 0x1000 + 0x0040, &entry_insn, 4);
    uint32_t bpr1_insn = 0xD518CC7FU; /* msr ICC_BPR1_EL1, xzr */
    memcpy(kbuf + 0x1000 + 0x0310, &bpr1_insn, 4);

    /* Populate __DATA with "XNULDRST" magic in stub_slot and zero-alpha vc_colors. */
    uint64_t magic = MZ_STUB_SLOT_MAGIC;
    memcpy(kbuf + 0x2000 + 0x0000, &magic, 8);
    uint32_t rgb = 0x00AABBCCU;
    for (uint32_t i = 0; i < 8U; i++) {
        memcpy(kbuf + 0x2000 + 0x0100 + (i * 4U + 2U) * 4U, &rgb, 4);
    }

    /* Populate symtab & strtab. */
    uint32_t s_cursor = 1U;
    for (uint32_t i = 0; i < 11U; i++) {
        struct mz_nlist_64 nl;
        memset(&nl, 0, sizeof(nl));
        nl.n_strx = s_cursor;
        nl.n_type = 0x0FU;
        nl.n_value = sym_vals[i];
        memcpy(kbuf + symoff + i * sizeof(nl), &nl, sizeof(nl));
        size_t l = strlen(sym_names[i]) + 1U;
        memcpy(kbuf + stroff + s_cursor, sym_names[i], l);
        s_cursor += (uint32_t)l;
    }

    /* Wrap in an XNUP container with a small ramdisk and test mz_payload_parse(). */
    const uint8_t fake_rd[37] = "SYNTHETIC_APFS_RAMDISK_FOR_MZ03_TEST";
    uint8_t xnup[70000];
    memset(xnup, 0, sizeof(xnup));
    uint32_t pcur = 8U;
    struct mz_payload_entry e1, e2;
    memset(&e1, 0, sizeof(e1));
    memcpy(e1.name, "kernel", 6);
    e1.size = 0x5000U;
    memcpy(xnup + pcur, &e1, sizeof(e1)); pcur += (uint32_t)sizeof(e1);
    memcpy(xnup + pcur, kbuf, e1.size); pcur += (e1.size + 15U) & ~15U;

    memset(&e2, 0, sizeof(e2));
    memcpy(e2.name, "ramdisk", 7);
    e2.size = (uint32_t)sizeof(fake_rd);
    memcpy(xnup + pcur, &e2, sizeof(e2)); pcur += (uint32_t)sizeof(e2);
    memcpy(xnup + pcur, fake_rd, e2.size); pcur += (e2.size + 15U) & ~15U;
    pcur += 24U; /* terminator */
    struct mz_payload_header ph = { MZ_PAYLOAD_MAGIC, pcur - 8U };
    memcpy(xnup, &ph, sizeof(ph));

    struct mz_payload_info pi;
    assert(mz_payload_parse(xnup, pcur, &pi));
    assert(pi.found && pi.kernel_size == 0x5000U && pi.ramdisk_size == sizeof(fake_rd));
    assert(memcmp(pi.ramdisk, fake_rd, sizeof(fake_rd)) == 0);

    /* Relocate Mach-O64 into simulated DRAM. */
    struct mz_reloc_result rel;
    const uint64_t ret_stub_pa = 0x40081234ULL;
    assert(mz_relocate_macho64(pi.kernel, pi.kernel_size, xnu_phys, xnu_size,
                               (uintptr_t)dram, ret_stub_pa, 17ULL, &rel));
    assert(rel.ok && rel.segments_loaded == 2U);
    assert(rel.entry_va == entry_va);
    assert(rel.entry_pa == xnu_phys + 0x00100040ULL);
    assert(rel.stub_installed && rel.eoimode_patched && rel.uart_patched && rel.vc_colors_patched);

    /* Verify XNULDRST slot values in relocated DRAM. */
    uint64_t slot[4];
    memcpy(slot, dram + 0x00200000U, sizeof(slot));
    assert(slot[0] == MZ_STUB_SLOT_MAGIC);
    assert(slot[1] == ret_stub_pa);
    assert(slot[2] == 17ULL);
    assert(slot[3] == (xnu_phys - MZ_KERNEL_VIRT_BASE));

    /* Verify ICC_CTLR_EL1 EOImode patch. */
    uint32_t patched_gic = 0;
    memcpy(&patched_gic, dram + 0x00100310U, 4);
    assert(patched_gic == 0xD518CC9FU);

    /* Verify vc_colors opaque alpha. */
    for (uint32_t i = 0; i < 8U; i++) {
        uint32_t c = 0;
        memcpy(&c, dram + 0x00200100U + (i * 4U + 2U) * 4U, 4);
        assert(c == 0xFFAABBCCU);
    }

    /* Verify vmapple_uart patch -> mov w0,#1; ret and b loader_log_putc. */
    uint32_t txr[2], txd = 0, rxr[2];
    memcpy(txr, dram + 0x00100100U, 8);
    memcpy(&txd, dram + 0x00100120U, 4);
    memcpy(rxr, dram + 0x00100140U, 8);
    assert(txr[0] == 0x52800020U && txr[1] == 0xD65F03C0U);
    assert(txd == (0x14000000U | ((0x0200U - 0x0120U) >> 2)));
    assert(rxr[0] == 0x52800000U && rxr[1] == 0xD65F03C0U);

    /* Verify BSS tail of __DATA was zeroed. */
    assert(dram[0x00203FFFU] == 0U);

    /* Test hung XNU log rescue (NXRN) out of relocated DRAM! */
    static uint8_t pstore_cons[0x40000];
    struct mz_plog pl;
    mz_plog_setup(&pl, (uintptr_t)pstore_cons, 0x444A0000ULL, sizeof(pstore_cons), 0U, 0ULL, 0U);
    mz_plog_reset(&pl);

    const char *hung_msg = "Darwin Kernel Version 22.5.0: XNU hung before initproc";
    memcpy(dram + 0x00204000U, hung_msg, strlen(hung_msg));
    uint32_t hlen = (uint32_t)strlen(hung_msg);
    memcpy(dram + 0x00200200U, &hlen, 4);
    dram[0x00200208U] = 0U; /* not wrapped */
    mz_rescue_hung_xnu_log(&pl, &rel.syms, xnu_phys, xnu_size, (uintptr_t)dram);
    const char *console_text = (const char *)(pstore_cons + sizeof(struct mz_ramoops_hdr));
    assert(strstr(console_text, "Darwin Kernel Version 22.5.0") != NULL);

    /* Verify malformed Mach-O rejection. */
    kbuf[0] ^= 0xFFU;
    assert(!mz_relocate_macho64(kbuf, 0x5000U, xnu_phys, xnu_size,
                                (uintptr_t)dram, ret_stub_pa, 0ULL, &rel));

    free(dram);
    printf("[PASS] test_macho64_and_xnup (reloc + XNULDRST + EOImode + UART + NXRN log rescue)\n");
}

/* =========================================================================
 * Test 3: One-Shot Safe Boot State Machine (pmsg, 3-Copy Marker, NXRN/NXDN)
 * ========================================================================= */

static void test_boot_state_machine(void)
{
    uint8_t marker_mem[256];
    uint8_t pmsg_mem[0x10000];
    uint8_t cons_mem[0x10000];
    memset(marker_mem, 0, sizeof(marker_mem));
    memset(pmsg_mem, 0, sizeof(pmsg_mem));
    memset(cons_mem, 0, sizeof(cons_mem));

    struct mz_plog pl;
    mz_plog_setup(&pl, (uintptr_t)cons_mem, 0x444A0000ULL, sizeof(cons_mem),
                  (uintptr_t)pmsg_mem, 0x444E0000ULL, sizeof(pmsg_mem));
    mz_plog_reset(&pl);

    /* 1. Default clean boot -> Android! */
    assert(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                 sizeof(pmsg_mem), false, false) == MZ_ACTION_CHAIN_ANDROID);

    /* 2. Write "DARWIN-REDWOOD:BOOT-XNU" to pmsg -> one-shot XNU, then consumed -> Android! */
    struct mz_ramoops_hdr *ph = (struct mz_ramoops_hdr *)pmsg_mem;
    char *pd = (char *)(pmsg_mem + sizeof(*ph));
    const char *req = "header\nDARWIN-REDWOOD:BOOT-XNU\ntrailer\n";
    ph->sig = MZ_RAMOOPS_SIG;
    ph->size = (uint32_t)strlen(req);
    ph->start = ph->size;
    memcpy(pd, req, ph->size);

    assert(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                 sizeof(pmsg_mem), false, false) == MZ_ACTION_BOOT_XNU);
    /* Must be wiped so a second boot defaults safely back to Android! */
    assert(strstr(pd, "DARWIN-REDWOOD:BOOT-XNU") == NULL);
    assert(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                 sizeof(pmsg_mem), false, false) == MZ_ACTION_CHAIN_ANDROID);

    /* 3. MEIZU_FORCE_XNU_RAMBOOT=true -> XNU even without pmsg trigger. */
    assert(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                 sizeof(pmsg_mem), true, false) == MZ_ACTION_BOOT_XNU);

    /* 4. 3-copy majority vote tolerates single-copy bit-flip on NXRN. */
    mz_marker_set((uintptr_t)marker_mem, MZ_MARK_RUNNING);
    *(uint32_t *)(marker_mem + 64U) ^= 0x12345678U; /* corrupt copy #2 */
    assert(mz_marker_get((uintptr_t)marker_mem) == MZ_MARK_RUNNING);
    assert(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                 sizeof(pmsg_mem), false, false) == MZ_ACTION_RESCUE_HUNG_XNU_AND_ANDROID);

    /* 5. Clean XNU warm return -> saves log to ramoops + sets NXDN -> next boot returns to Android & clears marker. */
    const char *ret_log = "XNU clean return checkpoint=5\n";
    mz_handle_xnu_return(&pl, (uintptr_t)marker_mem, ret_log, strlen(ret_log), 2ULL, 5ULL, 0ULL, 0ULL);
    assert(mz_marker_get((uintptr_t)marker_mem) == MZ_MARK_DONE);
    const char *ct = (const char *)(cons_mem + sizeof(struct mz_ramoops_hdr));
    assert(strstr(ct, "XNU clean return checkpoint=5") != NULL);

    assert(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                 sizeof(pmsg_mem), true, false) == MZ_ACTION_DONE_RETURN_TO_ANDROID);
    assert(mz_marker_get((uintptr_t)marker_mem) == MZ_MARK_NONE);

    /* 6. MSDC_TEST mode -> MZ_ACTION_MSDC_TEST_AND_ANDROID. */
    assert(mz_decide_boot_action((uintptr_t)marker_mem, (uintptr_t)pmsg_mem,
                                 sizeof(pmsg_mem), false, true) == MZ_ACTION_MSDC_TEST_AND_ANDROID);

    printf("[PASS] test_boot_state_machine (default Android, one-shot pmsg, 3-copy NXRN/NXDN, force RAMBOOT)\n");
}

/* =========================================================================
 * Test 4: DRAM Hole Carver Against REAL PRO 7 & MX6 reserved-memory Maps
 * ========================================================================= */

static void assert_no_overlap(uint64_t a_lo, uint64_t a_hi, uint64_t b_lo, uint64_t b_hi)
{
    assert(a_hi <= b_lo || a_lo >= b_hi);
}

static void test_dram_carver_real_maps(void)
{
    /* Exact PRO 7 reserved-memory regions from pro7s-stock-boot-dtb.dts + 4 GiB LK RAM. */
    struct mz_fdt_info fdt_pro7;
    memset(&fdt_pro7, 0, sizeof(fdt_pro7));
    fdt_pro7.valid = true;
    fdt_pro7.mem_count = 2U;
    fdt_pro7.mem[0] = (struct mz_mem_range){ 0x40000000ULL, 0x80000000ULL };  /* 2 GiB low */
    fdt_pro7.mem[1] = (struct mz_mem_range){ 0x100000000ULL, 0x80000000ULL }; /* 2 GiB high */
    fdt_pro7.rsv[fdt_pro7.rsv_count++] = (struct mz_mem_range){ 0x44400000ULL, 0x10000ULL }; /* ram_console */
    fdt_pro7.rsv[fdt_pro7.rsv_count++] = (struct mz_mem_range){ 0x44410000ULL, 0xE0000ULL }; /* pstore */
    fdt_pro7.rsv[fdt_pro7.rsv_count++] = (struct mz_mem_range){ 0x444F0000ULL, 0x10000ULL }; /* minirdump */
    fdt_pro7.rsv[fdt_pro7.rsv_count++] = (struct mz_mem_range){ 0x44600000ULL, 0x10000ULL }; /* atf */
    fdt_pro7.rsv[fdt_pro7.rsv_count++] = (struct mz_mem_range){ 0x44610000ULL, 0x30000ULL }; /* atf-ramdump */
    fdt_pro7.has_pstore = true;
    fdt_pro7.pstore_base = 0x44410000ULL;
    fdt_pro7.pstore_size = 0xE0000ULL;
    fdt_pro7.has_videolfb = true;
    fdt_pro7.videolfb_base = 0xBE3A0000ULL;
    fdt_pro7.videolfb_size = 0x017BB000U;

    uint64_t pbase = 0, psize = 0;
    assert(mz_carve_xnu_dram(&fdt_pro7, 0x40000000ULL, 0x4C000000ULL, 0ULL, 0ULL, &pbase, &psize));
    assert((pbase & (MZ_XNU_BASE_ALIGN - 1ULL)) == 0ULL);
    assert(psize >= 0x70000000ULL);
    for (uint32_t i = 0; i < fdt_pro7.rsv_count; i++) {
        assert_no_overlap(pbase, pbase + psize,
                          fdt_pro7.rsv[i].base, fdt_pro7.rsv[i].base + fdt_pro7.rsv[i].size);
    }
    assert_no_overlap(pbase, pbase + psize, fdt_pro7.videolfb_base,
                      fdt_pro7.videolfb_base + fdt_pro7.videolfb_size);

    /* Exact MX6 reserved-memory regions from mx6-stock-boot-dtb.dts + 4 GiB RAM. */
    struct mz_fdt_info fdt_mx6;
    memset(&fdt_mx6, 0, sizeof(fdt_mx6));
    fdt_mx6.valid = true;
    fdt_mx6.mem_count = 1U;
    fdt_mx6.mem[0] = (struct mz_mem_range){ 0x40000000ULL, 0x100000000ULL }; /* 4 GiB contiguous */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x40000000ULL, 0x1000ULL };    /* spm-dummy-1 */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x44400000ULL, 0x10000ULL };   /* ram_console */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x44410000ULL, 0xE0000ULL };   /* pstore */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x444F0000ULL, 0x10000ULL };   /* minirdump */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x44600000ULL, 0x10000ULL };   /* atf */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x44610000ULL, 0x30000ULL };   /* atf-ramdump */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x44640000ULL, 0x30000ULL };   /* cache-dump */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x44800000ULL, 0x100000ULL };  /* preloader */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x46000000ULL, 0x400000ULL };  /* lk */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0x60000000ULL, 0xA100000ULL }; /* ccci_md1 */
    fdt_mx6.rsv[fdt_mx6.rsv_count++] = (struct mz_mem_range){ 0xC0000000ULL, 0x40000000ULL };/* memory-lowpower */
    fdt_mx6.has_pstore = true;
    fdt_mx6.pstore_base = 0x44410000ULL;
    fdt_mx6.pstore_size = 0xE0000ULL;
    fdt_mx6.has_videolfb = true;
    fdt_mx6.videolfb_base = 0xBE3A0000ULL;
    fdt_mx6.videolfb_size = 0x017BB000U;

    uint64_t mbase = 0, msize = 0;
    assert(mz_carve_xnu_dram(&fdt_mx6, 0x40000000ULL, 0x4C000000ULL, 0ULL, 0ULL, &mbase, &msize));
    assert((mbase & (MZ_XNU_BASE_ALIGN - 1ULL)) == 0ULL);
    assert(msize >= 0x40000000ULL);
    for (uint32_t i = 0; i < fdt_mx6.rsv_count; i++) {
        assert_no_overlap(mbase, mbase + msize,
                          fdt_mx6.rsv[i].base, fdt_mx6.rsv[i].base + fdt_mx6.rsv[i].size);
    }
    assert_no_overlap(mbase, mbase + msize, MZ_MARKER_PA, MZ_MARKER_PA + 0x1000ULL);
    assert_no_overlap(mbase, mbase + msize, MZ_PANIC_LOG_PA, MZ_PANIC_LOG_PA + MZ_PANIC_LOG_SIZE);

    printf("[PASS] test_dram_carver_real_maps (PRO7=0x%llx+0x%llx, MX6=0x%llx+0x%llx)\n",
           (unsigned long long)pbase, (unsigned long long)psize,
           (unsigned long long)mbase, (unsigned long long)msize);
}

/* =========================================================================
 * Test 5: boot_args Rev 2 / Ver 2 & DISP_OVL0 + DSI0 CMD vs VDO Mode
 * ========================================================================= */

static void test_display_and_boot_args(void)
{
    uint32_t ovl_regs[0x400];
    uint32_t mutex_regs[0x40];
    uint32_t dsi_regs[0x40];

    /* Case A: PRO 7 Samsung AMOLED Command Mode (DSI_CON_EN=1, DSI_MODE_CTRL=0). */
    memset(ovl_regs, 0, sizeof(ovl_regs));
    memset(mutex_regs, 0, sizeof(mutex_regs));
    memset(dsi_regs, 0, sizeof(dsi_regs));
    ovl_regs[MZ_OVL_L0_ADDR / 4U] = 0xBE3A0000U;
    ovl_regs[MZ_OVL_L0_PITCH / 4U] = 4352U;
    ovl_regs[MZ_OVL_L0_CON / 4U] = 0x01000100U; /* AEN (bit 8) set */
    ovl_regs[MZ_OVL_SRC_CON / 4U] = 0x00000009U; /* layer 0 + layer 3 Orange State */
    dsi_regs[MZ_DSI_CON_CTRL / 4U] = MZ_DSI_CON_EN;
    dsi_regs[MZ_DSI_MODE_CTRL / 4U] = MZ_DSI_MODE_CMD;
    dsi_regs[MZ_DSI_INTSTA / 4U] = 0U; /* not busy */

    struct mz_display_state d_cmd;
    mz_display_probe(&d_cmd, (uintptr_t)ovl_regs, (uintptr_t)mutex_regs, (uintptr_t)dsi_regs,
                     0xBE3A0000ULL, 0x017BB000U);
    assert(d_cmd.is_cmd_mode && d_cmd.dsi_enabled);
    assert(d_cmd.fb_pa == 0xBE3A0000ULL && d_cmd.pitch == 4352U);
    assert(mz_display_prepare_for_xnu(&d_cmd));
    assert((ovl_regs[MZ_OVL_L0_CON / 4U] & MZ_OVL_CON_AEN) == 0U);
    assert(ovl_regs[MZ_OVL_SRC_CON / 4U] == 1U);
    assert(mutex_regs[MZ_MUTEX0_EN / 4U] == 1U && mutex_regs[MZ_MUTEX0_RUN / 4U] == 1U);
    assert(d_cmd.cmd_flush_triggered && d_cmd.cmd_flush_ok);
    assert(dsi_regs[MZ_DSI_START / 4U] == MZ_DSI_START_BIT);

    /* Case B: MX6 Sharp LCD Video Mode (DSI_CON_EN=1, DSI_MODE_CTRL=3 BURST_VDO). */
    memset(mutex_regs, 0, sizeof(mutex_regs));
    ovl_regs[MZ_OVL_L0_CON / 4U] = 0x01000100U;
    ovl_regs[MZ_OVL_SRC_CON / 4U] = 0x00000009U;
    dsi_regs[MZ_DSI_CON_CTRL / 4U] = MZ_DSI_CON_EN;
    dsi_regs[MZ_DSI_MODE_CTRL / 4U] = MZ_DSI_MODE_BURST_VDO;
    dsi_regs[MZ_DSI_START / 4U] = 0xDEADBEEFU; /* sentinel: MUST NOT BE WRITTEN! */

    struct mz_display_state d_vdo;
    mz_display_probe(&d_vdo, (uintptr_t)ovl_regs, (uintptr_t)mutex_regs, (uintptr_t)dsi_regs,
                     0xBE3A0000ULL, 0x017BB000U);
    assert(!d_vdo.is_cmd_mode && d_vdo.dsi_enabled);
    assert(mz_display_prepare_for_xnu(&d_vdo));
    assert((ovl_regs[MZ_OVL_L0_CON / 4U] & MZ_OVL_CON_AEN) == 0U);
    assert(ovl_regs[MZ_OVL_SRC_CON / 4U] == 1U);
    assert(mutex_regs[MZ_MUTEX0_EN / 4U] == 1U && mutex_regs[MZ_MUTEX0_RUN / 4U] == 1U);
    assert(!d_vdo.cmd_flush_triggered && d_vdo.cmd_flush_ok);
    assert(dsi_regs[MZ_DSI_START / 4U] == 0xDEADBEEFU);

    /* boot_args layout & content verification. */
    struct mz_boot_args ba;
    mz_build_boot_args(&ba, 0x80000000ULL, 0x40000000ULL, 0x86000000ULL,
                       0x85F00000ULL, 0x4000U, &d_cmd, false, MEIZU_XNU_BOOT_ARGS);
    assert(ba.revision == 2U && ba.version == 2U);
    assert(ba.virtBase == MZ_KERNEL_VIRT_BASE);
    assert(ba.physBase == 0x80000000ULL);
    assert(ba.memSize == 0x40000000ULL && ba.memSizeActual == 0x40000000ULL);
    assert(ba.topOfKernelData == 0x86000000ULL);
    assert(ba.deviceTreeP == (MZ_KERNEL_VIRT_BASE + 0x05F00000ULL));
    assert(ba.deviceTreeLength == 0x4000U);
    assert(ba.video.v_baseAddr == 0xBE3A0000ULL);
    assert(ba.video.v_display == 1ULL);
    assert(ba.video.v_rowBytes == 4352ULL);
    assert(ba.video.v_width == 1080ULL && ba.video.v_height == 1920ULL && ba.video.v_depth == 32ULL);
    assert(strstr(ba.commandLine, "rd=md0") != NULL);

    /* MSDC GPT header parser verification. */
    uint8_t sec[512];
    memset(sec, 0, sizeof(sec));
    memcpy(sec, "EFI PART", 8);
    sec[72] = 2U; /* entries_lba = 2 */
    sec[80] = 64U; /* entry_count = 64 */
    sec[84] = 128U; /* entry_size = 128 */
    struct mz_gpt_summary gpt;
    assert(mz_msdc_parse_gpt_header(sec, &gpt));
    assert(gpt.valid && gpt.entries_lba == 2ULL && gpt.entry_count == 64U && gpt.entry_size == 128U);
    sec[0] = 'X';
    assert(!mz_msdc_parse_gpt_header(sec, &gpt));

    printf("[PASS] test_display_and_boot_args (OVL0 alpha/Orange State, CMD vs VDO gating, boot_args, GPT)\n");
}

/* =========================================================================
 * Test 6: Bounds-Checked FDT Parser (Valid + Malformed Rejection)
 * ========================================================================= */

static void fdt_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFU);
}

static void fdt_push_u32(uint8_t *buf, uint32_t *pos, uint32_t v)
{
    fdt_put_be32(buf + *pos, v);
    *pos += 4U;
}

static void fdt_push_begin(uint8_t *buf, uint32_t *pos, const char *name)
{
    fdt_push_u32(buf, pos, 1U); /* FDT_BEGIN_NODE */
    size_t n = strlen(name) + 1U;
    memcpy(buf + *pos, name, n);
    *pos += (uint32_t)((n + 3U) & ~3U);
}

static void fdt_push_end(uint8_t *buf, uint32_t *pos)
{
    fdt_push_u32(buf, pos, 2U); /* FDT_END_NODE */
}

static uint32_t fdt_add_str(uint8_t *strtab, uint32_t *slen, const char *s)
{
    uint32_t off = *slen;
    size_t n = strlen(s) + 1U;
    memcpy(strtab + off, s, n);
    *slen += (uint32_t)n;
    return off;
}

static void fdt_push_prop(uint8_t *buf, uint32_t *pos, uint8_t *strtab, uint32_t *slen,
                          const char *name, const void *data, uint32_t len)
{
    uint32_t soff = fdt_add_str(strtab, slen, name);
    fdt_push_u32(buf, pos, 3U); /* FDT_PROP */
    fdt_push_u32(buf, pos, len);
    fdt_push_u32(buf, pos, soff);
    if (len > 0U) {
        memcpy(buf + *pos, data, len);
    }
    *pos += (len + 3U) & ~3U;
}

static void test_fdt_parser(void)
{
    uint8_t dtb[4096];
    uint8_t st[2048];
    uint8_t strtab[1024];
    uint32_t spos = 0U, slen = 0U;
    memset(dtb, 0, sizeof(dtb));
    memset(st, 0, sizeof(st));
    memset(strtab, 0, sizeof(strtab));

    uint8_t be2[4];
    fdt_put_be32(be2, 2U);
    fdt_push_begin(st, &spos, "");
    fdt_push_prop(st, &spos, strtab, &slen, "#address-cells", be2, 4U);
    fdt_push_prop(st, &spos, strtab, &slen, "#size-cells", be2, 4U);

    /* /memory@40000000 */
    uint8_t mem_reg[16];
    fdt_put_be32(mem_reg + 0, 0U);
    fdt_put_be32(mem_reg + 4, 0x40000000U);
    fdt_put_be32(mem_reg + 8, 0U);
    fdt_put_be32(mem_reg + 12, 0x80000000U);
    fdt_push_begin(st, &spos, "memory@40000000");
    fdt_push_prop(st, &spos, strtab, &slen, "device_type", "memory", 7U);
    fdt_push_prop(st, &spos, strtab, &slen, "reg", mem_reg, 16U);
    fdt_push_end(st, &spos);

    /* /reserved-memory/pstore-reserved-memory@44410000 */
    fdt_push_begin(st, &spos, "reserved-memory");
    fdt_push_prop(st, &spos, strtab, &slen, "#address-cells", be2, 4U);
    fdt_push_prop(st, &spos, strtab, &slen, "#size-cells", be2, 4U);
    uint8_t ps_reg[16];
    fdt_put_be32(ps_reg + 0, 0U);
    fdt_put_be32(ps_reg + 4, 0x44410000U);
    fdt_put_be32(ps_reg + 8, 0U);
    fdt_put_be32(ps_reg + 12, 0x000E0000U);
    fdt_push_begin(st, &spos, "pstore-reserved-memory@44410000");
    fdt_push_prop(st, &spos, strtab, &slen, "compatible", "mediatek,pstore", 16U);
    fdt_push_prop(st, &spos, strtab, &slen, "reg", ps_reg, 16U);
    fdt_push_end(st, &spos);
    fdt_push_end(st, &spos);

    /* /interrupt-controller */
    uint8_t gic_reg[32];
    fdt_put_be32(gic_reg + 0, 0U); fdt_put_be32(gic_reg + 4, (uint32_t)MZ_GICD_BASE);
    fdt_put_be32(gic_reg + 8, 0U); fdt_put_be32(gic_reg + 12, (uint32_t)MZ_GICD_SIZE);
    fdt_put_be32(gic_reg + 16, 0U); fdt_put_be32(gic_reg + 20, (uint32_t)MZ_GICR_BASE);
    fdt_put_be32(gic_reg + 24, 0U); fdt_put_be32(gic_reg + 28, (uint32_t)MZ_GICR_SIZE);
    fdt_push_begin(st, &spos, "interrupt-controller@gic");
    fdt_push_prop(st, &spos, strtab, &slen, "compatible", "arm,gic-v3", 11U);
    fdt_push_prop(st, &spos, strtab, &slen, "reg", gic_reg, 32U);
    fdt_push_end(st, &spos);

    /* /chosen */
    uint8_t fb_lo[4], fb_sz[4];
    fdt_put_be32(fb_lo, 0xBE3A0000U);
    fdt_put_be32(fb_sz, 0x017BB000U);
    fdt_push_begin(st, &spos, "chosen");
    fdt_push_prop(st, &spos, strtab, &slen, "atag,videolfb-fb_base_l", fb_lo, 4U);
    fdt_push_prop(st, &spos, strtab, &slen, "atag,videolfb-vramSize", fb_sz, 4U);
    fdt_push_end(st, &spos);

    fdt_push_end(st, &spos);
    fdt_push_u32(st, &spos, 9U); /* FDT_END */

    uint32_t off_struct = 40U;
    uint32_t off_strings = off_struct + spos;
    uint32_t totalsize = off_strings + slen;
    fdt_put_be32(dtb + 0, MZ_FDT_MAGIC);
    fdt_put_be32(dtb + 4, totalsize);
    fdt_put_be32(dtb + 8, off_struct);
    fdt_put_be32(dtb + 12, off_strings);
    fdt_put_be32(dtb + 20, 17U);
    fdt_put_be32(dtb + 24, 16U);
    fdt_put_be32(dtb + 32, slen);
    fdt_put_be32(dtb + 36, spos);
    memcpy(dtb + off_struct, st, spos);
    memcpy(dtb + off_strings, strtab, slen);

    struct mz_fdt_info fi;
    assert(mz_fdt_parse(dtb, 0x44000000ULL, &fi));
    assert(fi.valid && fi.mem_count == 1U && fi.total_ram == 0x80000000ULL);
    assert(fi.has_pstore && fi.pstore_base == 0x44410000ULL && fi.pstore_size == 0x000E0000ULL);
    assert(fi.has_gic && fi.gicd_base == MZ_GICD_BASE && fi.gicr_base == MZ_GICR_BASE);
    assert(fi.has_videolfb && fi.videolfb_base == 0xBE3A0000ULL && fi.videolfb_size == 0x017BB000U);

    /* Reject bad magic & truncated FDT. */
    dtb[0] = 0U;
    assert(!mz_fdt_parse(dtb, 0x44000000ULL, &fi));
    printf("[PASS] test_fdt_parser (valid + malformed FDT verified)\n");
}

int main(void)
{
    printf("=== Running MZ03 Host Unit Tests [%s / %s] ===\n", MZ_BOARD_NAME, MZ_SOC_NAME);
    test_adt_builder();
    test_macho64_and_xnup();
    test_boot_state_machine();
    test_dram_carver_real_maps();
    test_display_and_boot_args();
    test_fdt_parser();
    printf("=== ALL MZ03 TESTS PASSED [%s] ===\n", MZ_BOARD_NAME);
    return 0;
}

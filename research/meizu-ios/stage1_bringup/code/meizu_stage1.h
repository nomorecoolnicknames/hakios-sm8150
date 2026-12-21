/*
 * meizu_stage1.h
 *
 * Public structures and entry points for the freestanding AArch64 Stage-1
 * mtkloader prototype targeting Meizu PRO 7 (MT6757CD) and Meizu MX6 (MT6797).
 *
 * Cleanly testable both on AArch64 bare metal and on x86_64/arm64 hosts
 * (with GCC & Clang ASan+UBSan via -DMEIZU_STAGE1_HOST_TEST).
 */

#ifndef MEIZU_STAGE1_H
#define MEIZU_STAGE1_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../mtk_meizu_board_defs.h"

/* =========================================================================
 * Constants
 * ========================================================================= */

#define MEIZU_FDT_MAGIC             0xD00DFEEDU
#define MEIZU_FDT_BEGIN_NODE        0x00000001U
#define MEIZU_FDT_END_NODE          0x00000002U
#define MEIZU_FDT_PROP              0x00000003U
#define MEIZU_FDT_NOP               0x00000004U
#define MEIZU_FDT_END               0x00000009U

#define MEIZU_RAMOOPS_SIG           0x43474244U /* "DBGC" (Android pstore) */
#define MEIZU_FALLBACK_PLOG_SIZE    8192U

#define MEIZU_MAX_MEM_REGIONS       8U
#define MEIZU_MAX_RSV_REGIONS       16U
#define MEIZU_MAX_PROBED_CPUS       16U
#define MEIZU_BOOTARGS_MAX          512U
#define MEIZU_COMPAT_MAX            64U

#define MEIZU_MH_MAGIC_64           0xFEEDFACFU
#define MEIZU_LC_SEGMENT_64         0x00000019U
#define MEIZU_LC_UNIXTHREAD         0x00000005U

/* Default Milestone 0 behavior: diagnostic banner + log, do not jump to XNU. */
#ifndef MEIZU_ENABLE_XNU_JUMP
#define MEIZU_ENABLE_XNU_JUMP       0
#endif

/* =========================================================================
 * Android pstore / ramoops Ring Buffer ("DBGC")
 * ========================================================================= */

struct meizu_ramoops_hdr {
    uint32_t sig;
    uint32_t start;
    uint32_t size;
};

struct meizu_plog {
    uintptr_t base;
    uint32_t  total_size;
    uint32_t  cap;
    bool      from_dtb;
};

/* =========================================================================
 * Hardware & DTB Probe Structures
 * ========================================================================= */

struct meizu_mem_range {
    uint64_t base;
    uint64_t size;
};

struct meizu_fdt_info {
    bool     valid;
    uint64_t dtb_pa;
    uint32_t totalsize;
    uint32_t version;

    /* /memory */
    uint32_t               mem_count;
    struct meizu_mem_range mem[MEIZU_MAX_MEM_REGIONS];
    uint64_t               total_ram_bytes;

    /* /reserved-memory */
    uint32_t               rsv_count;
    struct meizu_mem_range rsv[MEIZU_MAX_RSV_REGIONS];

    /* /reserved-memory/ramoops */
    bool     has_ramoops;
    uint64_t ramoops_base;
    uint64_t ramoops_size;
    uint32_t ramoops_record_size;
    uint32_t ramoops_console_size;
    uint32_t ramoops_pmsg_size;

    /* /chosen */
    bool     has_bootargs;
    char     bootargs[MEIZU_BOOTARGS_MAX];
    bool     has_videolfb;
    uint64_t videolfb_base;
    uint32_t videolfb_size;
    uint32_t videolfb_fps;
    char     videolfb_lcm[MEIZU_COMPAT_MAX];

    /* simple-framebuffer */
    bool     has_simplefb;
    uint64_t simplefb_base;
    uint64_t simplefb_size;
    uint32_t simplefb_width;
    uint32_t simplefb_height;
    uint32_t simplefb_stride;
    char     simplefb_format[32];

    /* GIC probe (resolves PRO 7 GICv3 vs GIC-400 & MX6 GICR discrepancy) */
    bool     has_gic;
    char     gic_compat[MEIZU_COMPAT_MAX];
    uint64_t gic_reg0_base;
    uint64_t gic_reg0_size;
    uint64_t gic_reg1_base;
    uint64_t gic_reg1_size;

    /* sysirq / intpol probe */
    bool     has_sysirq;
    uint64_t sysirq_bank0_base;
    uint64_t sysirq_bank0_size;
    uint64_t sysirq_bank1_base;
    uint64_t sysirq_bank1_size;

    /* UART0 probe */
    bool     has_uart;
    char     uart_compat[MEIZU_COMPAT_MAX];
    uint64_t uart_base;
    uint32_t uart_spi;
    uint32_t uart_irq_flags;
    uint32_t uart_clock_hz;

    /* TOPRGU WDT probe */
    bool     has_wdt;
    uint64_t wdt_base;

    /* PMIC / PWRAP probe (read-only! zero PMIC writes in Stage-1) */
    bool     has_pmic;
    char     pmic_compat[MEIZU_COMPAT_MAX];
    uint64_t pwrap_base;
    uint32_t pwrap_spi;

    /* /cpus probe */
    uint32_t cpu_count;
    uint64_t cpu_mpidr[MEIZU_MAX_PROBED_CPUS];
};

struct meizu_sysregs {
    uint64_t current_el;
    uint64_t mpidr_el1;
    uint64_t cntfrq_el0;
    uint64_t cntpct_el0;
    uint64_t cntvct_el0;
    uint64_t sctlr;
    uint64_t id_aa64mmfr0;
    uint64_t id_aa64isar0;
};

struct meizu_fb_state {
    uintptr_t base;
    uint64_t  pa;
    uint32_t  width;
    uint32_t  height;
    uint32_t  pitch;
    uint32_t  ovl0_src_before;
    uint32_t  ovl0_con_before;
    uint32_t  ovl0_pitch_reg;
    uint32_t  ovl0_addr_reg;
    bool      ovl0_cleared;
    bool      active;
    const char *source;
};

/* =========================================================================
 * XNUP Payload & XNU-8796 boot_args (pexpert/pexpert/arm64/boot.h)
 * ========================================================================= */

struct meizu_payload_header {
    uint32_t magic; /* MTK_XNUP_MAGIC ("XNUP") */
    uint32_t size;  /* byte length of entries following this header */
};

struct meizu_payload_entry {
    char     name[16];
    uint32_t size;
    uint32_t reserved;
};

struct meizu_payload_info {
    bool           found;
    const uint8_t *kernel;
    uint32_t       kernel_size;
    bool           kernel_is_macho64;
    uint32_t       macho_ncmds;
    uint32_t       macho_seg_count;
    uint64_t       macho_entry_va;
    uint64_t       macho_min_va;
    uint64_t       macho_max_va;
    const uint8_t *ramdisk;
    uint32_t       ramdisk_size;
};

struct meizu_boot_video {
    uint64_t v_baseAddr;
    uint64_t v_display;
    uint64_t v_rowBytes;
    uint64_t v_width;
    uint64_t v_height;
    uint64_t v_depth;
};

struct meizu_boot_args {
    uint16_t                revision;
    uint16_t                version;
    uint64_t                virtBase;
    uint64_t                physBase;
    uint64_t                memSize;
    uint64_t                topOfKernelData;
    struct meizu_boot_video video;
    uint32_t                machineType;
    uint64_t                deviceTreeP;
    uint32_t                deviceTreeLength;
    char                    commandLine[MTK_BOOT_LINE_LENGTH];
    uint64_t                bootFlags;
    uint64_t                memSizeActual;
};

_Static_assert(__builtin_offsetof(struct meizu_boot_args, virtBase) == 8U,
               "boot_args.virtBase offset mismatch");
_Static_assert(__builtin_offsetof(struct meizu_boot_args, physBase) == 16U,
               "boot_args.physBase offset mismatch");
_Static_assert(__builtin_offsetof(struct meizu_boot_args, video) == 40U,
               "boot_args.video offset mismatch");
_Static_assert(__builtin_offsetof(struct meizu_boot_args, deviceTreeP) == 96U,
               "boot_args.deviceTreeP offset mismatch");
_Static_assert(__builtin_offsetof(struct meizu_boot_args, commandLine) == 108U,
               "boot_args.commandLine offset mismatch");
_Static_assert(__builtin_offsetof(struct meizu_boot_args, bootFlags) == 720U,
               "boot_args.bootFlags offset mismatch");

/* =========================================================================
 * Stage-1 Context (injectable bases for clean host unit testing)
 * ========================================================================= */

struct meizu_stage1_ctx {
    uintptr_t               wdt_base;
    uintptr_t               uart_base;
    uintptr_t               ovl0_base;
    uintptr_t               fb_override_va; /* non-zero in host tests */
    uintptr_t               plog_override_va;
    uint32_t                plog_override_size;
    const uint8_t          *xnup_blob;
    uint32_t                xnup_blob_max;

    uint32_t                wdt_status_before;
    uint32_t                wdt_mode_after;
    bool                    wdt_disarmed;

    struct meizu_sysregs    sysregs;
    struct meizu_fdt_info   fdt;
    struct meizu_plog       plog;
    struct meizu_fb_state   fb;
    struct meizu_payload_info payload;
    struct meizu_boot_args  boot_args;
    bool                    xnu_ready;
};

/* =========================================================================
 * Core API (bare-metal + host-testable)
 * ========================================================================= */

void     meizu_plog_init(struct meizu_plog *plog, uintptr_t base,
                         uint32_t total_size, bool from_dtb);
void     meizu_plog_putc(struct meizu_plog *plog, char c);
void     meizu_plog_puts(struct meizu_plog *plog, const char *s);

bool     meizu_fdt_parse(const void *dtb, uint64_t dtb_pa,
                         struct meizu_fdt_info *out);

bool     meizu_payload_parse_buf(const uint8_t *buf, uint32_t max_len,
                                 struct meizu_payload_info *out);

bool     meizu_select_xnu_window(const struct meizu_fdt_info *fdt,
                                 uint64_t *out_phys_base,
                                 uint64_t *out_mem_size);

bool     meizu_xnu_prepare_handoff(const struct meizu_fdt_info *fdt,
                                   const struct meizu_fb_state *fb,
                                   const struct meizu_payload_info *pi,
                                   struct meizu_boot_args *ba,
                                   uint64_t *out_entry_pa);

void     meizu_fb_draw_diagnostic_screen(const struct meizu_stage1_ctx *ctx);

void     meizu_stage1_run(struct meizu_stage1_ctx *ctx,
                          const void *dtb_ptr, uint64_t dtb_pa);

/* Bare-metal entry points called from meizu_stage1_start.S */
void     meizu_stage1_main(uint64_t dtb_pa);
void     meizu_stage1_fault(uint64_t vec, uint64_t esr,
                            uint64_t elr, uint64_t far);

/* Assembly helpers (defined in meizu_stage1_start.S on AArch64) */
#if !defined(MEIZU_STAGE1_HOST_TEST)
extern char    _start[];
extern char    meizu_chain_stub[];
extern char    meizu_chain_stub_end[];
extern void    meizu_jump_to_xnu(uint64_t entry_pa, uint64_t boot_args_pa)
                   __attribute__((noreturn));
extern int64_t meizu_psci_smc(uint64_t fid, uint64_t a1,
                              uint64_t a2, uint64_t a3);
#endif

#endif /* MEIZU_STAGE1_H */

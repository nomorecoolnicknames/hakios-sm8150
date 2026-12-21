/*
 * meizu_mtkloader.h
 *
 * Milestone 1-2 freestanding AArch64 bare-metal mtkloader for:
 *   - TARGET_MEIZU_PRO7 : Meizu PRO 7 Standard (pro7s / M1792L, MT6757CD)
 *   - TARGET_MEIZU_MX6  : Meizu MX6 (mx6 / m95 / M685, MT6797)
 *
 * Grounded directly in verified stock DTBs:
 *   - pro7s-stock-boot-dtb.dts (arm,gic-v3 @ 0x0c000000/0x0c200000,
 *       pstore @ 0x44410000/0xe0000, disp_ovl0 @ 0x1400b000,
 *       mm_mutex @ 0x14025000, dsi0 @ 0x14022000 CMD mode, msdc0 @ 0x11230000)
 *   - mx6-stock-boot-dtb.dts   (arm,gic-v3 @ 0x19000000/0x19200000,
 *       pstore @ 0x44410000/0xe0000, disp_ovl0 @ 0x1400b000,
 *       mm_mutex @ 0x1401f000, dsi0 @ 0x1401c000 VDO mode, msdc0 @ 0x11230000)
 *
 * Safety & build constraints:
 *   - Runs on bare metal with MMU/caches OFF (Device-nGnRnE memory):
 *     compile with -mgeneral-regs-only -mstrict-align -fno-builtin -nostdlib.
 *   - Default-Android safe one-shot boot: boots Android unless pmsg carries
 *     "DARWIN-REDWOOD:BOOT-XNU" (consumed once) or MEIZU_FORCE_XNU_RAMBOOT=1
 *     (for one-shot fastboot boot RAM probes only).
 *   - ZERO real serials or secrets; ZERO DualSense/gamepad code.
 */

#ifndef MEIZU_MTKLOADER_H
#define MEIZU_MTKLOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 0. Target Selection & Compile-Time Switches
 * ========================================================================= */

#if defined(TARGET_MEIZU_PRO7) && defined(TARGET_MEIZU_MX6)
#error "Define exactly one of TARGET_MEIZU_PRO7 or TARGET_MEIZU_MX6"
#endif

#if !defined(TARGET_MEIZU_PRO7) && !defined(TARGET_MEIZU_MX6)
#error "Define one target: -DTARGET_MEIZU_PRO7 or -DTARGET_MEIZU_MX6"
#endif

/* Placeholder serial (never commit a real serial; override with -DXNU_SERIAL=...). */
#ifndef XNU_SERIAL
#define XNU_SERIAL                  "HAKIOS0000000000"
#endif

/* 0 (default): safe Android default, one-shot XNU via pmsg "DARWIN-REDWOOD:BOOT-XNU".
 * 1: ONLY for safe one-shot `fastboot boot` RAM probes (never flash to boot!). */
#ifndef MEIZU_FORCE_XNU_RAMBOOT
#define MEIZU_FORCE_XNU_RAMBOOT     0
#endif

/* 0 (default): normal boot; 1: read-only PIO eMMC GPT test on MSDC0 then Android. */
#ifndef MSDC_TEST
#define MSDC_TEST                   0
#endif

/* Watchdog timeout (seconds) while XNU runs (0 = disabled; max 31 s). */
#ifndef XNU_WDT_SECONDS
#define XNU_WDT_SECONDS             0
#endif

/* Optional XNU early checkpoint (osfmk/arm/arm_init.c LOADER_CHECKPOINT). */
#ifndef XNU_CHECKPOINT
#define XNU_CHECKPOINT              0
#endif

/* loader_return_after seconds (0 = disabled). */
#ifndef XNU_RETURN_AFTER
#define XNU_RETURN_AFTER            "0"
#endif

/* 0 = graphics mode (v_display=1); 1 = verbose text console (-v, v_display=0). */
#ifndef XNU_VERBOSE
#define XNU_VERBOSE                 0
#endif

/* 1 = kernel reads root directly from eMMC (emmc_root=1); 0 = md0 ramdisk only. */
#ifndef XNU_ROOT_EMMC
#define XNU_ROOT_EMMC               0
#endif

/* Number of CPUs offered to XNU in /cpus (strictly excluding watcher core!). */
#ifndef XNU_CORES
#define XNU_CORES                   4U
#endif

/* 0 = no watcher core reserved; 1 = reserve core_order[XNU_CORES] exclusively. */
#ifndef XNU_WATCHER_ENABLED
#define XNU_WATCHER_ENABLED         0
#endif

#ifndef XNU_EXTRA_ARGS
#define XNU_EXTRA_ARGS              "cpus=1"
#endif

#if XNU_ROOT_EMMC
#define MEIZU_XNU_ROOT_ARG          "rd=md0 emmc_root=1"
#else
#define MEIZU_XNU_ROOT_ARG          "rd=md0"
#endif

#if XNU_VERBOSE
#define MEIZU_XNU_BOOT_ARGS \
    "debug=0x8 serial=3 " MEIZU_XNU_ROOT_ARG " -v " XNU_EXTRA_ARGS \
    " loader_return_after=" XNU_RETURN_AFTER
#else
#define MEIZU_XNU_BOOT_ARGS \
    "debug=0x8 serial=3 " MEIZU_XNU_ROOT_ARG " " XNU_EXTRA_ARGS \
    " loader_return_after=" XNU_RETURN_AFTER
#endif

/* =========================================================================
 * 1. Shared MediaTek ARM64 & HakiOS XNU-8796 Constants
 * ========================================================================= */

#define MZ_DRAM_BASE                0x40000000ULL
#define MZ_KERNEL_PA                0x40080000ULL
#define MZ_LOADER_STACK_PA          0x40078000ULL
#define MZ_CHAIN_OFFSET             0x00040000U   /* 256 KiB loader window */
#define MZ_CHAIN_STUB_PA            0x4A000000ULL /* trampoline for Android Image copy */

/* Three-copy warm-reset run marker in DRAM (clear of LK/pstore/XNU). */
#define MZ_MARKER_PA                0x44880000ULL
#define MZ_MARKER_STRIDE            64U
#define MZ_MARK_NONE                0x00000000U
#define MZ_MARK_RUNNING             0x4E52584EU   /* "NXRN" */
#define MZ_MARK_DONE                0x4E44584EU   /* "NXDN" */

/* Panic log DRAM region (/pram), outside XNU's carved window. */
#define MZ_PANIC_LOG_PA             0x44900000ULL
#define MZ_PANIC_LOG_SIZE           0x00080000U   /* 512 KiB */

/* XNU-8796 layout constants (pexpert/pexpert/arm64/boot.h). */
#define MZ_KERNEL_VIRT_BASE         0xFFFFFFF004000000ULL
#define MZ_XNU_BASE_ALIGN           0x02000000ULL /* 32 MiB alignment */
#define MZ_XNU_MAX_MEM_SIZE         0x180000000ULL /* 6 GiB max */
#define MZ_XNU_MIN_MEM_SIZE         0x08000000ULL /* 128 MiB minimum */
#define MZ_PAGE_SIZE_VM             0x4000ULL     /* 16 KiB Apple VM page */
#define MZ_BOOT_LINE_LENGTH         608U
#define MZ_BOOT_ARGS_REV            2U
#define MZ_BOOT_ARGS_VER            2U

/* Binary magic values. */
#define MZ_ARM64_IMAGE_MAGIC        0x644D5241U   /* "ARM\x64" */
#define MZ_FDT_MAGIC                0xD00DFEEDU
#define MZ_PAYLOAD_MAGIC            0x50554E58U   /* "XNUP" */
#define MZ_MH_MAGIC_64              0xFEEDFACFU
#define MZ_LC_SYMTAB                0x00000002U
#define MZ_LC_UNIXTHREAD            0x00000005U
#define MZ_LC_SEGMENT_64            0x00000019U
#define MZ_STUB_SLOT_MAGIC          0x545352444C554E58ULL /* "XNULDRST" */

/* Android pstore / ramoops constants (verified identical on PRO 7 & MX6 DTBs). */
#define MZ_RAMOOPS_SIG              0x43474244U   /* "DBGC" */
#define MZ_PSTORE_DEFAULT_BASE      0x44410000ULL
#define MZ_PSTORE_DEFAULT_SIZE      0x000E0000U
#define MZ_RAM_CONSOLE_BASE         0x44400000ULL
#define MZ_RAM_CONSOLE_SIZE         0x00010000U
/* Verified MTK double-console pstore layout (MZ01 pro7s/mx6 ram.c):
 *   PRO 7 (4.4 Flyme): dump 0x44410000 (0x4f000), cprz 0x4445f000 (0x40000),
 *                      bprz 0x4449f000 (0x40000), fprz 0x444df000 (0x1000), mprz 0x444e0000 (0x10000)
 *   MX6   (3.18):      dump 0x44410000 (0xaf000), cprz 0x444bf000 (0x10000),
 *                      bprz 0x444cf000 (0x10000), fprz 0x444df000 (0x1000), mprz 0x444e0000 (0x10000) */
#if defined(TARGET_MEIZU_MX6)
#define MZ_RAMOOPS_CONSOLE_DEFAULT  0x00010000U   /* 64 KiB on MX6 */
#else
#define MZ_RAMOOPS_CONSOLE_DEFAULT  0x00040000U   /* 256 KiB on PRO 7 */
#endif
#define MZ_RAMOOPS_PMSG_DEFAULT     0x00010000U   /* 64 KiB */
#ifndef MZ_RAMOOPS_FTRACE_DEFAULT
#define MZ_RAMOOPS_FTRACE_DEFAULT   0x00001000U   /* 4 KiB MIN_MEM_SIZE */
#endif
#ifndef MZ_RAMOOPS_DOUBLE_CONSOLE
#define MZ_RAMOOPS_DOUBLE_CONSOLE   1             /* MTK cprz + bprz */
#endif
#define MZ_BOOT_XNU_PMSG_FLAG       "DARWIN-REDWOOD:BOOT-XNU"
#define MZ_BOOT_XNU_PMSG_LEN        23U

/* ARM Generic Timer (verified 0xC65D40 = 13 MHz in both stock DTBs). */
#define MZ_TIMER_FREQ_HZ            13000000ULL

/* TOPRGU Watchdog (verified 0x10007000 on both PRO 7 & MX6). */
#define MZ_TOPRGU_BASE              0x10007000ULL
#define MZ_WDT_MODE                 0x00U
#define MZ_WDT_LENGTH               0x04U
#define MZ_WDT_RESTART              0x08U
#define MZ_WDT_STATUS               0x0CU
#define MZ_WDT_SWRST                0x14U
#define MZ_WDT_MODE_EN              (1U << 0)
#define MZ_WDT_MODE_EXT_POL_HIGH    (1U << 1)
#define MZ_WDT_MODE_IRQ_EN          (1U << 3)
#define MZ_WDT_MODE_DUAL_EN         (1U << 6)
#define MZ_WDT_MODE_KEY             0x22000000U
#define MZ_WDT_LENGTH_KEY           0x00000008U
#define MZ_WDT_RESTART_KEY          0x00001971U
#define MZ_WDT_SWRST_KEY            0x00001209U

/* MediaTek APUART0 (verified 0x11002000, SPI 91, 26 MHz on both targets). */
#define MZ_UART0_BASE               0x11002000ULL
#define MZ_UART0_SIZE               0x00001000ULL
#define MZ_UART0_SPI                91U
#define MZ_UART_THR                 0x00U
#define MZ_UART_IER                 0x04U
#define MZ_UART_LSR                 0x14U
#define MZ_UART_LSR_THRE            0x20U

/* MediaTek MSDC0 eMMC (verified 0x11230000, SPI 79 on both targets). */
#define MZ_MSDC0_BASE               0x11230000ULL
#define MZ_MSDC0_SIZE               0x00010000ULL
#define MZ_MSDC0_SPI                79U

/* MediaTek SSUSB / USB3 (verified 0x11270000/0x11280000/0x11290000 on both). */
#define MZ_SSUSB_BASE               0x11270000ULL
#define MZ_SSUSB_SIZE               0x00010000ULL
#define MZ_SSUSB_SIF_BASE           0x11280000ULL
#define MZ_SSUSB_SIF_SIZE           0x00010000ULL
#define MZ_SSUSB_SIF2_BASE          0x11290000ULL
#define MZ_SSUSB_SIF2_SIZE          0x00010000ULL

/* PSCI function IDs. */
#define MZ_PSCI_CPU_ON_32           0x84000003U
#define MZ_PSCI_CPU_ON_64           0xC4000003U
#define MZ_PSCI_SYSTEM_RESET        0x84000009U

/* =========================================================================
 * 2. Per-Target Verified Hardware Map (from stock DTBs)
 * ========================================================================= */

#if defined(TARGET_MEIZU_PRO7)

#define MZ_BOARD_NAME               "pro7s"
#define MZ_SOC_NAME                 "MT6757CD"
#define MZ_BOOT_PART_MAX_BYTES      (32U * 1024U * 1024U) /* 32 MiB */

/* CPUs: 8x Cortex-A53 (0x000..0x003 @ 1.638 GHz, 0x100..0x103 @ 2.340 GHz). */
#define MZ_NUM_CPUS                 8U
#define MZ_MAX_OFFER_CPUS           7U /* at least 1 core spare for watcher */
#define MZ_CPU_BIG_FREQ_HZ          2340000000ULL
#define MZ_CPU_LITTLE_FREQ_HZ       1638000000ULL

/* Boot core 0x000 first, then the 4 fast A53 cores, then remaining little cores. */
static const uint32_t mz_core_order_mpidr[MZ_NUM_CPUS] = {
    0x000U, 0x100U, 0x101U, 0x102U, 0x103U, 0x001U, 0x002U, 0x003U
};
static const uint8_t mz_core_is_small[MZ_NUM_CPUS] = {
    1U, 0U, 0U, 0U, 0U, 1U, 1U, 1U
};

/* Verified GICv3 & sysirq from pro7s-stock-boot-dtb.dts. */
#define MZ_GICD_BASE                0x0C000000ULL
#define MZ_GICD_SIZE                0x00040000ULL
#define MZ_GICR_BASE                0x0C200000ULL
#define MZ_GICR_SIZE                0x00200000ULL
#define MZ_SYSIRQ_BANK0_BASE        0x10200620ULL
#define MZ_SYSIRQ_BANK1_BASE        0x10200690ULL

/* /arm-io spans 0x0c000000..0x18000000 (covers GIC, TOPRGU, UART0, MSDC0, USB, DISP). */
#define MZ_ARM_IO_BASE              0x0C000000ULL
#define MZ_ARM_IO_SIZE              0x0C000000ULL

/* Verified Display pipeline from pro7s-stock-boot-dtb.dts. */
#define MZ_DISP_OVL0_BASE           0x1400B000ULL
#define MZ_DISP_MUTEX_BASE          0x14025000ULL
#define MZ_DSI0_BASE                0x14022000ULL /* d53g_fhd_dsi_cmd_sec (CMD mode!) */
#define MZ_DSI1_BASE                0x14023000ULL /* rm67162_hvga_vdo_m1791 (rear) */
#define MZ_PANEL_W                  1080U
#define MZ_PANEL_H                  1920U
#define MZ_PANEL_PITCH              4352U         /* 1088 px * 4 B (32-px aligned) */
#define MZ_PANEL_IS_OLED            1U
#define MZ_PANEL_DEFAULT_CMD_MODE   1U
#define MZ_LK_FB_BASE_HINT          0xBE3A0000ULL
#define MZ_LK_FB_SIZE_HINT          0x017BB000U

#elif defined(TARGET_MEIZU_MX6)

#define MZ_BOARD_NAME               "mx6"
#define MZ_SOC_NAME                 "MT6797"
#define MZ_BOOT_PART_MAX_BYTES      (16U * 1024U * 1024U) /* 16 MiB (verified!) */

/* CPUs: 10-core tri-cluster (4x A53 @ 1.391G, 4x A53 @ 1.950G, 2x A72 @ 2.288G). */
#define MZ_NUM_CPUS                 10U
#define MZ_MAX_OFFER_CPUS           9U /* at least 1 core spare for watcher */
#define MZ_CPU_BIG_FREQ_HZ          2288000000ULL
#define MZ_CPU_LITTLE_FREQ_HZ       1391000000ULL

/* Boot core 0x000 first, then BOTH big A72s (0x200, 0x201), mid A53s, little A53s. */
static const uint32_t mz_core_order_mpidr[MZ_NUM_CPUS] = {
    0x000U, 0x200U, 0x201U, 0x100U, 0x101U, 0x102U, 0x103U, 0x001U, 0x002U, 0x003U
};
static const uint8_t mz_core_is_small[MZ_NUM_CPUS] = {
    1U, 0U, 0U, 1U, 1U, 1U, 1U, 1U, 1U, 1U
};

/* Verified GICv3 & sysirq from mx6-stock-boot-dtb.dts. */
#define MZ_GICD_BASE                0x19000000ULL
#define MZ_GICD_SIZE                0x00040000ULL
#define MZ_GICR_BASE                0x19200000ULL
#define MZ_GICR_SIZE                0x00200000ULL
#define MZ_SYSIRQ_BANK0_BASE        0x10220620ULL
#define MZ_SYSIRQ_BANK1_BASE        0x10220690ULL

/* /arm-io spans 0x10000000..0x1a000000 (covers TOPRGU, UART0, MSDC0, USB, DISP, GIC). */
#define MZ_ARM_IO_BASE              0x10000000ULL
#define MZ_ARM_IO_SIZE              0x0A000000ULL

/* Verified Display pipeline from mx6-stock-boot-dtb.dts. */
#define MZ_DISP_OVL0_BASE           0x1400B000ULL
#define MZ_DISP_MUTEX_BASE          0x1401F000ULL /* differs from PRO 7's 0x14025000! */
#define MZ_DSI0_BASE                0x1401C000ULL /* ft8716_fhd_vdo_sharp (VDO mode!) */
#define MZ_DSI1_BASE                0x1401D000ULL
#define MZ_PANEL_W                  1080U
#define MZ_PANEL_H                  1920U
#define MZ_PANEL_PITCH              4352U         /* 1088 px * 4 B */
#define MZ_PANEL_IS_OLED            0U
#define MZ_PANEL_DEFAULT_CMD_MODE   0U
#define MZ_LK_FB_BASE_HINT          0xBE3A0000ULL
#define MZ_LK_FB_SIZE_HINT          0x017BB000U

#endif /* TARGET_MEIZU_PRO7 / TARGET_MEIZU_MX6 */

_Static_assert(XNU_CORES >= 1U && XNU_CORES <= MZ_MAX_OFFER_CPUS,
               "XNU_CORES must be >= 1 and leave at least 1 core for watcher");

#define MZ_WATCHER_CORE_MPIDR       mz_core_order_mpidr[XNU_CORES]

/* =========================================================================
 * 3. Low-Level MMIO & Barrier Helpers
 * ========================================================================= */

static inline uint32_t mz_rd32(uintptr_t addr)
{
    return *(volatile uint32_t *)addr;
}

static inline void mz_wr32(uintptr_t addr, uint32_t val)
{
    *(volatile uint32_t *)addr = val;
}

static inline void mz_dsb_sy(void)
{
#if defined(__aarch64__) && !defined(MEIZU_HOST_TEST)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

static inline void mz_isb(void)
{
#if defined(__aarch64__) && !defined(MEIZU_HOST_TEST)
    __asm__ volatile("isb" ::: "memory");
#endif
}

/* =========================================================================
 * 4. Data Structures (pstore, FDT, Mach-O, boot_args, Boot State Machine)
 * ========================================================================= */

#define MZ_MAX_MEM_REGIONS          8U
#define MZ_MAX_RSV_REGIONS          32U
#define MZ_MAX_PROBED_CPUS          16U
#define MZ_MAX_STR                  64U
#define MZ_BOOTARGS_MAX             512U

struct mz_ramoops_hdr {
    uint32_t sig;
    uint32_t start;
    uint32_t size;
};

struct mz_plog {
    uintptr_t console_va;
    uint64_t  console_pa;
    uint32_t  console_size;
    uint32_t  console_cap;
    uintptr_t pmsg_va;
    uint64_t  pmsg_pa;
    uint32_t  pmsg_size;
    bool      active;
};

struct mz_mem_range {
    uint64_t base;
    uint64_t size;
};

struct mz_fdt_info {
    bool                valid;
    uint64_t            dtb_pa;
    uint32_t            totalsize;

    uint32_t            mem_count;
    struct mz_mem_range mem[MZ_MAX_MEM_REGIONS];
    uint64_t            total_ram;

    uint32_t            rsv_count;
    struct mz_mem_range rsv[MZ_MAX_RSV_REGIONS];

    /* pstore / ramoops */
    bool                has_pstore;
    uint64_t            pstore_base;
    uint64_t            pstore_size;
    uint32_t            ramoops_console_size;
    uint32_t            ramoops_ftrace_size;
    uint32_t            ramoops_pmsg_size;

    /* /chosen */
    char                bootargs[MZ_BOOTARGS_MAX];
    bool                has_videolfb;
    uint64_t            videolfb_base;
    uint32_t            videolfb_size;
    char                videolfb_lcm[MZ_MAX_STR];

    /* Hardware nodes */
    bool                has_gic;
    char                gic_compat[MZ_MAX_STR];
    uint64_t            gicd_base;
    uint64_t            gicd_size;
    uint64_t            gicr_base;
    uint64_t            gicr_size;

    bool                has_uart;
    uint64_t            uart_base;

    bool                has_ovl0;
    uint64_t            ovl0_base;

    bool                has_mutex;
    uint64_t            mutex_base;

    bool                has_dsi0;
    uint64_t            dsi0_base;

    bool                has_msdc0;
    uint64_t            msdc0_base;

    bool                has_wdt;
    uint64_t            wdt_base;

    uint32_t            cpu_count;
    uint32_t            cpu_mpidr[MZ_MAX_PROBED_CPUS];
};

/* XNU-8796 boot_args (pexpert/pexpert/arm64/boot.h). */
struct mz_boot_video {
    uint64_t v_baseAddr;
    uint64_t v_display;
    uint64_t v_rowBytes;
    uint64_t v_width;
    uint64_t v_height;
    uint64_t v_depth;
};

struct mz_boot_args {
    uint16_t             revision;
    uint16_t             version;
    uint64_t             virtBase;
    uint64_t             physBase;
    uint64_t             memSize;
    uint64_t             topOfKernelData;
    struct mz_boot_video video;
    uint32_t             machineType;
    uint64_t             deviceTreeP;
    uint32_t             deviceTreeLength;
    char                 commandLine[MZ_BOOT_LINE_LENGTH];
    uint64_t             bootFlags;
    uint64_t             memSizeActual;
};

_Static_assert(__builtin_offsetof(struct mz_boot_args, virtBase) == 8U, "boot_args.virtBase");
_Static_assert(__builtin_offsetof(struct mz_boot_args, physBase) == 16U, "boot_args.physBase");
_Static_assert(__builtin_offsetof(struct mz_boot_args, video) == 40U, "boot_args.video");
_Static_assert(__builtin_offsetof(struct mz_boot_args, deviceTreeP) == 96U, "boot_args.deviceTreeP");
_Static_assert(__builtin_offsetof(struct mz_boot_args, commandLine) == 108U, "boot_args.commandLine");
_Static_assert(__builtin_offsetof(struct mz_boot_args, bootFlags) == 720U, "boot_args.bootFlags");

/* Mach-O 64-bit structures. */
struct mz_mach_header_64 {
    uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved;
};

struct mz_load_command {
    uint32_t cmd, cmdsize;
};

struct mz_segment_command_64 {
    uint32_t cmd, cmdsize;
    char     segname[16];
    uint64_t vmaddr, vmsize, fileoff, filesize;
    uint32_t maxprot, initprot, nsects, flags;
};

struct mz_symtab_command {
    uint32_t cmd, cmdsize, symoff, nsyms, stroff, strsize;
};

struct mz_nlist_64 {
    uint32_t n_strx;
    uint8_t  n_type, n_sect;
    uint16_t n_desc;
    uint64_t n_value;
};

/* XNUP payload container. */
struct mz_payload_header {
    uint32_t magic;
    uint32_t size;
};

struct mz_payload_entry {
    char     name[16];
    uint32_t size;
    uint32_t reserved;
};

struct mz_payload_info {
    bool           found;
    const uint8_t *kernel;
    uint32_t       kernel_size;
    const uint8_t *ramdisk;
    uint32_t       ramdisk_size;
};

/* Resolved XNU symbols for patching & warm-return log rescue. */
struct mz_xnu_syms {
    uint64_t stub_slot;
    uint64_t vc_colors;
    uint64_t log;
    uint64_t log_len;
    uint64_t log_ring_at;
    uint64_t log_wrapped;
    uint64_t panic_str;
    uint64_t uart_tx_ready;
    uint64_t uart_tx_data;
    uint64_t uart_rx_ready;
    uint64_t log_putc;
    uint64_t gic_cpu_init;
};

struct mz_reloc_result {
    bool               ok;
    uint64_t           entry_va;
    uint64_t           entry_pa;
    uint64_t           vm_lo;
    uint64_t           vm_hi;
    uint64_t           kern_hi_pa;
    uint32_t           segments_loaded;
    bool               stub_installed;
    bool               eoimode_patched;
    bool               uart_patched;
    bool               vc_colors_patched;
    struct mz_xnu_syms syms;
};

/* One-shot safe boot state machine decisions. */
enum mz_boot_action {
    MZ_ACTION_CHAIN_ANDROID = 0,
    MZ_ACTION_RESCUE_HUNG_XNU_AND_ANDROID = 1,
    MZ_ACTION_DONE_RETURN_TO_ANDROID = 2,
    MZ_ACTION_BOOT_XNU = 3,
    MZ_ACTION_MSDC_TEST_AND_ANDROID = 4
};

/* Display state (shared with meizu_ovl_dsi.h). */
struct mz_display_state {
    uintptr_t ovl0_va;
    uintptr_t mutex_va;
    uintptr_t dsi0_va;
    uint64_t  fb_pa;
    uintptr_t fb_va;
    uint32_t  fb_size;
    uint32_t  width;
    uint32_t  height;
    uint32_t  pitch;
    uint32_t  ovl_con_before;
    uint32_t  ovl_src_before;
    uint32_t  dsi_mode_reg;
    uint32_t  dsi_con_reg;
    bool      is_cmd_mode;
    bool      dsi_enabled;
    bool      cmd_flush_triggered;
    bool      cmd_flush_ok;
    bool      alpha_cleared;
};

/* =========================================================================
 * 5. Public API (Bare-Metal + Host Unit Tests)
 * ========================================================================= */

void   *mz_memset(void *dst, int c, size_t n);
void   *mz_memcpy(void *dst, const void *src, size_t n);
size_t  mz_strlen(const char *s);
int     mz_strcmp(const char *a, const char *b);
int     mz_memcmp_vol(const volatile void *a, const void *b, size_t n);

/* Watchdog & marker */
uint32_t mz_wdt_disarm(uintptr_t wdt_base);
void     mz_wdt_arm_seconds(uintptr_t wdt_base, uint32_t seconds);
void     mz_marker_set(uintptr_t marker_va, uint32_t val);
uint32_t mz_marker_get(uintptr_t marker_va);

/* ramoops / pmsg */
void     mz_plog_setup(struct mz_plog *pl,
                       uintptr_t console_va, uint64_t console_pa, uint32_t console_size,
                       uintptr_t pmsg_va, uint64_t pmsg_pa, uint32_t pmsg_size);
void     mz_plog_reset(struct mz_plog *pl);
void     mz_plog_putc(struct mz_plog *pl, char c);
void     mz_plog_puts(struct mz_plog *pl, const char *s);
void     mz_plog_write_span(struct mz_plog *pl, const volatile char *buf, uint64_t len);
bool     mz_pmsg_take_flag(uintptr_t pmsg_va, uint32_t pmsg_size,
                           const char *flag, uint32_t flag_len);

/* State machine */
enum mz_boot_action mz_decide_boot_action(uintptr_t marker_va,
                                          uintptr_t pmsg_va,
                                          uint32_t pmsg_size,
                                          bool force_xnu_ramboot,
                                          bool msdc_test_mode);

/* FDT & DRAM carver */
bool     mz_fdt_parse(const void *dtb, uint64_t dtb_pa, struct mz_fdt_info *out);
bool     mz_carve_xnu_dram(const struct mz_fdt_info *fdt,
                           uint64_t loader_lo, uint64_t loader_hi,
                           uint64_t extra_rsv_lo, uint64_t extra_rsv_hi,
                           uint64_t *out_phys_base, uint64_t *out_mem_size);

/* XNUP payload & Mach-O 64-bit relocator */
bool     mz_payload_parse(const uint8_t *buf, uint32_t max_len,
                          struct mz_payload_info *out);
void     mz_find_xnu_syms(const uint8_t *kernel, uint32_t kernel_size,
                          struct mz_xnu_syms *out);
bool     mz_relocate_macho64(const uint8_t *kernel, uint32_t kernel_size,
                             uint64_t xnu_phys_base, uint64_t xnu_mem_size,
                             uintptr_t dram_host_base,
                             uint64_t return_stub_pa, uint64_t checkpoint,
                             struct mz_reloc_result *out);
void     mz_rescue_hung_xnu_log(struct mz_plog *pl,
                                const struct mz_xnu_syms *syms,
                                uint64_t xnu_phys_base, uint64_t xnu_mem_size,
                                uintptr_t dram_host_base);
void     mz_build_boot_args(struct mz_boot_args *ba,
                            uint64_t xnu_phys_base, uint64_t xnu_mem_size,
                            uint64_t top_of_kernel_data,
                            uint64_t dt_pa, uint32_t dt_len,
                            const struct mz_display_state *disp,
                            bool verbose_console,
                            const char *cmdline);

/* Warm-return handler (called from assembly on bare metal, direct in host tests). */
void     mz_handle_xnu_return(struct mz_plog *pl, uintptr_t marker_va,
                              const volatile char *log_buf, uint64_t log_len,
                              uint64_t reason, uint64_t code,
                              uint64_t elr, uint64_t far);

/* Bare-metal assembly interfaces. */
#if !defined(MEIZU_HOST_TEST)
extern char    _start[];
extern char    meizu_chain_stub[];
extern char    meizu_chain_stub_end[];
extern char    meizu_xnu_return_stub[];
extern void    meizu_jump_to_xnu(uint64_t entry_pa, uint64_t boot_args_pa)
                   __attribute__((noreturn));
extern void    meizu_psci_system_reset(void);
extern int64_t meizu_psci_cpu_on(uint64_t mpidr, uint64_t entry_pa, uint64_t ctx);
extern void    meizu_dcache_clean_range(uint64_t va, uint64_t len);
extern uint64_t mz_xnu_fp[4];

void           meizu_mtkloader_main(uint64_t dtb_pa);
void           meizu_xnu_returned(uint64_t log_pa, uint64_t log_len,
                                  uint64_t reason, uint64_t code,
                                  uint64_t elr, uint64_t far);
void           meizu_loader_fault(uint64_t vec, uint64_t esr,
                                  uint64_t elr, uint64_t far);
#endif

#endif /* MEIZU_MTKLOADER_H */

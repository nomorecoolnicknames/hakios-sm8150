/*
 * mtk_meizu_board_defs.h
 *
 * Stage-1 HakiOS (XNU-8796 / bare-metal mtkloader) board definitions for:
 *   - TARGET_MEIZU_PRO7 : Meizu PRO 7 Standard (M1792L / pro7s, MT6757CD)
 *   - TARGET_MEIZU_MX6  : Meizu MX6 (m95 / M685, MT6797)
 *
 * Grounding:
 *   - Meizu research M01, M03, M04, M05, M06, M09, M10, M17, M18, M20
 *   - Upstream Linux 6.18.54 arch/arm64/boot/dts/mediatek/mt6797.dtsi
 *   - HakiOS upstream/mtk: mtkloader/{start.S,mtkloader.c,mtkdbg.h}
 *   - HakiOS XNU tree: osfmk/arm64/{gic_v3_irq.c,psci_smp.c},
 *                      pexpert/pexpert/arm64/{BCM2837.h,board_config.h,boot.h}
 *
 * Compile check (host syntax check):
 *   gcc -fsyntax-only -Wall -Wextra -Werror -DTARGET_MEIZU_PRO7 mtk_meizu_board_defs.h
 *   gcc -fsyntax-only -Wall -Wextra -Werror -DTARGET_MEIZU_MX6  mtk_meizu_board_defs.h
 *
 * Safety:
 *   - Header performs NO automatic hardware writes at include time.
 *   - Every MMIO helper takes the caller-mapped base address (PA when MMU off
 *     in mtkloader, ml_io_map() VA inside XNU).
 *   - Addresses marked UNVERIFIED MUST be confirmed against the stock boot.img
 *     DTB before enabling hardware writes on a real handset.
 *   - No secrets, no DualSense/gamepad code.
 */

#ifndef MTK_MEIZU_BOARD_DEFS_H
#define MTK_MEIZU_BOARD_DEFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 0. Target Selection Guard
 * ========================================================================= */

#if defined(TARGET_MEIZU_PRO7) && defined(TARGET_MEIZU_MX6)
#error "Define exactly one of TARGET_MEIZU_PRO7 or TARGET_MEIZU_MX6"
#endif

#if !defined(TARGET_MEIZU_PRO7) && !defined(TARGET_MEIZU_MX6)
#error "Define one target: -DTARGET_MEIZU_PRO7 (MT6757CD) or -DTARGET_MEIZU_MX6 (MT6797)"
#endif

/* =========================================================================
 * 1. Architecture / Memory / Boot Protocol Constants (Shared MTK ARM64)
 * ========================================================================= */

/* ARM64 Linux Image / MediaTek LK load convention (unlike SM8150 0x80000000). */
#define MTK_DRAM_BASE               0x40000000ULL
#define MTK_KERNEL_TEXT_OFFSET      0x00080000ULL
#define MTK_KERNEL_LOAD_PA          (MTK_DRAM_BASE + MTK_KERNEL_TEXT_OFFSET) /* 0x40080000 */
#define MTK_LOADER_STACK_PA         (MTK_KERNEL_LOAD_PA - 0x00008000ULL)     /* 0x40078000 */
#define MTK_CHAIN_OFFSET            0x00040000U  /* 256 KiB pad before Android Image */
#define MTK_CHAIN_STUB_PA           0x4A000000ULL /* verify free in live mblock/FDT */

/* HakiOS XNU-8796 / mtkloader conventions (matches pexpert/arm64/boot.h). */
#define MTK_XNU_VIRT_BASE           0xFFFFFFF004000000ULL
#define MTK_XNU_LINK_OFFSET         0x03000000ULL /* kernel text 48 MiB above base */
#define MTK_XNU_BASE_ALIGN          0x02000000ULL /* 32 MiB L2 block alignment (16K VM) */
#define MTK_XNU_MAX_MEM_SIZE        0x180000000ULL /* 6 GiB (bootstrap PT covers 8 GiB) */
#define MTK_XNU_PAGE_SIZE_HW        0x1000U       /* 4 KiB HW granule (ARMv8.0-A) */
#define MTK_XNU_PAGE_SIZE_VM        0x4000U       /* 16 KiB VM via TEST_PAGE_RATIO_4 */
#define MTK_BOOT_LINE_LENGTH        608U
#define MTK_BOOT_ARGS_REVISION2     2U
#define MTK_BOOT_ARGS_VERSION2      2U
#define MTK_XNUP_MAGIC              0x50554E58U   /* "XNUP" */
#define MTK_ARM64_IMAGE_MAGIC       0x644D5241U   /* "ARM\x64" at +0x38 */

/* ARMv8.0-A capability flags (critical for XNU-8796 BCM2837.h port). */
#define MTK_ARMV8_HAS_PAN           0 /* MUST set __ARM_PAN_AVAILABLE__ = 0 and drop +pan */
#define MTK_ARMV8_HAS_TGRAN16       0 /* Cortex-A53/A72 lack 16K HW page granule */
#define MTK_ARMV8_HAS_LSE           0 /* No FEAT_LSE; runtime-dispatched in iOS 16.5 DSC */
#define MTK_ARMV8_HAS_PAC           0 /* No FEAT_PAuth */

/* ARM Generic Timer (MediaTek 13 MHz system counter; always confirm CNTFRQ_EL0). */
#define MTK_ARCH_TIMER_FREQ_HZ      13000000ULL
#define MTK_ARCH_TIMER_OSC_26M_HZ   26000000ULL
#define MTK_GIC_PPI_SEC_PHYS        29U /* GIC_PPI 13 */
#define MTK_GIC_PPI_NS_PHYS         30U /* GIC_PPI 14 */
#define MTK_GIC_PPI_VTIMER          27U /* GIC_PPI 11 -> matches GIC_INTID_VTIMER_DEFAULT */
#define MTK_GIC_PPI_HYP             26U /* GIC_PPI 10 */

/* PSCI 0.2 / 1.0 SMC function IDs (ARM DEN0022). */
#define MTK_PSCI_METHOD_SMC         1
#define MTK_PSCI_VERSION            0x84000000U
#define MTK_PSCI_CPU_OFF            0x84000002U
#define MTK_PSCI_CPU_ON_32          0x84000003U /* Meizu MT6797 flat DTS lists SMC32! */
#define MTK_PSCI_CPU_ON_64          0xC4000003U /* Try SMC64 first, fall back to SMC32 */
#define MTK_PSCI_AFFINITY_INFO_64   0xC4000004U
#define MTK_PSCI_SYSTEM_OFF         0x84000008U
#define MTK_PSCI_SYSTEM_RESET       0x84000009U
#define MTK_PSCI_RET_SUCCESS        0
#define MTK_PSCI_RET_NOT_SUPPORTED  (-1)
#define MTK_PSCI_RET_ALREADY_ON     (-4)

/* =========================================================================
 * 2. Per-Target Physical MMIO Maps & CPU Topology
 * ========================================================================= */

#if defined(TARGET_MEIZU_PRO7)
/* -------------------------------------------------------------------------
 * Meizu PRO 7 Standard (M1792L / pro7s) — MediaTek MT6757CD (Helio P25)
 * Attached on phone-host 1-9.4 (unlocked Orange State, full backup on lab-host).
 * Boot header: Android v0 (Nougat, 4.4 stock kernel).
 * BROM: hw_code = 0x551 (verify vs 0x688 variant!), dacode = 0x6757.
 * ------------------------------------------------------------------------- */
#define MTK_BOARD_NAME              "pro7s"
#define MTK_SOC_NAME                "MT6757CD"
#define MTK_BROM_HW_CODE            0x0551U
#define MTK_BROM_DA_CODE            0x6757U

/* CPU: 8x Cortex-A53 dual-cluster (ARMv8.0-A). */
#define MTK_NUM_CPUS                8U
#define MTK_NUM_CLUSTERS            2U
#define MTK_MAX_CPU_FREQ_HZ         2600000000ULL /* perf cluster A53 */
#define MTK_LITTLE_CPU_FREQ_HZ      1600000000ULL

/* Core boot/offer order (MPIDR Aff1:Aff0). Boot core 0x000 first, then fast cluster. */
static const uint32_t mtk_cpu_mpidr[MTK_NUM_CPUS] = {
    0x000U, 0x001U, 0x002U, 0x003U, /* Cluster 0: 4x A53 */
    0x100U, 0x101U, 0x102U, 0x103U, /* Cluster 1: 4x A53 */
};
/* Indices into mtk_cpu_mpidr[]; adjust once live FDT identifies higher-clock cluster. */
static const uint8_t mtk_core_order[MTK_NUM_CPUS] = {
    0U, 4U, 5U, 6U, 7U, 1U, 2U, 3U
};

/* Core SoC peripheral bases (0x551 verified in mtkclient; double-check live DTB!). */
#ifndef MTK_TOPRGU_BASE
#define MTK_TOPRGU_BASE             0x10007000ULL /* Note: 0x688 variant uses 0x10211000! */
#endif
#define MTK_TOPRGU_SIZE             0x1000ULL

#ifndef MTK_UART0_BASE
#define MTK_UART0_BASE              0x11002000ULL /* 0x551 in mtkclient; verify live DTB */
#endif
#define MTK_UART0_SIZE              0x0400ULL
#define MTK_UART0_SPI_INTID         (32U + 91U)   /* UNVERIFIED on MT6757CD — read stock DTB */
#define MTK_UART_CLK_HZ             26000000U

#define MTK_TOPCKGEN_BASE           0x10000000ULL /* typical; verify stock DTB */
#define MTK_INFRACFG_BASE           0x10001000ULL /* typical; verify stock DTB */
#define MTK_SCPSYS_BASE             0x10006000ULL /* typical; verify stock DTB */
#define MTK_PWRAP_BASE              0x1000D000ULL /* confirmed by M01 dump (SPI 163) */
#define MTK_PWRAP_SPI_INTID         (32U + 163U)  /* M01 pro7s dump */
#define MTK_MSDC0_BASE              0x11230000ULL /* eMMC 5.1 */
#define MTK_SSUSB_MTU3_BASE         0x11270000ULL /* M01 pro7s dump (SPI 72, NOT MUSB!) */
#define MTK_SSUSB_IPPC_BASE         0x11280000ULL
#define MTK_SSUSB_TPHY_BASE         0x11290000ULL
#define MTK_SSUSB_SPI_INTID         (32U + 72U)

/*
 * GIC DISCREPANCY FLAG FOR MT6757CD:
 *   - M01 (SPI 72 GICv3) & M05 (boot log "GICv3: CPU0: found redistributor")
 *     indicate GICv3, exact GICD/GICR bases UNVERIFIED (must dump stock DTB).
 *   - M03 cites family MT6755/MT6757 DTS using GIC-400 (GICv2) at
 *     GICD=0x10231000, GICC=0x10232000, sysirq=0x10200620.
 * Default to PRO7_GIC_IS_V3=1; set -DPRO7_GIC_IS_V3=0 if live DTB shows arm,gic-400.
 */
#ifndef PRO7_GIC_IS_V3
#define PRO7_GIC_IS_V3              1
#endif

#if PRO7_GIC_IS_V3
#define MTK_GIC_IS_V3               1
#define MTK_GIC_IS_V2               0
#define MTK_GIC_BASE_UNVERIFIED     1
#ifndef MTK_GICD_BASE
#define MTK_GICD_BASE               0x00000000ULL /* UNVERIFIED — fill from stock pro7s DTB! */
#endif
#ifndef MTK_GICD_SIZE
#define MTK_GICD_SIZE               0x00010000ULL
#endif
#ifndef MTK_GICR_BASE
#define MTK_GICR_BASE               0x00000000ULL /* UNVERIFIED — fill from stock pro7s DTB! */
#endif
#ifndef MTK_GICR_SIZE
#define MTK_GICR_SIZE               0x00100000ULL /* >= 8 * 0x20000 = 0x100000 */
#endif
#else /* GIC-400 (GICv2) fallback from M03 */
#define MTK_GIC_IS_V3               0
#define MTK_GIC_IS_V2               1
#define MTK_GIC_BASE_UNVERIFIED     1
#ifndef MTK_GICD_BASE
#define MTK_GICD_BASE               0x10231000ULL /* family DTS; verify live pro7s DTB */
#endif
#ifndef MTK_GICD_SIZE
#define MTK_GICD_SIZE               0x00001000ULL
#endif
#ifndef MTK_GICC_BASE
#define MTK_GICC_BASE               0x10232000ULL /* family DTS; verify live pro7s DTB */
#endif
#ifndef MTK_GICC_SIZE
#define MTK_GICC_SIZE               0x00001000ULL
#endif
#endif /* PRO7_GIC_IS_V3 */

#ifndef MTK_SYSIRQ_BANK0_BASE
#define MTK_SYSIRQ_BANK0_BASE       0x10200620ULL /* UNVERIFIED — verify stock pro7s DTB */
#endif
#define MTK_SYSIRQ_BANK0_WORDS      8U            /* 256 SPIs */
#define MTK_SYSIRQ_BANK1_BASE       0x00000000ULL /* single bank assumed until DTB checked */
#define MTK_SYSIRQ_BANK1_WORDS      0U

/* /arm-io MMIO span covering GIC + TOPRGU + UART0 (adjust once GIC base confirmed). */
#define MTK_ARM_IO_BASE             0x10000000ULL
#define MTK_ARM_IO_SIZE             0x04000000ULL

/* Primary display (5.2" Samsung Super AMOLED 1080x1920) & LK handoff. */
#define MTK_MMSYS_BASE              0x14000000ULL
#define MTK_DISP_OVL0_BASE          0x14007000ULL /* verified MT6757 ddp_drv dmesg (M09) */
#define MTK_PANEL_W                 1080U
#define MTK_PANEL_H                 1920U
#define MTK_FB_ALIGNMENT_PX         32U
#define MTK_FB_PITCH_BYTES          (((MTK_PANEL_W + MTK_FB_ALIGNMENT_PX - 1U) / MTK_FB_ALIGNMENT_PX) * MTK_FB_ALIGNMENT_PX * 4U) /* 4352 */
#define MTK_LK_FB_BASE_HINT         0xBE3A0000ULL /* M01 pro7s mblock-4 hint; read live FDT! */
#define MTK_LK_FB_SIZE_HINT         0x01BE0000ULL

/* Secondary rear AMOLED (1.91" EDO E1918AM3.A, RM67162, Stage-4 optional). */
#define MTK_HAS_REAR_AMOLED         1
#define MTK_SUBPANEL_W              240U
#define MTK_SUBPANEL_H              536U
#define MTK_SUBPANEL_FRAME_RGB565   (MTK_SUBPANEL_W * MTK_SUBPANEL_H * 2U) /* 257280 B */

/* PMIC / PWRAP register offsets (UNVERIFIED on MT6757CD — DO NOT write without DTB!). */
#define MTK_PMIC_NAME               "MT6355" /* M01 live dump (vs MT6351DV in M06 teardown) */
#define MTK_PWRAP_OFFSETS_VERIFIED  0

#elif defined(TARGET_MEIZU_MX6)
/* -------------------------------------------------------------------------
 * Meizu MX6 (m95 / M685) — MediaTek MT6797 (Helio X20)
 * Unlocked via Kaeru-patched LK + TWRP + BROM mtkclient.
 * Boot header: Android v0 (2048 B page, Image.gz-dtb, no 512 B MTK hdr).
 * BROM: hw_code = 0x279, dacode = 0x6797.
 * ------------------------------------------------------------------------- */
#define MTK_BOARD_NAME              "mx6"
#define MTK_SOC_NAME                "MT6797"
#define MTK_BROM_HW_CODE            0x0279U
#define MTK_BROM_DA_CODE            0x6797U

/* CPU: 10-core tri-cluster (ARMv8.0-A) — bump MAX_CPUS=10, MAX_CPU_CLUSTERS=3. */
#define MTK_NUM_CPUS                10U
#define MTK_NUM_CLUSTERS            3U
#define MTK_MAX_CPU_FREQ_HZ         2300000000ULL /* Cluster 2: 2x Cortex-A72 */
#define MTK_MID_CPU_FREQ_HZ         2000000000ULL /* Cluster 1: 4x Cortex-A53 */
#define MTK_LITTLE_CPU_FREQ_HZ      1400000000ULL /* Cluster 0: 4x Cortex-A53 */

/* Verified verbatim in upstream Linux 6.18.54 mt6797.dtsi. */
static const uint32_t mtk_cpu_mpidr[MTK_NUM_CPUS] = {
    0x000U, 0x001U, 0x002U, 0x003U, /* Cluster 0: 4x A53 (little) */
    0x100U, 0x101U, 0x102U, 0x103U, /* Cluster 1: 4x A53 (mid) */
    0x200U, 0x201U,                 /* Cluster 2: 2x A72 (big) */
};
/* Boot core 0x000 first, then BOTH big A72s (so cpus=3 already gets 2x A72!). */
static const uint8_t mtk_core_order[MTK_NUM_CPUS] = {
    0U, 8U, 9U, 4U, 5U, 6U, 7U, 1U, 2U, 3U
};

/* Verified verbatim in upstream mt6797.dtsi. */
#define MTK_TOPCKGEN_BASE           0x10000000ULL
#define MTK_INFRACFG_BASE           0x10001000ULL
#define MTK_PIO_BASE                0x10005000ULL
#define MTK_SCPSYS_BASE             0x10006000ULL
#define MTK_TOPRGU_BASE             0x10007000ULL
#define MTK_TOPRGU_SIZE             0x0100ULL
#define MTK_APMIXEDSYS_BASE         0x1000C000ULL
#define MTK_PWRAP_BASE              0x1000D000ULL

#define MTK_UART0_BASE              0x11002000ULL
#define MTK_UART0_SIZE              0x0400ULL
#define MTK_UART0_SPI_INTID         (32U + 91U)   /* GIC_SPI 91, IRQ_TYPE_LEVEL_LOW */
#define MTK_UART_CLK_HZ             26000000U
#define MTK_I2C0_BASE               0x11007000ULL
#define MTK_MSDC0_BASE              0x11230000ULL /* eMMC 5.1 (MX6 DEVICE_FACTS) */
#define MTK_DISP_PWM_BASE           0x11006000ULL /* LCD backlight */
#define MTK_KEYPAD_BASE             0x10010000ULL

/*
 * GICv3 — verified verbatim in upstream Linux 6.18.54 _mt6797.dtsi:
 *   reg = <0 0x19000000 0 0x10000>,   (GICD)
 *         <0 0x19200000 0 0x200000>,  (GICR)
 *         <0 0x10240000 0 0x2000>;    (GICC legacy)
 * NOTE: M05 reported GICR = 0x190C0000; reconcile against live MX6 stock DTB!
 */
#define MTK_GIC_IS_V3               1
#define MTK_GIC_IS_V2               0
#define MTK_GIC_BASE_UNVERIFIED     0
#ifndef MTK_GICD_BASE
#define MTK_GICD_BASE               0x19000000ULL
#endif
#define MTK_GICD_SIZE               0x00010000ULL
#ifndef MTK_GICR_BASE
#define MTK_GICR_BASE               0x19200000ULL /* upstream mt6797.dtsi (vs M05 0x190C0000) */
#endif
#define MTK_GICR_SIZE               0x00200000ULL /* >= 10 * 0x20000 = 0x140000 */
#define MTK_GICC_LEGACY_BASE        0x10240000ULL

/* Two non-contiguous sysirq/intpol banks (upstream mt6797.dtsi reg, ignoring typo @10200620). */
#define MTK_SYSIRQ_BANK0_BASE       0x10220620ULL
#define MTK_SYSIRQ_BANK0_WORDS      8U            /* 0x20 B -> hwirq 0..255 */
#define MTK_SYSIRQ_BANK1_BASE       0x10220690ULL
#define MTK_SYSIRQ_BANK1_WORDS      4U            /* 0x10 B -> hwirq 256..383 */

/* /arm-io MMIO span covering TOPRGU (0x10007000), UART0 (0x11002000), GIC (0x19000000..). */
#define MTK_ARM_IO_BASE             0x10000000ULL
#define MTK_ARM_IO_SIZE             0x0A000000ULL /* 0x10000000..0x1A000000 */

/* Primary display (5.5" Sharp TDDI LCD 1080x1920). */
#define MTK_MMSYS_BASE              0x14000000ULL
#define MTK_DISP_OVL0_BASE          0x1400B000ULL /* 96Boards MT6797 Functional Spec */
#define MTK_PANEL_W                 1080U
#define MTK_PANEL_H                 1920U
#define MTK_FB_ALIGNMENT_PX         32U
#define MTK_FB_PITCH_BYTES          (((MTK_PANEL_W + MTK_FB_ALIGNMENT_PX - 1U) / MTK_FB_ALIGNMENT_PX) * MTK_FB_ALIGNMENT_PX * 4U) /* 4352 */
#define MTK_HAS_REAR_AMOLED         0

/* PMIC / PWRAP (verified MT6797 v1 offsets from mainline mtk-pmic-wrap.c). */
#define MTK_PMIC_NAME               "MT6351V"
#define MTK_PWRAP_OFFSETS_VERIFIED  1
#define MTK_PWRAP_WACS2_EN          0x98U
#define MTK_PWRAP_INIT_DONE2        0x9CU
#define MTK_PWRAP_WACS2_CMD         0xA0U
#define MTK_PWRAP_WACS2_RDATA       0xA4U
#define MTK_PWRAP_WACS2_VLDCLR      0xA8U
#define MTK_PWRAP_CMD_WRITE_SHIFT   31U
#define MTK_PWRAP_CMD_ADDR_SHIFT    16U

#endif /* TARGET_MEIZU_PRO7 / TARGET_MEIZU_MX6 */

/* =========================================================================
 * 3. Low-Level MMIO & Barrier Primitives (Host-Syntax-Check Safe)
 * ========================================================================= */

static inline uint32_t
mtk_mmio_r32(uintptr_t base, uint32_t offset)
{
    return *(volatile uint32_t *)(base + (uintptr_t)offset);
}

static inline void
mtk_mmio_w32(uintptr_t base, uint32_t offset, uint32_t val)
{
    *(volatile uint32_t *)(base + (uintptr_t)offset) = val;
}

static inline uint64_t
mtk_mmio_r64(uintptr_t base, uint32_t offset)
{
    return *(volatile uint64_t *)(base + (uintptr_t)offset);
}

static inline void
mtk_dsb_sy(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

static inline void
mtk_isb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("isb" ::: "memory");
#endif
}

static inline void
mtk_wfe(void)
{
#if defined(__aarch64__)
    __asm__ volatile("wfe" ::: "memory");
#endif
}

/* =========================================================================
 * 4. MediaTek TOPRGU Watchdog (MT6797 / MT6757CD)
 * ========================================================================= */

#define MTK_WDT_MODE                0x00U
#define MTK_WDT_MODE_EN             (1U << 0)
#define MTK_WDT_MODE_EXT_POL_HIGH   (1U << 1)
#define MTK_WDT_MODE_EXRST_EN       (1U << 2)
#define MTK_WDT_MODE_IRQ_EN         (1U << 3)
#define MTK_WDT_MODE_AUTO_START     (1U << 4)
#define MTK_WDT_MODE_DUAL_EN        (1U << 6)
#define MTK_WDT_MODE_KEY            0x22000000U /* Required on EVERY write to WDT_MODE */

#define MTK_WDT_LENGTH              0x04U
#define MTK_WDT_LENGTH_KEY          0x00000008U
#define MTK_WDT_LENGTH_TIMEOUT(n)   (((uint32_t)(n)) << 5)

#define MTK_WDT_RST                 0x08U
#define MTK_WDT_RST_RELOAD          0x00001971U /* Reload / kick counter */

#define MTK_WDT_STATUS              0x0CU       /* Cleared when WDT_MODE is written! */
#define MTK_WDT_SWRST               0x14U
#define MTK_WDT_SWRST_KEY           0x00001209U /* Immediate software reset */
#define MTK_WDT_NONRST_REG          0x20U       /* Preserved across WDT/SW reset (verify) */
#define MTK_WDT_NONRST_REG2         0x24U

static inline uint32_t
mtk_wdt_read_status(uintptr_t wdt_base)
{
    /* Call BEFORE mtk_wdt_disable() if boot-reason telemetry is wanted. */
    return mtk_mmio_r32(wdt_base, MTK_WDT_STATUS);
}

static inline void
mtk_wdt_disable(uintptr_t wdt_base)
{
    uint32_t mode = mtk_mmio_r32(wdt_base, MTK_WDT_MODE);
    mode &= ~(MTK_WDT_MODE_EN | MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN);
    mtk_mmio_w32(wdt_base, MTK_WDT_MODE, mode | MTK_WDT_MODE_KEY);
    mtk_mmio_w32(wdt_base, MTK_WDT_RST, MTK_WDT_RST_RELOAD);
    mtk_dsb_sy();
}

static inline void
mtk_wdt_pet(uintptr_t wdt_base)
{
    mtk_mmio_w32(wdt_base, MTK_WDT_RST, MTK_WDT_RST_RELOAD);
    mtk_dsb_sy();
}

static inline void
mtk_wdt_arm_seconds(uintptr_t wdt_base, uint32_t sec)
{
    if (sec == 0U) {
        mtk_wdt_disable(wdt_base);
        return;
    }
    if (sec > 31U) {
        sec = 31U; /* 32,768 Hz / 512 ticks -> max 31 s in mtk_wdt.c */
    }
    mtk_mmio_w32(wdt_base, MTK_WDT_LENGTH,
                 MTK_WDT_LENGTH_TIMEOUT(sec << 6) | MTK_WDT_LENGTH_KEY);
    mtk_mmio_w32(wdt_base, MTK_WDT_RST, MTK_WDT_RST_RELOAD);
    uint32_t mode = mtk_mmio_r32(wdt_base, MTK_WDT_MODE);
    mode &= ~(MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN);
    mode |= MTK_WDT_MODE_EN | MTK_WDT_MODE_EXT_POL_HIGH;
    mtk_mmio_w32(wdt_base, MTK_WDT_MODE, mode | MTK_WDT_MODE_KEY);
    mtk_dsb_sy();
}

static inline void __attribute__((noreturn))
mtk_wdt_swrst(uintptr_t wdt_base)
{
    uint32_t mode = mtk_mmio_r32(wdt_base, MTK_WDT_MODE);
    mode &= ~(MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN);
    mtk_mmio_w32(wdt_base, MTK_WDT_MODE, mode | MTK_WDT_MODE_KEY);
    mtk_dsb_sy();
    mtk_mmio_w32(wdt_base, MTK_WDT_SWRST, MTK_WDT_SWRST_KEY);
    for (;;) {
        mtk_wfe();
    }
}

/* =========================================================================
 * 5. MediaTek 8250-Compatible UART (reg-shift = 2, 26 MHz crystal)
 * ========================================================================= */

#define MTK_UART_REG(idx)           (((uint32_t)(idx)) << 2)
#define MTK_UART_RBR                MTK_UART_REG(0x00) /* RX (DLAB=0) */
#define MTK_UART_THR                MTK_UART_REG(0x00) /* TX (DLAB=0) */
#define MTK_UART_DLL                MTK_UART_REG(0x00) /* Divisor low (DLAB=1) */
#define MTK_UART_IER                MTK_UART_REG(0x01) /* IRQ enable (DLAB=0) */
#define MTK_UART_DLM                MTK_UART_REG(0x01) /* Divisor high (DLAB=1) */
#define MTK_UART_IIR                MTK_UART_REG(0x02) /* IRQ ID (read) */
#define MTK_UART_FCR                MTK_UART_REG(0x02) /* FIFO control (write) */
#define MTK_UART_LCR                MTK_UART_REG(0x03) /* Line control */
#define MTK_UART_MCR                MTK_UART_REG(0x04) /* Modem control */
#define MTK_UART_LSR                MTK_UART_REG(0x05) /* Line status */
#define MTK_UART_MSR                MTK_UART_REG(0x06) /* Modem status */
#define MTK_UART_SCR                MTK_UART_REG(0x07) /* Scratch */

/* MediaTek-specific high-speed fractional baud registers (8250_mtk.c). */
#define MTK_UART_HIGHS              MTK_UART_REG(0x09) /* 0=/16, 1=/8, 2=/4, 3=custom */
#define MTK_UART_SAMPLE_COUNT       MTK_UART_REG(0x0A) /* sample_count - 1 */
#define MTK_UART_SAMPLE_POINT       MTK_UART_REG(0x0B) /* (sample_count / 2) - 1 */
#define MTK_UART_RATE_FIX           MTK_UART_REG(0x0D)
#define MTK_UART_FRACDIV_L          MTK_UART_REG(0x15)

#define MTK_UART_LCR_8N1            0x03U
#define MTK_UART_LCR_DLAB           0x80U
#define MTK_UART_FCR_ENABLE_RESET   0x07U /* Enable + clear RX & TX FIFOs */
#define MTK_UART_LSR_DR             0x01U /* RX data ready */
#define MTK_UART_LSR_THRE           0x20U /* TX holding reg empty */

static inline void
mtk_uart_init_keep_baud(uintptr_t uart_base)
{
    /* Day-1 safe: mask IRQs, leave Preloader/LK baud/HIGHS/pinmux untouched. */
    mtk_mmio_w32(uart_base, MTK_UART_IER, 0U);
    mtk_dsb_sy();
}

static inline void
mtk_uart_init_baud(uintptr_t uart_base, uint32_t clk_hz, uint32_t baud)
{
    uint32_t divisor;
    if (baud == 0U || clk_hz == 0U) {
        mtk_uart_init_keep_baud(uart_base);
        return;
    }
    mtk_mmio_w32(uart_base, MTK_UART_IER, 0U);
    mtk_mmio_w32(uart_base, MTK_UART_FCR, MTK_UART_FCR_ENABLE_RESET);

    if (baud <= 115200U) {
        /* Standard 16x oversampling (HIGHS = 0). */
        divisor = (clk_hz + (8U * baud)) / (16U * baud);
        mtk_mmio_w32(uart_base, MTK_UART_HIGHS, 0U);
    } else {
        /* High-speed custom sampling (8250_mtk.c HIGHS = 3, e.g. 921600 @ 26 MHz). */
        uint32_t quot = (clk_hz + (baud / 2U)) / baud;
        uint32_t sample = (quot > 256U) ? 256U : ((quot < 4U) ? 4U : quot);
        divisor = (clk_hz + (sample * baud) / 2U) / (sample * baud);
        if (divisor == 0U) {
            divisor = 1U;
        }
        mtk_mmio_w32(uart_base, MTK_UART_HIGHS, 3U);
        mtk_mmio_w32(uart_base, MTK_UART_SAMPLE_COUNT, sample - 1U);
        mtk_mmio_w32(uart_base, MTK_UART_SAMPLE_POINT, (sample / 2U) - 1U);
    }

    mtk_mmio_w32(uart_base, MTK_UART_LCR, MTK_UART_LCR_8N1 | MTK_UART_LCR_DLAB);
    mtk_mmio_w32(uart_base, MTK_UART_DLL, divisor & 0xFFU);
    mtk_mmio_w32(uart_base, MTK_UART_DLM, (divisor >> 8) & 0xFFU);
    mtk_mmio_w32(uart_base, MTK_UART_LCR, MTK_UART_LCR_8N1);
    mtk_dsb_sy();
}

static inline bool
mtk_uart_tx_ready(uintptr_t uart_base)
{
    return (mtk_mmio_r32(uart_base, MTK_UART_LSR) & MTK_UART_LSR_THRE) != 0U;
}

static inline bool
mtk_uart_rx_ready(uintptr_t uart_base)
{
    return (mtk_mmio_r32(uart_base, MTK_UART_LSR) & MTK_UART_LSR_DR) != 0U;
}

static inline void
mtk_uart_putc(uintptr_t uart_base, char c)
{
    if (c == '\n') {
        while (!mtk_uart_tx_ready(uart_base)) {
        }
        mtk_mmio_w32(uart_base, MTK_UART_THR, (uint32_t)'\r');
    }
    while (!mtk_uart_tx_ready(uart_base)) {
    }
    mtk_mmio_w32(uart_base, MTK_UART_THR, (uint32_t)(uint8_t)c);
}

static inline void
mtk_uart_puts(uintptr_t uart_base, const char *s)
{
    while (s != NULL && *s != '\0') {
        mtk_uart_putc(uart_base, *s++);
    }
}

static inline int
mtk_uart_getc_nonblock(uintptr_t uart_base)
{
    if (!mtk_uart_rx_ready(uart_base)) {
        return -1;
    }
    return (int)(mtk_mmio_r32(uart_base, MTK_UART_RBR) & 0xFFU);
}

/* =========================================================================
 * 6. GICv3 / GICv2 Definitions & MediaTek sysirq (intpol) Inverter
 * ========================================================================= */

#define MTK_GIC_SGI_SIGNAL          0U /* matches osfmk/arm64/gic_v3_irq.c */
#define MTK_GIC_SGI_STOP            1U
#define MTK_GIC_SPI_MIN             32U
#define MTK_GIC_SPURIOUS_MIN        1020U
#define MTK_GIC_PRIORITY_DEFAULT    0xA0U

/* Distributor registers (common GICv2/v3 subset). */
#define MTK_GICD_CTLR               0x0000U
#define MTK_GICD_CTLR_ENABLE_G1NS   (1U << 1)
#define MTK_GICD_CTLR_ARE_NS        (1U << 4)
#define MTK_GICD_CTLR_RWP           (1U << 31)
#define MTK_GICD_IGROUPR(n)         (0x0080U + 4U * (n))
#define MTK_GICD_ISENABLER(n)       (0x0100U + 4U * (n))
#define MTK_GICD_ICENABLER(n)       (0x0180U + 4U * (n))
#define MTK_GICD_ICPENDR(n)         (0x0280U + 4U * (n))
#define MTK_GICD_ICACTIVER(n)       (0x0380U + 4U * (n))
#define MTK_GICD_IPRIORITYR(n)      (0x0400U + (n))
#define MTK_GICD_ICFGR(n)           (0x0C00U + 4U * (n))
#define MTK_GICD_IGRPMODR(n)        (0x0D00U + 4U * (n))
#define MTK_GICD_IROUTER(n)         (0x6000U + 8U * (n))

#if MTK_GIC_IS_V3
/* GICv3 Redistributor layout (per-CPU frame = 128 KiB). */
#define MTK_GICR_FRAME_SIZE         0x20000U
#define MTK_GICR_TYPER              0x0008U
#define MTK_GICR_TYPER_LAST         (1U << 4)
#define MTK_GICR_WAKER              0x0014U
#define MTK_GICR_WAKER_PROCSLEEP    (1U << 1)
#define MTK_GICR_WAKER_CHILDASLEEP  (1U << 2)
#define MTK_GICR_SGI_BASE           0x10000U
#define MTK_GICR_IGROUPR0           (MTK_GICR_SGI_BASE + 0x0080U)
#define MTK_GICR_ISENABLER0         (MTK_GICR_SGI_BASE + 0x0100U)
#define MTK_GICR_ICENABLER0         (MTK_GICR_SGI_BASE + 0x0180U)
#define MTK_GICR_ICPENDR0           (MTK_GICR_SGI_BASE + 0x0280U)
#define MTK_GICR_ICACTIVER0         (MTK_GICR_SGI_BASE + 0x0380U)
#define MTK_GICR_IPRIORITYR(n)      (MTK_GICR_SGI_BASE + 0x0400U + (n))
#define MTK_GICR_IGRPMODR0          (MTK_GICR_SGI_BASE + 0x0D00U)

/* Clear ICC_CTLR_EL1.EOImode (bit 1) so ICC_EOIR1_EL1 completes + deactivates. */
static inline void
mtk_gicv3_clear_eoimode(void)
{
#if defined(__aarch64__)
    uint64_t ctlr;
    __asm__ volatile("mrs %0, ICC_CTLR_EL1" : "=r"(ctlr));
    ctlr &= ~(1ULL << 1);
    __asm__ volatile("msr ICC_CTLR_EL1, %0; isb" :: "r"(ctlr));
#endif
}
#else
/* GIC-400 (GICv2) CPU interface MMIO offsets (fallback if PRO 7 DTB is v2). */
#define MTK_GICC_CTLR               0x0000U
#define MTK_GICC_PMR                0x0004U
#define MTK_GICC_BPR                0x0008U
#define MTK_GICC_IAR                0x000CU
#define MTK_GICC_EOIR               0x0010U
#endif /* MTK_GIC_IS_V3 */

/*
 * MediaTek sysirq (intpol) polarity inverter.
 * GIC accepts only active-high level or rising-edge on SPIs; set bit=1 in
 * sysirq for IRQ_TYPE_LEVEL_LOW or IRQ_TYPE_EDGE_FALLING peripherals (e.g. UART0).
 * PPIs/SGIs (intid < 32) bypass sysirq.
 */
static inline void
mtk_sysirq_set_invert(uintptr_t bank0_base, uintptr_t bank1_base,
                      uint32_t intid, bool invert)
{
    uint32_t hwirq, word, bit, val;
    uintptr_t reg_base;
    uint32_t reg_off;

    if (intid < MTK_GIC_SPI_MIN || bank0_base == 0U) {
        return;
    }
    hwirq = intid - MTK_GIC_SPI_MIN;
    word = hwirq >> 5;
    bit = hwirq & 0x1FU;

    if (word < MTK_SYSIRQ_BANK0_WORDS) {
        reg_base = bank0_base;
        reg_off = word * 4U;
    } else if (MTK_SYSIRQ_BANK1_WORDS > 0U && bank1_base != 0U &&
               word < (MTK_SYSIRQ_BANK0_WORDS + MTK_SYSIRQ_BANK1_WORDS)) {
        reg_base = bank1_base;
        reg_off = (word - MTK_SYSIRQ_BANK0_WORDS) * 4U;
    } else {
        return;
    }

    val = mtk_mmio_r32(reg_base, reg_off);
    if (invert) {
        val |= (1U << bit);
    } else {
        val &= ~(1U << bit);
    }
    mtk_mmio_w32(reg_base, reg_off, val);
    mtk_dsb_sy();
}

/* =========================================================================
 * 7. Display / LK simplefb Handoff (DISP_OVL0 + DISP_RDMA0)
 * ========================================================================= */

#define MTK_OVL_SRC_CON             0x02CU /* layer enable bitmask (bit 3 = Orange State!) */
#define MTK_OVL_L0_CON              0x030U
#define MTK_OVL_L0_PITCH            0x044U
#define MTK_OVL_L0_ADDR             0xF40U /* MT8173+ convention; verify matches fb_base_l! */
#define MTK_OVL_CON_AEN             (1U << 8)  /* per-pixel alpha enable */
#define MTK_OVL_CON_BYTE_SWAP       (1U << 24)

#define MTK_RDMA_INT_ENABLE         0x0000U
#define MTK_RDMA_INT_STATUS         0x0004U
#define MTK_RDMA_FRAME_END_INT      (1U << 2) /* 60 Hz EOF / VSYNC */

/* Disable LK's per-pixel alpha on L0 and hide layer-3 "Orange State" overlay. */
static inline void
mtk_ovl0_prepare_simplefb(uintptr_t ovl0_base)
{
    uint32_t con = mtk_mmio_r32(ovl0_base, MTK_OVL_L0_CON);
    mtk_mmio_w32(ovl0_base, MTK_OVL_L0_CON, con & ~MTK_OVL_CON_AEN);
    mtk_mmio_w32(ovl0_base, MTK_OVL_SRC_CON, 1U); /* keep only layer 0 */
    mtk_dsb_sy();
}

static inline void
mtk_fb_put_pixel_argb(uintptr_t fb_base, uint32_t pitch_bytes,
                      uint32_t x, uint32_t y, uint32_t rgb)
{
    uint32_t off = y * pitch_bytes + x * 4U;
    mtk_mmio_w32(fb_base, off, 0xFF000000U | (rgb & 0x00FFFFFFU));
}

#endif /* MTK_MEIZU_BOARD_DEFS_H */

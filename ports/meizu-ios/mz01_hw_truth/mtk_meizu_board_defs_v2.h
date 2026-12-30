/*
 * mtk_meizu_board_defs_v2.h
 *
 * Verified Stage-1 HakiOS (XNU-8796 / bare-metal mtkloader) board definitions:
 *   - TARGET_MEIZU_PRO7 : Meizu PRO 7 Standard (M1792L / pro7s, MT6757CD)
 *   - TARGET_MEIZU_MX6  : Meizu MX6 (m95 / M685, MT6797)
 *
 * Ground-truth reconciliation (MZ01):
 *   - Stock decompiled DTBs: pro7s-stock-boot-dtb.dts, mx6-stock-boot-dtb.dts
 *   - Live captures on lab-host: pro7s-stock-20261130/{iomem,interrupts,gpt-table,
 *     twrp-dmesg,k2-console-ramoops}, pro7s-k618-live-test-v2-20261221/pstore/,
 *     meizu_mx6_m95/captures/m95-boot-b13-20260807/dmesg-first-b13.txt
 *   - Vendor kernel headers on lab-host: pro7s-kernel-4.4-base & meizu_mx6_m95
 *     (fs/pstore/ram.c, pmic_wrap/pwrap_hal*.h, video/dispsys/ddp_reg*.h)
 *   - Stock boot.img headers and scatter/GPT tables
 *
 * Host syntax checks:
 *   gcc -std=c11 -fsyntax-only -Wall -Wextra -Werror -DTARGET_MEIZU_PRO7 mtk_meizu_board_defs_v2.h
 *   gcc -std=c11 -fsyntax-only -Wall -Wextra -Werror -DTARGET_MEIZU_MX6  mtk_meizu_board_defs_v2.h
 *
 * Safety:
 *   - Performs NO automatic hardware writes at include time.
 *   - Every MMIO helper takes the caller-mapped base address.
 *   - Placeholder serial only ("HAKIOS0000000000"); zero real secrets.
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
 * 1. Shared ARM64 / MediaTek / XNU-8796 Constants
 * ========================================================================= */

#ifndef MTK_XNU_SERIAL
#define MTK_XNU_SERIAL              "HAKIOS0000000000"
#endif

#define MTK_DRAM_BASE               0x40000000ULL
#define MTK_KERNEL_TEXT_OFFSET      0x00080000ULL
#define MTK_KERNEL_LOAD_PA          (MTK_DRAM_BASE + MTK_KERNEL_TEXT_OFFSET) /* 0x40080000 */
#define MTK_LOADER_STACK_PA         (MTK_KERNEL_LOAD_PA - 0x00008000ULL)     /* 0x40078000 */
#define MTK_CHAIN_OFFSET            0x00040000U
#define MTK_CHAIN_STUB_PA           0x4A000000ULL /* Free in both live mblock maps */

#define MTK_XNU_VIRT_BASE           0xFFFFFFF004000000ULL
#define MTK_XNU_LINK_OFFSET         0x03000000ULL
#define MTK_XNU_BASE_ALIGN          0x02000000ULL /* 32 MiB L2 block alignment (16K VM) */
#define MTK_XNU_MAX_MEM_SIZE        0x180000000ULL
#define MTK_XNU_PAGE_SIZE_HW        0x1000U
#define MTK_XNU_PAGE_SIZE_VM        0x4000U
#define MTK_BOOT_LINE_LENGTH        608U
#define MTK_BOOT_ARGS_REVISION2     2U
#define MTK_BOOT_ARGS_VERSION2      2U
#define MTK_XNUP_MAGIC              0x50554E58U /* "XNUP" */
#define MTK_ARM64_IMAGE_MAGIC       0x644D5241U /* "ARM\x64" at +0x38 */
#define MTK_RAMOOPS_SIG             0x43474244U /* "DBGC" */

/* ARMv8.0-A capability flags (XNU-8796 BCM2837.h port). */
#define MTK_ARMV8_HAS_PAN           0
#define MTK_ARMV8_HAS_TGRAN16       0
#define MTK_ARMV8_HAS_LSE           0
#define MTK_ARMV8_HAS_PAC           0

/* ARM Generic Timer (13 MHz on both MT6757CD and MT6797). */
#define MTK_ARCH_TIMER_FREQ_HZ      13000000ULL
#define MTK_ARCH_TIMER_OSC_26M_HZ   26000000ULL
#define MTK_GIC_PPI_MAINTENANCE     25U /* GIC_PPI 9 */
#define MTK_GIC_PPI_HYP             26U /* GIC_PPI 10 */
#define MTK_GIC_PPI_VTIMER          27U /* GIC_PPI 11 */
#define MTK_GIC_PPI_SEC_PHYS        29U /* GIC_PPI 13 */
#define MTK_GIC_PPI_NS_PHYS         30U /* GIC_PPI 14 */

/* PSCI 0.2 / 1.0 SMC function IDs. */
#define MTK_PSCI_METHOD_SMC         1
#define MTK_PSCI_VERSION            0x84000000U
#define MTK_PSCI_CPU_SUSPEND_32     0x84000001U
#define MTK_PSCI_CPU_OFF            0x84000002U
#define MTK_PSCI_CPU_ON_32          0x84000003U
#define MTK_PSCI_AFFINITY_INFO_32   0x84000004U
#define MTK_PSCI_CPU_ON_64          0xC4000003U
#define MTK_PSCI_AFFINITY_INFO_64   0xC4000004U
#define MTK_PSCI_SYSTEM_OFF         0x84000008U
#define MTK_PSCI_SYSTEM_RESET       0x84000009U
#define MTK_PSCI_RET_SUCCESS        0
#define MTK_PSCI_RET_NOT_SUPPORTED  (-1)
#define MTK_PSCI_RET_ALREADY_ON     (-4)

/* Shared boot.img v0 header constants (verified against both stock images). */
#define MTK_BOOT_IMG_HDR_VERSION    0U
#define MTK_BOOT_IMG_PAGE_SIZE      2048U
#define MTK_BOOT_IMG_KERNEL_ADDR    0x40080000ULL
#define MTK_BOOT_IMG_RAMDISK_ADDR   0x45000000ULL
#define MTK_BOOT_IMG_TAGS_ADDR      0x44000000ULL
#define MTK_BOOT_IMG_SECOND_ADDR    0x40F00000ULL

/* Shared reserved-memory base/size (both stock DTBs + live boots). */
#define MTK_RAM_CONSOLE_BASE        0x44400000ULL
#define MTK_RAM_CONSOLE_SIZE        0x00010000ULL
#define MTK_RAMOOPS_BASE            0x44410000ULL
#define MTK_RAMOOPS_SIZE            0x000E0000ULL
#define MTK_RAMOOPS_RECORD_SIZE     0x00001000ULL /* MIN_MEM_SIZE in both MTK ram.c */
#define MTK_RAMOOPS_FTRACE_SIZE     0x00001000ULL /* MIN_MEM_SIZE in both MTK ram.c */
#define MTK_RAMOOPS_FTRACE_BASE     0x444DF000ULL
#define MTK_RAMOOPS_PMSG_BASE       0x444E0000ULL
#define MTK_RAMOOPS_PMSG_SIZE       0x00010000ULL
#define MTK_MINIRDUMP_BASE          0x444F0000ULL
#define MTK_MINIRDUMP_SIZE          0x00010000ULL
#define MTK_ATF_BASE                0x44600000ULL
#define MTK_ATF_SIZE                0x00010000ULL
#define MTK_ATF_RAMDUMP_BASE        0x44610000ULL
#define MTK_ATF_RAMDUMP_SIZE        0x00030000ULL

/* Shared warm-reset telemetry addresses (inside clean free RAM on both). */
#define MTK_MARKER_PA               0x80000000ULL
#define MTK_PANIC_LOG_BASE          0x80100000ULL

/* Shared PWRAP WACS2 register offsets (pwrap_hal_v1.h & pwrap_hal_d2.h). */
#define MTK_PWRAP_OFFSETS_VERIFIED  1
#define MTK_PWRAP_WACS2_EN          0x98U
#define MTK_PWRAP_INIT_DONE2        0x9CU
#define MTK_PWRAP_WACS2_CMD         0xA0U
#define MTK_PWRAP_WACS2_RDATA       0xA4U
#define MTK_PWRAP_WACS2_VLDCLR      0xA8U
#define MTK_PWRAP_CMD_WRITE_SHIFT   31U
#define MTK_PWRAP_CMD_ADDR_SHIFT    16U

/* =========================================================================
 * 2. Per-Target Verified Physical MMIO Maps & CPU Topology
 * ========================================================================= */

#if defined(TARGET_MEIZU_PRO7)
/* -------------------------------------------------------------------------
 * Meizu PRO 7 Standard (M1792L / pro7s) — MediaTek MT6757CD (Helio P25)
 * RAM: 4 GiB LPDDR4X (0x40000000..0x13FFFFFFF), boot partition: 32 MiB.
 * ------------------------------------------------------------------------- */
#define MTK_BOARD_NAME              "pro7s"
#define MTK_SOC_NAME                "MT6757CD"
#define MTK_BROM_HW_CODE            0x0551U
#define MTK_BROM_DA_CODE            0x6757U
#define MTK_DRAM_SIZE               0x100000000ULL
#define MTK_BOOT_PART_MAX_BYTES     0x02000000U /* 32 MiB (mmcblk0p26) */

/* Safe 32 MiB-aligned XNU DRAM window (clears dram_r1_dummy_read @ 0x13FFFF000). */
#define MTK_XNU_PHYS_BASE           0xC0000000ULL
#define MTK_XNU_MEM_SIZE            0x7E000000ULL /* 2016 MiB */

/*
 * Stock Flyme 4.4 ramoops (MTK double-console cprz + bprz in fs/pstore/ram.c):
 *   dump=0x44410000..0x4445EFFF (0x4F000)
 *   cprz=0x4445F000..0x4449EFFF (0x40000) <- console-ramoops (262132 B live)
 *   bprz=0x4449F000..0x444DEFFF (0x40000)
 *   fprz=0x444DF000..0x444DFFFF (0x01000)
 *   mprz=0x444E0000..0x444EFFFF (0x10000) <- pmsg-ramoops-0 (65524 B live)
 */
#define MTK_RAMOOPS_CONSOLE_SIZE    0x00040000ULL
#define MTK_RAMOOPS_CONSOLE_BASE    0x4445F000ULL
#define MTK_RAMOOPS_BACKUP_BASE     0x4449F000ULL
#define MTK_RAMOOPS_DUMP_SIZE       0x0004F000ULL

/* Live reserved DRAM windows (twrp-dmesg.txt / k2-console-ramoops.txt). */
#define MTK_TEE_BASE                0x9FFC0000ULL /* mblock-3 + mblock-2 */
#define MTK_TEE_SIZE                0x05040000ULL
#define MTK_CONSYS_MEM_BASE         0xBDC00000ULL
#define MTK_CONSYS_MEM_SIZE         0x00200000ULL
#define MTK_SPM_MEM_BASE            0xBDFA0000ULL
#define MTK_SPM_MEM_SIZE            0x00038000ULL
#define MTK_LOG_STORE_BASE          0xBFF80000ULL
#define MTK_LOG_STORE_SIZE          0x00080000ULL

/* CPU: 8x Cortex-A53 dual-cluster (cluster0: 1.638 GHz, cluster1: 2.340 GHz). */
#define MTK_NUM_CPUS                8U
#define MTK_NUM_CLUSTERS            2U
#define MTK_MAX_CPU_FREQ_HZ         2340000000ULL /* 0x8b799100 (stock DTB) */
#define MTK_LITTLE_CPU_FREQ_HZ      1638000000ULL /* 0x61a1e580 (stock DTB) */

static const uint32_t mtk_cpu_mpidr[MTK_NUM_CPUS] = {
    0x000U, 0x001U, 0x002U, 0x003U, /* Cluster 0: 4x A53 (cap 716) */
    0x100U, 0x101U, 0x102U, 0x103U, /* Cluster 1: 4x A53 (cap 1024) */
};
static const uint8_t mtk_core_order[MTK_NUM_CPUS] = {
    0U, 4U, 5U, 6U, 7U, 1U, 2U, 3U
};

/* Core SoC MMIO (pro7s-stock-boot-dtb.dts + live iomem/interrupts). */
#define MTK_TOPCKGEN_BASE           0x10000000ULL
#define MTK_INFRACFG_BASE           0x10001000ULL
#define MTK_PERICFG_BASE            0x10003000ULL
#define MTK_PIO_BASE                0x10005000ULL
#define MTK_SCPSYS_BASE             0x10006000ULL
#define MTK_TOPRGU_BASE             0x10007000ULL
#define MTK_TOPRGU_SIZE             0x1000ULL
#define MTK_TOPRGU_SPI_INTID        (32U + 130U) /* GICv3 162 Edge */
#define MTK_APXGPT_BASE             0x10008000ULL
#define MTK_APXGPT_SPI_INTID        (32U + 154U) /* GICv3 186 Level */
#define MTK_EINTC_BASE              0x1000B000ULL
#define MTK_EINTC_SPI_INTID         (32U + 155U)
#define MTK_APMIXEDSYS_BASE         0x1000C000ULL
#define MTK_PWRAP_BASE              0x1000D000ULL
#define MTK_PWRAP_SPI_INTID         (32U + 163U) /* GICv3 195 Level */
#define MTK_KEYPAD_BASE             0x10010000ULL
#define MTK_KEYPAD_SPI_INTID        (32U + 164U) /* GICv3 196 Edge */
#define MTK_MDCLDMA_BASE            0x10014000ULL
#define MTK_MDCLDMA_SPI_INTID       (32U + 251U) /* CLDMA_AP (0xfb) */
#define MTK_CPUXGPT_BASE            0x10200000ULL

#define MTK_UART0_BASE              0x11002000ULL
#define MTK_UART0_SIZE              0x1000ULL
#define MTK_UART0_SPI_INTID         (32U + 91U)  /* GICv3 123 Level (0x5b) */
#define MTK_UART_CLK_HZ             26000000U
#define MTK_BTIF_BASE               0x1100C000ULL
#define MTK_BTIF_SPI_INTID          (32U + 112U) /* GICv3 144 Level (0x70) */
#define MTK_AFE_BASE                0x11220000ULL
#define MTK_AFE_SIZE                0x1000ULL
#define MTK_AFE_SPI_INTID           (32U + 142U) /* 0x8e */
#define MTK_AFE_SRAM_BASE           0x11221000ULL
#define MTK_AFE_SRAM_SIZE           0xB400ULL
#define MTK_MSDC0_BASE              0x11230000ULL
#define MTK_MSDC0_SIZE              0x10000ULL
#define MTK_MSDC0_SPI_INTID         (32U + 79U)  /* GICv3 111 Level (0x4f) */
#define MTK_SSUSB_MTU3_BASE         0x11270000ULL
#define MTK_SSUSB_DEV_BASE          0x11271000ULL
#define MTK_SSUSB_IPPC_BASE         0x11280700ULL
#define MTK_SSUSB_SIF_BASE          0x11280000ULL
#define MTK_SSUSB_TPHY_BASE         0x11290000ULL
#define MTK_SSUSB_SPI_INTID         (32U + 72U)  /* GICv3 104 Level (0x48) */
#define MTK_SSUSB_XHCI_SPI_INTID    (32U + 123U) /* 0x7b */

/* I2C controllers (note: stock DTB swapped node labels of i2c3 and i2c5). */
#define MTK_I2C0_BASE               0x11007000ULL /* cam2/sub, lcd_bias, drv2604@5a */
#define MTK_I2C1_BASE               0x11014000ULL /* sensors */
#define MTK_I2C2_BASE               0x11015000ULL /* cs43130@30, tfa98xx@34, imu */
#define MTK_I2C3_BASE               0x11011000ULL /* bq27532@55 */
#define MTK_I2C4_BASE               0x11017000ULL /* imx386@1a, ft6336@38, st_fts@49 */
#define MTK_I2C5_BASE               0x1100F000ULL /* rt5081/mt6370@34, tcpc@4e */
#define MTK_TOUCH_I2C_BUS           4U
#define MTK_TOUCH_I2C_ADDR          0x49U
#define MTK_SUBTOUCH_I2C_ADDR       0x38U
#define MTK_DAC_I2C_ADDR            0x30U
#define MTK_SUBPMIC_FLASH_I2C_ADDR  0x34U

/* GPU (Mali-T880MP2, 0x0880 r1p0). */
#define MTK_MFGCFG_BASE             0x13000000ULL
#define MTK_MALI_BASE               0x13040000ULL
#define MTK_MALI_SIZE               0x4000ULL
#define MTK_MALI_JOB_SPI_INTID      (32U + 247U) /* 0xf7 */
#define MTK_MALI_MMU_SPI_INTID      (32U + 246U) /* 0xf6 */
#define MTK_MALI_GPU_SPI_INTID      (32U + 245U) /* 0xf5 */

/* GICv3 (stock DTB line 388-400 + live k2-console-ramoops CPU0..CPU7). */
#define MTK_GIC_IS_V3               1
#define MTK_GIC_IS_V2               0
#define MTK_GICD_BASE               0x0C000000ULL
#define MTK_GICD_SIZE               0x00040000ULL
#define MTK_GICR_BASE               0x0C200000ULL
#define MTK_GICR_SIZE               0x00200000ULL

/* Two non-contiguous sysirq/intpol banks (reg_len_pol0 = 8). */
#define MTK_SYSIRQ_BANK0_BASE       0x10200620ULL
#define MTK_SYSIRQ_BANK0_WORDS      8U
#define MTK_SYSIRQ_BANK1_BASE       0x10200690ULL
#define MTK_SYSIRQ_BANK1_WORDS      4U

/* CONSYS & Camera (SENINF / CAMSV). */
#define MTK_CONSYS_BASE             0x18070000ULL
#define MTK_CONSYS_SIZE             0x200ULL
#define MTK_SENINF0_BASE            0x1A040000ULL
#define MTK_CAMSV0_BASE             0x1A050000ULL

/* /arm-io MMIO span covering GIC (0x0C000000) through CAMSV (0x1A057FFF). */
#define MTK_ARM_IO_BASE             0x0C000000ULL
#define MTK_ARM_IO_SIZE             0x0F000000ULL /* 0x0C000000..0x1B000000 */

/* Display pipeline (stock DTB lines 3352-3625; ddp_reg*.h). */
#define MTK_MMSYS_BASE              0x14000000ULL
#define MTK_DISP_OVL0_BASE          0x1400B000ULL /* SPI 188 (0xbc) */
#define MTK_DISP_OVL0_2L_BASE       0x1400D000ULL /* SPI 190 (0xbe) */
#define MTK_DISP_RDMA0_BASE         0x1400F000ULL /* SPI 192 (0xc0) */
#define MTK_DSI0_BASE               0x14022000ULL /* SPI 210 (0xd2) */
#define MTK_DSI1_BASE               0x14023000ULL /* SPI 211 (0xd3) */
#define MTK_DISP_MUTEX_BASE         0x14025000ULL
#define MTK_MUTEX0_EN_OFF           0x020U
#define MTK_MUTEX0_RST_OFF          0x028U
#define MTK_MUTEX0_MOD0_OFF         0x030U
#define MTK_MUTEX0_MOD1_OFF         0x034U
#define MTK_PANEL_W                 1080U
#define MTK_PANEL_H                 1920U
#define MTK_FB_ALIGNMENT_PX         32U
#define MTK_FB_PITCH_BYTES          (((MTK_PANEL_W + MTK_FB_ALIGNMENT_PX - 1U) / MTK_FB_ALIGNMENT_PX) * MTK_FB_ALIGNMENT_PX * 4U) /* 4352 */
#define MTK_LK_FB_BASE_LIVE         0xBE3A0000ULL /* mblock-4-platform_init */
#define MTK_LK_FB_SIZE_LIVE         0x01BE0000ULL

/* Secondary rear AMOLED (Raydium RM67162 on DSI1). */
#define MTK_HAS_REAR_AMOLED         1
#define MTK_SUBPANEL_W              240U
#define MTK_SUBPANEL_H              536U
#define MTK_SUBPANEL_FRAME_RGB565   (MTK_SUBPANEL_W * MTK_SUBPANEL_H * 2U)

/* Primary PMIC via PWRAP. */
#define MTK_PMIC_NAME               "MT6355"
#define MTK_PMIC_EINT               150U

#elif defined(TARGET_MEIZU_MX6)
/* -------------------------------------------------------------------------
 * Meizu MX6 (m95 / M685) — MediaTek MT6797 (Helio X20)
 * RAM: 3 GiB LPDDR3 (0x40000000..0xFFFFFFFF), boot partition: 16 MiB.
 * ------------------------------------------------------------------------- */
#define MTK_BOARD_NAME              "mx6"
#define MTK_SOC_NAME                "MT6797"
#define MTK_BROM_HW_CODE            0x0279U
#define MTK_BROM_DA_CODE            0x6797U
#define MTK_DRAM_SIZE               0xC0000000ULL
#define MTK_BOOT_PART_MAX_BYTES     0x01000000U /* 16 MiB (scatter 0x2dd40000..0x2ed40000) */

/* Safe 32 MiB-aligned XNU DRAM window (clean mblock[5][r1]). */
#define MTK_XNU_PHYS_BASE           0xC0000000ULL
#define MTK_XNU_MEM_SIZE            0x40000000ULL /* 1024 MiB */

/*
 * Stock 3.18 ramoops (MTK double-console cprz + bprz in fs/pstore/ram.c):
 *   dump=0x44410000..0x444BEFFF (0xAF000)
 *   cprz=0x444BF000..0x444CEFFF (0x10000) <- console-ramoops (last-kmsg 65814 B)
 *   bprz=0x444CF000..0x444DEFFF (0x10000)
 *   fprz=0x444DF000..0x444DFFFF (0x01000)
 *   mprz=0x444E0000..0x444EFFFF (0x10000) <- pmsg-ramoops-0
 */
#define MTK_RAMOOPS_CONSOLE_SIZE    0x00010000ULL
#define MTK_RAMOOPS_CONSOLE_BASE    0x444BF000ULL
#define MTK_RAMOOPS_BACKUP_BASE     0x444CF000ULL
#define MTK_RAMOOPS_DUMP_SIZE       0x000AF000ULL

/* Live reserved DRAM windows (dmesg-first-b13.txt). */
#define MTK_TEE_BASE                0xBB7C0000ULL
#define MTK_TEE_SIZE                0x04840000ULL
#define MTK_CONSYS_MEM_BASE         0xB9600000ULL
#define MTK_CONSYS_MEM_SIZE         0x00200000ULL
#define MTK_SPM_MEM_BASE            0xB99C0000ULL
#define MTK_SPM_MEM_SIZE            0x00016000ULL
#define MTK_SCP_MEM_BASE            0x8F000000ULL
#define MTK_SCP_MEM_SIZE            0x01000000ULL

/* CPU: 10-core tri-cluster (4x A53 + 4x A53 + 2x A72). */
#define MTK_NUM_CPUS                10U
#define MTK_NUM_CLUSTERS            3U
#define MTK_MAX_CPU_FREQ_HZ         2288000000ULL /* 0x88606600 (stock DTB) */
#define MTK_MID_CPU_FREQ_HZ         1950000000ULL /* 0x743aa380 (stock DTB) */
#define MTK_LITTLE_CPU_FREQ_HZ      1391000000ULL /* 0x52e8f9c0 (stock DTB) */

static const uint32_t mtk_cpu_mpidr[MTK_NUM_CPUS] = {
    0x000U, 0x001U, 0x002U, 0x003U, /* Cluster 0: 4x A53 (little) */
    0x100U, 0x101U, 0x102U, 0x103U, /* Cluster 1: 4x A53 (mid) */
    0x200U, 0x201U,                 /* Cluster 2: 2x A72 (big) */
};
static const uint8_t mtk_core_order[MTK_NUM_CPUS] = {
    0U, 8U, 9U, 4U, 5U, 6U, 7U, 1U, 2U, 3U
};

/* Core SoC MMIO (mx6-stock-boot-dtb.dts + _mt6797.dtsi). */
#define MTK_TOPCKGEN_BASE           0x10000000ULL
#define MTK_INFRACFG_BASE           0x10001000ULL
#define MTK_PERICFG_BASE            0x10003000ULL
#define MTK_PIO_BASE                0x10005000ULL
#define MTK_SCPSYS_BASE             0x10006000ULL
#define MTK_TOPRGU_BASE             0x10007000ULL
#define MTK_TOPRGU_SIZE             0x1000ULL
#define MTK_TOPRGU_SPI_INTID        (32U + 137U) /* 0x89 -> GIC 169 (0xa9) */
#define MTK_APXGPT_BASE             0x10008000ULL
#define MTK_APXGPT_SPI_INTID        (32U + 169U) /* 0xa9 -> GIC 201 */
#define MTK_EINTC_BASE              0x1000B000ULL
#define MTK_EINTC_SPI_INTID         (32U + 170U)
#define MTK_APMIXEDSYS_BASE         0x1000C000ULL
#define MTK_PWRAP_BASE              0x1000D000ULL
#define MTK_PWRAP_SPI_INTID         (32U + 178U) /* 0xb2 -> GIC 210 */
#define MTK_KEYPAD_BASE             0x10010000ULL
#define MTK_KEYPAD_SPI_INTID        (32U + 179U) /* 0xb3 -> GIC 211 */
#define MTK_MDCLDMA_BASE            0x10014000ULL
#define MTK_MDCLDMA_SPI_INTID       (32U + 265U) /* 0x109 */
#define MTK_CPUXGPT_BASE            0x10220000ULL

#define MTK_UART0_BASE              0x11002000ULL
#define MTK_UART0_SIZE              0x1000ULL
#define MTK_UART0_SPI_INTID         (32U + 91U)  /* GIC 123 Level (0x5b) */
#define MTK_UART_CLK_HZ             26000000U
#define MTK_DISP_PWM_BASE           0x11006000ULL
#define MTK_PWM_DISP_BASE           0x1100F000ULL
#define MTK_BTIF_BASE               0x1100C000ULL
#define MTK_BTIF_SPI_INTID          (32U + 130U) /* 0x82 */
#define MTK_AFE_BASE                0x11220000ULL
#define MTK_AFE_SIZE                0x10000ULL
#define MTK_AFE_SPI_INTID           (32U + 151U) /* 0x97 */
#define MTK_MSDC0_BASE              0x11230000ULL
#define MTK_MSDC0_SIZE              0x10000ULL
#define MTK_MSDC0_SPI_INTID         (32U + 79U)  /* GIC 111 Level (0x4f) */
#define MTK_SSUSB_MTU3_BASE         0x11270000ULL
#define MTK_SSUSB_SIF_BASE          0x11280000ULL
#define MTK_SSUSB_TPHY_BASE         0x11290000ULL
#define MTK_SSUSB_SPI_INTID         (32U + 127U) /* 0x7f musb-hdrc */
#define MTK_SSUSB_XHCI_SPI_INTID    (32U + 126U) /* 0x7e xhci */

/* I2C controllers (mx6-stock-boot-dtb.dts:2996-3428). */
#define MTK_I2C0_BASE               0x11007000ULL /* bq27532@55, strobe@63, bq2589x@6b */
#define MTK_I2C1_BASE               0x11008000ULL /* apds9922@53, lsm6ds3@6a */
#define MTK_I2C2_BASE               0x11013000ULL /* tfa98xx@34 (IMM) */
#define MTK_I2C3_BASE               0x11014000ULL /* cameras (IMM) */
#define MTK_I2C4_BASE               0x11011000ULL /* cap_touch@20 (FT8716) */
#define MTK_I2C5_BASE               0x1101C000ULL /* motor@5a, bq2589x_sub@6b */
#define MTK_TOUCH_I2C_BUS           4U
#define MTK_TOUCH_I2C_ADDR          0x20U
#define MTK_FLASH_I2C_ADDR          0x63U

/* GPU (Mali-T880MP4). */
#define MTK_MFGCFG_BASE             0x13000000ULL
#define MTK_MALI_BASE               0x13040000ULL
#define MTK_MALI_SIZE               0x4000ULL
#define MTK_MALI_JOB_SPI_INTID      (32U + 264U) /* 0x108 */
#define MTK_MALI_MMU_SPI_INTID      (32U + 263U) /* 0x107 */
#define MTK_MALI_GPU_SPI_INTID      (32U + 262U) /* 0x106 */

/* GICv3 (mx6-stock-boot-dtb.dts:415-428 + _mt6797.dtsi:462-472 + live dmesg). */
#define MTK_GIC_IS_V3               1
#define MTK_GIC_IS_V2               0
#define MTK_GICD_BASE               0x19000000ULL
#define MTK_GICD_SIZE               0x00040000ULL
#define MTK_GICR_BASE               0x19200000ULL
#define MTK_GICR_SIZE               0x00200000ULL
#define MTK_GICC_LEGACY_BASE        0x10240000ULL

/* Two non-contiguous sysirq/intpol banks (reg_len_pol0 = 8). */
#define MTK_SYSIRQ_BANK0_BASE       0x10220620ULL
#define MTK_SYSIRQ_BANK0_WORDS      8U
#define MTK_SYSIRQ_BANK1_BASE       0x10220690ULL
#define MTK_SYSIRQ_BANK1_WORDS      4U

/* CONSYS & Camera (SENINF0..7 / CAMSV00..21). */
#define MTK_CONSYS_BASE             0x18070000ULL
#define MTK_CONSYS_SIZE             0x200ULL
#define MTK_SENINF0_BASE            0x1A040000ULL
#define MTK_CAMSV0_BASE             0x1A050000ULL

/* /arm-io MMIO span covering TOPRGU (0x10007000) through CAMSV (0x1A055FFF). */
#define MTK_ARM_IO_BASE             0x10000000ULL
#define MTK_ARM_IO_SIZE             0x0B000000ULL /* 0x10000000..0x1B000000 */

/* Display pipeline (mx6-stock-boot-dtb.dts:3718-3945; ddp_reg.h). */
#define MTK_MMSYS_BASE              0x14000000ULL
#define MTK_DISP_OVL0_BASE          0x1400B000ULL /* SPI 213 (0xd5) */
#define MTK_DISP_OVL0_2L_BASE       0x1400D000ULL /* SPI 215 (0xd7) */
#define MTK_DISP_RDMA0_BASE         0x1400F000ULL /* SPI 217 (0xd9) */
#define MTK_DSI0_BASE               0x1401C000ULL /* SPI 229 (0xe5) */
#define MTK_DSI1_BASE               0x1401D000ULL /* SPI 230 (0xe6) */
#define MTK_DISP_MUTEX_BASE         0x1401F000ULL /* SPI 202 (0xca) */
#define MTK_MUTEX0_EN_OFF           0x020U
#define MTK_MUTEX0_RST_OFF          0x028U
#define MTK_MUTEX0_MOD_OFF          0x02CU
#define MTK_PANEL_W                 1080U
#define MTK_PANEL_H                 1920U
#define MTK_FB_ALIGNMENT_PX         32U
#define MTK_FB_PITCH_BYTES          (((MTK_PANEL_W + MTK_FB_ALIGNMENT_PX - 1U) / MTK_FB_ALIGNMENT_PX) * MTK_FB_ALIGNMENT_PX * 4U) /* 4352 */
#define MTK_LK_FB_BASE_LIVE         0xB9BE0000ULL /* videolfb live dmesg */
#define MTK_LK_FB_SIZE_LIVE         0x01BE0000ULL
#define MTK_HAS_REAR_AMOLED         0

/* Primary PMIC via PWRAP. */
#define MTK_PMIC_NAME               "MT6351"
#define MTK_PMIC_EINT               262U

#endif /* TARGET_MEIZU_PRO7 / TARGET_MEIZU_MX6 */

/* =========================================================================
 * 3. Low-Level MMIO & Barrier Primitives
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
 * 4. MediaTek TOPRGU Watchdog (MT6757CD / MT6797)
 * ========================================================================= */

#define MTK_WDT_MODE                0x00U
#define MTK_WDT_MODE_EN             (1U << 0)
#define MTK_WDT_MODE_EXT_POL_HIGH   (1U << 1)
#define MTK_WDT_MODE_EXRST_EN       (1U << 2)
#define MTK_WDT_MODE_IRQ_EN         (1U << 3)
#define MTK_WDT_MODE_AUTO_START     (1U << 4)
#define MTK_WDT_MODE_DUAL_EN        (1U << 6)
#define MTK_WDT_MODE_KEY            0x22000000U

#define MTK_WDT_LENGTH              0x04U
#define MTK_WDT_LENGTH_KEY          0x00000008U
#define MTK_WDT_LENGTH_TIMEOUT(n)   (((uint32_t)(n)) << 5)

#define MTK_WDT_RST                 0x08U
#define MTK_WDT_RST_RELOAD          0x00001971U

#define MTK_WDT_STATUS              0x0CU
#define MTK_WDT_SWRST               0x14U
#define MTK_WDT_SWRST_KEY           0x00001209U
#define MTK_WDT_NONRST_REG          0x20U
#define MTK_WDT_NONRST_REG2         0x24U

static inline uint32_t
mtk_wdt_read_status(uintptr_t wdt_base)
{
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
        sec = 31U;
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
#define MTK_UART_RBR                MTK_UART_REG(0x00)
#define MTK_UART_THR                MTK_UART_REG(0x00)
#define MTK_UART_DLL                MTK_UART_REG(0x00)
#define MTK_UART_IER                MTK_UART_REG(0x01)
#define MTK_UART_DLM                MTK_UART_REG(0x01)
#define MTK_UART_IIR                MTK_UART_REG(0x02)
#define MTK_UART_FCR                MTK_UART_REG(0x02)
#define MTK_UART_LCR                MTK_UART_REG(0x03)
#define MTK_UART_MCR                MTK_UART_REG(0x04)
#define MTK_UART_LSR                MTK_UART_REG(0x05)
#define MTK_UART_MSR                MTK_UART_REG(0x06)
#define MTK_UART_SCR                MTK_UART_REG(0x07)

#define MTK_UART_HIGHS              MTK_UART_REG(0x09)
#define MTK_UART_SAMPLE_COUNT       MTK_UART_REG(0x0A)
#define MTK_UART_SAMPLE_POINT       MTK_UART_REG(0x0B)
#define MTK_UART_RATE_FIX           MTK_UART_REG(0x0D)
#define MTK_UART_FRACDIV_L          MTK_UART_REG(0x15)

#define MTK_UART_LCR_8N1            0x03U
#define MTK_UART_LCR_DLAB           0x80U
#define MTK_UART_FCR_ENABLE_RESET   0x07U
#define MTK_UART_LSR_DR             0x01U
#define MTK_UART_LSR_THRE           0x20U

static inline void
mtk_uart_init_keep_baud(uintptr_t uart_base)
{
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
        divisor = (clk_hz + (8U * baud)) / (16U * baud);
        mtk_mmio_w32(uart_base, MTK_UART_HIGHS, 0U);
    } else {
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
 * 6. GICv3 Definitions & MediaTek sysirq (intpol) Inverter
 * ========================================================================= */

#define MTK_GIC_SGI_SIGNAL          0U
#define MTK_GIC_SGI_STOP            1U
#define MTK_GIC_SPI_MIN             32U
#define MTK_GIC_SPURIOUS_MIN        1020U
#define MTK_GIC_PRIORITY_DEFAULT    0xA0U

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

#define MTK_OVL_SRC_CON             0x02CU /* ddp_reg_ovl.h / ddp_reg.h */
#define MTK_OVL_L0_CON              0x030U
#define MTK_OVL_L0_PITCH            0x044U
#define MTK_OVL_L0_ADDR             0xF40U
#define MTK_OVL_CON_AEN             (1U << 8)
#define MTK_OVL_CON_BYTE_SWAP       (1U << 24)

#define MTK_RDMA_INT_ENABLE         0x0000U
#define MTK_RDMA_INT_STATUS         0x0004U
#define MTK_RDMA_FRAME_END_INT      (1U << 2)

static inline void
mtk_ovl0_prepare_simplefb(uintptr_t ovl0_base)
{
    uint32_t con = mtk_mmio_r32(ovl0_base, MTK_OVL_L0_CON);
    mtk_mmio_w32(ovl0_base, MTK_OVL_L0_CON, con & ~MTK_OVL_CON_AEN);
    mtk_mmio_w32(ovl0_base, MTK_OVL_SRC_CON, 1U);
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

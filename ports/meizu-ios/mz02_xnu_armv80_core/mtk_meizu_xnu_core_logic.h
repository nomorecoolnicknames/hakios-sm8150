/*
 * mtk_meizu_xnu_core_logic.h
 *
 * Pure freestanding C11 core logic for the XNU-8796 ARMv8.0-A port targeting:
 *   - Meizu PRO 7 Standard (MT6757CD / Helio P25, 8x Cortex-A53, 2 clusters)
 *   - Meizu MX6            (MT6797   / Helio X20, 4x A53 + 4x A53 + 2x A72, 3 clusters)
 *
 * Compiles cleanly under both `-DKERNEL` (XNU-8796 arm64) and host C11
 * (`-std=c11 -Wall -Wextra -Wpedantic -Werror`) with zero libc dependencies.
 *
 * Hardware truth verified from stock boot.img DTBs:
 *   - pro7s-stock-boot-dtb.dts (MT6757CD):
 *       GICD=0x0c000000/0x40000, GICR=0x0c200000/0x200000,
 *       intpol0=0x10200620 (8 words = 256 SPIs), intpol1=0x10200690 (4 words = 128 SPIs),
 *       toprgu=0x10007000 (SPI 130 EDGE_FALLING),
 *       apuart0=0x11002000 (SPI 91 LEVEL_LOW, 26 MHz, reg-shift=2),
 *       armv8-timer 13 MHz (0x00c65d40), vtimer PPI 11 -> INTID 27,
 *       psci-0.2 SMC, 8 CPUs (0x000..0x003, 0x100..0x103).
 *   - mx6-stock-boot-dtb.dts & _mt6797.dtsi (MT6797):
 *       GICD=0x19000000/0x40000, GICR=0x19200000/0x200000,
 *       intpol0=0x10220620 (8 words = 256 SPIs), intpol1=0x10220690 (4 words = 128 SPIs),
 *       toprgu=0x10007000 (SPI 137 EDGE_FALLING),
 *       apuart0=0x11002000 (SPI 91 LEVEL_LOW, 26 MHz, reg-shift=2),
 *       armv8-timer 13 MHz (0x00c65d40), vtimer PPI 11 -> INTID 27,
 *       psci-0.2 SMC (explicit 32-bit FIDs 0x84000001..0x84000004),
 *       10 CPUs (0x000..0x003, 0x100..0x103, 0x200..0x201).
 *
 * SAFETY CONTRACT:
 *   Every hardware write is gated behind explicit opt-in boot-args (default 0).
 *   Explicit `=0` ALWAYS wins over any other setting.
 *   When `meizu_mtk=0` (or absent), QEMU and Qualcomm `vayu` behavior is 100% untouched.
 */

#ifndef _MTK_MEIZU_XNU_CORE_LOGIC_H_
#define _MTK_MEIZU_XNU_CORE_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. ARMv8.0-A Safety Configuration Constants
 * ========================================================================= */

#define MTK_MEIZU_PRO7_MAX_CPUS         8u
#define MTK_MEIZU_PRO7_MAX_CLUSTERS     2u
#define MTK_MEIZU_MX6_MAX_CPUS          10u
#define MTK_MEIZU_MX6_MAX_CLUSTERS      3u
#define MTK_MEIZU_MAX_CPUS_LIMIT        10u
#define MTK_MEIZU_MAX_CLUSTERS_LIMIT    3u

#define MTK_MEIZU_HW_PGSHIFT_4K         12u
#define MTK_MEIZU_VM_PGSHIFT_16K        14u
#define MTK_MEIZU_PAGE_RATIO_4          4u

#if defined(MEIZU_MTK_ARMV80) && (MEIZU_MTK_ARMV80 != 0)
#  if defined(__ARM_PAN_AVAILABLE__) && (__ARM_PAN_AVAILABLE__ != 0)
#    error "MEIZU_MTK_ARMV80 requires __ARM_PAN_AVAILABLE__ == 0 (Cortex-A53/A72 have no FEAT_PAN)"
#  endif
#  if defined(__ARM_FEATURE_PAN)
#    error "MEIZU_MTK_ARMV80 must not be compiled with +pan target feature"
#  endif
#  if defined(__ARM_16K_PG__) && (__ARM_16K_PG__ != 0)
#    error "MEIZU_MTK_ARMV80 requires 4 KB hardware page tables (Cortex-A53/A72 TGran16 == 0)"
#  endif
#endif

typedef enum mtk_meizu_board {
	MTK_MEIZU_BOARD_NONE = 0,
	MTK_MEIZU_BOARD_PRO7 = 1, /* Meizu PRO 7 Standard (MT6757CD) */
	MTK_MEIZU_BOARD_MX6  = 2  /* Meizu MX6 (MT6797) */
} mtk_meizu_board_t;

typedef enum mtk_cpu_tier {
	MTK_CPU_TIER_INVALID = 0,
	MTK_CPU_TIER_E       = 1, /* Efficiency cluster (Cortex-A53) */
	MTK_CPU_TIER_P       = 2  /* Performance cluster (Cortex-A72) */
} mtk_cpu_tier_t;

typedef struct mtk_meizu_board_profile {
	mtk_meizu_board_t board;
	const char       *name;
	const char       *soc;
	uint64_t          gicd_paddr;
	uint64_t          gicd_size;
	uint64_t          gicr_paddr;
	uint64_t          gicr_size;
	uint64_t          sysirq_bank0_paddr;
	uint64_t          sysirq_bank0_size;
	uint32_t          sysirq_bank0_words;
	uint64_t          sysirq_bank1_paddr;
	uint64_t          sysirq_bank1_size;
	uint32_t          sysirq_bank1_words;
	uint64_t          toprgu_paddr;
	uint64_t          toprgu_size;
	uint32_t          toprgu_spi;
	uint64_t          uart0_paddr;
	uint64_t          uart0_size;
	uint32_t          uart0_spi;
	uint32_t          uart0_clk_hz;
	uint32_t          timer_freq_hz;
	uint32_t          vtimer_ppi_intid;
	uint32_t          max_cpus;
	uint32_t          max_clusters;
	bool              psci_default_smc32;
	bool              armv80_no_pan;
	uint32_t          mpidr_table[MTK_MEIZU_MAX_CPUS_LIMIT];
	mtk_cpu_tier_t    cluster_tier[MTK_MEIZU_MAX_CLUSTERS_LIMIT];
} mtk_meizu_board_profile_t;

/* Stock-DTB-verified constants */
#define MTK_PRO7_GICD_PADDR             0x0C000000ULL
#define MTK_PRO7_GICD_SIZE              0x00040000ULL
#define MTK_PRO7_GICR_PADDR             0x0C200000ULL
#define MTK_PRO7_GICR_SIZE              0x00200000ULL
#define MTK_PRO7_SYSIRQ_BANK0_PADDR     0x10200620ULL
#define MTK_PRO7_SYSIRQ_BANK1_PADDR     0x10200690ULL
#define MTK_PRO7_TOPRGU_SPI             130u /* DT <0x00 0x82 0x02> */

#define MTK_MX6_GICD_PADDR              0x19000000ULL
#define MTK_MX6_GICD_SIZE               0x00040000ULL
#define MTK_MX6_GICR_PADDR              0x19200000ULL
#define MTK_MX6_GICR_SIZE               0x00200000ULL
#define MTK_MX6_SYSIRQ_BANK0_PADDR      0x10220620ULL
#define MTK_MX6_SYSIRQ_BANK1_PADDR      0x10220690ULL
#define MTK_MX6_TOPRGU_SPI              137u /* DT <0x00 0x89 0x02> */

#define MTK_COMMON_SYSIRQ_BANK_SIZE     0x00001000ULL
#define MTK_COMMON_SYSIRQ_BANK0_WORDS   8u   /* 256 SPIs: hwirq 0..255 */
#define MTK_COMMON_SYSIRQ_BANK1_WORDS   4u   /* 128 SPIs: hwirq 256..383 */
#define MTK_COMMON_SYSIRQ_MAX_SPIS      384u /* hwirq 0..383 (INTID 32..415) */

#define MTK_COMMON_TOPRGU_PADDR         0x10007000ULL
#define MTK_COMMON_TOPRGU_SIZE          0x00001000ULL

#define MTK_COMMON_UART0_PADDR          0x11002000ULL
#define MTK_COMMON_UART0_SIZE           0x00001000ULL
#define MTK_COMMON_UART0_SPI            91u  /* DT <0x00 0x5b 0x08> LEVEL_LOW */
#define MTK_COMMON_UART0_CLK_HZ         26000000u

#define MTK_COMMON_TIMER_FREQ_HZ        13000000u /* 0x00c65d40 = 13 MHz */
#define MTK_COMMON_VTIMER_PPI_INTID     27u       /* GIC_PPI 11 -> 16 + 11 = 27 */

static inline bool
mtk_meizu_get_board_profile(mtk_meizu_board_t board, mtk_meizu_board_profile_t *out)
{
	if (out == NULL) {
		return false;
	}
	if (board == MTK_MEIZU_BOARD_PRO7) {
		mtk_meizu_board_profile_t p = {
			.board              = MTK_MEIZU_BOARD_PRO7,
			.name               = "Meizu PRO 7",
			.soc                = "MT6757CD",
			.gicd_paddr         = MTK_PRO7_GICD_PADDR,
			.gicd_size          = MTK_PRO7_GICD_SIZE,
			.gicr_paddr         = MTK_PRO7_GICR_PADDR,
			.gicr_size          = MTK_PRO7_GICR_SIZE,
			.sysirq_bank0_paddr = MTK_PRO7_SYSIRQ_BANK0_PADDR,
			.sysirq_bank0_size  = MTK_COMMON_SYSIRQ_BANK_SIZE,
			.sysirq_bank0_words = MTK_COMMON_SYSIRQ_BANK0_WORDS,
			.sysirq_bank1_paddr = MTK_PRO7_SYSIRQ_BANK1_PADDR,
			.sysirq_bank1_size  = MTK_COMMON_SYSIRQ_BANK_SIZE,
			.sysirq_bank1_words = MTK_COMMON_SYSIRQ_BANK1_WORDS,
			.toprgu_paddr       = MTK_COMMON_TOPRGU_PADDR,
			.toprgu_size        = MTK_COMMON_TOPRGU_SIZE,
			.toprgu_spi         = MTK_PRO7_TOPRGU_SPI,
			.uart0_paddr        = MTK_COMMON_UART0_PADDR,
			.uart0_size         = MTK_COMMON_UART0_SIZE,
			.uart0_spi          = MTK_COMMON_UART0_SPI,
			.uart0_clk_hz       = MTK_COMMON_UART0_CLK_HZ,
			.timer_freq_hz      = MTK_COMMON_TIMER_FREQ_HZ,
			.vtimer_ppi_intid   = MTK_COMMON_VTIMER_PPI_INTID,
			.max_cpus           = MTK_MEIZU_PRO7_MAX_CPUS,
			.max_clusters       = MTK_MEIZU_PRO7_MAX_CLUSTERS,
			.psci_default_smc32 = false,
			.armv80_no_pan      = true,
			.mpidr_table        = {
				0x000u, 0x001u, 0x002u, 0x003u,
				0x100u, 0x101u, 0x102u, 0x103u,
				0xFFFFFFFFu, 0xFFFFFFFFu
			},
			.cluster_tier       = {
				MTK_CPU_TIER_E, MTK_CPU_TIER_E, MTK_CPU_TIER_INVALID
			}
		};
		*out = p;
		return true;
	}
	if (board == MTK_MEIZU_BOARD_MX6) {
		mtk_meizu_board_profile_t p = {
			.board              = MTK_MEIZU_BOARD_MX6,
			.name               = "Meizu MX6",
			.soc                = "MT6797",
			.gicd_paddr         = MTK_MX6_GICD_PADDR,
			.gicd_size          = MTK_MX6_GICD_SIZE,
			.gicr_paddr         = MTK_MX6_GICR_PADDR,
			.gicr_size          = MTK_MX6_GICR_SIZE,
			.sysirq_bank0_paddr = MTK_MX6_SYSIRQ_BANK0_PADDR,
			.sysirq_bank0_size  = MTK_COMMON_SYSIRQ_BANK_SIZE,
			.sysirq_bank0_words = MTK_COMMON_SYSIRQ_BANK0_WORDS,
			.sysirq_bank1_paddr = MTK_MX6_SYSIRQ_BANK1_PADDR,
			.sysirq_bank1_size  = MTK_COMMON_SYSIRQ_BANK_SIZE,
			.sysirq_bank1_words = MTK_COMMON_SYSIRQ_BANK1_WORDS,
			.toprgu_paddr       = MTK_COMMON_TOPRGU_PADDR,
			.toprgu_size        = MTK_COMMON_TOPRGU_SIZE,
			.toprgu_spi         = MTK_MX6_TOPRGU_SPI,
			.uart0_paddr        = MTK_COMMON_UART0_PADDR,
			.uart0_size         = MTK_COMMON_UART0_SIZE,
			.uart0_spi          = MTK_COMMON_UART0_SPI,
			.uart0_clk_hz       = MTK_COMMON_UART0_CLK_HZ,
			.timer_freq_hz      = MTK_COMMON_TIMER_FREQ_HZ,
			.vtimer_ppi_intid   = MTK_COMMON_VTIMER_PPI_INTID,
			.max_cpus           = MTK_MEIZU_MX6_MAX_CPUS,
			.max_clusters       = MTK_MEIZU_MX6_MAX_CLUSTERS,
			.psci_default_smc32 = true,
			.armv80_no_pan      = true,
			.mpidr_table        = {
				0x000u, 0x001u, 0x002u, 0x003u,
				0x100u, 0x101u, 0x102u, 0x103u,
				0x200u, 0x201u
			},
			.cluster_tier       = {
				MTK_CPU_TIER_E, MTK_CPU_TIER_E, MTK_CPU_TIER_P
			}
		};
		*out = p;
		return true;
	}
	return false;
}

/* =========================================================================
 * 2. 13 MHz ARM Generic Timer Timebase Rational Helper (matches XNU rtclock.c)
 * ========================================================================= */

typedef struct mtk_timer_timebase {
	uint32_t freq_hz;
	uint32_t numer;
	uint32_t denom;
	uint32_t sec_divisor;
	uint32_t usec_divisor;
	bool     exact_usec;
} mtk_timer_timebase_t;

static inline uint64_t
mtk_gcd_u64(uint64_t a, uint64_t b)
{
	while (b != 0u) {
		uint64_t t = a % b;
		a = b;
		b = t;
	}
	return a;
}

static inline bool
mtk_timer_compute_timebase(uint32_t freq_hz, mtk_timer_timebase_t *out)
{
	const uint64_t nsec_per_sec = 1000000000ULL;
	uint64_t g;

	if (out == NULL || freq_hz == 0u) {
		return false;
	}
	g = mtk_gcd_u64(nsec_per_sec, (uint64_t)freq_hz);
	out->freq_hz      = freq_hz;
	out->numer        = (uint32_t)(nsec_per_sec / g);
	out->denom        = (uint32_t)((uint64_t)freq_hz / g);
	out->sec_divisor  = freq_hz;
	out->usec_divisor = freq_hz / 1000000u;
	out->exact_usec   = ((freq_hz % 1000000u) == 0u);
	return true;
}

/* =========================================================================
 * 3. Opt-In Boot-Arg Parser (Explicit `=0` ALWAYS Wins)
 * ========================================================================= */

typedef struct mtk_meizu_boot_args {
	mtk_meizu_board_t board;              /* meizu_mtk=0|1|2 (default 0) */
	bool              board_explicit_zero;
	bool              wdt_dis;            /* mtk_wdt_dis=0|1 (default 0) */
	bool              eoimode_fix;        /* mtk_eoimode_fix=0|1 (default 0) */
	bool              sysirq;             /* mtk_sysirq=0|1 (default 0) */
	bool              psci_smc32;         /* mtk_psci_smc32=0|1 (default 0) */
	bool              uart_enable;        /* mtk_uart=0|1 (default 0) */
	bool              wdt_swrst_on_halt;  /* mtk_wdt_swrst_on_halt=0|1 (default 0) */
	uint32_t          loader_return_after;/* loader_return_after=N (default 0) */
} mtk_meizu_boot_args_t;

static inline bool
mtk_ba_is_space(char c)
{
	return (c == ' ' || c == '\t' || c == '\n' || c == '\r');
}

static inline bool
mtk_ba_key_eq(const char *tok, size_t key_len, const char *lit)
{
	size_t i = 0;

	while (i < key_len && lit[i] != '\0') {
		if (tok[i] != lit[i]) {
			return false;
		}
		i++;
	}
	return (i == key_len && lit[i] == '\0');
}

static inline bool
mtk_ba_parse_u32(const char *s, size_t len, uint32_t *val_out)
{
	uint64_t acc = 0;
	uint32_t base = 10u;
	size_t i = 0;

	if (s == NULL || len == 0u || val_out == NULL) {
		return false;
	}
	if (len > 2u && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16u;
		i = 2u;
	}
	if (i >= len) {
		return false;
	}
	for (; i < len; i++) {
		unsigned char c = (unsigned char)s[i];
		uint32_t digit;

		if (c >= '0' && c <= '9') {
			digit = (uint32_t)(c - '0');
		} else if (base == 16u && c >= 'a' && c <= 'f') {
			digit = (uint32_t)(c - 'a' + 10);
		} else if (base == 16u && c >= 'A' && c <= 'F') {
			digit = (uint32_t)(c - 'A' + 10);
		} else {
			return false;
		}
		acc = acc * base + digit;
		if (acc > 0xFFFFFFFFULL) {
			return false;
		}
	}
	*val_out = (uint32_t)acc;
	return true;
}

static inline void
mtk_meizu_boot_args_defaults(mtk_meizu_boot_args_t *out)
{
	if (out == NULL) {
		return;
	}
	out->board               = MTK_MEIZU_BOARD_NONE;
	out->board_explicit_zero = false;
	out->wdt_dis             = false;
	out->eoimode_fix         = false;
	out->sysirq              = false;
	out->psci_smc32          = false;
	out->uart_enable         = false;
	out->wdt_swrst_on_halt   = false;
	out->loader_return_after = 0u;
}

/*
 * Parse XNU boot-args string with strict safety invariants:
 *   1. Every feature defaults to 0 (off).
 *   2. Explicit `key=0` anywhere in cmdline ALWAYS wins over `key=1|2|N`
 *      regardless of left-to-right token order.
 *   3. Explicit `meizu_mtk=0` anywhere in cmdline is a master kill switch that
 *      disables the board profile and every MediaTek hardware toggle.
 *   4. Board-MMIO toggles (`mtk_wdt_dis`, `mtk_sysirq`, `mtk_uart`,
 *      `mtk_wdt_swrst_on_halt`) require `board != MTK_MEIZU_BOARD_NONE` so no
 *      physical MMIO address is ever guessed on QEMU or Qualcomm `vayu`.
 */
static inline void
mtk_meizu_parse_boot_args(const char *cmdline, mtk_meizu_boot_args_t *out)
{
	bool zero_board = false;
	bool zero_wdt   = false;
	bool zero_eoi   = false;
	bool zero_sys   = false;
	bool zero_psci  = false;
	bool zero_uart  = false;
	bool zero_swrst = false;
	bool zero_lra   = false;
	const char *p;

	if (out == NULL) {
		return;
	}
	mtk_meizu_boot_args_defaults(out);
	if (cmdline == NULL) {
		return;
	}

	p = cmdline;
	while (*p != '\0') {
		const char *tok_start;
		const char *eq = NULL;
		size_t tok_len = 0;

		while (*p != '\0' && mtk_ba_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		tok_start = p;
		while (*p != '\0' && !mtk_ba_is_space(*p)) {
			if (*p == '=' && eq == NULL) {
				eq = p;
			}
			p++;
		}
		tok_len = (size_t)(p - tok_start);
		if (eq == NULL || eq == tok_start) {
			continue;
		}

		{
			size_t key_len = (size_t)(eq - tok_start);
			const char *val_str = eq + 1;
			size_t val_len = tok_len - key_len - 1u;
			uint32_t val = 0u;

			if (!mtk_ba_parse_u32(val_str, val_len, &val)) {
				continue;
			}

			if (mtk_ba_key_eq(tok_start, key_len, "meizu_mtk")) {
				if (val == 0u) {
					zero_board = true;
				} else if (val == 1u) {
					out->board = MTK_MEIZU_BOARD_PRO7;
				} else if (val == 2u) {
					out->board = MTK_MEIZU_BOARD_MX6;
				}
			} else if (mtk_ba_key_eq(tok_start, key_len, "mtk_wdt_dis")) {
				if (val == 0u) {
					zero_wdt = true;
				} else {
					out->wdt_dis = true;
				}
			} else if (mtk_ba_key_eq(tok_start, key_len, "mtk_eoimode_fix")) {
				if (val == 0u) {
					zero_eoi = true;
				} else {
					out->eoimode_fix = true;
				}
			} else if (mtk_ba_key_eq(tok_start, key_len, "mtk_sysirq")) {
				if (val == 0u) {
					zero_sys = true;
				} else {
					out->sysirq = true;
				}
			} else if (mtk_ba_key_eq(tok_start, key_len, "mtk_psci_smc32")) {
				if (val == 0u) {
					zero_psci = true;
				} else {
					out->psci_smc32 = true;
				}
			} else if (mtk_ba_key_eq(tok_start, key_len, "mtk_uart")) {
				if (val == 0u) {
					zero_uart = true;
				} else {
					out->uart_enable = true;
				}
			} else if (mtk_ba_key_eq(tok_start, key_len, "mtk_wdt_swrst_on_halt")) {
				if (val == 0u) {
					zero_swrst = true;
				} else {
					out->wdt_swrst_on_halt = true;
				}
			} else if (mtk_ba_key_eq(tok_start, key_len, "loader_return_after")) {
				if (val == 0u) {
					zero_lra = true;
				} else {
					out->loader_return_after = val;
				}
			}
		}
	}

	/* Explicit =0 ALWAYS wins */
	if (zero_board) {
		out->board               = MTK_MEIZU_BOARD_NONE;
		out->board_explicit_zero = true;
		out->wdt_dis             = false;
		out->eoimode_fix         = false;
		out->sysirq              = false;
		out->psci_smc32          = false;
		out->uart_enable         = false;
		out->wdt_swrst_on_halt   = false;
	}
	if (zero_wdt) {
		out->wdt_dis = false;
	}
	if (zero_eoi) {
		out->eoimode_fix = false;
	}
	if (zero_sys) {
		out->sysirq = false;
	}
	if (zero_psci) {
		out->psci_smc32 = false;
	}
	if (zero_uart) {
		out->uart_enable = false;
	}
	if (zero_swrst) {
		out->wdt_swrst_on_halt = false;
	}
	if (zero_lra) {
		out->loader_return_after = 0u;
	}

	/* Never allow board-specific MMIO ops without an active board profile */
	if (out->board == MTK_MEIZU_BOARD_NONE) {
		out->wdt_dis           = false;
		out->sysirq            = false;
		out->uart_enable       = false;
		out->wdt_swrst_on_halt = false;
	}
}

/* =========================================================================
 * 4. Freestanding MMIO Abstraction (Shared by Kernel & Host Unit Tests)
 * ========================================================================= */

typedef struct mtk_mmio_ops {
	uint32_t (*read32)(void *ctx, uintptr_t addr);
	void     (*write32)(void *ctx, uintptr_t addr, uint32_t val);
	void     (*dsb)(void *ctx);
	void      *ctx;
} mtk_mmio_ops_t;

static inline uint32_t
mtk_mmio_r32(const mtk_mmio_ops_t *ops, uintptr_t addr)
{
	return ops->read32(ops->ctx, addr);
}

static inline void
mtk_mmio_w32(const mtk_mmio_ops_t *ops, uintptr_t addr, uint32_t val)
{
	ops->write32(ops->ctx, addr, val);
}

static inline void
mtk_mmio_dsb(const mtk_mmio_ops_t *ops)
{
	if (ops->dsb != NULL) {
		ops->dsb(ops->ctx);
	}
}

/* =========================================================================
 * 5. MTK_UART (8250_mtk, reg-shift=2, Preserve LK Baud, Bounded TX Poll)
 * ========================================================================= */

#define MTK_UART_REG_SHIFT          2u
#define MTK_UART_OFF(idx)           ((uintptr_t)(idx) << MTK_UART_REG_SHIFT)

#define MTK_UART_RBR_THR            MTK_UART_OFF(0x00u) /* 0x00 */
#define MTK_UART_IER                MTK_UART_OFF(0x01u) /* 0x04 */
#define MTK_UART_IIR_FCR            MTK_UART_OFF(0x02u) /* 0x08 */
#define MTK_UART_LCR                MTK_UART_OFF(0x03u) /* 0x0C */
#define MTK_UART_MCR                MTK_UART_OFF(0x04u) /* 0x10 */
#define MTK_UART_LSR                MTK_UART_OFF(0x05u) /* 0x14 */
#define MTK_UART_MSR                MTK_UART_OFF(0x06u) /* 0x18 */
#define MTK_UART_SCR                MTK_UART_OFF(0x07u) /* 0x1C */
#define MTK_UART_HIGHS              MTK_UART_OFF(0x09u) /* 0x24 */
#define MTK_UART_SAMPLE_COUNT       MTK_UART_OFF(0x0Au) /* 0x28 */
#define MTK_UART_SAMPLE_POINT       MTK_UART_OFF(0x0Bu) /* 0x2C */
#define MTK_UART_RATE_FIX           MTK_UART_OFF(0x0Du) /* 0x34 */
#define MTK_UART_FRACDIV_L          MTK_UART_OFF(0x15u) /* 0x54 */

#define MTK_UART_LSR_DR             0x01u
#define MTK_UART_LSR_THRE           0x20u
#define MTK_UART_LSR_TEMT           0x40u

#define MTK_UART_DEFAULT_MAX_SPINS  100000u
#define MTK_UART_RING_CAP           256u

typedef struct mtk_uart_ctx {
	uintptr_t      base;
	mtk_mmio_ops_t mmio;
	uint32_t       max_spins;
	bool           initialized;
	uint64_t       tx_bytes;
	uint64_t       tx_timeouts;
	uint64_t       rx_bytes;
} mtk_uart_ctx_t;

typedef struct mtk_uart_tx_ring {
	uint8_t  buf[MTK_UART_RING_CAP];
	uint32_t head;
	uint32_t tail;
	uint32_t count;
	uint64_t dropped;
} mtk_uart_tx_ring_t;

/*
 * Initialize MTK_UART for polling console:
 *   - Masks UART interrupts (IER = 0).
 *   - Leaves Preloader/LK baud rate, LCR, HIGHS, SAMPLE_COUNT, SAMPLE_POINT,
 *     and pinmux strictly untouched.
 */
static inline bool
mtk_uart_init(mtk_uart_ctx_t *u, uintptr_t base, mtk_mmio_ops_t mmio, uint32_t max_spins)
{
	if (u == NULL || base == 0u || mmio.read32 == NULL || mmio.write32 == NULL) {
		return false;
	}
	u->base        = base;
	u->mmio        = mmio;
	u->max_spins   = (max_spins != 0u) ? max_spins : MTK_UART_DEFAULT_MAX_SPINS;
	u->tx_bytes    = 0u;
	u->tx_timeouts = 0u;
	u->rx_bytes    = 0u;

	mtk_mmio_w32(&u->mmio, u->base + MTK_UART_IER, 0u);
	mtk_mmio_dsb(&u->mmio);
	u->initialized = true;
	return true;
}

static inline bool
mtk_uart_tx_ready(const mtk_uart_ctx_t *u)
{
	if (u == NULL || !u->initialized) {
		return false;
	}
	return (mtk_mmio_r32(&u->mmio, u->base + MTK_UART_LSR) & MTK_UART_LSR_THRE) != 0u;
}

static inline bool
mtk_uart_rx_ready(const mtk_uart_ctx_t *u)
{
	if (u == NULL || !u->initialized) {
		return false;
	}
	return (mtk_mmio_r32(&u->mmio, u->base + MTK_UART_LSR) & MTK_UART_LSR_DR) != 0u;
}

static inline bool
mtk_uart_putc_bounded(mtk_uart_ctx_t *u, uint8_t ch)
{
	uint32_t spin;

	if (u == NULL || !u->initialized) {
		return false;
	}
	for (spin = 0u; spin < u->max_spins; spin++) {
		if ((mtk_mmio_r32(&u->mmio, u->base + MTK_UART_LSR) & MTK_UART_LSR_THRE) != 0u) {
			mtk_mmio_w32(&u->mmio, u->base + MTK_UART_RBR_THR, (uint32_t)ch);
			u->tx_bytes++;
			return true;
		}
	}
	u->tx_timeouts++;
	return false;
}

static inline int
mtk_uart_getc_nonblock(mtk_uart_ctx_t *u)
{
	if (u == NULL || !u->initialized) {
		return -1;
	}
	if ((mtk_mmio_r32(&u->mmio, u->base + MTK_UART_LSR) & MTK_UART_LSR_DR) == 0u) {
		return -1;
	}
	u->rx_bytes++;
	return (int)(mtk_mmio_r32(&u->mmio, u->base + MTK_UART_RBR_THR) & 0xFFu);
}

static inline void
mtk_uart_ring_init(mtk_uart_tx_ring_t *r)
{
	if (r == NULL) {
		return;
	}
	r->head    = 0u;
	r->tail    = 0u;
	r->count   = 0u;
	r->dropped = 0u;
}

static inline bool
mtk_uart_ring_push(mtk_uart_tx_ring_t *r, uint8_t ch)
{
	if (r == NULL) {
		return false;
	}
	if (r->count >= MTK_UART_RING_CAP) {
		r->dropped++;
		return false;
	}
	r->buf[r->head] = ch;
	r->head = (r->head + 1u) % MTK_UART_RING_CAP;
	r->count++;
	return true;
}

static inline uint32_t
mtk_uart_ring_drain(mtk_uart_tx_ring_t *r, mtk_uart_ctx_t *u)
{
	uint32_t sent = 0u;

	if (r == NULL || u == NULL || !u->initialized) {
		return 0u;
	}
	while (r->count > 0u) {
		uint8_t ch = r->buf[r->tail];
		if (!mtk_uart_putc_bounded(u, ch)) {
			break;
		}
		r->tail = (r->tail + 1u) % MTK_UART_RING_CAP;
		r->count--;
		sent++;
	}
	return sent;
}

/* =========================================================================
 * 6. GICv3 Per-CPU ICC_CTLR_EL1.EOImode Clear & 2-Bank mtk_sysirq Inverter
 * ========================================================================= */

#define MTK_ICC_CTLR_EL1_EOIMODE    (1ULL << 1)
#define MTK_GIC_SPI_MIN_INTID       32u
#define MTK_GIC_SPURIOUS_MIN_INTID  1020u

/* Linux / DT IRQ trigger types */
#define MTK_IRQ_TYPE_NONE           0u
#define MTK_IRQ_TYPE_EDGE_RISING    1u
#define MTK_IRQ_TYPE_EDGE_FALLING   2u
#define MTK_IRQ_TYPE_EDGE_BOTH      3u
#define MTK_IRQ_TYPE_LEVEL_HIGH     4u
#define MTK_IRQ_TYPE_LEVEL_LOW      8u

static inline bool
mtk_gic_eoimode_is_set(uint64_t icc_ctlr_el1)
{
	return (icc_ctlr_el1 & MTK_ICC_CTLR_EL1_EOIMODE) != 0ULL;
}

/*
 * Clear ICC_CTLR_EL1.EOImode (bit 1) so ICC_EOIR1_EL1 performs both priority
 * drop and interrupt deactivation. Preserves all other architectural bits.
 */
static inline uint64_t
mtk_gic_clear_eoimode_val(uint64_t icc_ctlr_el1, bool *was_set_out)
{
	bool was_set = mtk_gic_eoimode_is_set(icc_ctlr_el1);

	if (was_set_out != NULL) {
		*was_set_out = was_set;
	}
	return icc_ctlr_el1 & ~MTK_ICC_CTLR_EL1_EOIMODE;
}

typedef struct mtk_sysirq_ctx {
	uintptr_t      bank0_va;
	uint32_t       bank0_words; /* 8 words = SPI 0..255 */
	uintptr_t      bank1_va;
	uint32_t       bank1_words; /* 4 words = SPI 256..383 */
	mtk_mmio_ops_t mmio;
	bool           initialized;
	uint64_t       writes;
} mtk_sysirq_ctx_t;

static inline bool
mtk_sysirq_init(mtk_sysirq_ctx_t *s, uintptr_t bank0_va, uint32_t bank0_words,
    uintptr_t bank1_va, uint32_t bank1_words, mtk_mmio_ops_t mmio)
{
	if (s == NULL || bank0_va == 0u || bank0_words == 0u ||
	    mmio.read32 == NULL || mmio.write32 == NULL) {
		return false;
	}
	s->bank0_va    = bank0_va;
	s->bank0_words = bank0_words;
	s->bank1_va    = bank1_va;
	s->bank1_words = (bank1_va != 0u) ? bank1_words : 0u;
	s->mmio        = mmio;
	s->writes      = 0u;
	s->initialized = true;
	return true;
}

static inline bool
mtk_sysirq_resolve_intid(const mtk_sysirq_ctx_t *s, uint32_t gic_intid,
    uint32_t *bank_out, uintptr_t *reg_addr_out, uint32_t *bit_out)
{
	uint32_t hwirq;
	uint32_t word;
	uint32_t bit;

	if (s == NULL || !s->initialized || gic_intid < MTK_GIC_SPI_MIN_INTID) {
		return false;
	}
	hwirq = gic_intid - MTK_GIC_SPI_MIN_INTID;
	word  = hwirq >> 5;
	bit   = hwirq & 31u;

	if (word < s->bank0_words) {
		if (bank_out != NULL) {
			*bank_out = 0u;
		}
		if (reg_addr_out != NULL) {
			*reg_addr_out = s->bank0_va + ((uintptr_t)word * 4u);
		}
		if (bit_out != NULL) {
			*bit_out = bit;
		}
		return true;
	}
	if (s->bank1_va != 0u && word < (s->bank0_words + s->bank1_words)) {
		uint32_t b1_word = word - s->bank0_words;
		if (bank_out != NULL) {
			*bank_out = 1u;
		}
		if (reg_addr_out != NULL) {
			*reg_addr_out = s->bank1_va + ((uintptr_t)b1_word * 4u);
		}
		if (bit_out != NULL) {
			*bit_out = bit;
		}
		return true;
	}
	return false;
}

/*
 * Program MediaTek 2-bank intpol register for a GIC SPI (INTID >= 32):
 *   - LEVEL_LOW / EDGE_FALLING -> INTPOL bit = 1 (invert so GIC sees HIGH/RISING)
 *   - LEVEL_HIGH / EDGE_RISING -> INTPOL bit = 0 (pass-through)
 *   - PPI/SGI (<32), out-of-range (>= 32 + total_spis), or unsupported types
 *     return false without touching MMIO.
 */
static inline bool
mtk_sysirq_set_type(mtk_sysirq_ctx_t *s, uint32_t gic_intid, uint32_t irq_type)
{
	uintptr_t reg_addr = 0u;
	uint32_t bit = 0u;
	bool invert = false;
	uint32_t val;

	if (irq_type == MTK_IRQ_TYPE_LEVEL_LOW || irq_type == MTK_IRQ_TYPE_EDGE_FALLING) {
		invert = true;
	} else if (irq_type == MTK_IRQ_TYPE_LEVEL_HIGH || irq_type == MTK_IRQ_TYPE_EDGE_RISING) {
		invert = false;
	} else {
		return false;
	}

	if (!mtk_sysirq_resolve_intid(s, gic_intid, NULL, &reg_addr, &bit)) {
		return false;
	}

	val = mtk_mmio_r32(&s->mmio, reg_addr);
	if (invert) {
		val |= (1u << bit);
	} else {
		val &= ~(1u << bit);
	}
	mtk_mmio_w32(&s->mmio, reg_addr, val);
	mtk_mmio_dsb(&s->mmio);
	s->writes++;
	return true;
}

/* After sysirq normalizes polarity, GICD_ICFGR only ever sees level-high (0) or edge-rising (2). */
static inline bool
mtk_gic_icfgr_for_irq_type(uint32_t irq_type, uint32_t *icfgr_2bit_out)
{
	if (icfgr_2bit_out == NULL) {
		return false;
	}
	if (irq_type == MTK_IRQ_TYPE_LEVEL_HIGH || irq_type == MTK_IRQ_TYPE_LEVEL_LOW) {
		*icfgr_2bit_out = 0u; /* 0b00: level-sensitive */
		return true;
	}
	if (irq_type == MTK_IRQ_TYPE_EDGE_RISING || irq_type == MTK_IRQ_TYPE_EDGE_FALLING) {
		*icfgr_2bit_out = 2u; /* 0b10: edge-triggered */
		return true;
	}
	return false;
}

/* =========================================================================
 * 7. TOPRGU Watchdog (0x10007000): Status Latch, Disarm, Pet, Clean SWRST
 * ========================================================================= */

#define MTK_WDT_MODE                0x00u
#define MTK_WDT_MODE_EN             (1u << 0)
#define MTK_WDT_MODE_EXT_POL_HI     (1u << 1)
#define MTK_WDT_MODE_EXRST_EN       (1u << 2)
#define MTK_WDT_MODE_IRQ_EN         (1u << 3)
#define MTK_WDT_MODE_AUTO_START     (1u << 4)
#define MTK_WDT_MODE_DUAL_EN        (1u << 6)
#define MTK_WDT_MODE_KEY            0x22000000u

#define MTK_WDT_LENGTH              0x04u
#define MTK_WDT_LENGTH_KEY          0x00000008u
#define MTK_WDT_LENGTH_TIMEOUT(n)   (((uint32_t)(n) & 0x7FFu) << 5)
#define MTK_WDT_MAX_TIMEOUT_SEC     31u

#define MTK_WDT_RST                 0x08u
#define MTK_WDT_RST_RELOAD          0x00001971u

#define MTK_WDT_STATUS              0x0Cu

#define MTK_WDT_SWRST               0x14u
#define MTK_WDT_SWRST_KEY           0x00001209u

typedef struct mtk_wdt_ctx {
	uintptr_t      base;
	mtk_mmio_ops_t mmio;
	bool           initialized;
	bool           disarmed;
	bool           status_latched;
	bool           swrst_triggered;
	uint32_t       saved_status;
	uint32_t       last_timeout_sec;
	uint64_t       pet_count;
} mtk_wdt_ctx_t;

static inline bool
mtk_wdt_init(mtk_wdt_ctx_t *w, uintptr_t base, mtk_mmio_ops_t mmio)
{
	if (w == NULL || base == 0u || mmio.read32 == NULL || mmio.write32 == NULL) {
		return false;
	}
	w->base             = base;
	w->mmio             = mmio;
	w->initialized      = true;
	w->disarmed         = false;
	w->status_latched   = false;
	w->swrst_triggered  = false;
	w->saved_status     = 0u;
	w->last_timeout_sec = 0u;
	w->pet_count        = 0u;
	return true;
}

/*
 * Read TOPRGU WDT_STATUS.
 * Hardware note: writing WDT_MODE clears WDT_STATUS, so we latch the first
 * read before any WDT_MODE write ever occurs.
 */
static inline uint32_t
mtk_wdt_read_status(mtk_wdt_ctx_t *w)
{
	uint32_t st;

	if (w == NULL || !w->initialized) {
		return 0u;
	}
	st = mtk_mmio_r32(&w->mmio, w->base + MTK_WDT_STATUS);
	if (!w->status_latched) {
		w->saved_status   = st;
		w->status_latched = true;
	}
	return st;
}

static inline bool
mtk_wdt_disarm(mtk_wdt_ctx_t *w)
{
	uint32_t mode;

	if (w == NULL || !w->initialized) {
		return false;
	}
	/* Preserve reset cause before WDT_MODE write clears WDT_STATUS */
	if (!w->status_latched) {
		(void)mtk_wdt_read_status(w);
	}
	mode = mtk_mmio_r32(&w->mmio, w->base + MTK_WDT_MODE);
	mode &= ~(MTK_WDT_MODE_EN | MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN);
	mtk_mmio_w32(&w->mmio, w->base + MTK_WDT_MODE, mode | MTK_WDT_MODE_KEY);
	mtk_mmio_w32(&w->mmio, w->base + MTK_WDT_RST, MTK_WDT_RST_RELOAD);
	mtk_mmio_dsb(&w->mmio);
	w->disarmed = true;
	return true;
}

static inline uint32_t
mtk_wdt_encode_length(uint32_t sec)
{
	if (sec == 0u) {
		sec = 1u;
	}
	if (sec > MTK_WDT_MAX_TIMEOUT_SEC) {
		sec = MTK_WDT_MAX_TIMEOUT_SEC;
	}
	/* 32768 Hz / 512 = 64 ticks/sec => sec << 6 ticks */
	return MTK_WDT_LENGTH_TIMEOUT(sec << 6) | MTK_WDT_LENGTH_KEY;
}

static inline bool
mtk_wdt_set_timeout_and_pet(mtk_wdt_ctx_t *w, uint32_t sec)
{
	uint32_t clamped = sec;

	if (w == NULL || !w->initialized) {
		return false;
	}
	if (clamped == 0u) {
		clamped = 1u;
	}
	if (clamped > MTK_WDT_MAX_TIMEOUT_SEC) {
		clamped = MTK_WDT_MAX_TIMEOUT_SEC;
	}
	mtk_mmio_w32(&w->mmio, w->base + MTK_WDT_LENGTH, mtk_wdt_encode_length(clamped));
	mtk_mmio_w32(&w->mmio, w->base + MTK_WDT_RST, MTK_WDT_RST_RELOAD);
	mtk_mmio_dsb(&w->mmio);
	w->last_timeout_sec = clamped;
	w->pet_count++;
	return true;
}

static inline bool
mtk_wdt_pet(mtk_wdt_ctx_t *w)
{
	if (w == NULL || !w->initialized) {
		return false;
	}
	mtk_mmio_w32(&w->mmio, w->base + MTK_WDT_RST, MTK_WDT_RST_RELOAD);
	mtk_mmio_dsb(&w->mmio);
	w->pet_count++;
	return true;
}

static inline bool
mtk_wdt_swrst(mtk_wdt_ctx_t *w)
{
	uint32_t mode;

	if (w == NULL || !w->initialized) {
		return false;
	}
	if (!w->status_latched) {
		(void)mtk_wdt_read_status(w);
	}
	mode = mtk_mmio_r32(&w->mmio, w->base + MTK_WDT_MODE);
	mode &= ~(MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN);
	mtk_mmio_w32(&w->mmio, w->base + MTK_WDT_MODE, mode | MTK_WDT_MODE_KEY);
	mtk_mmio_dsb(&w->mmio);
	mtk_mmio_w32(&w->mmio, w->base + MTK_WDT_SWRST, MTK_WDT_SWRST_KEY);
	mtk_mmio_dsb(&w->mmio);
	w->swrst_triggered = true;
	return true;
}

/* =========================================================================
 * 8. PSCI SMC64->SMC32 Fallback & 10-Core Tri-Cluster MPIDR Affinity Table
 * ========================================================================= */

#define MTK_PSCI_CPU_SUSPEND_32     0x84000001u
#define MTK_PSCI_CPU_OFF            0x84000002u
#define MTK_PSCI_CPU_ON_32          0x84000003u
#define MTK_PSCI_AFFINITY_INFO_32   0x84000004u
#define MTK_PSCI_SYSTEM_OFF         0x84000008u
#define MTK_PSCI_SYSTEM_RESET       0x84000009u

#define MTK_PSCI_CPU_SUSPEND_64     0xC4000001u
#define MTK_PSCI_CPU_ON_64          0xC4000003u
#define MTK_PSCI_AFFINITY_INFO_64   0xC4000004u

#define MTK_PSCI_RET_SUCCESS            0
#define MTK_PSCI_RET_NOT_SUPPORTED     (-1)
#define MTK_PSCI_RET_INVALID_PARAMS    (-2)
#define MTK_PSCI_RET_DENIED            (-3)
#define MTK_PSCI_RET_ALREADY_ON        (-4)
#define MTK_PSCI_RET_ON_PENDING        (-5)
#define MTK_PSCI_RET_INTERNAL_FAILURE  (-6)
#define MTK_PSCI_RET_NOT_PRESENT       (-7)
#define MTK_PSCI_RET_DISABLED          (-8)
#define MTK_PSCI_RET_INVALID_ADDRESS   (-9)

#define MTK_PSCI_AFFINITY_ON            0
#define MTK_PSCI_AFFINITY_OFF           1
#define MTK_PSCI_AFFINITY_ON_PENDING    2

typedef struct mtk_psci_ops {
	int64_t (*call)(void *ctx, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3);
	void     *ctx;
} mtk_psci_ops_t;

typedef struct mtk_psci_state {
	bool     force_smc32;
	bool     allow_smc32_fallback;
	bool     latched_smc32;
	uint32_t calls_64;
	uint32_t calls_32;
	uint32_t fallbacks;
} mtk_psci_state_t;

static inline void
mtk_psci_state_init(mtk_psci_state_t *st, bool force_smc32, bool allow_smc32_fallback)
{
	if (st == NULL) {
		return;
	}
	st->force_smc32          = force_smc32;
	st->allow_smc32_fallback = allow_smc32_fallback;
	st->latched_smc32        = force_smc32;
	st->calls_64             = 0u;
	st->calls_32             = 0u;
	st->fallbacks            = 0u;
}

static inline int64_t
mtk_psci_cpu_on(mtk_psci_state_t *st, const mtk_psci_ops_t *ops,
    uint64_t target_mpidr, uint64_t entry_pa, uint64_t context_id)
{
	int64_t ret;

	if (st == NULL || ops == NULL || ops->call == NULL) {
		return MTK_PSCI_RET_INVALID_PARAMS;
	}
	if (st->force_smc32 || st->latched_smc32) {
		if (entry_pa > 0xFFFFFFFFULL || context_id > 0xFFFFFFFFULL) {
			return MTK_PSCI_RET_INVALID_ADDRESS;
		}
		st->calls_32++;
		return ops->call(ops->ctx, MTK_PSCI_CPU_ON_32,
		    target_mpidr & 0xFFFFFFFFULL, entry_pa, context_id);
	}

	st->calls_64++;
	ret = ops->call(ops->ctx, MTK_PSCI_CPU_ON_64, target_mpidr, entry_pa, context_id);
	if (ret == MTK_PSCI_RET_NOT_SUPPORTED && st->allow_smc32_fallback) {
		if (entry_pa > 0xFFFFFFFFULL || context_id > 0xFFFFFFFFULL) {
			return MTK_PSCI_RET_INVALID_ADDRESS;
		}
		st->calls_32++;
		ret = ops->call(ops->ctx, MTK_PSCI_CPU_ON_32,
		    target_mpidr & 0xFFFFFFFFULL, entry_pa, context_id);
		if (ret != MTK_PSCI_RET_NOT_SUPPORTED) {
			st->latched_smc32 = true;
			st->fallbacks++;
		}
	}
	return ret;
}

static inline int64_t
mtk_psci_affinity_info(mtk_psci_state_t *st, const mtk_psci_ops_t *ops,
    uint64_t target_mpidr, uint64_t lowest_level)
{
	int64_t ret;

	if (st == NULL || ops == NULL || ops->call == NULL) {
		return MTK_PSCI_RET_INVALID_PARAMS;
	}
	if (st->force_smc32 || st->latched_smc32) {
		st->calls_32++;
		return ops->call(ops->ctx, MTK_PSCI_AFFINITY_INFO_32,
		    target_mpidr & 0xFFFFFFFFULL, lowest_level & 0xFFFFFFFFULL, 0u);
	}

	st->calls_64++;
	ret = ops->call(ops->ctx, MTK_PSCI_AFFINITY_INFO_64, target_mpidr, lowest_level, 0u);
	if (ret == MTK_PSCI_RET_NOT_SUPPORTED && st->allow_smc32_fallback) {
		st->calls_32++;
		ret = ops->call(ops->ctx, MTK_PSCI_AFFINITY_INFO_32,
		    target_mpidr & 0xFFFFFFFFULL, lowest_level & 0xFFFFFFFFULL, 0u);
		if (ret != MTK_PSCI_RET_NOT_SUPPORTED) {
			st->latched_smc32 = true;
			st->fallbacks++;
		}
	}
	return ret;
}

static inline uint32_t
mtk_mpidr_aff0(uint64_t mpidr)
{
	return (uint32_t)(mpidr & 0xFFu);
}

static inline uint32_t
mtk_mpidr_aff1(uint64_t mpidr)
{
	return (uint32_t)((mpidr >> 8) & 0xFFu);
}

static inline uint32_t
mtk_mpidr_to_gicr_affinity(uint64_t mpidr)
{
	return (uint32_t)((((mpidr >> 32) & 0xFFULL) << 24) | (mpidr & 0xFFFFFFULL));
}

static inline bool
mtk_mpidr_to_sgi1r(uint64_t mpidr, uint32_t sgi_id, uint64_t *sgi1r_out)
{
	uint64_t aff0 = mpidr & 0xFFULL;
	uint64_t aff1 = (mpidr >> 8) & 0xFFULL;
	uint64_t aff2 = (mpidr >> 16) & 0xFFULL;
	uint64_t aff3 = (mpidr >> 32) & 0xFFULL;

	if (sgi1r_out == NULL || sgi_id >= 16u || aff0 >= 16u) {
		return false;
	}
	*sgi1r_out = (aff3 << 48) | (aff2 << 32) | ((uint64_t)sgi_id << 24) |
	    (aff1 << 16) | (1ULL << aff0);
	return true;
}

static inline int
mtk_board_mpidr_to_cpu(const mtk_meizu_board_profile_t *p, uint64_t mpidr)
{
	uint32_t aff = (uint32_t)(mpidr & 0xFFFFFFu);
	uint32_t i;

	if (p == NULL) {
		return -1;
	}
	for (i = 0u; i < p->max_cpus && i < MTK_MEIZU_MAX_CPUS_LIMIT; i++) {
		if (p->mpidr_table[i] == aff) {
			return (int)i;
		}
	}
	return -1;
}

static inline bool
mtk_board_cpu_to_mpidr(const mtk_meizu_board_profile_t *p, uint32_t cpu, uint32_t *mpidr_out)
{
	if (p == NULL || mpidr_out == NULL || cpu >= p->max_cpus || cpu >= MTK_MEIZU_MAX_CPUS_LIMIT) {
		return false;
	}
	*mpidr_out = p->mpidr_table[cpu];
	return true;
}

static inline mtk_cpu_tier_t
mtk_board_mpidr_tier(const mtk_meizu_board_profile_t *p, uint64_t mpidr)
{
	uint32_t cluster = mtk_mpidr_aff1(mpidr);

	if (p == NULL || cluster >= p->max_clusters || cluster >= MTK_MEIZU_MAX_CLUSTERS_LIMIT) {
		return MTK_CPU_TIER_INVALID;
	}
	return p->cluster_tier[cluster];
}

/* =========================================================================
 * 9. loader_return State Machine (Matches upstream mtk:loader_return.c)
 * ========================================================================= */

#define MTK_LOADER_LOG_SIZE_DEFAULT     (1536u * 1024u)
#define MTK_LOADER_LOG_HEAD_DEFAULT     (256u * 1024u)
#define MTK_LOADER_LOG_RING_DEFAULT     (1024u * 1024u)

#define MTK_LOADER_LIVE_MAGIC           0x214556494C554E58ULL /* "XNULIVE!" */
#define MTK_LOADER_LIVE_MAGIC2          0x324556494C554E58ULL /* "XNULIVE2" */

#define MTK_LOADER_REASON_ORDERLY       0ULL
#define MTK_LOADER_REASON_CHECKPOINT    2ULL

typedef enum mtk_lr_state {
	MTK_LR_STATE_IDLE           = 0,
	MTK_LR_STATE_QUIESCING      = 1,
	MTK_LR_STATE_LINEARIZED     = 2,
	MTK_LR_STATE_READY_JUMP     = 3,
	MTK_LR_STATE_NO_STUB        = 4,
	MTK_LR_STATE_SWRST_FALLBACK = 5
} mtk_lr_state_t;

typedef struct mtk_loader_log {
	char    *buf;
	uint32_t total_size;
	uint32_t head_size;
	uint32_t ring_size;
	uint32_t len;
	uint32_t ring_at;
	bool     wrapped;
	bool     linear;
} mtk_loader_log_t;

typedef struct mtk_loader_return_sm {
	mtk_lr_state_t state;
	bool           entered;
	uint64_t       stub_pa;
	uint64_t       checkpoint_target;
	uint64_t       last_reason;
	uint64_t       last_code;
	uint32_t       l1_index;
	uint32_t       l2_index;
	uint32_t       return_after_sec;
	bool           wdt_quiesced;
} mtk_loader_return_sm_t;

static inline bool
mtk_loader_log_init(mtk_loader_log_t *log, char *buf,
    uint32_t total_size, uint32_t head_size, uint32_t ring_size)
{
	if (log == NULL || buf == NULL || head_size == 0u || ring_size == 0u ||
	    head_size > total_size || ring_size > (total_size - head_size)) {
		return false;
	}
	log->buf        = buf;
	log->total_size = total_size;
	log->head_size  = head_size;
	log->ring_size  = ring_size;
	log->len        = 0u;
	log->ring_at    = 0u;
	log->wrapped    = false;
	log->linear     = false;
	return true;
}

static inline void
mtk_loader_log_putc(mtk_loader_log_t *log, char c)
{
	if (log == NULL || log->buf == NULL || c == '\r') {
		return;
	}
	if (log->linear || log->len < log->head_size) {
		if (log->len < log->total_size) {
			log->buf[log->len++] = c;
		}
		return;
	}
	log->buf[log->head_size + log->ring_at] = c;
	if (++log->ring_at == log->ring_size) {
		log->ring_at = 0u;
		log->wrapped = true;
	}
	if (!log->wrapped) {
		log->len = log->head_size + log->ring_at;
	}
}

static inline void
mtk_loader_log_puts(mtk_loader_log_t *log, const char *s)
{
	if (log == NULL || s == NULL) {
		return;
	}
	while (*s != '\0') {
		mtk_loader_log_putc(log, *s++);
	}
}

static inline void
mtk_mem_copy(char *dst, const char *src, uint32_t n)
{
	uint32_t i;

	for (i = 0u; i < n; i++) {
		dst[i] = src[i];
	}
}

/*
 * Linearize head + ring oldest-first, matching upstream mtk:loader_return.c.
 */
static inline bool
mtk_loader_log_linearize(mtk_loader_log_t *log, char *scratch, uint32_t scratch_size)
{
	static const char note[] = "\n\n[... log dropped between head and ring ...]\n\n";
	const uint32_t note_len = (uint32_t)(sizeof(note) - 1u);
	uint32_t older;

	if (log == NULL || log->buf == NULL) {
		return false;
	}
	if (log->linear) {
		return true;
	}
	log->linear = true;
	if (!log->wrapped) {
		return true;
	}
	if (scratch == NULL || scratch_size < log->ring_size) {
		return false;
	}
	older = log->ring_size - log->ring_at;
	mtk_mem_copy(scratch, log->buf + log->head_size + log->ring_at, older);
	mtk_mem_copy(scratch + older, log->buf + log->head_size, log->ring_at);

	if (log->ring_size > note_len) {
		mtk_mem_copy(log->buf + log->head_size, note, note_len);
		mtk_mem_copy(log->buf + log->head_size + note_len,
		    scratch + note_len, log->ring_size - note_len);
	} else {
		mtk_mem_copy(log->buf + log->head_size, scratch, log->ring_size);
	}
	log->len = log->head_size + log->ring_size;
	return true;
}

/*
 * Validate 4 KB-granule TTBR0 identity map for the loader's return stub,
 * matching upstream mtk:loader_return.c (t0sz in [25, 33], L1=1 GB, L2=2 MB).
 */
static inline bool
mtk_loader_validate_stub(uint64_t stub_pa, uint64_t tcr_el1,
    uint32_t *l1_idx_out, uint32_t *l2_idx_out)
{
	uint64_t t0sz = tcr_el1 & 0x3FULL;

	if (stub_pa == 0ULL) {
		return false;
	}
	if (t0sz < 25ULL || t0sz > 33ULL) {
		return false;
	}
	if ((stub_pa >> (64ULL - t0sz)) != 0ULL) {
		return false;
	}
	if (l1_idx_out != NULL) {
		*l1_idx_out = (uint32_t)(stub_pa >> 30);
	}
	if (l2_idx_out != NULL) {
		*l2_idx_out = (uint32_t)((stub_pa >> 21) & 0x1FFULL);
	}
	return true;
}

static inline void
mtk_loader_return_sm_init(mtk_loader_return_sm_t *sm, uint64_t stub_pa,
    uint64_t checkpoint_target, uint32_t return_after_sec)
{
	if (sm == NULL) {
		return;
	}
	sm->state             = MTK_LR_STATE_IDLE;
	sm->entered           = false;
	sm->stub_pa           = stub_pa;
	sm->checkpoint_target = checkpoint_target;
	sm->last_reason       = 0ULL;
	sm->last_code         = 0ULL;
	sm->l1_index          = 0u;
	sm->l2_index          = 0u;
	sm->return_after_sec  = return_after_sec;
	sm->wdt_quiesced      = false;
}

static inline bool
mtk_loader_should_checkpoint(const mtk_loader_return_sm_t *sm, uint64_t n)
{
	return (sm != NULL && n != 0ULL && sm->checkpoint_target == n);
}

static inline bool
mtk_loader_timer_expired(const mtk_loader_return_sm_t *sm, uint64_t elapsed_sec)
{
	return (sm != NULL && sm->return_after_sec != 0u &&
	    elapsed_sec >= (uint64_t)sm->return_after_sec);
}

/*
 * Advance the safe warm-return state machine:
 *   1. Re-entry guard (`entered`): returns false if already returning.
 *   2. Quiesces TOPRGU WDT if active (disarm so warm-return ramoops write is never cut off).
 *   3. Linearizes loader log buffer if provided.
 *   4. Validates TTBR0 stub mapping (`tcr_el1`).
 *   5. If no valid stub exists AND `allow_swrst_fallback` is true AND `wdt` is active,
 *      performs clean TOPRGU software reset (`0x1209`).
 */
static inline mtk_lr_state_t
mtk_loader_return_prepare(mtk_loader_return_sm_t *sm, uint64_t reason, uint64_t code,
    uint64_t tcr_el1, mtk_wdt_ctx_t *wdt, mtk_loader_log_t *log,
    char *scratch, uint32_t scratch_size, bool allow_swrst_fallback)
{
	if (sm == NULL) {
		return MTK_LR_STATE_NO_STUB;
	}
	if (sm->entered) {
		return sm->state;
	}
	sm->entered     = true;
	sm->last_reason = reason;
	sm->last_code   = code;
	sm->state       = MTK_LR_STATE_QUIESCING;

	if (wdt != NULL && wdt->initialized && !wdt->disarmed) {
		(void)mtk_wdt_disarm(wdt);
		sm->wdt_quiesced = true;
	} else if (wdt != NULL && wdt->initialized) {
		sm->wdt_quiesced = true;
	}

	if (log != NULL) {
		(void)mtk_loader_log_linearize(log, scratch, scratch_size);
	}
	sm->state = MTK_LR_STATE_LINEARIZED;

	if (mtk_loader_validate_stub(sm->stub_pa, tcr_el1, &sm->l1_index, &sm->l2_index)) {
		sm->state = MTK_LR_STATE_READY_JUMP;
		return sm->state;
	}

	if (allow_swrst_fallback && wdt != NULL && wdt->initialized) {
		(void)mtk_wdt_swrst(wdt);
		sm->state = MTK_LR_STATE_SWRST_FALLBACK;
		return sm->state;
	}

	sm->state = MTK_LR_STATE_NO_STUB;
	return sm->state;
}

#ifdef __cplusplus
}
#endif

#endif /* _MTK_MEIZU_XNU_CORE_LOGIC_H_ */

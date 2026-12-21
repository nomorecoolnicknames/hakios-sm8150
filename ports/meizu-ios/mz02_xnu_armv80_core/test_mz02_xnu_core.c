/*
 * test_mz02_xnu_core.c
 *
 * Comprehensive host unit test suite for `mtk_meizu_xnu_core_logic.h`.
 * Compile and run with BOTH GCC and Clang:
 *   gcc   -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -DMEIZU_MTK_ARMV80=1 -D__ARM_PAN_AVAILABLE__=0 test_mz02_xnu_core.c -o test_gcc && ./test_gcc
 *   clang -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -DMEIZU_MTK_ARMV80=1 -D__ARM_PAN_AVAILABLE__=0 test_mz02_xnu_core.c -o test_clang && ./test_clang
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_meizu_xnu_core_logic.h"

static uint32_t g_tests_run = 0;
static uint32_t g_assertions = 0;

#define EXPECT_TRUE(cond) do { \
	g_assertions++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

#define EXPECT_EQ_U64(a, b) do { \
	uint64_t _va = (uint64_t)(a); \
	uint64_t _vb = (uint64_t)(b); \
	g_assertions++; \
	if (_va != _vb) { \
		fprintf(stderr, "FAIL %s:%d: %s (0x%" PRIx64 ") != %s (0x%" PRIx64 ")\n", \
		    __FILE__, __LINE__, #a, _va, #b, _vb); \
		exit(1); \
	} \
} while (0)

#define EXPECT_EQ_I64(a, b) do { \
	int64_t _va = (int64_t)(a); \
	int64_t _vb = (int64_t)(b); \
	g_assertions++; \
	if (_va != _vb) { \
		fprintf(stderr, "FAIL %s:%d: %s (%" PRId64 ") != %s (%" PRId64 ")\n", \
		    __FILE__, __LINE__, #a, _va, #b, _vb); \
		exit(1); \
	} \
} while (0)

#define RUN_TEST(fn) do { \
	fn(); \
	g_tests_run++; \
	printf("  [PASS] %s\n", #fn); \
} while (0)

/* =========================================================================
 * Test 1: Board Profiles & ARMv8.0-A Safety Config
 * ========================================================================= */
static void
test_board_profiles_and_timer(void)
{
	mtk_meizu_board_profile_t p7, mx6;
	mtk_timer_timebase_t tb;

	EXPECT_TRUE(!mtk_meizu_get_board_profile(MTK_MEIZU_BOARD_NONE, &p7));
	EXPECT_TRUE(!mtk_meizu_get_board_profile(MTK_MEIZU_BOARD_PRO7, NULL));

	/* Meizu PRO 7 Standard (MT6757CD) verified against pro7s-stock-boot-dtb.dts */
	EXPECT_TRUE(mtk_meizu_get_board_profile(MTK_MEIZU_BOARD_PRO7, &p7));
	EXPECT_EQ_U64(p7.gicd_paddr, 0x0C000000ULL);
	EXPECT_EQ_U64(p7.gicd_size,  0x00040000ULL);
	EXPECT_EQ_U64(p7.gicr_paddr, 0x0C200000ULL);
	EXPECT_EQ_U64(p7.gicr_size,  0x00200000ULL);
	EXPECT_EQ_U64(p7.sysirq_bank0_paddr, 0x10200620ULL);
	EXPECT_EQ_U64(p7.sysirq_bank1_paddr, 0x10200690ULL);
	EXPECT_EQ_U64(p7.sysirq_bank0_words, 8u);
	EXPECT_EQ_U64(p7.sysirq_bank1_words, 4u);
	EXPECT_EQ_U64(p7.toprgu_paddr, 0x10007000ULL);
	EXPECT_EQ_U64(p7.toprgu_spi, 130u);
	EXPECT_EQ_U64(p7.uart0_paddr, 0x11002000ULL);
	EXPECT_EQ_U64(p7.uart0_spi, 91u);
	EXPECT_EQ_U64(p7.timer_freq_hz, 13000000u);
	EXPECT_EQ_U64(p7.vtimer_ppi_intid, 27u);
	EXPECT_EQ_U64(p7.max_cpus, 8u);
	EXPECT_EQ_U64(p7.max_clusters, 2u);
	EXPECT_TRUE(!p7.psci_default_smc32);
	EXPECT_TRUE(p7.armv80_no_pan);

	/* Meizu MX6 (MT6797) verified against mx6-stock-boot-dtb.dts & _mt6797.dtsi */
	EXPECT_TRUE(mtk_meizu_get_board_profile(MTK_MEIZU_BOARD_MX6, &mx6));
	EXPECT_EQ_U64(mx6.gicd_paddr, 0x19000000ULL);
	EXPECT_EQ_U64(mx6.gicd_size,  0x00040000ULL);
	EXPECT_EQ_U64(mx6.gicr_paddr, 0x19200000ULL);
	EXPECT_EQ_U64(mx6.gicr_size,  0x00200000ULL);
	EXPECT_EQ_U64(mx6.sysirq_bank0_paddr, 0x10220620ULL);
	EXPECT_EQ_U64(mx6.sysirq_bank1_paddr, 0x10220690ULL);
	EXPECT_EQ_U64(mx6.sysirq_bank0_words, 8u);
	EXPECT_EQ_U64(mx6.sysirq_bank1_words, 4u);
	EXPECT_EQ_U64(mx6.toprgu_paddr, 0x10007000ULL);
	EXPECT_EQ_U64(mx6.toprgu_spi, 137u);
	EXPECT_EQ_U64(mx6.uart0_paddr, 0x11002000ULL);
	EXPECT_EQ_U64(mx6.uart0_spi, 91u);
	EXPECT_EQ_U64(mx6.timer_freq_hz, 13000000u);
	EXPECT_EQ_U64(mx6.vtimer_ppi_intid, 27u);
	EXPECT_EQ_U64(mx6.max_cpus, 10u);
	EXPECT_EQ_U64(mx6.max_clusters, 3u);
	EXPECT_TRUE(mx6.psci_default_smc32);
	EXPECT_TRUE(mx6.armv80_no_pan);

	/* 13 MHz ARM Generic Timer exact rational math (rtclock.c) */
	EXPECT_TRUE(!mtk_timer_compute_timebase(0u, &tb));
	EXPECT_TRUE(mtk_timer_compute_timebase(13000000u, &tb));
	EXPECT_EQ_U64(tb.numer, 1000u);
	EXPECT_EQ_U64(tb.denom, 13u);
	EXPECT_EQ_U64(tb.sec_divisor, 13000000u);
	EXPECT_EQ_U64(tb.usec_divisor, 13u);
	EXPECT_TRUE(tb.exact_usec);

	/* Regression check: 24 MHz Apple default & 19.2 MHz Qualcomm */
	EXPECT_TRUE(mtk_timer_compute_timebase(24000000u, &tb));
	EXPECT_EQ_U64(tb.numer, 125u);
	EXPECT_EQ_U64(tb.denom, 3u);
	EXPECT_TRUE(mtk_timer_compute_timebase(19200000u, &tb));
	EXPECT_EQ_U64(tb.numer, 625u);
	EXPECT_EQ_U64(tb.denom, 12u);
	EXPECT_TRUE(!tb.exact_usec);
}

/* =========================================================================
 * Test 2: Boot-Arg Parser & Strict Precedence (`=0` ALWAYS Wins)
 * ========================================================================= */
static void
test_boot_args_precedence(void)
{
	mtk_meizu_boot_args_t ba;

	/* Default / NULL / QEMU / vayu boot-args: 100% disabled */
	mtk_meizu_parse_boot_args(NULL, &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_NONE);
	EXPECT_TRUE(!ba.wdt_dis && !ba.eoimode_fix && !ba.sysirq && !ba.psci_smc32 && !ba.uart_enable);
	EXPECT_EQ_U64(ba.loader_return_after, 0u);

	mtk_meizu_parse_boot_args("debug=0x8 serial=3 vtimer_intid=19 rd=md0", &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_NONE);
	EXPECT_TRUE(!ba.wdt_dis && !ba.eoimode_fix && !ba.sysirq && !ba.psci_smc32 && !ba.uart_enable);

	/* Board selected alone: hardware write flags MUST remain 0 (one variable per run) */
	mtk_meizu_parse_boot_args("meizu_mtk=1", &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_PRO7);
	EXPECT_TRUE(!ba.wdt_dis && !ba.eoimode_fix && !ba.sysirq && !ba.psci_smc32 && !ba.uart_enable);

	/* Full opt-in on MX6 */
	mtk_meizu_parse_boot_args(
	    "meizu_mtk=2 mtk_wdt_dis=1 mtk_eoimode_fix=1 mtk_sysirq=1 mtk_psci_smc32=1 mtk_uart=1 loader_return_after=45",
	    &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_MX6);
	EXPECT_TRUE(ba.wdt_dis && ba.eoimode_fix && ba.sysirq && ba.psci_smc32 && ba.uart_enable);
	EXPECT_EQ_U64(ba.loader_return_after, 45u);

	/* Explicit =0 AFTER =1 ALWAYS wins */
	mtk_meizu_parse_boot_args(
	    "meizu_mtk=1 mtk_wdt_dis=1 mtk_wdt_dis=0 mtk_eoimode_fix=1 mtk_eoimode_fix=0 "
	    "mtk_sysirq=1 mtk_sysirq=0 mtk_psci_smc32=1 mtk_psci_smc32=0 loader_return_after=60 loader_return_after=0",
	    &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_PRO7);
	EXPECT_TRUE(!ba.wdt_dis && !ba.eoimode_fix && !ba.sysirq && !ba.psci_smc32);
	EXPECT_EQ_U64(ba.loader_return_after, 0u);

	/* Explicit =0 BEFORE =1 ALSO ALWAYS wins */
	mtk_meizu_parse_boot_args(
	    "meizu_mtk=2 mtk_wdt_dis=0 mtk_wdt_dis=1 mtk_eoimode_fix=0 mtk_eoimode_fix=1 "
	    "mtk_sysirq=0 mtk_sysirq=1 mtk_psci_smc32=0 mtk_psci_smc32=1 mtk_uart=0 mtk_uart=1 "
	    "loader_return_after=0 loader_return_after=30",
	    &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_MX6);
	EXPECT_TRUE(!ba.wdt_dis && !ba.eoimode_fix && !ba.sysirq && !ba.psci_smc32 && !ba.uart_enable);
	EXPECT_EQ_U64(ba.loader_return_after, 0u);

	/* Master kill switch meizu_mtk=0 ALWAYS wins (before or after meizu_mtk=1|2) */
	mtk_meizu_parse_boot_args("meizu_mtk=2 mtk_wdt_dis=1 mtk_eoimode_fix=1 mtk_sysirq=1 mtk_psci_smc32=1 meizu_mtk=0", &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_NONE);
	EXPECT_TRUE(ba.board_explicit_zero);
	EXPECT_TRUE(!ba.wdt_dis && !ba.eoimode_fix && !ba.sysirq && !ba.psci_smc32 && !ba.uart_enable);

	mtk_meizu_parse_boot_args("meizu_mtk=0 meizu_mtk=1 mtk_wdt_dis=1 mtk_eoimode_fix=1 mtk_sysirq=1", &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_NONE);
	EXPECT_TRUE(!ba.wdt_dis && !ba.eoimode_fix && !ba.sysirq);

	/* MMIO-dependent flags without meizu_mtk board selection MUST NOT activate */
	mtk_meizu_parse_boot_args("mtk_wdt_dis=1 mtk_sysirq=1 mtk_uart=1 mtk_eoimode_fix=1 mtk_psci_smc32=1", &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_NONE);
	EXPECT_TRUE(!ba.wdt_dis && !ba.sysirq && !ba.uart_enable);
	EXPECT_TRUE(ba.eoimode_fix && ba.psci_smc32); /* pure CPU/PSCI knobs allowed if meizu_mtk!=0 */

	/* Hex & malformed values */
	mtk_meizu_parse_boot_args("meizu_mtk=0x2 loader_return_after=0x1e meizu_mtk=bad mtk_wdt_dis=abc", &ba);
	EXPECT_EQ_U64(ba.board, MTK_MEIZU_BOARD_MX6);
	EXPECT_EQ_U64(ba.loader_return_after, 30u);
	EXPECT_TRUE(!ba.wdt_dis);
}

/* =========================================================================
 * Test 3: MTK_UART (8250_mtk reg-shift=2, Keep LK Baud, Bounded Poll & Ring)
 * ========================================================================= */
typedef struct mock_uart_hw {
	uint32_t regs[32]; /* indexed by byte_offset / 4 */
	uint32_t writes[32];
	uint32_t busy_polls_remaining;
	uint8_t  tx_capture[512];
	uint32_t tx_len;
	uint8_t  rx_byte;
	bool     rx_avail;
	uint32_t dsb_count;
} mock_uart_hw_t;

static uint32_t
mock_uart_read32(void *ctx, uintptr_t addr)
{
	mock_uart_hw_t *hw = (mock_uart_hw_t *)ctx;
	uintptr_t off = addr - 0x11002000u;

	EXPECT_TRUE((off & 3u) == 0u && (off >> 2) < 32u);
	if (off == MTK_UART_LSR) {
		uint32_t lsr = 0u;
		if (hw->busy_polls_remaining > 0u) {
			hw->busy_polls_remaining--;
		} else {
			lsr |= MTK_UART_LSR_THRE | MTK_UART_LSR_TEMT;
		}
		if (hw->rx_avail) {
			lsr |= MTK_UART_LSR_DR;
		}
		return lsr;
	}
	if (off == MTK_UART_RBR_THR) {
		hw->rx_avail = false;
		return (uint32_t)hw->rx_byte;
	}
	return hw->regs[off >> 2];
}

static void
mock_uart_write32(void *ctx, uintptr_t addr, uint32_t val)
{
	mock_uart_hw_t *hw = (mock_uart_hw_t *)ctx;
	uintptr_t off = addr - 0x11002000u;

	EXPECT_TRUE((off & 3u) == 0u && (off >> 2) < 32u);
	hw->regs[off >> 2] = val;
	hw->writes[off >> 2]++;
	if (off == MTK_UART_RBR_THR && hw->tx_len < sizeof(hw->tx_capture)) {
		hw->tx_capture[hw->tx_len++] = (uint8_t)(val & 0xFFu);
	}
}

static void
mock_uart_dsb(void *ctx)
{
	((mock_uart_hw_t *)ctx)->dsb_count++;
}

static void
test_mtk_uart_regshift_lk_baud_and_ring(void)
{
	mock_uart_hw_t hw;
	mtk_uart_ctx_t u;
	mtk_uart_tx_ring_t ring;
	mtk_mmio_ops_t ops = { mock_uart_read32, mock_uart_write32, mock_uart_dsb, &hw };

	memset(&hw, 0, sizeof(hw));
	/* Pre-populate LK baud / LCR / HIGHS / SAMPLE_COUNT registers */
	hw.regs[MTK_UART_IER >> 2]          = 0x0Fu;
	hw.regs[MTK_UART_LCR >> 2]          = 0x03u; /* 8N1 */
	hw.regs[MTK_UART_HIGHS >> 2]        = 0x03u; /* custom SAMPLE_COUNT */
	hw.regs[MTK_UART_SAMPLE_COUNT >> 2] = 0x1Bu; /* 921600 baud from 26 MHz */
	hw.regs[MTK_UART_SAMPLE_POINT >> 2] = 0x0Du;

	EXPECT_TRUE(mtk_uart_init(&u, 0x11002000u, ops, 16u));

	/* Verify IER masked to 0 and LK baud/LCR/HIGHS untouched */
	EXPECT_EQ_U64(hw.regs[MTK_UART_IER >> 2], 0u);
	EXPECT_EQ_U64(hw.writes[MTK_UART_IER >> 2], 1u);
	EXPECT_EQ_U64(hw.writes[MTK_UART_LCR >> 2], 0u);
	EXPECT_EQ_U64(hw.writes[MTK_UART_HIGHS >> 2], 0u);
	EXPECT_EQ_U64(hw.writes[MTK_UART_SAMPLE_COUNT >> 2], 0u);
	EXPECT_EQ_U64(hw.writes[MTK_UART_SAMPLE_POINT >> 2], 0u);
	EXPECT_EQ_U64(hw.regs[MTK_UART_SAMPLE_COUNT >> 2], 0x1Bu);
	EXPECT_EQ_U64(hw.dsb_count, 1u);

	/* Bounded TX poll succeeds after 5 busy reads */
	hw.busy_polls_remaining = 5u;
	EXPECT_TRUE(mtk_uart_putc_bounded(&u, 'H'));
	EXPECT_EQ_U64(u.tx_bytes, 1u);
	EXPECT_EQ_U64(u.tx_timeouts, 0u);
	EXPECT_EQ_U64(hw.tx_capture[0], 'H');

	/* Bounded TX poll times out cleanly without hanging when THRE stuck at 0 */
	hw.busy_polls_remaining = 100u;
	EXPECT_TRUE(!mtk_uart_putc_bounded(&u, 'X'));
	EXPECT_EQ_U64(u.tx_bytes, 1u);
	EXPECT_EQ_U64(u.tx_timeouts, 1u);

	/* RX path */
	EXPECT_EQ_I64(mtk_uart_getc_nonblock(&u), -1);
	hw.rx_byte = 'Q';
	hw.rx_avail = true;
	EXPECT_TRUE(mtk_uart_rx_ready(&u));
	EXPECT_EQ_I64(mtk_uart_getc_nonblock(&u), 'Q');
	EXPECT_EQ_U64(u.rx_bytes, 1u);

	/* Software TX ring overflow & bounded drain */
	mtk_uart_ring_init(&ring);
	for (uint32_t i = 0u; i < MTK_UART_RING_CAP + 5u; i++) {
		bool ok = mtk_uart_ring_push(&ring, (uint8_t)('A' + (i % 26u)));
		if (i < MTK_UART_RING_CAP) {
			EXPECT_TRUE(ok);
		} else {
			EXPECT_TRUE(!ok);
		}
	}
	EXPECT_EQ_U64(ring.count, MTK_UART_RING_CAP);
	EXPECT_EQ_U64(ring.dropped, 5u);

	hw.busy_polls_remaining = 0u;
	EXPECT_EQ_U64(mtk_uart_ring_drain(&ring, &u), MTK_UART_RING_CAP);
	EXPECT_EQ_U64(ring.count, 0u);
	EXPECT_EQ_U64(u.tx_bytes, 1u + MTK_UART_RING_CAP);
}

/* =========================================================================
 * Test 4: GICv3 EOImode Clear & 2-Bank mtk_sysirq Polarity (SPI 0..383)
 * ========================================================================= */
typedef struct mock_sysirq_hw {
	uintptr_t b0_base;
	uintptr_t b1_base;
	uint32_t  b0[8];
	uint32_t  b1[4];
	uint32_t  dsb_count;
} mock_sysirq_hw_t;

static uint32_t
mock_sysirq_read32(void *ctx, uintptr_t addr)
{
	mock_sysirq_hw_t *hw = (mock_sysirq_hw_t *)ctx;

	if (addr >= hw->b0_base && addr < hw->b0_base + 32u) {
		return hw->b0[(addr - hw->b0_base) >> 2];
	}
	if (addr >= hw->b1_base && addr < hw->b1_base + 16u) {
		return hw->b1[(addr - hw->b1_base) >> 2];
	}
	fprintf(stderr, "Unexpected sysirq read addr=0x%" PRIxPTR "\n", addr);
	exit(1);
}

static void
mock_sysirq_write32(void *ctx, uintptr_t addr, uint32_t val)
{
	mock_sysirq_hw_t *hw = (mock_sysirq_hw_t *)ctx;

	if (addr >= hw->b0_base && addr < hw->b0_base + 32u) {
		hw->b0[(addr - hw->b0_base) >> 2] = val;
		return;
	}
	if (addr >= hw->b1_base && addr < hw->b1_base + 16u) {
		hw->b1[(addr - hw->b1_base) >> 2] = val;
		return;
	}
	fprintf(stderr, "Unexpected sysirq write addr=0x%" PRIxPTR "\n", addr);
	exit(1);
}

static void
mock_sysirq_dsb(void *ctx)
{
	((mock_sysirq_hw_t *)ctx)->dsb_count++;
}

static void
verify_sysirq_board(mtk_meizu_board_t board_id)
{
	mtk_meizu_board_profile_t prof;
	mock_sysirq_hw_t hw;
	mtk_sysirq_ctx_t sys;
	mtk_mmio_ops_t ops = { mock_sysirq_read32, mock_sysirq_write32, mock_sysirq_dsb, &hw };
	uint32_t spi;

	EXPECT_TRUE(mtk_meizu_get_board_profile(board_id, &prof));
	memset(&hw, 0, sizeof(hw));
	hw.b0_base = (uintptr_t)prof.sysirq_bank0_paddr;
	hw.b1_base = (uintptr_t)prof.sysirq_bank1_paddr;

	EXPECT_TRUE(mtk_sysirq_init(&sys,
	    hw.b0_base, prof.sysirq_bank0_words,
	    hw.b1_base, prof.sysirq_bank1_words, ops));

	/* SGIs/PPIs (<32) and out-of-range SPI (>=384) must be rejected with zero writes */
	for (uint32_t intid = 0u; intid < 32u; intid++) {
		EXPECT_TRUE(!mtk_sysirq_set_type(&sys, intid, MTK_IRQ_TYPE_LEVEL_LOW));
	}
	EXPECT_TRUE(!mtk_sysirq_set_type(&sys, 32u + 384u, MTK_IRQ_TYPE_LEVEL_LOW));
	EXPECT_TRUE(!mtk_sysirq_set_type(&sys, 32u + 91u, MTK_IRQ_TYPE_NONE));
	EXPECT_TRUE(!mtk_sysirq_set_type(&sys, 32u + 91u, MTK_IRQ_TYPE_EDGE_BOTH));
	EXPECT_EQ_U64(sys.writes, 0u);

	/* Exhaustive sweep across ALL 384 SPIs (0..255 in Bank 0, 256..383 in Bank 1) */
	for (spi = 0u; spi < 384u; spi++) {
		uint32_t intid = 32u + spi;
		uint32_t bank = 99u, bit = 99u;
		uintptr_t reg_addr = 0u;
		uint32_t expected_word = (spi < 256u) ? (spi >> 5) : ((spi >> 5) - 8u);
		uintptr_t expected_addr = (spi < 256u)
		    ? (hw.b0_base + expected_word * 4u)
		    : (hw.b1_base + expected_word * 4u);

		EXPECT_TRUE(mtk_sysirq_resolve_intid(&sys, intid, &bank, &reg_addr, &bit));
		EXPECT_EQ_U64(bank, (spi < 256u) ? 0u : 1u);
		EXPECT_EQ_U64(reg_addr, expected_addr);
		EXPECT_EQ_U64(bit, spi & 31u);

		/* Set invert via LEVEL_LOW / EDGE_FALLING alternating */
		uint32_t inv_type = (spi & 1u) ? MTK_IRQ_TYPE_EDGE_FALLING : MTK_IRQ_TYPE_LEVEL_LOW;
		EXPECT_TRUE(mtk_sysirq_set_type(&sys, intid, inv_type));

		uint32_t word_val = (spi < 256u) ? hw.b0[expected_word] : hw.b1[expected_word];
		EXPECT_TRUE((word_val & (1u << bit)) != 0u);
	}
	/* All 12 words across both banks must now be 0xFFFFFFFF */
	for (uint32_t w = 0u; w < 8u; w++) {
		EXPECT_EQ_U64(hw.b0[w], 0xFFFFFFFFu);
	}
	for (uint32_t w = 0u; w < 4u; w++) {
		EXPECT_EQ_U64(hw.b1[w], 0xFFFFFFFFu);
	}

	/* Clear every even SPI to HIGH/RISING without disturbing odd neighbor bits */
	for (spi = 0u; spi < 384u; spi += 2u) {
		uint32_t norm_type = ((spi >> 1) & 1u) ? MTK_IRQ_TYPE_EDGE_RISING : MTK_IRQ_TYPE_LEVEL_HIGH;
		EXPECT_TRUE(mtk_sysirq_set_type(&sys, 32u + spi, norm_type));
	}
	for (uint32_t w = 0u; w < 8u; w++) {
		EXPECT_EQ_U64(hw.b0[w], 0xAAAAAAAAu);
	}
	for (uint32_t w = 0u; w < 4u; w++) {
		EXPECT_EQ_U64(hw.b1[w], 0xAAAAAAAAu);
	}

	/* Real DTB check: apuart0 SPI 91 (INTID 123, LEVEL_LOW) -> Bank 0 word 2 bit 27 */
	hw.b0[2] = 0u;
	EXPECT_TRUE(mtk_sysirq_set_type(&sys, 32u + 91u, MTK_IRQ_TYPE_LEVEL_LOW));
	EXPECT_EQ_U64(hw.b0[2], (1u << 27));
}

static void
test_gicv3_eoimode_and_sysirq_2bank(void)
{
	bool was_set = false;
	uint32_t icfgr = 0u;

	/* ICC_CTLR_EL1.EOImode (bit 1) clear preserves all other architectural bits */
	uint64_t dirty_ctlr = 0x0000000000040703ULL; /* PRIbits=4, IDbits=0, A3V=1, CBPR=1, EOImode=1 */
	EXPECT_TRUE(mtk_gic_eoimode_is_set(dirty_ctlr));
	uint64_t fixed = mtk_gic_clear_eoimode_val(dirty_ctlr, &was_set);
	EXPECT_TRUE(was_set);
	EXPECT_EQ_U64(fixed, 0x0000000000040701ULL);
	EXPECT_TRUE(!mtk_gic_eoimode_is_set(fixed));

	/* Clearing already-clean ICC_CTLR_EL1 is idempotent */
	uint64_t fixed2 = mtk_gic_clear_eoimode_val(fixed, &was_set);
	EXPECT_TRUE(!was_set);
	EXPECT_EQ_U64(fixed2, fixed);

	/* GICD_ICFGR encoding after sysirq normalization */
	EXPECT_TRUE(mtk_gic_icfgr_for_irq_type(MTK_IRQ_TYPE_LEVEL_LOW, &icfgr));
	EXPECT_EQ_U64(icfgr, 0u);
	EXPECT_TRUE(mtk_gic_icfgr_for_irq_type(MTK_IRQ_TYPE_LEVEL_HIGH, &icfgr));
	EXPECT_EQ_U64(icfgr, 0u);
	EXPECT_TRUE(mtk_gic_icfgr_for_irq_type(MTK_IRQ_TYPE_EDGE_FALLING, &icfgr));
	EXPECT_EQ_U64(icfgr, 2u);
	EXPECT_TRUE(mtk_gic_icfgr_for_irq_type(MTK_IRQ_TYPE_EDGE_RISING, &icfgr));
	EXPECT_EQ_U64(icfgr, 2u);
	EXPECT_TRUE(!mtk_gic_icfgr_for_irq_type(MTK_IRQ_TYPE_NONE, &icfgr));

	/* Verify BOTH PRO 7 (0x10200620/0x10200690) and MX6 (0x10220620/0x10220690) */
	verify_sysirq_board(MTK_MEIZU_BOARD_PRO7);
	verify_sysirq_board(MTK_MEIZU_BOARD_MX6);
}

/* =========================================================================
 * Test 5: TOPRGU Watchdog (0x10007000) State Machine
 * ========================================================================= */
typedef struct mock_wdt_hw {
	uint32_t mode;
	uint32_t length;
	uint32_t rst_last;
	uint32_t status;
	uint32_t swrst_last;
	uint32_t rst_writes;
	uint32_t bad_key_writes;
	uint32_t dsb_count;
} mock_wdt_hw_t;

static uint32_t
mock_wdt_read32(void *ctx, uintptr_t addr)
{
	mock_wdt_hw_t *hw = (mock_wdt_hw_t *)ctx;
	uintptr_t off = addr - 0x10007000u;

	if (off == MTK_WDT_MODE) {
		return hw->mode;
	}
	if (off == MTK_WDT_LENGTH) {
		return hw->length;
	}
	if (off == MTK_WDT_STATUS) {
		return hw->status;
	}
	return 0u;
}

static void
mock_wdt_write32(void *ctx, uintptr_t addr, uint32_t val)
{
	mock_wdt_hw_t *hw = (mock_wdt_hw_t *)ctx;
	uintptr_t off = addr - 0x10007000u;

	if (off == MTK_WDT_MODE) {
		if ((val & 0xFF000000u) != MTK_WDT_MODE_KEY) {
			hw->bad_key_writes++;
			return;
		}
		hw->mode = val & 0x00FFFFFFu;
		/* Hardware quirk: writing WDT_MODE clears WDT_STATUS! */
		hw->status = 0u;
	} else if (off == MTK_WDT_LENGTH) {
		if ((val & 0x1Fu) != MTK_WDT_LENGTH_KEY) {
			hw->bad_key_writes++;
			return;
		}
		hw->length = val;
	} else if (off == MTK_WDT_RST) {
		hw->rst_last = val;
		hw->rst_writes++;
	} else if (off == MTK_WDT_SWRST) {
		hw->swrst_last = val;
	}
}

static void
mock_wdt_dsb(void *ctx)
{
	((mock_wdt_hw_t *)ctx)->dsb_count++;
}

static void
test_toprgu_wdt_state_machine(void)
{
	mock_wdt_hw_t hw;
	mtk_wdt_ctx_t wdt;
	mtk_mmio_ops_t ops = { mock_wdt_read32, mock_wdt_write32, mock_wdt_dsb, &hw };

	memset(&hw, 0, sizeof(hw));
	/* Simulate armed LK watchdog with HW reset status bit set */
	hw.mode   = MTK_WDT_MODE_EN | MTK_WDT_MODE_EXT_POL_HI | MTK_WDT_MODE_EXRST_EN |
	            MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN;
	hw.status = 0x80000001u;

	EXPECT_TRUE(mtk_wdt_init(&wdt, 0x10007000u, ops));
	EXPECT_TRUE(mtk_wdt_disarm(&wdt));

	/* Verify WDT_STATUS was latched BEFORE WDT_MODE write cleared it */
	EXPECT_TRUE(wdt.status_latched);
	EXPECT_EQ_U64(wdt.saved_status, 0x80000001u);
	EXPECT_EQ_U64(hw.status, 0u);

	/* Verify EN/IRQ_EN/DUAL_EN cleared while EXT_POL_HI/EXRST_EN preserved */
	EXPECT_EQ_U64(hw.bad_key_writes, 0u);
	EXPECT_EQ_U64(hw.mode, MTK_WDT_MODE_EXT_POL_HI | MTK_WDT_MODE_EXRST_EN);
	EXPECT_EQ_U64(hw.rst_last, MTK_WDT_RST_RELOAD);
	EXPECT_TRUE(wdt.disarmed);

	/* Timeout encoding & clamping (1..31s) */
	EXPECT_TRUE(mtk_wdt_set_timeout_and_pet(&wdt, 0u));
	EXPECT_EQ_U64(wdt.last_timeout_sec, 1u);
	EXPECT_EQ_U64(hw.length, ((1u << 6) << 5) | MTK_WDT_LENGTH_KEY);

	EXPECT_TRUE(mtk_wdt_set_timeout_and_pet(&wdt, 99u));
	EXPECT_EQ_U64(wdt.last_timeout_sec, 31u);
	EXPECT_EQ_U64(hw.length, ((31u << 6) << 5) | MTK_WDT_LENGTH_KEY);
	EXPECT_EQ_U64(hw.bad_key_writes, 0u);

	/* Pet */
	EXPECT_TRUE(mtk_wdt_pet(&wdt));
	EXPECT_EQ_U64(wdt.pet_count, 3u);
	EXPECT_EQ_U64(hw.rst_last, 0x1971u);

	/* Clean software reset (0x1209) */
	hw.mode |= MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN;
	EXPECT_TRUE(mtk_wdt_swrst(&wdt));
	EXPECT_TRUE(wdt.swrst_triggered);
	EXPECT_EQ_U64(hw.mode & (MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_DUAL_EN), 0u);
	EXPECT_EQ_U64(hw.swrst_last, 0x1209u);
	EXPECT_EQ_U64(hw.bad_key_writes, 0u);
}

/* =========================================================================
 * Test 6: PSCI 64->32 Fallback & 10-Core Tri-Cluster MPIDR Table
 * ========================================================================= */
typedef struct mock_psci_fw {
	bool     reject_64bit;
	uint64_t last_fid;
	uint64_t last_a1;
	uint64_t last_a2;
	uint32_t total_calls;
} mock_psci_fw_t;

static int64_t
mock_psci_call(void *ctx, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3)
{
	mock_psci_fw_t *fw = (mock_psci_fw_t *)ctx;

	(void)a3;
	fw->last_fid = fid;
	fw->last_a1  = a1;
	fw->last_a2  = a2;
	fw->total_calls++;

	if (fid == MTK_PSCI_CPU_ON_64 || fid == MTK_PSCI_AFFINITY_INFO_64) {
		return fw->reject_64bit ? MTK_PSCI_RET_NOT_SUPPORTED : MTK_PSCI_RET_SUCCESS;
	}
	if (fid == MTK_PSCI_CPU_ON_32) {
		return MTK_PSCI_RET_SUCCESS;
	}
	if (fid == MTK_PSCI_AFFINITY_INFO_32) {
		return MTK_PSCI_AFFINITY_OFF;
	}
	return MTK_PSCI_RET_NOT_SUPPORTED;
}

static void
test_psci_fallback_and_10core_mpidr(void)
{
	mock_psci_fw_t fw;
	mtk_psci_ops_t ops = { mock_psci_call, &fw };
	mtk_psci_state_t st;
	mtk_meizu_board_profile_t mx6, p7;

	/* Case 1: SMC64 succeeds -> no fallback */
	memset(&fw, 0, sizeof(fw));
	mtk_psci_state_init(&st, false, true);
	EXPECT_EQ_I64(mtk_psci_cpu_on(&st, &ops, 0x200u, 0x40080000ULL, 0u), MTK_PSCI_RET_SUCCESS);
	EXPECT_EQ_U64(fw.last_fid, MTK_PSCI_CPU_ON_64);
	EXPECT_EQ_U64(st.calls_64, 1u);
	EXPECT_EQ_U64(st.calls_32, 0u);
	EXPECT_TRUE(!st.latched_smc32);

	/* Case 2: SMC64 rejected, fallback disabled -> returns NOT_SUPPORTED */
	memset(&fw, 0, sizeof(fw));
	fw.reject_64bit = true;
	mtk_psci_state_init(&st, false, false);
	EXPECT_EQ_I64(mtk_psci_cpu_on(&st, &ops, 0x100u, 0x40080000ULL, 0u), MTK_PSCI_RET_NOT_SUPPORTED);
	EXPECT_EQ_U64(st.calls_64, 1u);
	EXPECT_EQ_U64(st.calls_32, 0u);

	/* Case 3: SMC64 rejected, fallback enabled -> falls back to 0x84000003 and latches */
	memset(&fw, 0, sizeof(fw));
	fw.reject_64bit = true;
	mtk_psci_state_init(&st, false, true);
	EXPECT_EQ_I64(mtk_psci_cpu_on(&st, &ops, 0x201u, 0x40080000ULL, 0u), MTK_PSCI_RET_SUCCESS);
	EXPECT_EQ_U64(fw.last_fid, MTK_PSCI_CPU_ON_32);
	EXPECT_EQ_U64(st.calls_64, 1u);
	EXPECT_EQ_U64(st.calls_32, 1u);
	EXPECT_EQ_U64(st.fallbacks, 1u);
	EXPECT_TRUE(st.latched_smc32);

	/* Subsequent CPU_ON & AFFINITY_INFO go straight to SMC32 */
	EXPECT_EQ_I64(mtk_psci_cpu_on(&st, &ops, 0x200u, 0x40080000ULL, 0u), MTK_PSCI_RET_SUCCESS);
	EXPECT_EQ_U64(st.calls_64, 1u);
	EXPECT_EQ_U64(st.calls_32, 2u);
	EXPECT_EQ_I64(mtk_psci_affinity_info(&st, &ops, 0x201u, 0u), MTK_PSCI_AFFINITY_OFF);
	EXPECT_EQ_U64(fw.last_fid, MTK_PSCI_AFFINITY_INFO_32);
	EXPECT_EQ_U64(st.calls_32, 3u);

	/* Case 4: >4 GiB entry_pa MUST NOT truncate to 32-bit SMC32 */
	EXPECT_EQ_I64(mtk_psci_cpu_on(&st, &ops, 0x101u, 0x140080000ULL, 0u), MTK_PSCI_RET_INVALID_ADDRESS);

	/* MX6 10-core tri-cluster MPIDR table verification */
	EXPECT_TRUE(mtk_meizu_get_board_profile(MTK_MEIZU_BOARD_MX6, &mx6));
	const uint32_t expected_mx6[10] = {
		0x000u, 0x001u, 0x002u, 0x003u,
		0x100u, 0x101u, 0x102u, 0x103u,
		0x200u, 0x201u
	};
	for (uint32_t cpu = 0u; cpu < 10u; cpu++) {
		uint32_t mpidr = 0u;
		uint64_t sgi1r = 0u;

		EXPECT_TRUE(mtk_board_cpu_to_mpidr(&mx6, cpu, &mpidr));
		EXPECT_EQ_U64(mpidr, expected_mx6[cpu]);
		EXPECT_EQ_I64(mtk_board_mpidr_to_cpu(&mx6, mpidr), (int64_t)cpu);
		EXPECT_EQ_U64(mtk_mpidr_to_gicr_affinity(mpidr), mpidr);
		EXPECT_TRUE(mtk_mpidr_to_sgi1r(mpidr, 1u, &sgi1r));
		EXPECT_EQ_U64(sgi1r,
		    (1ULL << 24) | ((uint64_t)mtk_mpidr_aff1(mpidr) << 16) | (1ULL << mtk_mpidr_aff0(mpidr)));

		mtk_cpu_tier_t expected_tier = (cpu < 8u) ? MTK_CPU_TIER_E : MTK_CPU_TIER_P;
		EXPECT_EQ_U64(mtk_board_mpidr_tier(&mx6, mpidr), expected_tier);
	}
	EXPECT_EQ_I64(mtk_board_mpidr_to_cpu(&mx6, 0x202u), -1);

	/* PRO 7 8-core dual-cluster rejects cluster 2 */
	EXPECT_TRUE(mtk_meizu_get_board_profile(MTK_MEIZU_BOARD_PRO7, &p7));
	EXPECT_EQ_I64(mtk_board_mpidr_to_cpu(&p7, 0x103u), 7);
	EXPECT_EQ_I64(mtk_board_mpidr_to_cpu(&p7, 0x200u), -1);
	EXPECT_EQ_U64(mtk_board_mpidr_tier(&p7, 0x200u), MTK_CPU_TIER_INVALID);
}

/* =========================================================================
 * Test 7: loader_return State Machine, Log Ring Linearization & TTBR0 Stub
 * ========================================================================= */
static void
test_loader_return_state_machine(void)
{
	char log_buf[256];
	char scratch[128];
	mtk_loader_log_t log;
	mtk_loader_return_sm_t sm;
	mock_wdt_hw_t hw;
	mtk_wdt_ctx_t wdt;
	mtk_mmio_ops_t ops = { mock_wdt_read32, mock_wdt_write32, mock_wdt_dsb, &hw };
	uint32_t l1 = 0u, l2 = 0u;

	/* TTBR0 stub validation matching upstream mtk:loader_return.c */
	EXPECT_TRUE(!mtk_loader_validate_stub(0ULL, 25ULL, &l1, &l2));
	EXPECT_TRUE(!mtk_loader_validate_stub(0x40080000ULL, 24ULL, &l1, &l2)); /* t0sz < 25 */
	EXPECT_TRUE(!mtk_loader_validate_stub(0x40080000ULL, 34ULL, &l1, &l2)); /* t0sz > 33 */
	/* t0sz=33 -> 31-bit VA (2 GiB), 0x80000000 out of range */
	EXPECT_TRUE(!mtk_loader_validate_stub(0x80000000ULL, 33ULL, &l1, &l2));
	/* Valid MediaTek DRAM stub 0x40200000 with t0sz=25 (39-bit VA) */
	EXPECT_TRUE(mtk_loader_validate_stub(0x40200000ULL, 25ULL, &l1, &l2));
	EXPECT_EQ_U64(l1, 1u); /* 0x40000000 >> 30 == 1 */
	EXPECT_EQ_U64(l2, 1u); /* (0x40200000 >> 21) & 0x1ff == 1 */

	/* Head (32 B) + Ring (96 B) + Tail (128 B) log capture & wrapped linearization */
	memset(log_buf, 0, sizeof(log_buf));
	memset(scratch, 0, sizeof(scratch));
	EXPECT_TRUE(mtk_loader_log_init(&log, log_buf, sizeof(log_buf), 32u, 96u));

	mtk_loader_log_puts(&log, "HEAD:0123456789\r\nABCDEFGHIJKLMNO"); /* 31 chars after \r strip */
	mtk_loader_log_putc(&log, '!'); /* fills byte 31 -> head full */
	EXPECT_EQ_U64(log.len, 32u);
	EXPECT_TRUE(!log.wrapped);

	/* Write 150 bytes into 96-byte ring -> forces wrap */
	for (uint32_t i = 0u; i < 150u; i++) {
		mtk_loader_log_putc(&log, (char)('a' + (i % 26u)));
	}
	EXPECT_TRUE(log.wrapped);

	/* Prepare warm return with armed WDT and valid stub */
	memset(&hw, 0, sizeof(hw));
	hw.mode = MTK_WDT_MODE_EN;
	hw.status = 0x1234u;
	EXPECT_TRUE(mtk_wdt_init(&wdt, 0x10007000u, ops));

	mtk_loader_return_sm_init(&sm, 0x40200000ULL, 17ULL, 60u);
	EXPECT_TRUE(mtk_loader_should_checkpoint(&sm, 17ULL));
	EXPECT_TRUE(!mtk_loader_should_checkpoint(&sm, 18ULL));
	EXPECT_TRUE(!mtk_loader_timer_expired(&sm, 59ULL));
	EXPECT_TRUE(mtk_loader_timer_expired(&sm, 60ULL));

	mtk_lr_state_t st = mtk_loader_return_prepare(
	    &sm, MTK_LOADER_REASON_CHECKPOINT, 17ULL, 25ULL,
	    &wdt, &log, scratch, sizeof(scratch), false);
	EXPECT_EQ_U64(st, MTK_LR_STATE_READY_JUMP);
	EXPECT_TRUE(sm.entered);
	EXPECT_TRUE(sm.wdt_quiesced);
	EXPECT_TRUE(wdt.disarmed);
	EXPECT_EQ_U64(sm.l1_index, 1u);
	EXPECT_EQ_U64(sm.l2_index, 1u);
	EXPECT_TRUE(log.linear);
	EXPECT_EQ_U64(log.len, 32u + 96u);
	/* Head preserved intact; drop banner placed at start of ring; last byte matches i=149 */
	EXPECT_TRUE(memcmp(log_buf, "HEAD:0123456789\nABCDEFGHIJKLMNO!", 32u) == 0);
	EXPECT_TRUE(memcmp(log_buf + 32u, "\n\n[... log dropped", 18u) == 0);
	EXPECT_EQ_U64((uint8_t)log_buf[32u + 95u], (uint8_t)('a' + (149u % 26u)));

	/* Tail append after linearize works without clobbering head/ring */
	mtk_loader_log_puts(&log, "\nPANIC_TAIL");
	EXPECT_EQ_U64(log.len, 32u + 96u + 11u);

	/* Re-entry guard blocks second call */
	EXPECT_EQ_U64(
	    mtk_loader_return_prepare(&sm, MTK_LOADER_REASON_ORDERLY, 0ULL, 25ULL,
	        &wdt, &log, scratch, sizeof(scratch), true),
	    MTK_LR_STATE_READY_JUMP);
	EXPECT_TRUE(!wdt.swrst_triggered);

	/* No-stub + allow_swrst_fallback -> clean TOPRGU swrst (0x1209) */
	mtk_loader_return_sm_init(&sm, 0ULL, 0ULL, 0u);
	st = mtk_loader_return_prepare(&sm, MTK_LOADER_REASON_ORDERLY, 0ULL, 25ULL,
	    &wdt, NULL, NULL, 0u, true);
	EXPECT_EQ_U64(st, MTK_LR_STATE_SWRST_FALLBACK);
	EXPECT_TRUE(wdt.swrst_triggered);
	EXPECT_EQ_U64(hw.swrst_last, 0x1209u);
}

int
main(void)
{
	printf("Running MZ02 XNU ARMv8.0-A Core Logic Unit Tests...\n");
	RUN_TEST(test_board_profiles_and_timer);
	RUN_TEST(test_boot_args_precedence);
	RUN_TEST(test_mtk_uart_regshift_lk_baud_and_ring);
	RUN_TEST(test_gicv3_eoimode_and_sysirq_2bank);
	RUN_TEST(test_toprgu_wdt_state_machine);
	RUN_TEST(test_psci_fallback_and_10core_mpidr);
	RUN_TEST(test_loader_return_state_machine);
	printf("ALL PASS: %u test suites, %u assertions verified.\n", g_tests_run, g_assertions);
	return 0;
}

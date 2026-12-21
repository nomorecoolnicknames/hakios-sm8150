#!/usr/bin/env python3
"""
apply_mz02_xnu_armv80.py — 2-pass idempotent, lexical-brace-checked XNU-8796
ARMv8.0-A core patcher for Meizu PRO 7 (MT6757CD) & Meizu MX6 (MT6797).

Targets (XNU-8796 / i16-f12/tree):
  1. pexpert/pexpert/arm64/BCM2837.h      (MEIZU_MTK_ARMV80 -> __ARM_PAN_AVAILABLE__ 0, MTK_UART)
  2. pexpert/pexpert/arm64/board_config.h (MAX_CPUS=10/CLUSTERS=3 MX6, 8/2 PRO7)
  3. makedefs/MakeInc.def                 (MEIZU_MTK_ARMV80=1 -> no +pan, -mcpu=cortex-a53)
  4. pexpert/arm/pe_serial.c              (MTK_UART 8250_mtk reg-shift=2, opt-in boot-arg)
  5. osfmk/arm64/gic_v3_irq.c             (per-CPU EOImode=0 clear + 2-bank mtk_sysirq polarity)
  6. osfmk/arm64/psci_smp.c               (PSCI CPU_ON/AFFINITY_INFO 64->32 fallback, opt-in)
  7. bsd/conf/files                       (register bsd/dev/mtk_meizu_core.c)
  8. bsd/dev/mtk_meizu_core.c             (installed kernel wrapper module)
  9. bsd/dev/mtk_meizu_xnu_core_logic.h   (installed freestanding core logic header)

SAFETY:
  - Every hardware write is gated behind explicit opt-in boot-args (default 0).
  - Default BCM2837 builds (QEMU and Qualcomm vayu) remain 100% untouched.
  - Supports --check, --apply, --verify-applied.
  - Pass 1 and Pass 2 of --apply produce byte-for-byte identical SHA-256 hashes.
"""

import argparse
import hashlib
import os
import shutil
import sys
from pathlib import Path
from typing import Dict, List, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent

MARKER_BCM2837_PAN = "/* MZ02_MEIZU_MTK_ARMV80_PAN */"
MARKER_BCM2837_UART = "/* MZ02_MEIZU_MTK_UART */"
MARKER_BOARD_TOPO = "/* MZ02_MEIZU_MTK_TOPOLOGY */"
MARKER_MAKEINC = "# MZ02_MEIZU_MTK_ARMV80_FLAGS"
MARKER_PE_SERIAL_DRV = "/* MZ02_MTK_UART_DRIVER */"
MARKER_PE_SERIAL_INIT = "/* MZ02_MTK_UART_INIT */"
MARKER_GIC_DECL = "/* MZ02_MTK_GIC_SUPPORT */"
MARKER_GIC_EOI = "/* MZ02_MTK_GIC_EOIMODE */"
MARKER_GIC_INIT = "/* MZ02_MTK_GIC_INIT */"
MARKER_PSCI_DECL = "/* MZ02_MTK_PSCI_SMC32_DECL */"
MARKER_PSCI_INIT = "/* MZ02_MTK_PSCI_SMC32_INIT */"
MARKER_PSCI_CPUON = "/* MZ02_MTK_PSCI_CPUON */"
MARKER_PSCI_AFF1 = "/* MZ02_MTK_PSCI_AFF1 */"
MARKER_PSCI_AFF2 = "/* MZ02_MTK_PSCI_AFF2 */"
MARKER_BSD_FILES = "bsd/dev/mtk_meizu_core.c\tstandard"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def check_c_lexical_balance(text: str, label: str) -> Tuple[bool, str]:
    """
    Lexically strip C/C++ comments and string/char literals, then verify
    exact nesting balance of {}, (), and [] across the file.
    """
    n = len(text)
    i = 0
    line = 1
    stack: List[Tuple[str, int]] = []
    pairs = {"{": "}", "(": ")", "[": "]"}
    closers = {"}": "{", ")": "(", "]": "["}

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if ch == "\n":
            line += 1
            i += 1
            continue

        # Line comment
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue

        # Block comment
        if ch == "/" and nxt == "*":
            start_line = line
            i += 2
            closed = False
            while i + 1 < n:
                if text[i] == "\n":
                    line += 1
                if text[i] == "*" and text[i + 1] == "/":
                    i += 2
                    closed = True
                    break
                i += 1
            if not closed:
                return False, f"{label}:{start_line}: unterminated block comment"
            continue

        # String or character literal
        if ch in ('"', "'"):
            quote = ch
            start_line = line
            i += 1
            closed = False
            while i < n:
                c = text[i]
                if c == "\\":
                    if i + 1 < n and text[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if c == "\n":
                    break
                if c == quote:
                    i += 1
                    closed = True
                    break
                i += 1
            if not closed:
                return False, f"{label}:{start_line}: unterminated {quote} literal"
            continue

        if ch in pairs:
            stack.append((ch, line))
        elif ch in closers:
            if not stack or stack[-1][0] != closers[ch]:
                top = f"{stack[-1][0]}@{stack[-1][1]}" if stack else "EMPTY"
                return False, f"{label}:{line}: mismatched '{ch}' (stack top: {top})"
            stack.pop()
        i += 1

    if stack:
        top_ch, top_line = stack[-1]
        return False, f"{label}:{top_line}: unclosed '{top_ch}' ({len(stack)} open)"
    return True, "OK"


def apply_replace_once(
    text: str, marker: str, target: str, replacement: str, label: str
) -> Tuple[str, str]:
    """
    Idempotent exact single-occurrence replacement.
    Returns (new_text, status) where status in {"already", "patched"}.
    """
    if marker in text:
        return text, "already"
    count = text.count(target)
    if count == 0:
        raise RuntimeError(f"{label}: anchor not found for {marker}")
    if count > 1:
        raise RuntimeError(f"{label}: anchor matched {count} times (expected 1) for {marker}")
    return text.replace(target, replacement, 1), "patched"


# ---------------------------------------------------------------------------
# Patch definitions
# ---------------------------------------------------------------------------

PE_SERIAL_MTK_DRIVER = """#endif /* VMAPPLE_UART */

/* MZ02_MTK_UART_DRIVER */
#ifdef MTK_UART

static vm_offset_t mtk_uart0_base_vaddr = 0;

#define MTK_UART_RBR_THR_REG    (*(volatile uint32_t *)(mtk_uart0_base_vaddr + 0x00u))
#define MTK_UART_IER_REG        (*(volatile uint32_t *)(mtk_uart0_base_vaddr + 0x04u))
#define MTK_UART_LSR_REG        (*(volatile uint32_t *)(mtk_uart0_base_vaddr + 0x14u))
#define MTK_UART_LSR_DR_BIT     0x01u
#define MTK_UART_LSR_THRE_BIT   0x20u
#define MTK_UART_TX_POLL_LIMIT  100000u

static uint32_t mtk_uart_tx_poll_budget = 0;

static bool
mtk_uart_bootarg_enabled(void)
{
	const char *args = PE_boot_args();
	bool board_set = false, board_zero = false;
	bool uart_set = false, uart_zero = false;

	if (args == NULL) {
		return false;
	}
	while (*args != '\\0') {
		while (*args == ' ' || *args == '\\t') {
			args++;
		}
		if (strncmp(args, "meizu_mtk=0", 11) == 0 && (args[11] == '\\0' || args[11] == ' ' || args[11] == '\\t')) {
			board_zero = true;
		} else if ((strncmp(args, "meizu_mtk=1", 11) == 0 || strncmp(args, "meizu_mtk=2", 11) == 0) &&
		    (args[11] == '\\0' || args[11] == ' ' || args[11] == '\\t')) {
			board_set = true;
		} else if (strncmp(args, "mtk_uart=0", 10) == 0 && (args[10] == '\\0' || args[10] == ' ' || args[10] == '\\t')) {
			uart_zero = true;
		} else if (strncmp(args, "mtk_uart=1", 10) == 0 && (args[10] == '\\0' || args[10] == ' ' || args[10] == '\\t')) {
			uart_set = true;
		}
		while (*args != '\\0' && *args != ' ' && *args != '\\t') {
			args++;
		}
	}
	return board_set && !board_zero && uart_set && !uart_zero;
}

static unsigned int
mtk_uart_tr0(void)
{
	if (mtk_uart0_base_vaddr == 0) {
		return 1u;
	}
	if ((MTK_UART_LSR_REG & MTK_UART_LSR_THRE_BIT) != 0u) {
		mtk_uart_tx_poll_budget = 0;
		return 1u;
	}
	/* Bounded poll: never deadlock console if infra UART clock is gated. */
	if (++mtk_uart_tx_poll_budget >= MTK_UART_TX_POLL_LIMIT) {
		mtk_uart_tx_poll_budget = 0;
		return 1u;
	}
	return 0u;
}

static void
mtk_uart_td0(uint8_t c)
{
	if (mtk_uart0_base_vaddr != 0 && (MTK_UART_LSR_REG & MTK_UART_LSR_THRE_BIT) != 0u) {
		MTK_UART_RBR_THR_REG = (uint32_t)c;
	}
}

static unsigned int
mtk_uart_rr0(void)
{
	if (mtk_uart0_base_vaddr == 0) {
		return 0u;
	}
	return (MTK_UART_LSR_REG & MTK_UART_LSR_DR_BIT) != 0u ? 1u : 0u;
}

static uint8_t
mtk_uart_rd0(void)
{
	if (mtk_uart0_base_vaddr == 0) {
		return 0u;
	}
	return (uint8_t)(MTK_UART_RBR_THR_REG & 0xffu);
}

static void
mtk_uart_init(void)
{
	/* Preserve Preloader/LK baud rate, HIGHS, SAMPLE_COUNT and pinmux; mask IRQs only. */
	if (mtk_uart0_base_vaddr != 0) {
		MTK_UART_IER_REG = 0u;
	}
}

SECURITY_READ_ONLY_LATE(static struct pe_serial_functions) mtk_uart_serial_functions =
{
	.init = mtk_uart_init,
	.transmit_ready = mtk_uart_tr0,
	.transmit_data = mtk_uart_td0,
	.receive_ready = mtk_uart_rr0,
	.receive_data = mtk_uart_rd0,
	.device = SERIAL_UNKNOWN
};

#endif /* MTK_UART */"""

PE_SERIAL_MTK_INIT = """\tif (vmapple_uart0_base_vaddr != 0) {
\t\tregister_serial_functions(&vmapple_uart_serial_functions);
\t}
#endif /* VMAPPLE_UART */

/* MZ02_MTK_UART_INIT */
#ifdef MTK_UART
\tif (mtk_uart_bootarg_enabled()) {
\t\tuint64_t mtk_uart_pa = 0x11002000ULL;
\t\tuint64_t mtk_uart_sz = 0x1000ULL;
\t\tif (SecureDTFindEntry("name", "mtk-uart0", &entryP) == kSuccess &&
\t\t    SecureDTGetProperty(entryP, "reg", (void const **)&reg_prop, &prop_size) == kSuccess &&
\t\t    prop_size >= 2 * sizeof(uintptr_t)) {
\t\t\tmtk_uart_pa = (*reg_prop >= 0x01000000ULL) ? *reg_prop : (soc_base + *reg_prop);
\t\t\tmtk_uart_sz = *(reg_prop + 1);
\t\t}
\t\tmtk_uart0_base_vaddr = ml_io_map((vm_offset_t)mtk_uart_pa, (vm_size_t)mtk_uart_sz);
\t\tif (mtk_uart0_base_vaddr != 0) {
\t\t\tregister_serial_functions(&mtk_uart_serial_functions);
\t\t}
\t}
#endif /* MTK_UART */"""

GIC_DECL_BLOCK = """static uint32_t    gic_vtimer_intid = GIC_INTID_VTIMER_DEFAULT;
/* MZ02_MTK_GIC_SUPPORT */
static uint32_t    gic_mtk_eoimode_fix;
static uint32_t    gic_mtk_sysirq_enabled;
static vm_offset_t gic_mtk_intpol_b0;
static vm_offset_t gic_mtk_intpol_b1;
static uint32_t    gic_mtk_board_id;

#define GIC_MTK_ICC_CTLR_EOIMODE    (1ULL << 1)
#define GIC_MTK_PRO7_INTPOL0_PA     0x10200620ULL
#define GIC_MTK_PRO7_INTPOL1_PA     0x10200690ULL
#define GIC_MTK_MX6_INTPOL0_PA      0x10220620ULL
#define GIC_MTK_MX6_INTPOL1_PA      0x10220690ULL
#define GIC_MTK_INTPOL_BANK_SIZE    0x1000ULL
#define GIC_MTK_INTPOL_B0_WORDS     8u
#define GIC_MTK_INTPOL_B1_WORDS     4u

static void
gic_v3_mtk_parse_optin(void)
{
	const char *args = PE_boot_args();
	uint32_t board = 0;
	bool board_zero = false;
	bool eoi_set = false, eoi_zero = false;
	bool sys_set = false, sys_zero = false;

	if (args == NULL) {
		return;
	}
	while (*args != '\\0') {
		while (*args == ' ' || *args == '\\t') {
			args++;
		}
		if (strncmp(args, "meizu_mtk=0", 11) == 0 && (args[11] == '\\0' || args[11] == ' ' || args[11] == '\\t')) {
			board_zero = true;
		} else if (strncmp(args, "meizu_mtk=1", 11) == 0 && (args[11] == '\\0' || args[11] == ' ' || args[11] == '\\t')) {
			board = 1;
		} else if (strncmp(args, "meizu_mtk=2", 11) == 0 && (args[11] == '\\0' || args[11] == ' ' || args[11] == '\\t')) {
			board = 2;
		} else if (strncmp(args, "mtk_eoimode_fix=0", 17) == 0 && (args[17] == '\\0' || args[17] == ' ' || args[17] == '\\t')) {
			eoi_zero = true;
		} else if (strncmp(args, "mtk_eoimode_fix=1", 17) == 0 && (args[17] == '\\0' || args[17] == ' ' || args[17] == '\\t')) {
			eoi_set = true;
		} else if (strncmp(args, "mtk_sysirq=0", 12) == 0 && (args[12] == '\\0' || args[12] == ' ' || args[12] == '\\t')) {
			sys_zero = true;
		} else if (strncmp(args, "mtk_sysirq=1", 12) == 0 && (args[12] == '\\0' || args[12] == ' ' || args[12] == '\\t')) {
			sys_set = true;
		}
		while (*args != '\\0' && *args != ' ' && *args != '\\t') {
			args++;
		}
	}
	if (board_zero) {
		return;
	}
	gic_mtk_board_id = board;
	gic_mtk_eoimode_fix = (eoi_set && !eoi_zero) ? 1u : 0u;
	if (board != 0 && sys_set && !sys_zero) {
		uint64_t b0_pa = (board == 2) ? GIC_MTK_MX6_INTPOL0_PA : GIC_MTK_PRO7_INTPOL0_PA;
		uint64_t b1_pa = (board == 2) ? GIC_MTK_MX6_INTPOL1_PA : GIC_MTK_PRO7_INTPOL1_PA;

		gic_mtk_intpol_b0 = ml_io_map((vm_offset_t)b0_pa, (vm_size_t)GIC_MTK_INTPOL_BANK_SIZE);
		gic_mtk_intpol_b1 = ml_io_map((vm_offset_t)b1_pa, (vm_size_t)GIC_MTK_INTPOL_BANK_SIZE);
		if (gic_mtk_intpol_b0 != 0 && gic_mtk_intpol_b1 != 0) {
			gic_mtk_sysirq_enabled = 1u;
			kprintf("gic: mtk_sysirq enabled (board=%u, bank0=0x%llx, bank1=0x%llx)\\n",
			    board, (unsigned long long)b0_pa, (unsigned long long)b1_pa);
		}
	}
}

void gic_v3_mtk_sysirq_set_polarity(uint32_t intid, bool invert);
void
gic_v3_mtk_sysirq_set_polarity(uint32_t intid, bool invert)
{
	uint32_t hwirq, word, bit, val;
	vm_offset_t reg;

	if (!gic_mtk_sysirq_enabled || intid < GIC_INTID_SPI_MIN) {
		return;
	}
	hwirq = intid - GIC_INTID_SPI_MIN;
	word = hwirq >> 5;
	bit = hwirq & 31u;
	if (word < GIC_MTK_INTPOL_B0_WORDS) {
		reg = gic_mtk_intpol_b0 + (vm_offset_t)(word * 4u);
	} else if (word < (GIC_MTK_INTPOL_B0_WORDS + GIC_MTK_INTPOL_B1_WORDS) && gic_mtk_intpol_b1 != 0) {
		reg = gic_mtk_intpol_b1 + (vm_offset_t)((word - GIC_MTK_INTPOL_B0_WORDS) * 4u);
	} else {
		return;
	}
	val = *(volatile uint32_t *)reg;
	if (invert) {
		val |= (1u << bit);
	} else {
		val &= ~(1u << bit);
	}
	*(volatile uint32_t *)reg = val;
	__builtin_arm_dsb(DSB_SY);
}"""

GIC_EOI_BLOCK = """static void
gic_cpu_interface(void)
{
	/* MZ02_MTK_GIC_EOIMODE */
	if (gic_mtk_eoimode_fix != 0u) {
		uint64_t icc_ctlr = __builtin_arm_rsr64("ICC_CTLR_EL1");
		if ((icc_ctlr & GIC_MTK_ICC_CTLR_EOIMODE) != 0ULL) {
			__builtin_arm_wsr64("ICC_CTLR_EL1", icc_ctlr & ~GIC_MTK_ICC_CTLR_EOIMODE);
			__builtin_arm_isb(ISB_SY);
		}
	}
	__builtin_arm_wsr64("ICC_AP1R0_EL1", 0);"""

GIC_INIT_BLOCK = """\t\tif (PE_parse_boot_argn("vtimer_intid", &vtimer_intid, sizeof(vtimer_intid)) &&
\t\t    vtimer_intid >= 16 && vtimer_intid < GIC_INTID_SPI_MIN) {
\t\t\tgic_vtimer_intid = vtimer_intid;
\t\t}
\t\t/* MZ02_MTK_GIC_INIT */
\t\tgic_v3_mtk_parse_optin();"""

PSCI_DECL_BLOCK = """#define PSCI_AFFINITY_INFO      0xC4000004u
/* MZ02_MTK_PSCI_SMC32_DECL */
#define PSCI_CPU_ON_32          0x84000003u
#define PSCI_AFFINITY_INFO_32   0x84000004u
static uint32_t psci_mtk_smc32_optin;
static uint32_t psci_mtk_smc32_latched;"""

PSCI_HELPER_ANCHOR = """static const char *
psci_error(int64_t status)"""

PSCI_HELPER_BLOCK = """/* MZ02_MTK_PSCI_SMC32_HELPERS */
static int64_t
psci_call_cpu_on(uint64_t target_mpidr, uint64_t entry_pa, uint64_t context_id)
{
	int64_t ret;

	if (psci_mtk_smc32_optin && psci_mtk_smc32_latched) {
		if (entry_pa > 0xFFFFFFFFULL || context_id > 0xFFFFFFFFULL) {
			return -9; /* INVALID_ADDRESS */
		}
		return psci_call(PSCI_CPU_ON_32, target_mpidr & 0xFFFFFFFFULL, entry_pa, context_id);
	}
	ret = psci_call(PSCI_CPU_ON, target_mpidr, entry_pa, context_id);
	if (ret == -1 && psci_mtk_smc32_optin) {
		if (entry_pa > 0xFFFFFFFFULL || context_id > 0xFFFFFFFFULL) {
			return -9; /* INVALID_ADDRESS */
		}
		ret = psci_call(PSCI_CPU_ON_32, target_mpidr & 0xFFFFFFFFULL, entry_pa, context_id);
		if (ret != -1) {
			psci_mtk_smc32_latched = 1u;
		}
	}
	return ret;
}

static int64_t
psci_call_affinity_info(uint64_t target_mpidr, uint64_t lowest_level)
{
	int64_t ret;

	if (psci_mtk_smc32_optin && psci_mtk_smc32_latched) {
		return psci_call(PSCI_AFFINITY_INFO_32, target_mpidr & 0xFFFFFFFFULL,
		    lowest_level & 0xFFFFFFFFULL, 0);
	}
	ret = psci_call(PSCI_AFFINITY_INFO, target_mpidr, lowest_level, 0);
	if (ret == -1 && psci_mtk_smc32_optin) {
		ret = psci_call(PSCI_AFFINITY_INFO_32, target_mpidr & 0xFFFFFFFFULL,
		    lowest_level & 0xFFFFFFFFULL, 0);
		if (ret != -1) {
			psci_mtk_smc32_latched = 1u;
		}
	}
	return ret;
}

static void
psci_mtk_parse_smc32_optin(void)
{
	const char *args = PE_boot_args();
	bool board_zero = false, smc32_set = false, smc32_zero = false;

	if (args == NULL) {
		return;
	}
	while (*args != '\\0') {
		while (*args == ' ' || *args == '\\t') {
			args++;
		}
		if (strncmp(args, "meizu_mtk=0", 11) == 0 && (args[11] == '\\0' || args[11] == ' ' || args[11] == '\\t')) {
			board_zero = true;
		} else if (strncmp(args, "mtk_psci_smc32=0", 16) == 0 && (args[16] == '\\0' || args[16] == ' ' || args[16] == '\\t')) {
			smc32_zero = true;
		} else if (strncmp(args, "mtk_psci_smc32=1", 16) == 0 && (args[16] == '\\0' || args[16] == ' ' || args[16] == '\\t')) {
			smc32_set = true;
		}
		while (*args != '\\0' && *args != ' ' && *args != '\\t') {
			args++;
		}
	}
	if (!board_zero && smc32_set && !smc32_zero) {
		psci_mtk_smc32_optin = 1u;
		kprintf("psci: mtk_psci_smc32=1 enabled (64->32 fallback 0xC4000003->0x84000003)\\n");
	}
}

static const char *
psci_error(int64_t status)"""


def patch_tree(tree_root: Path, mode: str) -> Dict[str, str]:
    results: Dict[str, str] = {}

    # 1. BCM2837.h
    p = tree_root / "pexpert/pexpert/arm64/BCM2837.h"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        MARKER_BCM2837_PAN,
        "#define __ARM_PAN_AVAILABLE__     1",
        f"{MARKER_BCM2837_PAN}\n"
        "#if defined(MEIZU_MTK_ARMV80) && (MEIZU_MTK_ARMV80 != 0)\n"
        "#define __ARM_PAN_AVAILABLE__     0\n"
        "#else\n"
        "#define __ARM_PAN_AVAILABLE__     1\n"
        "#endif",
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        MARKER_BCM2837_UART,
        "#define VMAPPLE_UART                    /* PL011, as found on QEMU virt */",
        "#define VMAPPLE_UART                    /* PL011, as found on QEMU virt */\n"
        f"{MARKER_BCM2837_UART}\n"
        "#define MTK_UART                        /* 8250_mtk reg-shift=2, opt-in via meizu_mtk=1|2 mtk_uart=1 */",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "BCM2837.h")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already"):
        raise RuntimeError("BCM2837.h is not fully applied")
    results["pexpert/pexpert/arm64/BCM2837.h"] = "already" if (st1 == "already" and st2 == "already") else "patched"

    # 2. board_config.h
    p = tree_root / "pexpert/pexpert/arm64/board_config.h"
    orig = p.read_text(encoding="utf-8")
    cur, st = apply_replace_once(
        orig,
        MARKER_BOARD_TOPO,
        "#ifdef ARM64_BOARD_CONFIG_BCM2837\n"
        "#include <pexpert/arm64/BCM2837.h>\n\n"
        "#define MAX_L2_CLINE                   6\n"
        "#define MAX_CPUS                       8 /* the Raspberry Pi has four; the boards this runs on now have up to eight */\n"
        "#define MAX_CPU_CLUSTERS               1",
        "#ifdef ARM64_BOARD_CONFIG_BCM2837\n"
        "#include <pexpert/arm64/BCM2837.h>\n\n"
        "#define MAX_L2_CLINE                   6\n"
        f"{MARKER_BOARD_TOPO}\n"
        "#if defined(MEIZU_MTK_ARMV80_MX6)\n"
        "#define MAX_CPUS                       10 /* Meizu MX6 (MT6797): 4xA53 + 4xA53 + 2xA72 */\n"
        "#define MAX_CPU_CLUSTERS               3\n"
        "#define MAX_CPU_CLUSTER_PHY_ID         3\n"
        "#elif defined(MEIZU_MTK_ARMV80_PRO7)\n"
        "#define MAX_CPUS                       8  /* Meizu PRO 7 (MT6757CD): 4xA53 + 4xA53 */\n"
        "#define MAX_CPU_CLUSTERS               2\n"
        "#define MAX_CPU_CLUSTER_PHY_ID         2\n"
        "#else\n"
        "#define MAX_CPUS                       8 /* the Raspberry Pi has four; the boards this runs on now have up to eight */\n"
        "#define MAX_CPU_CLUSTERS               1\n"
        "#endif",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "board_config.h")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and st != "already":
        raise RuntimeError("board_config.h is not applied")
    results["pexpert/pexpert/arm64/board_config.h"] = st

    # 3. makedefs/MakeInc.def
    p = tree_root / "makedefs/MakeInc.def"
    orig = p.read_text(encoding="utf-8")
    cur, st = apply_replace_once(
        orig,
        MARKER_MAKEINC,
        "MACHINE_FLAGS_ARM64_BCM2837 = -DARM64_BOARD_CONFIG_BCM2837 -Xclang -target-feature -Xclang +pan",
        f"{MARKER_MAKEINC}\n"
        "ifeq ($(MEIZU_MTK_ARMV80),1)\n"
        "MACHINE_FLAGS_ARM64_BCM2837 = -DARM64_BOARD_CONFIG_BCM2837 -DMEIZU_MTK_ARMV80=1 -mcpu=cortex-a53\n"
        "ifeq ($(MEIZU_MTK_BOARD),mx6)\n"
        "MACHINE_FLAGS_ARM64_BCM2837 += -DMEIZU_MTK_ARMV80_MX6=1\n"
        "else\n"
        "MACHINE_FLAGS_ARM64_BCM2837 += -DMEIZU_MTK_ARMV80_PRO7=1\n"
        "endif\n"
        "else\n"
        "MACHINE_FLAGS_ARM64_BCM2837 = -DARM64_BOARD_CONFIG_BCM2837 -Xclang -target-feature -Xclang +pan\n"
        "endif",
        str(p),
    )
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and st != "already":
        raise RuntimeError("makedefs/MakeInc.def is not applied")
    results["makedefs/MakeInc.def"] = st

    # 4. pexpert/arm/pe_serial.c
    p = tree_root / "pexpert/arm/pe_serial.c"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        MARKER_PE_SERIAL_DRV,
        "\t.device = SERIAL_VMAPPLE_UART\n};\n\n#endif /* VMAPPLE_UART */",
        "\t.device = SERIAL_VMAPPLE_UART\n};\n\n" + PE_SERIAL_MTK_DRIVER,
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        MARKER_PE_SERIAL_INIT,
        "\tif (vmapple_uart0_base_vaddr != 0) {\n\t\tregister_serial_functions(&vmapple_uart_serial_functions);\n\t}\n#endif /* VMAPPLE_UART */",
        PE_SERIAL_MTK_INIT,
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "pe_serial.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already"):
        raise RuntimeError("pe_serial.c is not fully applied")
    results["pexpert/arm/pe_serial.c"] = "already" if (st1 == "already" and st2 == "already") else "patched"

    # 5. osfmk/arm64/gic_v3_irq.c
    p = tree_root / "osfmk/arm64/gic_v3_irq.c"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        MARKER_GIC_DECL,
        "static uint32_t    gic_vtimer_intid = GIC_INTID_VTIMER_DEFAULT;",
        GIC_DECL_BLOCK,
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        MARKER_GIC_EOI,
        'static void\ngic_cpu_interface(void)\n{\n\t__builtin_arm_wsr64("ICC_AP1R0_EL1", 0);',
        GIC_EOI_BLOCK,
        str(p),
    )
    cur, st3 = apply_replace_once(
        cur,
        MARKER_GIC_INIT,
        '\t\tif (PE_parse_boot_argn("vtimer_intid", &vtimer_intid, sizeof(vtimer_intid)) &&\n'
        '\t\t    vtimer_intid >= 16 && vtimer_intid < GIC_INTID_SPI_MIN) {\n'
        '\t\t\tgic_vtimer_intid = vtimer_intid;\n'
        '\t\t}',
        GIC_INIT_BLOCK,
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "gic_v3_irq.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already" or st3 != "already"):
        raise RuntimeError("gic_v3_irq.c is not fully applied")
    results["osfmk/arm64/gic_v3_irq.c"] = (
        "already" if (st1 == "already" and st2 == "already" and st3 == "already") else "patched"
    )

    # 6. osfmk/arm64/psci_smp.c
    p = tree_root / "osfmk/arm64/psci_smp.c"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        MARKER_PSCI_DECL,
        "#define PSCI_AFFINITY_INFO      0xC4000004u",
        PSCI_DECL_BLOCK,
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        "/* MZ02_MTK_PSCI_SMC32_HELPERS */",
        PSCI_HELPER_ANCHOR,
        PSCI_HELPER_BLOCK,
        str(p),
    )
    cur, st3 = apply_replace_once(
        cur,
        MARKER_PSCI_INIT,
        "\tpsci_idle_init();",
        f"\t{MARKER_PSCI_INIT}\n\tpsci_mtk_parse_smc32_optin();\n\tpsci_idle_init();",
        str(p),
    )
    cur, st4 = apply_replace_once(
        cur,
        MARKER_PSCI_CPUON,
        "\tstatus = psci_call(PSCI_CPU_ON, phys_id, entry, 0);",
        f"\t{MARKER_PSCI_CPUON}\n\tstatus = psci_call_cpu_on(phys_id, entry, 0);",
        str(p),
    )
    cur, st5 = apply_replace_once(
        cur,
        MARKER_PSCI_AFF1,
        "\t\t\t\tint64_t state = psci_call(PSCI_AFFINITY_INFO, cdp->cpu_phys_id, 0, 0);",
        f"\t\t\t\t{MARKER_PSCI_AFF1}\n\t\t\t\tint64_t state = psci_call_affinity_info(cdp->cpu_phys_id, 0);",
        str(p),
    )
    cur, st6 = apply_replace_once(
        cur,
        MARKER_PSCI_AFF2,
        "\t\t    psci_call(PSCI_AFFINITY_INFO, cdp->cpu_phys_id, 0, 0) != PSCI_AFFINITY_OFF) {",
        f"\t\t    /* MZ02_MTK_PSCI_AFF2 */ psci_call_affinity_info(cdp->cpu_phys_id, 0) != PSCI_AFFINITY_OFF) {{",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "psci_smp.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and any(s != "already" for s in (st1, st2, st3, st4, st5, st6)):
        raise RuntimeError("psci_smp.c is not fully applied")
    results["osfmk/arm64/psci_smp.c"] = (
        "already" if all(s == "already" for s in (st1, st2, st3, st4, st5, st6)) else "patched"
    )

    # 7. bsd/conf/files
    p = tree_root / "bsd/conf/files"
    orig = p.read_text(encoding="utf-8")
    cur, st = apply_replace_once(
        orig,
        MARKER_BSD_FILES,
        "bsd/dev/vayu_cell_net.c\tstandard",
        f"bsd/dev/vayu_cell_net.c\tstandard\n{MARKER_BSD_FILES}",
        str(p),
    )
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and st != "already":
        raise RuntimeError("bsd/conf/files is not applied")
    results["bsd/conf/files"] = st

    # 8 & 9. Install bsd/dev/mtk_meizu_core.c and bsd/dev/mtk_meizu_xnu_core_logic.h
    for fname in ("mtk_meizu_core.c", "mtk_meizu_xnu_core_logic.h"):
        src = SCRIPT_DIR / fname
        dst = tree_root / "bsd/dev" / fname
        if not src.exists():
            raise RuntimeError(f"Missing source deliverable: {src}")
        src_text = src.read_text(encoding="utf-8")
        ok, msg = check_c_lexical_balance(src_text, fname)
        if not ok:
            raise RuntimeError(f"Lexical check failed on deliverable {fname}: {msg}")
        src_hash = sha256_file(src)
        rel = f"bsd/dev/{fname}"
        if dst.exists() and sha256_file(dst) == src_hash:
            results[rel] = "already"
        else:
            if mode == "verify":
                raise RuntimeError(f"{rel} is missing or SHA-256 mismatch")
            if mode == "apply":
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(src, dst)
            results[rel] = "installed"

    return results


def main() -> int:
    ap = argparse.ArgumentParser(description="MZ02 XNU-8796 ARMv8.0-A Meizu MediaTek core patcher")
    ap.add_argument("--tree", required=True, help="Path to XNU-8796 shadow tree root")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--check", action="store_true", help="Dry-run anchor & balance check")
    g.add_argument("--apply", action="store_true", help="Apply patches idempotently")
    g.add_argument("--verify-applied", action="store_true", help="Verify all patches & lexical balance")
    ap.add_argument("--print-hashes", action="store_true", help="Print SHA-256 of all touched files")
    args = ap.parse_args()

    tree_root = Path(args.tree).resolve()
    if not tree_root.is_dir():
        print(f"ERROR: tree not found: {tree_root}", file=sys.stderr)
        return 2

    mode = "check" if args.check else ("apply" if args.apply else "verify")
    try:
        res = patch_tree(tree_root, mode)
    except Exception as exc:
        print(f"ERROR ({mode}): {exc}", file=sys.stderr)
        return 1

    for rel, st in res.items():
        line = f"[{mode.upper()}] {rel}: {st}"
        if args.print_hashes:
            fp = tree_root / rel
            if fp.exists():
                line += f"  sha256={sha256_file(fp)}"
        print(line)
    print(f"OK: {len(res)} targets processed in --{mode.replace('_', '-')} mode.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

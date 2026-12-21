#!/usr/bin/env python3
"""
apply_pro7_full_kernel.py — 2-pass idempotent, lexical-brace-checked Master
XNU-8796 Kernel Integration Patcher for Meizu PRO 7 (MT6757CD).

Chains MZ02 (ARMv8.0-A core: PAN=0, Cortex-A53, 8c/2cl, MTK UART, GICv3 EOImode
+ 2-bank sysirq, PSCI 64->32 fallback, TOPRGU core) AND installs/adapts ALL
Wave 1 PRO 7 kernel drivers (MZ04..MZ11) + unified PRO 7 registry + exact
opt-in XNU-8796 subsystem glue hooks!

Targets in XNU-8796 (`i16-f12/tree`):
  [MZ02 Core — chained from mz02_xnu_armv80_core/apply_mz02_xnu_armv80.py]
    1..9. BCM2837.h, board_config.h, MakeInc.def (+ -DMEIZU_MTK_BOARD_PRO7=1),
          pe_serial.c (+ mtk_uart_loader_log_putc), gic_v3_irq.c, psci_smp.c,
          bsd/conf/files, bsd/dev/mtk_meizu_core.c, bsd/dev/mtk_meizu_xnu_core_logic.h
  [PRO 7 Registry & Glue Header]
   10. bsd/dev/mtk_pro7_glue_shims.h
   11. bsd/dev/mtk_pro7_registry.c
  [MZ04..MZ11 Freestanding Logic Headers — copied verbatim, untouched]
   12..20. mtk_meizu_display_logic.h, mtk_usb_udc_logic.h, mtk_meizu_msdc_logic.h,
           mtk_meizu_i2c_pwrap_logic.h, mtk_meizu_audio_logic.h, mtk_mali_t880_logic.h,
           mtk_meizu_cam_logic.h, mtk_meizu_ccci_logic.h, mtk_meizu_connsys_btif_logic.h
  [MZ04..MZ11 Kernel Modules — installed & cleanly adapted to i16-f12 headers/sysctls]
   21..36. mtk_meizu_fb.c, mtk_pro7_rear_amoled.c, mtk_mtu3.c, mtk_musb.c,
           mtk_usbnet_bridge.c, mtk_meizu_emmc.c, mtk_meizu_i2c.c, mtk_meizu_touch.c,
           mtk_meizu_pwrap_batt.c, mtk_meizu_afe.c, mtk_cs43130_dac.c, mtk_mali_t880.c,
           mtk_meizu_camera.c, mtk_meizu_torch.c, mtk_meizu_ccci.c, mtk_meizu_btif_connsys.c
  [XNU-8796 Subsystem Glue Hooks — strictly opt-in, default=0 -> 0 MMIO]
   37. bsd/conf/files                        (register all 18 PRO 7 .c modules under standard)
   38. bsd/dev/vayu_usbnet.c                 (meizu_usb=1|2 -> mtk_usbnet_* dispatch)
   39. bsd/dev/hakios.input.c                (opt-in mtk_pro7_registry_bsd_input_hook)
   40. bsd/dev/hakios.audio.c                (opt-in mtk_pro7_registry_bsd_audio_hook)
   41. bsd/dev/hakios.image.c                (opt-in meizu_emmc active notice hook)
   42. bsd/kern/bsd_init.c                   (opt-in meizu_emmc_devfs() after devfs mount)
   43. iokit/bsddev/IOKitBSDInit.cpp         (opt-in meizu_emmc=2 -> meizu_emmc_root())
   44. iokit/Kernel/MiniIOMobileFramebuffer.cpp (opt-in meizu_fb=1|2 -> mtk_meizu_fb_*)
   45. iokit/Kernel/hakios.battery.cpp       (opt-in meizu_batt=1|2 backend property tag)
   46. osfmk/arm64/loader_return.c           (mtk_pro7_quiesce_all + optional MTK UART log mirror)

SAFETY:
  - ZERO `meizu_pro7_all` switch (one variable per run).
  - Default QEMU `-cpu cortex-a53` and Qualcomm `vayu` builds perform 0 PRO 7 MMIO writes.
  - Pass 1 and Pass 2 of `--apply` produce byte-for-byte identical SHA-256 hashes.
"""

import argparse
import hashlib
import importlib.util
import re
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_MZ_ROOT = Path("/home/vlad/brawl2/meizu-ios-work")
DEFAULT_P7_ROOT = SCRIPT_DIR.parent
DEFAULT_P7W3_ROOT = Path("/home/vlad/brawl2/meizu-pro7-wave3")
DEFAULT_P7W4_ROOT = Path("/home/vlad/brawl2/meizu-pro7-wave4")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def check_c_lexical_balance(text: str, label: str) -> Tuple[bool, str]:
    """Verify exact {}, (), [] lexical balance ignoring C/C++ comments and literals."""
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

        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue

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
    if marker in text:
        return text, "already"
    count = text.count(target)
    if count == 0:
        raise RuntimeError(f"{label}: anchor not found for {marker}")
    if count > 1:
        raise RuntimeError(f"{label}: anchor matched {count} times (expected 1) for {marker}")
    return text.replace(target, replacement, 1), "patched"


def install_text_file(
    dst: Path, content: str, label: str, mode: str, check_balance: bool = True
) -> str:
    if check_balance:
        ok, msg = check_c_lexical_balance(content, label)
        if not ok:
            raise RuntimeError(f"Lexical check failed on {label}: {msg}")
    data = content.encode("utf-8")
    want_hash = sha256_bytes(data)
    if dst.exists() and sha256_file(dst) == want_hash:
        return "already"
    if mode == "verify":
        raise RuntimeError(f"{label} is missing or SHA-256 mismatch")
    if mode == "apply":
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
    return "installed"


# ===========================================================================
# In-memory XNU-8796 (i16-f12) adaptations for Wave 1 kernel .c modules
# (Source files in meizu-ios-work/mz* are NEVER mutated!)
# ===========================================================================

def adapt_mtk_meizu_emmc(src: str) -> str:
    """
    1. Use SYSCTL_DECL(_kern_meizu) instead of SYSCTL_NODE so mtk_pro7_registry.c
       is the single owner of `kern.meizu` (zero duplicate symbol).
    2. Export `bool meizu_emmc_is_active(void)` for registry & hakios.image.c.
    """
    out = src
    old_node = 'SYSCTL_NODE(_kern, OID_AUTO, meizu, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "Meizu MTK platform drivers");'
    new_decl = (
        "/* P7_01_EMMC_ADAPT */\n"
        "bool\n"
        "meizu_emmc_is_active(void)\n"
        "{\n"
        "\treturn emmc_bmajor >= 0;\n"
        "}\n\n"
        "SYSCTL_DECL(_kern_meizu);"
    )
    out, _ = apply_replace_once(out, "/* P7_01_EMMC_ADAPT */", old_node, new_decl, "mtk_meizu_emmc.c")
    return out


def adapt_mtk_meizu_touch(src: str) -> str:
    """Adapt <sys/redwood_input.h> -> <sys/hakios.input.h> and direct hakios_touch_post()."""
    out = src
    out, _ = apply_replace_once(
        out,
        "/* P7_01_TOUCH_HDR */",
        "#include <sys/redwood_input.h>",
        "/* P7_01_TOUCH_HDR */\n#include <sys/hakios.input.h>",
        "mtk_meizu_touch.c",
    )
    out, _ = apply_replace_once(
        out,
        "/* P7_01_TOUCH_POST */",
        "#ifndef hakios_touch_post\n#define hakios_touch_post redwood_touch_post\n#endif",
        "/* P7_01_TOUCH_POST: hakios_touch_post() provided directly by <sys/hakios.input.h> */",
        "mtk_meizu_touch.c",
    )
    return out


def adapt_mtk_meizu_pwrap_batt(src: str) -> str:
    """Adapt <sys/redwood_input.h> -> <sys/hakios.input.h> and hakios_battery_state/report."""
    out = src
    out, _ = apply_replace_once(
        out,
        "/* P7_01_BATT_HDR */",
        "#include <sys/redwood_input.h>",
        "/* P7_01_BATT_HDR */\n#include <sys/hakios.input.h>",
        "mtk_meizu_pwrap_batt.c",
    )
    out, _ = apply_replace_once(
        out,
        "/* P7_01_BATT_POST */",
        "#ifndef hakios_touch_post\n#define hakios_touch_post redwood_touch_post\n#endif",
        "/* P7_01_BATT_POST: hakios_touch_post() provided directly by <sys/hakios.input.h> */",
        "mtk_meizu_pwrap_batt.c",
    )
    out, _ = apply_replace_once(
        out,
        "/* P7_01_BATT_STRUCT */",
        "struct redwood_battery_state rb;",
        "/* P7_01_BATT_STRUCT */\n\t\tstruct hakios_battery_state rb;",
        "mtk_meizu_pwrap_batt.c",
    )
    out, _ = apply_replace_once(
        out,
        "/* P7_01_BATT_REPORT */",
        "redwood_battery_report(&rb);",
        "/* P7_01_BATT_REPORT */\n\t\thakios_battery_report(&rb);",
        "mtk_meizu_pwrap_batt.c",
    )
    return out


def adapt_mtk_mali_t880(src: str) -> str:
    """Attach Mali sysctls under shared _kern_meizu instead of non-existent _kern_redwood."""
    out = src
    if "/* P7_01_MALI_SYSCTL */" not in out:
        if "SYSCTL_DECL(_kern_redwood);" not in out:
            raise RuntimeError("mtk_mali_t880.c: SYSCTL_DECL(_kern_redwood) anchor missing")
        out = out.replace(
            "SYSCTL_DECL(_kern_redwood);",
            "/* P7_01_MALI_SYSCTL */\nSYSCTL_DECL(_kern_meizu);",
            1,
        )
        out = out.replace("SYSCTL_UINT(_kern_redwood,", "SYSCTL_UINT(_kern_meizu,")
    return out


# ===========================================================================
# Exact Opt-In Glue Hook Patch Definitions
# ===========================================================================

def adapt_wave2_sysctl_node(src: str) -> str:
    """Replace standalone SYSCTL_NODE(_kern, OID_AUTO, meizu, ...) with SYSCTL_DECL(_kern_meizu);."""
    return re.sub(
        r"SYSCTL_NODE\s*\(\s*_kern\s*,\s*OID_AUTO\s*,\s*meizu\s*,[^;]*\);",
        "SYSCTL_DECL(_kern_meizu);",
        src,
        flags=re.S,
    )


BSD_FILES_BLOCK = """bsd/dev/mtk_meizu_core.c\tstandard
# P7_01_PRO7_KERNEL_MODULES
bsd/dev/mtk_pro7_registry.c\tstandard
bsd/dev/mtk_meizu_fb.c\tstandard
bsd/dev/mtk_pro7_rear_amoled.c\tstandard
bsd/dev/mtk_mtu3.c\tstandard
bsd/dev/mtk_musb.c\tstandard
bsd/dev/mtk_usbnet_bridge.c\tstandard
bsd/dev/mtk_meizu_emmc.c\tstandard
bsd/dev/mtk_meizu_i2c.c\tstandard
bsd/dev/mtk_meizu_touch.c\tstandard
bsd/dev/mtk_meizu_pwrap_batt.c\tstandard
bsd/dev/mtk_meizu_afe.c\tstandard
bsd/dev/mtk_cs43130_dac.c\tstandard
bsd/dev/mtk_mali_t880.c\tstandard
bsd/dev/mtk_meizu_camera.c\tstandard
bsd/dev/mtk_meizu_torch.c\tstandard
bsd/dev/mtk_meizu_ccci.c\tstandard
bsd/dev/mtk_meizu_btif_connsys.c\tstandard
bsd/dev/mtk_pro7_wifi.c\tstandard
bsd/dev/mtk_pro7_cpufreq_thermal.c\tstandard
bsd/dev/mtk_pro7_sensors.c\tstandard
bsd/dev/mtk_pro7_spi.c\tstandard
bsd/dev/mtk_pro7_mback_goodix.c\tstandard
bsd/dev/mtk_pro7_power_clk.c\tstandard
bsd/dev/mtk_mali_t880_iokit_glue.c\tstandard
bsd/dev/mtk_pro7_wifi_en0_bridge.c\tstandard
bsd/dev/mtk_pro7_bt_ios_bridge.c\tstandard
bsd/dev/mtk_pro7_modem_ios_bridge.c\tstandard
bsd/dev/mtk_pro7_audio_hal_bridge.c\tstandard
bsd/dev/mtk_pro7_display_vsync_pm.c\tstandard
bsd/dev/mtk_pro7_a53_sched_jetsam.c\tstandard
bsd/dev/mtk_pro7_vdec.c\tstandard
bsd/dev/mtk_pro7_venc.c\tstandard"""


def patch_makeinc_board_macro(tree_root: Path, mode: str) -> str:
    p = tree_root / "makedefs/MakeInc.def"
    orig = p.read_text(encoding="utf-8")
    cur, st = apply_replace_once(
        orig,
        "-DMEIZU_MTK_BOARD_PRO7=1",
        "MACHINE_FLAGS_ARM64_BCM2837 += -DMEIZU_MTK_ARMV80_PRO7=1",
        "MACHINE_FLAGS_ARM64_BCM2837 += -DMEIZU_MTK_ARMV80_PRO7=1 -DMEIZU_MTK_BOARD_PRO7=1",
        str(p),
    )
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and st != "already":
        raise RuntimeError("makedefs/MakeInc.def: MEIZU_MTK_BOARD_PRO7 not applied")
    return st


def patch_pe_serial_loader_putc(tree_root: Path, mode: str) -> str:
    """Expose opt-in mtk_uart_loader_log_putc(char) (0 MMIO when mtk_uart0_base_vaddr==0)."""
    p = tree_root / "pexpert/arm/pe_serial.c"
    orig = p.read_text(encoding="utf-8")
    anchor = "#endif /* MTK_UART */"
    replacement = (
        "/* P7_01_MTK_UART_LOADER_PUTC */\n"
        "void mtk_uart_loader_log_putc(char c);\n"
        "void\n"
        "mtk_uart_loader_log_putc(char c)\n"
        "{\n"
        "\tif (mtk_uart0_base_vaddr == 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (c == '\\n') {\n"
        "\t\tfor (uint32_t spins = 0; spins < 4096u && (MTK_UART_LSR_REG & MTK_UART_LSR_THRE_BIT) == 0u; spins++) {\n"
        "\t\t}\n"
        "\t\tif ((MTK_UART_LSR_REG & MTK_UART_LSR_THRE_BIT) != 0u) {\n"
        "\t\t\tMTK_UART_RBR_THR_REG = (uint32_t)'\\r';\n"
        "\t\t}\n"
        "\t}\n"
        "\tfor (uint32_t spins = 0; spins < 4096u && (MTK_UART_LSR_REG & MTK_UART_LSR_THRE_BIT) == 0u; spins++) {\n"
        "\t}\n"
        "\tif ((MTK_UART_LSR_REG & MTK_UART_LSR_THRE_BIT) != 0u) {\n"
        "\t\tMTK_UART_RBR_THR_REG = (uint32_t)(uint8_t)c;\n"
        "\t}\n"
        "}\n"
        "#else\n"
        "void mtk_uart_loader_log_putc(char c);\n"
        "void\n"
        "mtk_uart_loader_log_putc(char c)\n"
        "{\n"
        "\t(void)c;\n"
        "}\n"
        "#endif /* MTK_UART */"
    )
    # Match ONLY the first `#endif /* MTK_UART */` (driver section, right after mtk_uart_serial_functions)
    target = "\t.device = SERIAL_UNKNOWN\n};\n\n#endif /* MTK_UART */"
    repl = "\t.device = SERIAL_UNKNOWN\n};\n\n" + replacement
    cur, st = apply_replace_once(orig, "/* P7_01_MTK_UART_LOADER_PUTC */", target, repl, str(p))
    ok, msg = check_c_lexical_balance(cur, "pe_serial.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and st != "already":
        raise RuntimeError("pexpert/arm/pe_serial.c: P7_01_MTK_UART_LOADER_PUTC not applied")
    return st


def patch_vayu_usbnet(tree_root: Path, mode: str) -> str:
    p = tree_root / "bsd/dev/vayu_usbnet.c"
    orig = p.read_text(encoding="utf-8")
    cur = orig
    statuses: List[str] = []

    cur, s = apply_replace_once(
        cur,
        "/* P7_01_USBNET_INCL */",
        '#include <sys/vayu_usbnet.h>',
        '#include <sys/vayu_usbnet.h>\n/* P7_01_USBNET_INCL */\n#include "mtk_pro7_glue_shims.h"',
        str(p),
    )
    statuses.append(s)

    replacements = [
        (
            "/* P7_01_USBNET_LEVEL */",
            "uint32_t\nvayu_usbnet_level(void)\n{\n\treturn usb_level;\n}",
            "uint32_t\nvayu_usbnet_level(void)\n{\n\t/* P7_01_USBNET_LEVEL */\n\tif (mtk_usbnet_is_active()) { return 3u; }\n\treturn usb_level;\n}",
        ),
        (
            "/* P7_01_USBNET_EVENTS */",
            "uint64_t\nvayu_usbnet_events(void)\n{\n\treturn usb_events;\n}",
            "uint64_t\nvayu_usbnet_events(void)\n{\n\t/* P7_01_USBNET_EVENTS */\n\tif (mtk_usbnet_is_active()) { return mtk_usbnet_events(); }\n\treturn usb_events;\n}",
        ),
        (
            "/* P7_01_USBNET_RD */",
            "uint32_t\nvayu_usbnet_rd(vm_offset_t offset)\n{\n\treturn rd(dwc3, offset);\n}",
            "uint32_t\nvayu_usbnet_rd(vm_offset_t offset)\n{\n\t/* P7_01_USBNET_RD */\n\tif (mtk_usbnet_is_active()) { return mtk_usbnet_rd(offset); }\n\treturn rd(dwc3, offset);\n}",
        ),
        (
            "/* P7_01_USBNET_WR */",
            "void\nvayu_usbnet_wr(vm_offset_t offset, uint32_t value)\n{\n\t*(volatile uint32_t *)(dwc3 + offset) = value;\n}",
            "void\nvayu_usbnet_wr(vm_offset_t offset, uint32_t value)\n{\n\t/* P7_01_USBNET_WR */\n\tif (mtk_usbnet_is_active()) { mtk_usbnet_wr(offset, value); return; }\n\t*(volatile uint32_t *)(dwc3 + offset) = value;\n}",
        ),
        (
            "/* P7_01_USBNET_DMA_VA */",
            "vm_offset_t\nvayu_usbnet_dma_va(vm_offset_t offset)\n{\n\treturn usb_dma + offset;\n}",
            "vm_offset_t\nvayu_usbnet_dma_va(vm_offset_t offset)\n{\n\t/* P7_01_USBNET_DMA_VA */\n\tif (mtk_usbnet_is_active()) { return mtk_usbnet_dma_va(offset); }\n\treturn usb_dma + offset;\n}",
        ),
        (
            "/* P7_01_USBNET_DMA_PA */",
            "uint64_t\nvayu_usbnet_dma_pa(vm_offset_t offset)\n{\n\treturn usb_dma_pa + offset;\n}",
            "uint64_t\nvayu_usbnet_dma_pa(vm_offset_t offset)\n{\n\t/* P7_01_USBNET_DMA_PA */\n\tif (mtk_usbnet_is_active()) { return mtk_usbnet_dma_pa(offset); }\n\treturn usb_dma_pa + offset;\n}",
        ),
        (
            "/* P7_01_USBNET_TRB */",
            "void\nvayu_usbnet_trb(vm_offset_t trb, uint64_t buffer_pa, uint32_t size, uint32_t ctrl)\n{\n\tstruct vayu_usbnet_trb *entry = (struct vayu_usbnet_trb *)vayu_usbnet_dma_va(trb);",
            "void\nvayu_usbnet_trb(vm_offset_t trb, uint64_t buffer_pa, uint32_t size, uint32_t ctrl)\n{\n\t/* P7_01_USBNET_TRB */\n\tif (mtk_usbnet_is_active()) { mtk_usbnet_trb(trb, buffer_pa, size, ctrl); return; }\n\tstruct vayu_usbnet_trb *entry = (struct vayu_usbnet_trb *)vayu_usbnet_dma_va(trb);",
        ),
        (
            "/* P7_01_USBNET_EPCMD */",
            "int\nvayu_usbnet_ep_cmd_rsc(unsigned int phys, uint32_t cmd, uint32_t param0, uint32_t param1, uint32_t param2,\n    uint32_t *rsc)\n{\n\tint result;",
            "int\nvayu_usbnet_ep_cmd_rsc(unsigned int phys, uint32_t cmd, uint32_t param0, uint32_t param1, uint32_t param2,\n    uint32_t *rsc)\n{\n\t/* P7_01_USBNET_EPCMD */\n\tif (mtk_usbnet_is_active()) { return mtk_usbnet_ep_cmd_rsc(phys, cmd, param0, param1, param2, rsc); }\n\tint result;",
        ),
        (
            "/* P7_01_USBNET_EPCFG */",
            "int\nvayu_usbnet_ep_config(unsigned int phys, uint32_t type, uint32_t maxpacket, uint32_t fifo, uint32_t binterval,\n    bool xfer_in_progress, uint32_t action)\n{\n\tuint32_t param0, param1;",
            "int\nvayu_usbnet_ep_config(unsigned int phys, uint32_t type, uint32_t maxpacket, uint32_t fifo, uint32_t binterval,\n    bool xfer_in_progress, uint32_t action)\n{\n\t/* P7_01_USBNET_EPCFG */\n\tif (mtk_usbnet_is_active()) { return mtk_usbnet_ep_config(phys, type, maxpacket, fifo, binterval, xfer_in_progress, action); }\n\tuint32_t param0, param1;",
        ),
        (
            "/* P7_01_USBNET_SETUP_DONE */",
            "void\nvayu_usbnet_setup_done(void)\n{\n\tep0_setup_active = false;",
            "void\nvayu_usbnet_setup_done(void)\n{\n\t/* P7_01_USBNET_SETUP_DONE */\n\tif (mtk_usbnet_is_active()) { mtk_usbnet_setup_done(); return; }\n\tep0_setup_active = false;",
        ),
        (
            "/* P7_01_USBNET_SETUP_ARM */",
            "void\nvayu_usbnet_setup_arm(void)\n{\n\tuint64_t trb = vayu_usbnet_dma_pa(USB_DMA_EP0_TRB);",
            "void\nvayu_usbnet_setup_arm(void)\n{\n\t/* P7_01_USBNET_SETUP_ARM */\n\tif (mtk_usbnet_is_active()) { mtk_usbnet_setup_arm(); return; }\n\tuint64_t trb = vayu_usbnet_dma_pa(USB_DMA_EP0_TRB);",
        ),
        (
            "/* P7_01_USBNET_QUIESCE */",
            "void\nvayu_usbnet_quiesce(void)\n{\n\tunsigned int ms;",
            "void\nvayu_usbnet_quiesce(void)\n{\n\t/* P7_01_USBNET_QUIESCE */\n\tif (mtk_usbnet_is_active()) { mtk_usbnet_quiesce(); return; }\n\tunsigned int ms;",
        ),
        (
            "/* P7_01_USBNET_INIT */",
            "void\nvayu_usbnet_init(void)\n{\n\tthread_t thread;\n\tuint32_t level = 0, handover = 0;",
            "void\nvayu_usbnet_init(void)\n{\n\t/* P7_01_USBNET_INIT */\n\tif (mtk_usbnet_init()) {\n\t\tmtk_pro7_registry_mark_active(MTK_PRO7_SUBSYS_USB);\n\t\treturn;\n\t}\n\tthread_t thread;\n\tuint32_t level = 0, handover = 0;",
        ),
    ]
    for mk, tgt, rep in replacements:
        cur, s = apply_replace_once(cur, mk, tgt, rep, str(p))
        statuses.append(s)

    ok, msg = check_c_lexical_balance(cur, "vayu_usbnet.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and any(x != "already" for x in statuses):
        raise RuntimeError("bsd/dev/vayu_usbnet.c is not fully applied")
    return "already" if all(x == "already" for x in statuses) else "patched"


def patch_hakios_input(tree_root: Path, mode: str) -> str:
    p = tree_root / "bsd/dev/hakios.input.c"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        "/* P7_01_INPUT_INCL */",
        "#include <sys/hakios.input.h>",
        '#include <sys/hakios.input.h>\n/* P7_01_INPUT_INCL */\n#include "mtk_pro7_glue_shims.h"',
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        "/* P7_01_INPUT_HOOK */",
        "\thakios_adsp_init();\n\thakios_mpss_init();\n}",
        "\thakios_adsp_init();\n\thakios_mpss_init();\n\t/* P7_01_INPUT_HOOK */\n\tmtk_pro7_registry_bsd_input_hook();\n}",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "hakios.input.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already"):
        raise RuntimeError("bsd/dev/hakios.input.c is not fully applied")
    return "already" if (st1 == "already" and st2 == "already") else "patched"


def patch_hakios_audio(tree_root: Path, mode: str) -> str:
    p = tree_root / "bsd/dev/hakios.audio.c"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        "/* P7_01_AUDIO_INCL */",
        "#include <sys/hakios.audio.h>",
        '#include <sys/hakios.audio.h>\n/* P7_01_AUDIO_INCL */\n#include "mtk_pro7_glue_shims.h"',
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        "/* P7_01_AUDIO_HOOK */",
        "\thakios_torch_init();\n\thakios_camera_init();\n}",
        "\thakios_torch_init();\n\thakios_camera_init();\n\t/* P7_01_AUDIO_HOOK */\n\tmtk_pro7_registry_bsd_audio_hook();\n}",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "hakios.audio.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already"):
        raise RuntimeError("bsd/dev/hakios.audio.c is not fully applied")
    return "already" if (st1 == "already" and st2 == "already") else "patched"


def patch_hakios_image(tree_root: Path, mode: str) -> str:
    """Opt-in meizu_emmc=1 guard in hakios.image.c so fw_part never touches UFS when PRO 7 eMMC is active."""
    p = tree_root / "bsd/dev/hakios.image.c"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        "/* P7_01_IMAGE_DECL */",
        "static int fw_part = -1;",
        "static int fw_part = -1;\n/* P7_01_IMAGE_DECL */\nextern bool meizu_emmc_is_active(void);",
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        "/* P7_01_IMAGE_EMMC_GATE */",
        "\tif (!hakios_ufs_part(name, &v->index, &bytes)) {\n\t\treturn false;\n\t}",
        "\t/* P7_01_IMAGE_EMMC_GATE */\n"
        "\tif (meizu_emmc_is_active()) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tif (!hakios_ufs_part(name, &v->index, &bytes)) {\n"
        "\t\treturn false;\n"
        "\t}",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "hakios.image.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already"):
        raise RuntimeError("bsd/dev/hakios.image.c is not fully applied")
    return "already" if (st1 == "already" and st2 == "already") else "patched"


def patch_bsd_init(tree_root: Path, mode: str) -> str:
    p = tree_root / "bsd/kern/bsd_init.c"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        "/* P7_01_BSD_INIT_DECL */",
        "static void setconf(void);",
        "static void setconf(void);\n/* P7_01_BSD_INIT_DECL */\nextern void meizu_emmc_devfs(void);",
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        "/* P7_01_BSD_INIT_EMMC_DEVFS */",
        "\t\tdevfs_kernel_mount(mounthere);\n\t\thakios_input_init();           /* /dev/hakios-touch */",
        "\t\tdevfs_kernel_mount(mounthere);\n\t\t/* P7_01_BSD_INIT_EMMC_DEVFS */\n\t\tmeizu_emmc_devfs();            /* /dev/emmc0, /dev/remmc0 when meizu_emmc=1|2 */\n\t\thakios_input_init();           /* /dev/hakios-touch */",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "bsd_init.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already"):
        raise RuntimeError("bsd/kern/bsd_init.c is not fully applied")
    return "already" if (st1 == "already" and st2 == "already") else "patched"


def patch_iokit_bsd_init(tree_root: Path, mode: str) -> str:
    p = tree_root / "iokit/bsddev/IOKitBSDInit.cpp"
    orig = p.read_text(encoding="utf-8")
    cur, st1 = apply_replace_once(
        orig,
        "/* P7_01_EMMC_ROOT_DECL */",
        "extern int mdevgetrange(int devid, uint64_t *base, uint64_t *size);",
        "extern int mdevgetrange(int devid, uint64_t *base, uint64_t *size);\n"
        "/* P7_01_EMMC_ROOT_DECL */\n"
        "extern int meizu_emmc_root(dev_t *root);",
        str(p),
    )
    cur, st2 = apply_replace_once(
        cur,
        "/* P7_01_EMMC_ROOT_HOOK */",
        "//\n//\tNow check if we are trying to root on a memory device\n//",
        "/* P7_01_EMMC_ROOT_HOOK */\n"
        "\tuint32_t meizuEmmcMode = 0;\n"
        "\tif (PE_parse_boot_argn(\"meizu_emmc\", &meizuEmmcMode, sizeof(meizuEmmcMode)) && meizuEmmcMode >= 2) {\n"
        "\t\tOSSafeReleaseNULL(matching);\n"
        "\t\tif (meizu_emmc_root(root) != 0) {\n"
        "\t\t\tpanic(\"IOFindBSDRoot: meizu_emmc=%u, but target eMMC GPT partition could not be attached\", meizuEmmcMode);\n"
        "\t\t}\n"
        "\t\tstrlcpy(rootName, \"emmc0\", rootNameSize);\n"
        "\t\tIOLog(\"BSD root: %s, major %d, minor %d (Meizu MSDC0)\\n\", rootName, major(*root), minor(*root));\n"
        "\t\t*oflags = 0;\n"
        "\t\tgoto iofrootx;\n"
        "\t}\n\n"
        "//\n//\tNow check if we are trying to root on a memory device\n//",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "IOKitBSDInit.cpp")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and (st1 != "already" or st2 != "already"):
        raise RuntimeError("iokit/bsddev/IOKitBSDInit.cpp is not fully applied")
    return "already" if (st1 == "already" and st2 == "already") else "patched"


def patch_mini_iomobilefb(tree_root: Path, mode: str) -> str:
    p = tree_root / "iokit/Kernel/MiniIOMobileFramebuffer.cpp"
    orig = p.read_text(encoding="utf-8")

    decl_block = (
        'extern "C" { bool (*hakios_display_brightness)(uint32_t permille) = NULL; }\n'
        "/* P7_01_MEIZU_FB_DECL */\n"
        'extern "C" {\n'
        "int  mtk_meizu_fb_init(uint64_t fb_phys, uint32_t width, uint32_t height, uint32_t row_bytes, uint64_t vram_size);\n"
        "int  mtk_meizu_fb_present(uint32_t next_phys_addr);\n"
        "int  mtk_meizu_fb_set_backlight(uint8_t level_0_255);\n"
        "void mtk_pro7_registry_mark_active(uint32_t subsys_bit);\n"
        "uint64_t kvtophys(vm_offset_t va);\n"
        "}\n"
        "static bool gMeizuFbActive = false;\n"
        "static bool\n"
        "meizuFbBrightnessHook(uint32_t permille)\n"
        "{\n"
        "\tuint32_t clamped = permille > 1000u ? 1000u : permille;\n"
        "\tuint8_t level = (uint8_t)((clamped * 255u + 500u) / 1000u);\n"
        "\treturn mtk_meizu_fb_set_backlight(level) == 0;\n"
        "}"
    )
    cur, st1 = apply_replace_once(
        orig,
        "/* P7_01_MEIZU_FB_DECL */",
        'extern "C" { bool (*hakios_display_brightness)(uint32_t permille) = NULL; }',
        decl_block,
        str(p),
    )

    start_hook = (
        "\t/* P7_01_MEIZU_FB_START */\n"
        "\t{\n"
        "\t\tuint32_t mfb = 0, mbl = 0;\n"
        '\t\tif (PE_parse_boot_argn("meizu_fb", &mfb, sizeof(mfb)) && (mfb == 1u || mfb == 2u)) {\n'
        "\t\t\tuint64_t fbPa = kvtophys((vm_offset_t)fBase);\n"
        "\t\t\tuint64_t vramEst = (uint64_t)fRowBytes * (uint64_t)fPanelHeight * 2ULL;\n"
        "\t\t\tif (fbPa != 0ULL && mtk_meizu_fb_init(fbPa, fPanelWidth, fPanelHeight, fRowBytes, vramEst) == 0) {\n"
        "\t\t\t\tgMeizuFbActive = true;\n"
        "\t\t\t\tmtk_pro7_registry_mark_active(1u << 1);\n"
        '\t\t\t\tif (PE_parse_boot_argn("meizu_backlight", &mbl, sizeof(mbl)) && mbl != 0u && hakios_display_brightness == NULL) {\n'
        "\t\t\t\t\thakios_display_brightness = meizuFbBrightnessHook;\n"
        "\t\t\t\t}\n"
        '\t\t\t\tIOLog("MiniIOMobileFramebuffer: meizu_fb=%u armed (pa=%#llx %ux%u stride=%u bl=%u)\\n",\n'
        "\t\t\t\t    mfb, (unsigned long long)fbPa, fPanelWidth, fPanelHeight, fRowBytes, mbl);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        '\tsetProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");'
    )
    cur, st2 = apply_replace_once(
        cur,
        "/* P7_01_MEIZU_FB_START */",
        '\tsetProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");',
        start_hook,
        str(p),
    )

    present_hook = (
        "\t/* P7_01_MEIZU_FB_PRESENT */\n"
        "\tif (gMeizuFbActive) {\n"
        "\t\t(void)mtk_meizu_fb_present(0u);\n"
        "\t}\n"
        "\tdrawn = mach_absolute_time();"
    )
    cur, st3 = apply_replace_once(
        cur,
        "/* P7_01_MEIZU_FB_PRESENT */",
        "\tdrawn = mach_absolute_time();",
        present_hook,
        str(p),
    )

    ok, msg = check_c_lexical_balance(cur, "MiniIOMobileFramebuffer.cpp")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and any(x != "already" for x in (st1, st2, st3)):
        raise RuntimeError("iokit/Kernel/MiniIOMobileFramebuffer.cpp is not fully applied")
    return "already" if all(x == "already" for x in (st1, st2, st3)) else "patched"


def patch_hakios_battery_cpp(tree_root: Path, mode: str) -> str:
    p = tree_root / "iokit/Kernel/hakios.battery.cpp"
    orig = p.read_text(encoding="utf-8")
    cur, st = apply_replace_once(
        orig,
        "/* P7_01_MEIZU_BATT_TAG */",
        '\t\tmade->setName("HakiosBattery");',
        '\t\tmade->setName("HakiosBattery");\n'
        "\t\t/* P7_01_MEIZU_BATT_TAG */\n"
        "\t\t{\n"
        "\t\t\tuint32_t mbatt = 0;\n"
        '\t\t\tif (PE_parse_boot_argn("meizu_batt", &mbatt, sizeof(mbatt)) && mbatt != 0) {\n'
        '\t\t\t\tmade->setProperty("MeizuBatteryBackend", mbatt == 1 ? "PRO7-BQ27532-MT6355" : "MX6-BQ27532-BQ25892-MT6351");\n'
        "\t\t\t}\n"
        "\t\t}",
        str(p),
    )
    ok, msg = check_c_lexical_balance(cur, "hakios.battery.cpp")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and st != "already":
        raise RuntimeError("iokit/Kernel/hakios.battery.cpp is not applied")
    return st


def patch_loader_return(tree_root: Path, mode: str) -> str:
    """
    Adapt osfmk/arm64/loader_return.c from remotes/upstream/mtk:
      1. Opt-in MTK UART mirror in loader_log_putc() via mtk_uart_loader_log_putc()
         (0 MMIO when mtk_uart0_base_vaddr == 0).
      2. Call mtk_pro7_quiesce_all() in loader_return() (0 MMIO when meizu_mtk=0).
    """
    p = tree_root / "osfmk/arm64/loader_return.c"
    orig = p.read_text(encoding="utf-8")

    cur, st1 = apply_replace_once(
        orig,
        "/* P7_01_LOADER_RETURN_DECL */",
        "extern void hakios_battery_quiesce(void);       /* bsd/dev/hakios.battery.c: the charger's input limit back to UEFI's */",
        "extern void hakios_battery_quiesce(void);       /* bsd/dev/hakios.battery.c: the charger's input limit back to UEFI's */\n"
        "/* P7_01_LOADER_RETURN_DECL */\n"
        "extern void mtk_pro7_quiesce_all(void);         /* bsd/dev/mtk_pro7_registry.c: opt-in PRO 7 quiesce (0 MMIO when off) */\n"
        "extern void mtk_uart_loader_log_putc(char c);   /* pexpert/arm/pe_serial.c: opt-in MTK UART mirror (0 MMIO when off) */",
        str(p),
    )

    cur, st2 = apply_replace_once(
        cur,
        "/* P7_01_LOADER_UART_MIRROR */",
        "void\nloader_log_putc(char c)\n{\n\tuint64_t daif;\n\tbool locked = false;\n\n\tif (c == '\\r') {\n\t\treturn;\n\t}",
        "void\nloader_log_putc(char c)\n{\n\tuint64_t daif;\n\tbool locked = false;\n\n\tif (c == '\\r') {\n\t\treturn;\n\t}\n\t/* P7_01_LOADER_UART_MIRROR */\n\tmtk_uart_loader_log_putc(c);",
        str(p),
    )

    cur, st3 = apply_replace_once(
        cur,
        "/* P7_01_LOADER_PRO7_QUIESCE */",
        "\thakios_battery_quiesce();       /* the charger's input limit back to what UEFI left, if vayu_chg_enable=1 raised it */",
        "\thakios_battery_quiesce();       /* the charger's input limit back to what UEFI left, if vayu_chg_enable=1 raised it */\n"
        "\t/* P7_01_LOADER_PRO7_QUIESCE */\n"
        "\tmtk_pro7_quiesce_all();         /* Meizu PRO 7 opt-in subsystems (TOPRGU/USB/AFE); no-op when meizu_mtk=0 */",
        str(p),
    )

    ok, msg = check_c_lexical_balance(cur, "loader_return.c")
    if not ok:
        raise RuntimeError(f"Lexical check failed: {msg}")
    if mode == "apply" and cur != orig:
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify" and any(x != "already" for x in (st1, st2, st3)):
        raise RuntimeError("osfmk/arm64/loader_return.c is not fully applied")
    return "already" if all(x == "already" for x in (st1, st2, st3)) else "patched"


# ===========================================================================
# Master Orchestrator
# ===========================================================================

VERBATIM_LOGIC_HEADERS = [
    ("mz04_display_rear_amoled", "mtk_meizu_display_logic.h"),
    ("mz05_usb_mtu3_musb", "mtk_usb_udc_logic.h"),
    ("mz06_emmc_msdc", "mtk_meizu_msdc_logic.h"),
    ("mz07_i2c_touch_mback_pwrap", "mtk_meizu_i2c_pwrap_logic.h"),
    ("mz08_audio_afe_cs43130", "mtk_meizu_audio_logic.h"),
    ("mz09_mali_t880_panfrost", "mtk_mali_t880_logic.h"),
    ("mz10_camera_seninf_imx386", "mtk_meizu_cam_logic.h"),
    ("mz11_modem_ccci_connsys", "mtk_meizu_ccci_logic.h"),
    ("mz11_modem_ccci_connsys", "mtk_meizu_connsys_btif_logic.h"),
]

KERNEL_C_MODULES = [
    ("mz04_display_rear_amoled", "mtk_meizu_fb.c", None),
    ("mz04_display_rear_amoled", "mtk_pro7_rear_amoled.c", None),
    ("mz05_usb_mtu3_musb", "mtk_mtu3.c", None),
    ("mz05_usb_mtu3_musb", "mtk_musb.c", None),
    ("mz05_usb_mtu3_musb", "mtk_usbnet_bridge.c", None),
    ("mz06_emmc_msdc", "mtk_meizu_emmc.c", adapt_mtk_meizu_emmc),
    ("mz07_i2c_touch_mback_pwrap", "mtk_meizu_i2c.c", None),
    ("mz07_i2c_touch_mback_pwrap", "mtk_meizu_touch.c", adapt_mtk_meizu_touch),
    ("mz07_i2c_touch_mback_pwrap", "mtk_meizu_pwrap_batt.c", adapt_mtk_meizu_pwrap_batt),
    ("mz08_audio_afe_cs43130", "mtk_meizu_afe.c", None),
    ("mz08_audio_afe_cs43130", "mtk_cs43130_dac.c", None),
    ("mz09_mali_t880_panfrost", "mtk_mali_t880.c", adapt_mtk_mali_t880),
    ("mz10_camera_seninf_imx386", "mtk_meizu_camera.c", None),
    ("mz10_camera_seninf_imx386", "mtk_meizu_torch.c", None),
    ("mz11_modem_ccci_connsys", "mtk_meizu_ccci.c", None),
    ("mz11_modem_ccci_connsys", "mtk_meizu_btif_connsys.c", None),
]


WAVE2_LOGIC_HEADERS = [
    ("p7_02_pro7_wifi_mt6625l", "mtk_pro7_wifi_logic.h"),
    ("p7_03_pro7_cpufreq_thermal", "mtk_pro7_cpufreq_thermal_logic.h"),
    ("p7_04_pro7_sensors", "mtk_pro7_sensors_logic.h"),
    ("p7_06_pro7_spi_mback_tee", "mtk_pro7_spi_mback_logic.h"),
    ("p7_10_pro7_clks_pins_runbook", "mtk_pro7_clk_pin_defs.h"),
]

WAVE2_KERNEL_C_MODULES = [
    ("p7_02_pro7_wifi_mt6625l", "mtk_pro7_wifi.c", adapt_wave2_sysctl_node),
    ("p7_03_pro7_cpufreq_thermal", "mtk_pro7_cpufreq_thermal.c", adapt_wave2_sysctl_node),
    ("p7_04_pro7_sensors", "mtk_pro7_sensors.c", adapt_wave2_sysctl_node),
    ("p7_06_pro7_spi_mback_tee", "mtk_pro7_spi.c", None),
    ("p7_06_pro7_spi_mback_tee", "mtk_pro7_mback_goodix.c", adapt_wave2_sysctl_node),
]

WAVE3_LOGIC_HEADERS = [
    ("p7w3_01_power_clk_fix", "mtk_pro7_power_clk_logic.h", "bsd/dev"),
    ("p7w3_02_redwood_mali_iokit", "mtk_mali_t880_iokit_glue.h", "bsd/dev"),
    ("p7w3_02_redwood_mali_iokit", "mtk_mali_t880_iokit_glue.h", "iokit/Kernel"),
    ("p7w3_03_wifi_en0_bridge", "mtk_pro7_wifi_en0_bridge_logic.h", "bsd/dev"),
    ("p7w3_04_bt_airdrop_bridge", "mtk_pro7_bt_ios_bridge_logic.h", "bsd/dev"),
    ("p7w3_05_modem_calls_lte", "mtk_pro7_modem_ios_bridge_logic.h", "bsd/dev"),
    ("p7w3_07_audio_hal_cs43130", "mtk_pro7_audio_hal_bridge_logic.h", "bsd/dev"),
    ("p7w3_08_display_vsync_pm", "mtk_pro7_display_vsync_pm_logic.h", "bsd/dev"),
    ("p7w3_10_a53_fluency_jetsam", "mtk_pro7_a53_sched_jetsam_logic.h", "bsd/dev"),
]

WAVE3_KERNEL_MODULES = [
    ("p7w3_01_power_clk_fix", "mtk_pro7_power_clk.c", "bsd/dev"),
    ("p7w3_02_redwood_mali_iokit", "mtk_mali_t880_iokit_glue.c", "bsd/dev"),
    ("p7w3_02_redwood_mali_iokit", "RedwoodMali.cpp", "iokit/Kernel"),
    ("p7w3_03_wifi_en0_bridge", "mtk_pro7_wifi_en0_bridge.c", "bsd/dev"),
    ("p7w3_04_bt_airdrop_bridge", "mtk_pro7_bt_ios_bridge.c", "bsd/dev"),
    ("p7w3_05_modem_calls_lte", "mtk_pro7_modem_ios_bridge.c", "bsd/dev"),
    ("p7w3_07_audio_hal_cs43130", "mtk_pro7_audio_hal_bridge.c", "bsd/dev"),
    ("p7w3_08_display_vsync_pm", "mtk_pro7_display_vsync_pm.c", "bsd/dev"),
    ("p7w3_10_a53_fluency_jetsam", "mtk_pro7_a53_sched_jetsam.c", "bsd/dev"),
]

WAVE4_LOGIC_HEADERS = [
    ("p7w4_05_vcodec_silicon_audit", "mtk_pro7_vcodec_hw_defs.h", "bsd/dev"),
    ("p7w4_06_vdec_kernel", "mtk_pro7_vdec_logic.h", "bsd/dev"),
    ("p7w4_07_venc_kernel", "mtk_pro7_venc_logic.h", "bsd/dev"),
]

WAVE4_KERNEL_MODULES = [
    ("p7w4_06_vdec_kernel", "mtk_pro7_vdec.c", "bsd/dev"),
    ("p7w4_07_venc_kernel", "mtk_pro7_venc.c", "bsd/dev"),
]


def patch_iokit_conf_files(tree_root: Path, mode: str) -> str:
    p = tree_root / "iokit/conf/files"
    orig = p.read_text(encoding="utf-8")
    marker = "iokit/Kernel/RedwoodMali.cpp"
    if marker in orig:
        return "already"
    m = re.search(r"^iokit/Kernel/MiniAppleBiometric\.cpp[^\n]*$", orig, re.M)
    if not m:
        raise RuntimeError("iokit/conf/files: anchor MiniAppleBiometric.cpp missing")
    cur = orig[: m.end()] + "\niokit/Kernel/RedwoodMali.cpp\t\t\t\toptional iokitcpp" + orig[m.end() :]
    if mode == "apply":
        p.write_text(cur, encoding="utf-8")
    elif mode == "verify":
        raise RuntimeError("iokit/conf/files: RedwoodMali.cpp not registered")
    return "patched"


def load_mz02_module(mz_root: Path):
    mz02_script = mz_root / "mz02_xnu_armv80_core" / "apply_mz02_xnu_armv80.py"
    if not mz02_script.is_file():
        raise RuntimeError(f"MZ02 patcher not found: {mz02_script}")
    spec = importlib.util.spec_from_file_location("apply_mz02_xnu_armv80", mz02_script)
    mod = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(mod)
    return mod


def patch_full_tree(
    tree_root: Path,
    mz_root: Path,
    mode: str,
    p7_root: Optional[Path] = None,
    p7w3_root: Optional[Path] = None,
    p7w4_root: Optional[Path] = None,
) -> Dict[str, str]:
    results: Dict[str, str] = {}
    if p7_root is None:
        p7_root = DEFAULT_P7_ROOT
    if p7w3_root is None:
        p7w3_root = DEFAULT_P7W3_ROOT
    if p7w4_root is None:
        p7w4_root = DEFAULT_P7W4_ROOT

    # 1. Chain MZ02 core patcher
    mz02 = load_mz02_module(mz_root)
    mz02_res = mz02.patch_tree(tree_root, mode)
    for k, v in mz02_res.items():
        results[k] = v

    # 1b. Add -DMEIZU_MTK_BOARD_PRO7=1 alongside -DMEIZU_MTK_ARMV80_PRO7=1 in MakeInc.def
    if mode != "check" or "-DMEIZU_MTK_ARMV80_PRO7=1" in (tree_root / "makedefs/MakeInc.def").read_text(encoding="utf-8"):
        st = patch_makeinc_board_macro(tree_root, mode)
        if results.get("makedefs/MakeInc.def") == "already":
            results["makedefs/MakeInc.def"] = st
    else:
        # In --check on an unpatched tree, MZ02 didn't write MakeInc.def yet; anchor guaranteed by MZ02
        results["makedefs/MakeInc.def"] = "patched"

    # 1c. Add mtk_uart_loader_log_putc() to pe_serial.c (after MZ02 added MTK_UART block)
    pe_text = (tree_root / "pexpert/arm/pe_serial.c").read_text(encoding="utf-8")
    if mode != "check" or "#endif /* MTK_UART */" in pe_text:
        st = patch_pe_serial_loader_putc(tree_root, mode)
        if results.get("pexpert/arm/pe_serial.c") == "already":
            results["pexpert/arm/pe_serial.c"] = st

    # 2. Install PRO 7 unified registry & glue shims header from SCRIPT_DIR
    for fname in ("mtk_pro7_glue_shims.h", "mtk_pro7_registry.c"):
        src = SCRIPT_DIR / fname
        if not src.is_file():
            raise RuntimeError(f"Missing P7-01 deliverable: {src}")
        rel = f"bsd/dev/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, src.read_text(encoding="utf-8"), rel, mode, check_balance=True
        )

    # 3. Install all MZ04..MZ11 standalone freestanding logic headers verbatim
    for subdir, fname in VERBATIM_LOGIC_HEADERS:
        src = mz_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 1 logic header: {src}")
        rel = f"bsd/dev/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, src.read_text(encoding="utf-8"), rel, mode, check_balance=True
        )

    # 4. Install & adapt all MZ04..MZ11 kernel .c modules
    for subdir, fname, adapter in KERNEL_C_MODULES:
        src = mz_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 1 kernel module: {src}")
        content = src.read_text(encoding="utf-8")
        if adapter is not None:
            content = adapter(content)
        rel = f"bsd/dev/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, content, rel, mode, check_balance=True
        )

    # 4b. Install Wave 2 PRO 7 logic headers & kernel .c modules (P7-02/03/04/06/10)
    for subdir, fname in WAVE2_LOGIC_HEADERS:
        src = p7_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 2 logic header: {src}")
        rel = f"bsd/dev/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, src.read_text(encoding="utf-8"), rel, mode, check_balance=True
        )
    for subdir, fname, adapter in WAVE2_KERNEL_C_MODULES:
        src = p7_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 2 kernel module: {src}")
        content = src.read_text(encoding="utf-8")
        if adapter is not None:
            content = adapter(content)
        rel = f"bsd/dev/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, content, rel, mode, check_balance=True
        )

    # 4c. Install Wave 3 PRO 7 logic headers & kernel modules (P7W3-01/02/03/04/05/07/08/10 + RedwoodMali.cpp)
    for subdir, fname, dst_dir in WAVE3_LOGIC_HEADERS:
        src = p7w3_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 3 logic header: {src}")
        rel = f"{dst_dir}/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, src.read_text(encoding="utf-8"), rel, mode, check_balance=True
        )
    for subdir, fname, dst_dir in WAVE3_KERNEL_MODULES:
        src = p7w3_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 3 kernel module: {src}")
        rel = f"{dst_dir}/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, src.read_text(encoding="utf-8"), rel, mode, check_balance=True
        )
    results["iokit/conf/files"] = patch_iokit_conf_files(tree_root, mode)

    # 4d. Install Wave 4 PRO 7 Hardware Video Codec modules (P7W4-05/06/07: VDEC + VENC)
    for subdir, fname, dst_dir in WAVE4_LOGIC_HEADERS:
        src = p7w4_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 4 logic header: {src}")
        rel = f"{dst_dir}/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, src.read_text(encoding="utf-8"), rel, mode, check_balance=True
        )
    for subdir, fname, dst_dir in WAVE4_KERNEL_MODULES:
        src = p7w4_root / subdir / fname
        if not src.is_file():
            raise RuntimeError(f"Missing Wave 4 kernel module: {src}")
        rel = f"{dst_dir}/{fname}"
        results[rel] = install_text_file(
            tree_root / rel, src.read_text(encoding="utf-8"), rel, mode, check_balance=True
        )

    # 5. Register all 32 PRO 7 BSD .c modules in bsd/conf/files
    p_files = tree_root / "bsd/conf/files"
    orig_files = p_files.read_text(encoding="utf-8")
    if mode == "check" and "bsd/dev/mtk_meizu_core.c\tstandard" not in orig_files:
        # MZ02 hasn't written in --check mode; verify MZ02's anchor exists
        if "bsd/dev/vayu_cell_net.c\tstandard" not in orig_files:
            raise RuntimeError("bsd/conf/files: anchor vayu_cell_net.c missing")
        results["bsd/conf/files"] = "patched"
    else:
        cur_files, st_files = apply_replace_once(
            orig_files,
            "# P7_01_PRO7_KERNEL_MODULES",
            "bsd/dev/mtk_meizu_core.c\tstandard",
            BSD_FILES_BLOCK,
            str(p_files),
        )
        if mode == "apply" and cur_files != orig_files:
            p_files.write_text(cur_files, encoding="utf-8")
        elif mode == "verify" and st_files != "already":
            raise RuntimeError("bsd/conf/files: P7_01_PRO7_KERNEL_MODULES not applied")
        if results.get("bsd/conf/files") == "already":
            results["bsd/conf/files"] = st_files

    # 6. Apply exact opt-in subsystem glue hooks across XNU-8796
    results["bsd/dev/vayu_usbnet.c"] = patch_vayu_usbnet(tree_root, mode)
    results["bsd/dev/hakios.input.c"] = patch_hakios_input(tree_root, mode)
    results["bsd/dev/hakios.audio.c"] = patch_hakios_audio(tree_root, mode)
    results["bsd/dev/hakios.image.c"] = patch_hakios_image(tree_root, mode)
    results["bsd/kern/bsd_init.c"] = patch_bsd_init(tree_root, mode)
    results["iokit/bsddev/IOKitBSDInit.cpp"] = patch_iokit_bsd_init(tree_root, mode)
    results["iokit/Kernel/MiniIOMobileFramebuffer.cpp"] = patch_mini_iomobilefb(tree_root, mode)
    results["iokit/Kernel/hakios.battery.cpp"] = patch_hakios_battery_cpp(tree_root, mode)
    results["osfmk/arm64/loader_return.c"] = patch_loader_return(tree_root, mode)

    return results


def main() -> int:
    ap = argparse.ArgumentParser(
        description="P7-01 Unified Meizu PRO 7 (MT6757CD) XNU-8796 Master Kernel Patcher"
    )
    ap.add_argument("--tree", required=True, help="Path to XNU-8796 shadow tree root")
    ap.add_argument(
        "--mz-root",
        default=str(DEFAULT_MZ_ROOT),
        help="Root directory containing Wave 1 mz02..mz11 directories",
    )
    ap.add_argument(
        "--p7-root",
        default=str(DEFAULT_P7_ROOT),
        help="Root directory containing Wave 2 p7_02..p7_10 directories",
    )
    ap.add_argument(
        "--p7w3-root",
        default=str(DEFAULT_P7W3_ROOT),
        help="Root directory containing Wave 3 p7w3_01..p7w3_10 directories",
    )
    ap.add_argument(
        "--p7w4-root",
        default=str(DEFAULT_P7W4_ROOT),
        help="Root directory containing Wave 4 p7w4_01..p7w4_10 directories",
    )
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--check", action="store_true", help="Dry-run anchor & balance check")
    g.add_argument("--apply", action="store_true", help="Apply all patches idempotently")
    g.add_argument("--verify-applied", action="store_true", help="Verify all patches, markers & hashes")
    ap.add_argument("--print-hashes", action="store_true", help="Print SHA-256 of every target file")
    args = ap.parse_args()

    tree_root = Path(args.tree).resolve()
    mz_root = Path(args.mz_root).resolve()
    p7_root = Path(args.p7_root).resolve()
    p7w3_root = Path(args.p7w3_root).resolve()
    p7w4_root = Path(args.p7w4_root).resolve()
    if not tree_root.is_dir():
        print(f"ERROR: tree not found: {tree_root}", file=sys.stderr)
        return 2
    if not mz_root.is_dir():
        print(f"ERROR: mz-root not found: {mz_root}", file=sys.stderr)
        return 2
    if not p7_root.is_dir():
        print(f"ERROR: p7-root not found: {p7_root}", file=sys.stderr)
        return 2
    if not p7w3_root.is_dir():
        print(f"ERROR: p7w3-root not found: {p7w3_root}", file=sys.stderr)
        return 2
    if not p7w4_root.is_dir():
        print(f"ERROR: p7w4-root not found: {p7w4_root}", file=sys.stderr)
        return 2

    mode = "check" if args.check else ("apply" if args.apply else "verify")
    try:
        res = patch_full_tree(tree_root, mz_root, mode, p7_root=p7_root, p7w3_root=p7w3_root, p7w4_root=p7w4_root)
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

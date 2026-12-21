#!/usr/bin/env python3
"""
apply_f43_03_i27_kernel.py -- Idempotent XNU 12377 (iOS 27 / vayu-shared) kernel patcher
for Round f43-03: Camera (IMX582 + OV8856 + S5K3T2) + CSIPHY IRQ Diag + Lazy Ring + Audio call_mic_share.

Targets macbuild:~/hakios-build/vayu-shared/ (or a local scratch copy of bsd/{sys,dev}).
Changes:
  1. Installs bsd/sys/vayu_cam27_f43_logic.h (pure C11 freestanding state machines).
  2. Patches bsd/dev/vayu_camera.c:
     a) Includes <sys/vayu_cpufreq.h>, <sys/vayu_i27_cam_bio_f39.h>, <sys/vayu_cam27_f43_logic.h>.
     b) Wires OV8856 1-byte AE (vayu_cam_uw_fix=1), idle watchdog (vayu_cam_idle_ms=3000 + wrap guard +
        post-start & dev_write refresh + vayu_cpufreq_camera_hold) behind vayu_cam27_f39=1 (default 0).
     c) Reads and logs CSIPHY IRQ status registers (0x820/0x824/0x828) in show_paths().
     d) Makes cam_fake_ring_alloc() lazy on first open() behind vayu_cam27_lazy_ring=1 (or implied by
        vayu_cam27_f39=1) so vayu_cam27=1 wastes 0 MB at idle and never starves Metal / vayu_surface_pool.
  3. Patches bsd/dev/vayu_audio.c:
     - Ports vayu_call_mic_share=1 (default 0) from i16 f37/f39 so vayu_mic=1 pauses /dev/hakios-mic
       cleanly during q6voice calls instead of aborting vayu_voice, and resumes cleanly after hangup.

Usage:
  python3 apply_f43_03_i27_kernel.py --root /path/to/vayu-shared [--dry-run] [--check-idempotent]
"""

import argparse
import os
import sys
from pathlib import Path
from typing import Tuple

MARKER_CAM = "/* F43_03_I27_CAM_LAZY_UW_CSIPHY */"
MARKER_AUD = "/* F43_03_I27_CALL_MIC_SHARE */"

SCRIPT_DIR = Path(__file__).resolve().parent
LOGIC_HEADER = SCRIPT_DIR / "vayu_cam27_f43_logic.h"


def replace_once(src: str, old: str, new: str, label: str) -> str:
    count = src.count(old)
    if count == 0:
        raise RuntimeError(f"Anchor NOT FOUND for [{label}]:\n{old[:240]!r}")
    if count > 1:
        raise RuntimeError(f"Anchor AMBIGUOUS ({count} matches) for [{label}]:\n{old[:240]!r}")
    return src.replace(old, new, 1)


def patch_vayu_camera_c(src: str) -> Tuple[str, str]:
    if MARKER_CAM in src:
        return src, "ALREADY_APPLIED"

    # 1. Includes
    src = replace_once(
        src,
        "#include <sys/vayu_camera.h>",
        "#include <sys/vayu_camera.h>\n"
        f"{MARKER_CAM}\n"
        "#include <sys/vayu_cpufreq.h>\n"
        "#include <sys/vayu_i27_cam_bio_f39.h>\n"
        "#include <sys/vayu_cam27_f43_logic.h>",
        "vayu_camera.c includes",
    )

    # 2. Globals (note: g_imx582_ghold already exists at line 602 in vayu-shared!)
    src = replace_once(
        src,
        "static uint32_t g_uw_lanes;             /* vayu_cam_uw_lanes: 2 (the module's laneAssign 0x10) or 4 (the falsifier) */",
        "static uint32_t g_uw_lanes;             /* vayu_cam_uw_lanes: 2 (the module's laneAssign 0x10) or 4 (the falsifier) */\n"
        "static uint32_t g_cam27_f39;            /* vayu_cam27_f39=1: f43/f39 umbrella (uw_fix + idle_ms=3000 + lazy_ring) */\n"
        "static uint32_t g_uw_fix;               /* vayu_cam_uw_fix=1: OV8856 1-byte AE writes (0x3500..0x3502, 0x3508..0x3509) */\n"
        "static uint32_t g_cam_idle_ms = VAYU_CAM27_LEGACY_IDLE_MS; /* vayu_cam_idle_ms (3000 under vayu_cam27_f39=1) */\n"
        "static uint32_t g_cam27_lazy_ring;      /* vayu_cam27_lazy_ring=1 (or vayu_cam27_f39=1): allocate ring on first open() */\n"
        "static uint32_t g_cam27_csiphy_diag;    /* vayu_cam27_csiphy_diag=1 (or vayu_cam27_f39=1): CSIPHY IRQ logging */",
        "vayu_camera.c f43 globals",
    )

    # 3. Declare g_csiphy_va / g_csiphy_n before show_paths() and log CSIPHY IRQ 0x820/0x824/0x828
    old_show_paths = (
        "/* What the blocks say, in one line: the RX's packets, RDI 0's, the IFE's, the bus's and WM0's. */\n"
        "static void\n"
        "show_paths(const char *when)\n"
        "{\n"
        "\tprintf(\"vayu-camera: %s: CSID rx irq %#x, packets %u, ecc %#x, crc %u; RDI0 irq %#x status %#x, bytes %u/%u; \"\n"
        "\t    \"IFE irq %#x %#x, violation %#x; bus irq %#x %#x %#x, comp error %#x; WM0 status %#x %#x\\n\", when,\n"
        "\t    rd(g_csid_va + CSID_CSI2_RX_IRQ_STATUS), rd(g_csid_va + CSID_CSI2_RX_PKTS), rd(g_csid_va + CSID_CSI2_RX_ECC),\n"
        "\t    rd(g_csid_va + CSID_CSI2_RX_CRC), rd(g_csid_va + CSID_RDI0_IRQ_STATUS), rd(g_csid_va + CSID_RDI0_STATUS),\n"
        "\t    rd(g_csid_va + CSID_RDI0_BYTES_PING), rd(g_csid_va + CSID_RDI0_BYTES_PONG), rd(g_ife_va + IFE_IRQ_STATUS0),\n"
        "\t    rd(g_ife_va + IFE_IRQ_STATUS1), rd(g_ife_va + IFE_VIOLATION_STATUS), rd(g_ife_va + BUS_IRQ_STATUS0),\n"
        "\t    rd(g_ife_va + BUS_IRQ_STATUS1), rd(g_ife_va + BUS_IRQ_STATUS2), rd(g_ife_va + BUS_COMP_ERROR),\n"
        "\t    rd(g_ife_va + WM0_STATUS0), rd(g_ife_va + WM0_STATUS1));\n"
        "}"
    )
    new_show_paths = (
        "/* Forward-placed for show_paths() CSIPHY IRQ status readback (0x820/0x824/0x828). */\n"
        "static vm_offset_t g_csiphy_va;\n"
        "static unsigned g_csiphy_n;\n\n"
        "/* What the blocks say, in one line: the RX's packets, RDI 0's, the IFE's, the bus's, WM0's, and CSIPHY IRQ. */\n"
        "static void\n"
        "show_paths(const char *when)\n"
        "{\n"
        "\tprintf(\"vayu-camera: %s: CSID rx irq %#x, packets %u, ecc %#x, crc %u; RDI0 irq %#x status %#x, bytes %u/%u; \"\n"
        "\t    \"IFE irq %#x %#x, violation %#x; bus irq %#x %#x %#x, comp error %#x; WM0 status %#x %#x\\n\", when,\n"
        "\t    rd(g_csid_va + CSID_CSI2_RX_IRQ_STATUS), rd(g_csid_va + CSID_CSI2_RX_PKTS), rd(g_csid_va + CSID_CSI2_RX_ECC),\n"
        "\t    rd(g_csid_va + CSID_CSI2_RX_CRC), rd(g_csid_va + CSID_RDI0_IRQ_STATUS), rd(g_csid_va + CSID_RDI0_STATUS),\n"
        "\t    rd(g_csid_va + CSID_RDI0_BYTES_PING), rd(g_csid_va + CSID_RDI0_BYTES_PONG), rd(g_ife_va + IFE_IRQ_STATUS0),\n"
        "\t    rd(g_ife_va + IFE_IRQ_STATUS1), rd(g_ife_va + IFE_VIOLATION_STATUS), rd(g_ife_va + BUS_IRQ_STATUS0),\n"
        "\t    rd(g_ife_va + BUS_IRQ_STATUS1), rd(g_ife_va + BUS_IRQ_STATUS2), rd(g_ife_va + BUS_COMP_ERROR),\n"
        "\t    rd(g_ife_va + WM0_STATUS0), rd(g_ife_va + WM0_STATUS1));\n"
        "\tif (g_csiphy_va != 0 && g_csiphy_running) {\n"
        "\t\tstruct vayu_cam27_csiphy_irq cirq;\n"
        "\n"
        "\t\tcirq.s0 = rd(g_csiphy_va + VAYU_CSIPHY_IRQ_STATUS0);\n"
        "\t\tcirq.s1 = rd(g_csiphy_va + VAYU_CSIPHY_IRQ_STATUS1);\n"
        "\t\tcirq.s2 = rd(g_csiphy_va + VAYU_CSIPHY_IRQ_STATUS2);\n"
        "\t\tprintf(\"vayu-camera: %s: CSIPHY%u irq 0x820=%#x 0x824=%#x 0x828=%#x%s\\n\", when,\n"
        "\t\t    g_csiphy_n, cirq.s0, cirq.s1, cirq.s2, vayu_cam27_csiphy_irq_any(&cirq) ? \" (IRQ)\" : \"\");\n"
        "\t}\n"
        "}"
    )
    src = replace_once(src, old_show_paths, new_show_paths, "vayu_camera.c show_paths CSIPHY IRQ")

    # Remove duplicate static definitions of g_csiphy_va / g_csiphy_n at line ~4091
    src = replace_once(
        src,
        "static bool g_csiphy_mapped[4];\n"
        "static vm_offset_t g_csiphy_va;\n"
        "static unsigned g_csiphy_n;",
        "static bool g_csiphy_mapped[4];\n"
        "/* g_csiphy_va and g_csiphy_n declared above show_paths() */",
        "vayu_camera.c deduplicate g_csiphy_va/g_csiphy_n",
    )

    # 4. OV8856 1-byte AE in cam_stream_up()
    old_stream_uw = (
        "\tif (real && !full && cfg->fixed_exposure) {\n"
        "\t\t/*\n"
        "\t\t * The ultrawide: its mode block set 0x3501/0x3502 (the exposure) and 0x3508/0x3509 (the\n"
        "\t\t * gain) itself, addresses the other two sensors do not use. Writing the SMIA pair here\n"
        "\t\t * would land on registers the OV8856 uses for something else, so nothing is written and\n"
        "\t\t * the log says what the frames carry.\n"
        "\t\t */\n"
        "\t\tprintf(\"vayu-camera: %s: exposure and gain are the mode block's own (0x3501/0x3508): \"\n"
        "\t\t    \"no 0x0202/0x0204 write for this sensor\\n\", s->name);\n"
        "\t} else if (real && !full) {"
    )
    new_stream_uw = (
        "\tif (real && !full && cfg->fixed_exposure) {\n"
        "\t\tif (g_uw_fix != 0) {\n"
        "\t\t\tuint16_t tab_exp = 0, tab_gain = 0;\n"
        "\t\t\tuint32_t ov_lines = VAYU_OV8856_DEFAULT_LINES;\n"
        "\t\t\tuint32_t ov_gain = VAYU_OV8856_DEFAULT_GAIN;\n"
        "\t\t\tstruct vayu_i27_cam_i2c_op ov_ops[5];\n"
        "\t\t\tuint32_t ov_n;\n"
        "\t\t\tbool ok = true;\n"
        "\n"
        "\t\t\tif (cam_tab_reg16(&cam_tab[CAM_TAB_MODE], 0x3501, &tab_exp) && tab_exp != 0) {\n"
        "\t\t\t\tov_lines = (uint32_t)tab_exp / 16u;\n"
        "\t\t\t}\n"
        "\t\t\tif (cam_tab_reg16(&cam_tab[CAM_TAB_MODE], 0x3508, &tab_gain) && tab_gain != 0) {\n"
        "\t\t\t\tov_gain = (uint32_t)tab_gain;\n"
        "\t\t\t}\n"
        "\t\t\tvayu_cam27_f43_ov8856_clamp_ae(ov_lines, 1238u, ov_gain, 0x100u, 0x400u, &ov_lines, &ov_gain);\n"
        "\t\t\tov_n = vayu_i27_ov8856_build_ae_ops(ov_lines, ov_gain, ov_ops);\n"
        "\t\t\tfor (uint32_t oi = 0; oi < ov_n && ok; oi++) {\n"
        "\t\t\t\tok = cam_i2c_write_reg(&st->bus, s->addr7, ov_ops[oi].reg, 2, ov_ops[oi].val, ov_ops[oi].width);\n"
        "\t\t\t}\n"
        "\t\t\tprintf(\"vayu-camera: %s: vayu_cam_uw_fix=1: 1-byte AE 0x3500..0x3502 (%u lines) 0x3508..0x3509 (%#x): %s\\n\",\n"
        "\t\t\t    s->name, ov_lines, ov_gain, ok ? \"acknowledged\" : \"NOT ACKNOWLEDGED\");\n"
        "\t\t\tif (!ok) {\n"
        "\t\t\t\treturn false;\n"
        "\t\t\t}\n"
        "\t\t} else {\n"
        "\t\t\tprintf(\"vayu-camera: %s: exposure and gain are the mode block's own (0x3501/0x3508): \"\n"
        "\t\t\t    \"no 0x0202/0x0204 write for this sensor\\n\", s->name);\n"
        "\t\t}\n"
        "\t} else if (real && !full) {"
    )
    src = replace_once(src, old_stream_uw, new_stream_uw, "vayu_camera.c cam_stream_up OV8856 1-byte AE")

    # 5. OV8856 1-byte AE in cam_real_ae()
    src = replace_once(
        src,
        "\tif (cfg->fixed_exposure) {\n"
        "\t\t/* (the OV8856's exposure and gain are its mode block's: see cam_stream_up()) */",
        "\tif (cfg->fixed_exposure && g_uw_fix == 0) {\n"
        "\t\t/* (the OV8856's exposure and gain are its mode block's unless vayu_cam_uw_fix=1) */",
        "vayu_camera.c cam_real_ae OV8856 gate",
    )

    old_ae_write = (
        "\tcode = cam_real_gain_code(cfg, s, gain);\n"
        "\t{\n"
        "\t\tbool ghold = g_imx582_ghold != 0 && cfg == &cam_streams[0];\n"
        "\n"
        "\t\t/* (vayu_cam_imx582_ghold=1: 0x0104 holds the bank, so both are taken at the next frame start) */\n"
        "\t\tok = !ghold || cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0104, 1, 1, 1);\n"
        "\t\tok = ok && cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0202, 2, (uint16_t)lines, 2) &&\n"
        "\t\t    cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0204, 2, (uint16_t)code, 2);\n"
        "\t\tif (ghold) {\n"
        "\t\t\tok = cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0104, 1, 0, 1) && ok;\n"
        "\t\t}\n"
        "\t}"
    )
    new_ae_write = (
        "\tif (cfg->fixed_exposure && g_uw_fix != 0) {\n"
        "\t\tstruct vayu_i27_cam_i2c_op ov_ops[5];\n"
        "\t\tuint32_t ov_n = vayu_i27_ov8856_build_ae_ops(lines, gain, ov_ops);\n"
        "\n"
        "\t\tcode = gain;\n"
        "\t\tok = true;\n"
        "\t\tfor (uint32_t oi = 0; oi < ov_n && ok; oi++) {\n"
        "\t\t\tok = cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7,\n"
        "\t\t\t    ov_ops[oi].reg, 2, ov_ops[oi].val, ov_ops[oi].width);\n"
        "\t\t}\n"
        "\t} else {\n"
        "\t\tbool ghold = g_imx582_ghold != 0 && cfg == &cam_streams[0];\n"
        "\n"
        "\t\tcode = cam_real_gain_code(cfg, s, gain);\n"
        "\t\t/* (vayu_cam_imx582_ghold=1: 0x0104 holds the bank, so both are taken at the next frame start) */\n"
        "\t\tok = !ghold || cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0104, 1, 1, 1);\n"
        "\t\tok = ok && cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0202, 2, (uint16_t)lines, 2) &&\n"
        "\t\t    cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0204, 2, (uint16_t)code, 2);\n"
        "\t\tif (ghold) {\n"
        "\t\t\tok = cam_i2c_write_reg(&cam_real_stream.bus, cam_real_stream.s->addr7, 0x0104, 1, 0, 1) && ok;\n"
        "\t\t}\n"
        "\t}"
    )
    src = replace_once(src, old_ae_write, new_ae_write, "vayu_camera.c cam_real_ae OV8856 1-byte write")

    # 6. cam_session(): cpufreq hold + post-start idle refresh + wrap-safe idle watchdog
    old_session_start = (
        "\tif (!src->start(s, lines, gain, frame_lines)) {\n"
        "\t\tfailed = true;\n"
        "\t\tcam_fake_failed_why = \"the bring-up failed\";\n"
        "\t} else {\n"
        "\t\t/* f38-i27: post-start idle reset */\n"
        "\t\tuint32_t _f38 = 0, _cif = 0;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38));\n"
        "\t\t_cif = (_f38 != 0) ? 1u : 0u;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_cam_start_idle_fix\", &_cif, sizeof(_cif));\n"
        "\t\tif (_cif != 0) {\n"
        "\t\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\t\tcam_fake_last_read = cam_fake_ms();\n"
        "\t\t\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\t\t}\n"
        "\t}\n"
        "\n"
        "\twhile (!failed && cam_fake_open && cam_fake_switch_to == 0 && !cam_fake_broken) {\n"
        "\t\tstruct cam_frame_out out;\n"
        "\t\tint p = -1, rc;\n"
        "\n"
        "\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\tif (cam_fake_ms() - cam_fake_last_read > CAM_FAKE_IDLE_MS) {"
    )
    new_session_start = (
        "\tbool f43_hold = (g_cam27_f39 != 0);\n"
        "\tif (f43_hold) {\n"
        "\t\tvayu_cpufreq_camera_hold(true);\n"
        "\t}\n"
        "\tif (!src->start(s, lines, gain, frame_lines)) {\n"
        "\t\tfailed = true;\n"
        "\t\tcam_fake_failed_why = \"the bring-up failed\";\n"
        "\t} else {\n"
        "\t\t/* f38/f43-i27: post-start idle reset (refresh after slow sensor/pipeline bring-up) */\n"
        "\t\tuint32_t _f38 = 0, _cif = 0;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38));\n"
        "\t\t_cif = (_f38 != 0 || g_cam27_f39 != 0) ? 1u : 0u;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_cam_start_idle_fix\", &_cif, sizeof(_cif));\n"
        "\t\tif (_cif != 0) {\n"
        "\t\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\t\tcam_fake_last_read = cam_fake_ms();\n"
        "\t\t\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\t\t}\n"
        "\t}\n"
        "\n"
        "\twhile (!failed && cam_fake_open && cam_fake_switch_to == 0 && !cam_fake_broken) {\n"
        "\t\tstruct cam_frame_out out;\n"
        "\t\tint p = -1, rc;\n"
        "\n"
        "\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\tif (vayu_i27_cam_idle_expired(cam_fake_ms(), cam_fake_last_read, g_cam_idle_ms)) {"
    )
    src = replace_once(src, old_session_start, new_session_start, "vayu_camera.c cam_session start/idle")

    src = replace_once(
        src,
        "\tsrc->stop();\n"
        "\tlck_mtx_lock(&cam_fake_lock);\n"
        "\tcam_fake_streaming = false;",
        "\tsrc->stop();\n"
        "\tif (f43_hold) {\n"
        "\t\tvayu_cpufreq_camera_hold(false);\n"
        "\t}\n"
        "\tlck_mtx_lock(&cam_fake_lock);\n"
        "\tcam_fake_streaming = false;",
        "vayu_camera.c cam_session stop cpufreq hold release",
    )

    # 7. Lazy ring helpers + cam_fake_dev_open() on-demand ring allocation (0 MB at idle)
    old_dev_open = (
        "static int\n"
        "cam_fake_dev_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)\n"
        "{\n"
        "\tlck_mtx_lock(&cam_fake_lock);\n"
        "\tif (cam_fake_broken) {\n"
        "\t\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\t\treturn EIO;\n"
        "\t}\n"
        "\tcam_fake_opens++;\n"
        "\tcam_fake_open = true;\n"
        "\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\treturn 0;\n"
        "}"
    )
    new_dev_open = (
        "static struct vayu_cam27_lazy_ring g_cam27_ring_sm;\n"
        "static const struct cam_abi_sensor *g_cam27_ring_rows;\n"
        "static unsigned g_cam27_ring_row_count;\n"
        "static const char *g_cam27_ring_step;\n\n"
        "static bool\n"
        "cam_fake_ring_defer(const struct cam_abi_sensor *rows, unsigned count, const char *step)\n"
        "{\n"
        "\tuint32_t largest = 0;\n"
        "\n"
        "\tfor (unsigned i = 0; i < count; i++) {\n"
        "\t\tuint32_t bytes = RAW10_STRIDE(rows[i].width) * rows[i].height;\n"
        "\n"
        "\t\tlargest = bytes > largest ? bytes : largest;\n"
        "\t}\n"
        "\tif (!vayu_cam27_lazy_ring_init(&g_cam27_ring_sm, true, CAM_FAKE_RING, largest, PAGE_SIZE)) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tg_cam27_ring_rows = rows;\n"
        "\tg_cam27_ring_row_count = count;\n"
        "\tg_cam27_ring_step = step;\n"
        "\tprintf(\"vayu-camera: %s: lazy ring deferred (0 KB resident at idle; %llu KB on first open())\\n\",\n"
        "\t    step, (unsigned long long)(g_cam27_ring_sm.ring_bytes >> 10));\n"
        "\treturn true;\n"
        "}\n\n"
        "static bool\n"
        "cam_fake_ring_ensure_open(void)\n"
        "{\n"
        "\tfor (;;) {\n"
        "\t\tif (cam_fake_ring != 0 && vayu_cam27_lazy_ring_is_ready(&g_cam27_ring_sm)) {\n"
        "\t\t\treturn true;\n"
        "\t\t}\n"
        "\t\tif (g_cam27_ring_sm.state == VAYU_CAM_RING_ALLOCATING) {\n"
        "\t\t\t(void)msleep(&g_cam27_ring_sm, &cam_fake_lock, PZERO, \"vayu-cam-ring\", NULL);\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n"
        "\t\tif (g_cam27_ring_rows == NULL || g_cam27_ring_row_count == 0) {\n"
        "\t\t\treturn false;\n"
        "\t\t}\n"
        "\t\tif (vayu_cam27_lazy_ring_begin_alloc(&g_cam27_ring_sm)) {\n"
        "\t\t\tconst struct cam_abi_sensor *rows = g_cam27_ring_rows;\n"
        "\t\t\tunsigned count = g_cam27_ring_row_count;\n"
        "\t\t\tconst char *step = g_cam27_ring_step ? g_cam27_ring_step : \"step 6\";\n"
        "\t\t\tbool ok;\n"
        "\n"
        "\t\t\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\t\t\tok = cam_fake_ring_alloc(rows, count, step);\n"
        "\t\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\t\tvayu_cam27_lazy_ring_finish_alloc(&g_cam27_ring_sm, ok);\n"
        "\t\t\twakeup(&g_cam27_ring_sm);\n"
        "\t\t\treturn ok;\n"
        "\t\t}\n"
        "\t\treturn false;\n"
        "\t}\n"
        "}\n\n"
        "static int\n"
        "cam_fake_dev_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)\n"
        "{\n"
        "\tlck_mtx_lock(&cam_fake_lock);\n"
        "\tif (cam_fake_broken) {\n"
        "\t\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\t\treturn EIO;\n"
        "\t}\n"
        "\tif (g_cam27_lazy_ring != 0 && cam_fake_ring == 0) {\n"
        "\t\tif (!cam_fake_ring_ensure_open()) {\n"
        "\t\t\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\t\t\treturn ENOMEM;\n"
        "\t\t}\n"
        "\t}\n"
        "\tvayu_cam27_lazy_ring_record_open(&g_cam27_ring_sm);\n"
        "\tcam_fake_opens++;\n"
        "\tcam_fake_open = true;\n"
        "\tif (g_cam27_f39 != 0) {\n"
        "\t\tcam_fake_last_read = cam_fake_ms();\n"
        "\t}\n"
        "\tlck_mtx_unlock(&cam_fake_lock);\n"
        "\treturn 0;\n"
        "}"
    )
    src = replace_once(src, old_dev_open, new_dev_open, "vayu_camera.c lazy ring + cam_fake_dev_open")

    # 8. Defense-in-depth ring check in cam_fake_dev_read()
    src = replace_once(
        src,
        "\tif (cam_fake_broken || cam_fake_now == NULL) {",
        "\tif (cam_fake_broken || cam_fake_now == NULL || cam_fake_ring == 0) {",
        "vayu_camera.c cam_fake_dev_read ring guard",
    )

    # 9. Activity refresh in cam_fake_dev_write() on SENSOR and FOCUS commands
    src = replace_once(
        src,
        "\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\t/* (every sensor command is a switch, as before: the latest one wins) */\n"
        "\t\tcam_fake_switch_to = CAM_SWITCH(c.a, mode);\n"
        "\t\tlck_mtx_unlock(&cam_fake_lock);",
        "\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\t/* (every sensor command is a switch, as before: the latest one wins) */\n"
        "\t\tcam_fake_switch_to = CAM_SWITCH(c.a, mode);\n"
        "\t\tif (g_cam27_f39 != 0) {\n"
        "\t\t\tcam_fake_last_read = cam_fake_ms();\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&cam_fake_lock);",
        "vayu_camera.c cam_fake_dev_write SENSOR refresh",
    )
    src = replace_once(
        src,
        "\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\tcam_af_ask.pos = c.a;\n"
        "\t\tcam_af_ask.pending = true;\n"
        "\t\tlck_mtx_unlock(&cam_fake_lock);",
        "\t\tlck_mtx_lock(&cam_fake_lock);\n"
        "\t\tcam_af_ask.pos = c.a;\n"
        "\t\tcam_af_ask.pending = true;\n"
        "\t\tif (g_cam27_f39 != 0) {\n"
        "\t\t\tcam_fake_last_read = cam_fake_ms();\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&cam_fake_lock);",
        "vayu_camera.c cam_fake_dev_write FOCUS refresh",
    )

    # 10. Defer cam_fake_ring_alloc() at boot in cam_step5() and cam_step6() when lazy_ring=1
    src = replace_once(
        src,
        "\tif (!cam_fake_ring_alloc(cam_fake_sensors, CAM_FAKE_SENSOR_COUNT, \"step 5\")) {\n"
        "\t\tcam_fake_broken = true;\n"
        "\t\tprintf(\"vayu-camera: step 5: no ring: reads will say EIO\\n\");\n"
        "\t\treturn;\n"
        "\t}",
        "\tif (g_cam27_lazy_ring != 0) {\n"
        "\t\tif (!cam_fake_ring_defer(cam_fake_sensors, CAM_FAKE_SENSOR_COUNT, \"step 5\")) {\n"
        "\t\t\tcam_fake_broken = true;\n"
        "\t\t\tprintf(\"vayu-camera: step 5: lazy ring init failed: reads will say EIO\\n\");\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t} else if (!cam_fake_ring_alloc(cam_fake_sensors, CAM_FAKE_SENSOR_COUNT, \"step 5\")) {\n"
        "\t\tcam_fake_broken = true;\n"
        "\t\tprintf(\"vayu-camera: step 5: no ring: reads will say EIO\\n\");\n"
        "\t\treturn;\n"
        "\t}",
        "vayu_camera.c cam_step5 lazy ring",
    )
    src = replace_once(
        src,
        "\tif (!cam_fake_ring_alloc(cam_real_sensors, cam_real_sensor_count, \"step 6\")) {\n"
        "\t\tcam_fake_broken = true;\n"
        "\t\tprintf(\"vayu-camera: step 6: no ring: reads will say EIO\\n\");\n"
        "\t\treturn;\n"
        "\t}",
        "\tif (g_cam27_lazy_ring != 0) {\n"
        "\t\tif (!cam_fake_ring_defer(cam_real_sensors, cam_real_sensor_count, \"step 6\")) {\n"
        "\t\t\tcam_fake_broken = true;\n"
        "\t\t\tprintf(\"vayu-camera: step 6: lazy ring init failed: reads will say EIO\\n\");\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t} else if (!cam_fake_ring_alloc(cam_real_sensors, cam_real_sensor_count, \"step 6\")) {\n"
        "\t\tcam_fake_broken = true;\n"
        "\t\tprintf(\"vayu-camera: step 6: no ring: reads will say EIO\\n\");\n"
        "\t\treturn;\n"
        "\t}",
        "vayu_camera.c cam_step6 lazy ring",
    )

    # 11. Boot-arg parsing in vayu_camera_init()
    src = replace_once(
        src,
        "\tPE_parse_boot_argn(\"vayu_cam27_af\", &g_cam27_af, sizeof(g_cam27_af));",
        "\tPE_parse_boot_argn(\"vayu_cam27_af\", &g_cam27_af, sizeof(g_cam27_af));\n"
        "\t{\n"
        "\t\tuint32_t f39 = 0, exp_uw = 0, exp_idle = 0, exp_lazy = 0, exp_csi = 0;\n"
        "\t\tbool has_uw, has_idle, has_lazy, has_csi;\n"
        "\t\tstruct vayu_cam27_f43_cfg fcfg;\n"
        "\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_cam27_f39\", &f39, sizeof(f39));\n"
        "\t\thas_uw = PE_parse_boot_argn(\"vayu_cam_uw_fix\", &exp_uw, sizeof(exp_uw));\n"
        "\t\thas_idle = PE_parse_boot_argn(\"vayu_cam_idle_ms\", &exp_idle, sizeof(exp_idle));\n"
        "\t\thas_lazy = PE_parse_boot_argn(\"vayu_cam27_lazy_ring\", &exp_lazy, sizeof(exp_lazy));\n"
        "\t\thas_csi = PE_parse_boot_argn(\"vayu_cam27_csiphy_diag\", &exp_csi, sizeof(exp_csi));\n"
        "\t\tfcfg = vayu_cam27_f43_resolve_cfg(f39, has_uw, exp_uw, has_idle, exp_idle,\n"
        "\t\t    has_lazy, exp_lazy, has_csi, exp_csi);\n"
        "\t\tg_cam27_f39 = fcfg.f39_umbrella;\n"
        "\t\tg_uw_fix = fcfg.uw_fix;\n"
        "\t\tg_cam_idle_ms = fcfg.idle_ms;\n"
        "\t\tg_cam27_lazy_ring = fcfg.lazy_ring;\n"
        "\t\tg_cam27_csiphy_diag = fcfg.csiphy_diag;\n"
        "\t\tif (g_cam27_f39 != 0 || g_uw_fix != 0 || g_cam27_lazy_ring != 0 || has_idle) {\n"
        "\t\t\tprintf(\"vayu-camera: f43: vayu_cam27_f39=%u uw_fix=%u idle_ms=%u lazy_ring=%u csiphy_diag=%u\\n\",\n"
        "\t\t\t    g_cam27_f39, g_uw_fix, g_cam_idle_ms, g_cam27_lazy_ring, g_cam27_csiphy_diag);\n"
        "\t\t}\n"
        "\t}",
        "vayu_camera.c boot-args vayu_cam27_f39 / lazy_ring / uw_fix / idle_ms",
    )

    # 12. vayu_camera_start() gate
    src = replace_once(
        src,
        "\tif (!vayu_arg(\"vayu_cam27\") && !vayu_arg(\"vayu_camera\") && !vayu_arg(\"vayu_cam_af2\") &&\n"
        "\t    !vayu_arg(\"vayu_cam27_af2\") && !vayu_arg(\"vayu_cam_uw_pin\") && !vayu_arg(\"vayu_cam_uw\") &&\n"
        "\t    !vayu_arg(\"vayu_cam_af_settle\")) {",
        "\tif (!vayu_arg(\"vayu_cam27\") && !vayu_arg(\"vayu_cam27_f39\") && !vayu_arg(\"vayu_camera\") &&\n"
        "\t    !vayu_arg(\"vayu_cam_af2\") && !vayu_arg(\"vayu_cam27_af2\") && !vayu_arg(\"vayu_cam_uw_pin\") &&\n"
        "\t    !vayu_arg(\"vayu_cam_uw\") && !vayu_arg(\"vayu_cam_af_settle\")) {",
        "vayu_camera.c vayu_camera_start gate",
    )

    return src, "PATCHED"


def patch_vayu_audio_c(src: str) -> Tuple[str, str]:
    if MARKER_AUD in src:
        return src, "ALREADY_APPLIED"

    # 1. Include logic header
    src = replace_once(
        src,
        "#include <sys/vayu_locks.h>",
        "#include <sys/vayu_locks.h>\n"
        f"{MARKER_AUD}\n"
        "#include <sys/vayu_cam27_f43_logic.h>",
        "vayu_audio.c include vayu_cam27_f43_logic.h",
    )

    # 2. Globals
    src = replace_once(
        src,
        "static uint32_t mic_ios;                /* vayu_mic=1: /dev/hakios-mic for iOS's audio plug-in */",
        "static uint32_t mic_ios;                /* vayu_mic=1: /dev/hakios-mic for iOS's audio plug-in */\n"
        "static uint32_t call_mic_share;         /* f43 (vayu_call_mic_share=1): pause /dev/hakios-mic during voice calls */\n"
        "static volatile bool mic_paused_for_call;\n"
        "static volatile bool call_conv_rearm;",
        "vayu_audio.c call_mic_share globals",
    )

    # 3. mic_feed() break cleanly when mic_paused_for_call is asserted
    src = replace_once(
        src,
        "\t\t/*\n"
        "\t\t * R18: iOS closing the node ends the feed here and now (the caller takes the path down and the\n"
        "\t\t * next open re-initialises it). R17 kept it up for 30 minutes on this check alone.\n"
        "\t\t */\n"
        "\t\tif (!ios_wants || mic_stopping) {\n"
        "\t\t\tbreak;\n"
        "\t\t}",
        "\t\t/*\n"
        "\t\t * R18/f43: iOS closing the node or a q6voice call pausing /dev/hakios-mic ends the feed here.\n"
        "\t\t */\n"
        "\t\tif (!ios_wants || mic_stopping || mic_paused_for_call) {\n"
        "\t\t\tbreak;\n"
        "\t\t}",
        "vayu_audio.c mic_feed pause check",
    )

    # 4. ios_mic_thread() wait while paused, recheck under lock, never count pause as failure
    src = replace_once(
        src,
        "\t\twhile (!ios_wants && !mic_stopping) {\n"
        "\t\t\tdelay_for_interval(20, NSEC_PER_MSEC);\n"
        "\t\t}\n"
        "\t\tif (mic_stopping) {\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tlck_mtx_lock(&mic_lock);\n"
        "\t\tif (mic_stopping) {\n"
        "\t\t\tlck_mtx_unlock(&mic_lock);\n"
        "\t\t\tbreak;\n"
        "\t\t}",
        "\t\twhile ((!ios_wants || mic_paused_for_call) && !mic_stopping) {\n"
        "\t\t\tdelay_for_interval(20, NSEC_PER_MSEC);\n"
        "\t\t}\n"
        "\t\tif (mic_stopping) {\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tlck_mtx_lock(&mic_lock);\n"
        "\t\tif (mic_stopping) {\n"
        "\t\t\tlck_mtx_unlock(&mic_lock);\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tif (mic_paused_for_call) {\n"
        "\t\t\tlck_mtx_unlock(&mic_lock);\n"
        "\t\t\tcontinue;\n"
        "\t\t}",
        "vayu_audio.c ios_mic_thread wait/lock pause check",
    )

    src = replace_once(
        src,
        "\t\t\tif (result == MIC_FEED_FAILED || rebuilds >= MIC_REBUILDS || !ios_wants || mic_stopping) {\n"
        "\t\t\t\tok = result == MIC_FEED_OK;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\trebuilds++;\n"
        "\t\t\tmic_say(\"rebuilding the capture (%u of %u): the stream, the device path, the port and the codec's \"\n"
        "\t\t\t    \"path again, in Android's order\\n\", rebuilds, MIC_REBUILDS);\n"
        "\t\t\tlck_mtx_lock(&mic_lock);\n"
        "\t\t\tmic_path_down();\n"
        "\t\t\tif (!ios_wants || mic_stopping || !mic_path_up()) {\n"
        "\t\t\t\tlck_mtx_unlock(&mic_lock);\n"
        "\t\t\t\tok = false;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}",
        "\t\t\tif (result == MIC_FEED_FAILED || rebuilds >= MIC_REBUILDS || !ios_wants || mic_stopping || mic_paused_for_call) {\n"
        "\t\t\t\tok = (result == MIC_FEED_OK) || mic_paused_for_call;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\trebuilds++;\n"
        "\t\t\tmic_say(\"rebuilding the capture (%u of %u): the stream, the device path, the port and the codec's \"\n"
        "\t\t\t    \"path again, in Android's order\\n\", rebuilds, MIC_REBUILDS);\n"
        "\t\t\tlck_mtx_lock(&mic_lock);\n"
        "\t\t\tmic_path_down();\n"
        "\t\t\tif (mic_paused_for_call) {\n"
        "\t\t\t\tlck_mtx_unlock(&mic_lock);\n"
        "\t\t\t\tok = true;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tif (!ios_wants || mic_stopping || !mic_path_up()) {\n"
        "\t\t\t\tlck_mtx_unlock(&mic_lock);\n"
        "\t\t\t\tok = false;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}",
        "vayu_audio.c ios_mic_thread feed exit & rebuild pause check",
    )

    # 5. voice_begin() around line 6130: pause /dev/hakios-mic cleanly when vayu_call_mic_share=1
    old_voice_begin = (
        "\tif (mic_ios) {\n"
        "\t\tvoice_say(\"vayu_mic=1 owns the microphone's port %#x: vayu_voice is not done (drop vayu_mic)\\n\", mic_port_id);\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tif (!vayu_jack_ready()) {\n"
        "\t\tvoice_say(\"the codec is not up: vayu_voice needs vayu_jack>=2 (the microphones are its SLIMbus TX)\\n\");\n"
        "\t\treturn false;\n"
        "\t}"
    )
    new_voice_begin = (
        "\tif (mic_ios) {\n"
        "\t\tif (call_mic_share == 0) {\n"
        "\t\t\tvoice_say(\"vayu_mic=1 owns the microphone's port %#x: vayu_voice is not done (drop vayu_mic)\\n\", mic_port_id);\n"
        "\t\t\treturn false;\n"
        "\t\t}\n"
        "\t\tmic_paused_for_call = true;\n"
        "\t\tfor (unsigned ms = 0; ms < VAYU_CALL_MIC_PAUSE_TIMEOUT_MS && mic_active; ms += VAYU_CALL_MIC_PAUSE_POLL_MS) {\n"
        "\t\t\tdelay_for_interval(VAYU_CALL_MIC_PAUSE_POLL_MS, NSEC_PER_MSEC);\n"
        "\t\t}\n"
        "\t\tvoice_say(\"vayu_call_mic_share=1: paused /dev/hakios-mic (active=%u) so q6voice owns AFE %#x\\n\",\n"
        "\t\t    mic_active ? 1u : 0u, mic_port_id);\n"
        "\t}\n"
        "\tif (!vayu_jack_ready()) {\n"
        "\t\tmic_paused_for_call = false;\n"
        "\t\tvoice_say(\"the codec is not up: vayu_voice needs vayu_jack>=2 (the microphones are its SLIMbus TX)\\n\");\n"
        "\t\treturn false;\n"
        "\t}"
    )
    src = replace_once(src, old_voice_begin, new_voice_begin, "vayu_audio.c voice_begin call_mic_share")

    src = replace_once(
        src,
        "\tif (!ok) {\n"
        "\t\tvoice_say(\"FAILED: the voice path is not up (see the line above)\\n\");\n"
        "\t\tvoice_destroy();\n"
        "\t\tvoice_ports_down(p->tx_port);\n"
        "\t\treturn false;\n"
        "\t}",
        "\tif (!ok) {\n"
        "\t\tvoice_say(\"FAILED: the voice path is not up (see the line above)\\n\");\n"
        "\t\tvoice_destroy();\n"
        "\t\tvoice_ports_down(p->tx_port);\n"
        "\t\tmic_paused_for_call = false;\n"
        "\t\treturn false;\n"
        "\t}",
        "vayu_audio.c voice_begin failure unpause",
    )

    # 6. step_voice() resume mic when standalone vayu_voice=N finishes
    src = replace_once(
        src,
        "\tvoice_end(&p);\n"
        "\tvoice_busy = false;\n"
        "\treturn true;",
        "\tvoice_end(&p);\n"
        "\tvoice_busy = false;\n"
        "\tmic_paused_for_call = false;\n"
        "\treturn true;",
        "vayu_audio.c step_voice unpause",
    )

    # 7. vayu_audio_call_audio_conversation() rearm START VOICE after ring timeout
    src = replace_once(
        src,
        "\tif (on != 0) {\n"
        "\t\tif (call_route_want == 0) {\n"
        "\t\t\tcall_route_want = 1;\n"
        "\t\t}",
        "\tif (on != 0) {\n"
        "\t\tif (call_mic_share != 0) {\n"
        "\t\t\tcall_conv_rearm = true;\n"
        "\t\t}\n"
        "\t\tif (call_route_want == 0) {\n"
        "\t\t\tcall_route_want = 1;\n"
        "\t\t}",
        "vayu_audio.c call_audio_conversation rearm",
    )

    # 8. call_audio_thread(): consume call_conv_rearm and resume mic on call end
    src = replace_once(
        src,
        "\t\tcall_route_apply();\n"
        "\t\tcall_level_apply(p.dvc);\n"
        "\t\tif (!voice.started && (mode == 2 || mode == 3) && !gave_up_said) {",
        "\t\tcall_route_apply();\n"
        "\t\tcall_level_apply(p.dvc);\n"
        "\t\tif (call_conv_rearm) {\n"
        "\t\t\tcall_conv_rearm = false;\n"
        "\t\t\tif (!voice.started && gave_up_said) {\n"
        "\t\t\t\tgave_up_said = false;\n"
        "\t\t\t\tp.began = mach_absolute_time();\n"
        "\t\t\t\tvoice_say(\"vayu_call_mic_share=1: CONVERSATION arrived after ring timeout -> re-arming START VOICE\\n\");\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (!voice.started && (mode == 2 || mode == 3) && !gave_up_said) {",
        "vayu_audio.c call_audio_thread rearm START VOICE",
    )

    src = replace_once(
        src,
        "\t\t\t} else {\n"
        "\t\t\t\tcall_route_want = 0;\n"
        "\t\t\t\tvoice_say(\"vayu_call_audio=1: the call is over: the voice path is down\\n\");\n"
        "\t\t\t}",
        "\t\t\t} else {\n"
        "\t\t\t\tcall_route_want = 0;\n"
        "\t\t\t\tmic_paused_for_call = false;\n"
        "\t\t\t\tcall_conv_rearm = false;\n"
        "\t\t\t\tvoice_say(\"vayu_call_audio=1: the call is over: the voice path is down\\n\");\n"
        "\t\t\t}",
        "vayu_audio.c call_audio_thread resume mic on call end",
    )

    # 9. vayu_audio_init(): parse vayu_call_mic_share=1 (default 0)
    src = replace_once(
        src,
        "\tif (PE_parse_boot_argn(\"vayu_call_audio\", &call_audio_arg, sizeof(call_audio_arg)) && call_audio_arg != 0) {",
        "\tif (PE_parse_boot_argn(\"vayu_call_mic_share\", &call_mic_share, sizeof(call_mic_share)) && call_mic_share != 0) {\n"
        "\t\tsay(\"vayu-audio: vayu_call_mic_share=1: /dev/hakios-mic pauses cleanly during q6voice calls\\n\");\n"
        "\t}\n"
        "\tif (PE_parse_boot_argn(\"vayu_call_audio\", &call_audio_arg, sizeof(call_audio_arg)) && call_audio_arg != 0) {",
        "vayu_audio.c parse vayu_call_mic_share boot arg",
    )

    return src, "PATCHED"


def resolve_file(root: Path, rel: str) -> Path:
    p = root / rel
    if p.exists():
        return p
    flat = root / os.path.basename(rel)
    if flat.exists():
        return flat
    raise FileNotFoundError(f"Cannot find {rel} (or {os.path.basename(rel)}) under {root}")


def install_header(root: Path, dry_run: bool) -> str:
    if not LOGIC_HEADER.exists():
        raise FileNotFoundError(f"Missing logic header next to patcher: {LOGIC_HEADER}")
    sys_dir = root / "bsd" / "sys"
    dest = (sys_dir / LOGIC_HEADER.name) if sys_dir.is_dir() else (root / LOGIC_HEADER.name)
    content = LOGIC_HEADER.read_text(encoding="utf-8")
    if dest.exists() and dest.read_text(encoding="utf-8") == content:
        return f"ALREADY_UP_TO_DATE ({dest})"
    if not dry_run:
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(content, encoding="utf-8")
    return f"{'WOULD_INSTALL' if dry_run else 'INSTALLED'} ({dest})"


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply f43-03 iOS 27 kernel camera + audio call_mic_share patches")
    ap.add_argument("--root", required=True, help="Path to vayu-shared XNU tree (containing bsd/dev, bsd/sys)")
    ap.add_argument("--dry-run", action="store_true", help="Verify anchors without writing files")
    ap.add_argument("--check-idempotent", action="store_true", help="Verify 2nd pass produces ALREADY_APPLIED in memory")
    args = ap.parse_args()

    root = Path(args.root).resolve()
    if not root.is_dir():
        print(f"ERROR: root directory does not exist: {root}", file=sys.stderr)
        return 1

    hdr_status = install_header(root, args.dry_run)
    print(f"[header] vayu_cam27_f43_logic.h: {hdr_status}")

    targets = [
        ("bsd/dev/vayu_camera.c", patch_vayu_camera_c),
        ("bsd/dev/vayu_audio.c", patch_vayu_audio_c),
    ]
    for rel, fn in targets:
        path = resolve_file(root, rel)
        orig = path.read_text(encoding="utf-8")
        patched, status = fn(orig)
        if args.check_idempotent:
            patched2, status2 = fn(patched)
            if status2 != "ALREADY_APPLIED" or patched2 != patched:
                raise RuntimeError(f"Idempotency check FAILED for {rel}: status2={status2}")
        if status == "PATCHED" and not args.dry_run:
            path.write_text(patched, encoding="utf-8")
        tag = f"WOULD_PATCH" if (status == "PATCHED" and args.dry_run) else status
        print(f"[patch]  {rel}: {tag}{' (idempotent OK)' if args.check_idempotent else ''}")

    print("apply_f43_03_i27_kernel: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

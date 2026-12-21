#!/usr/bin/env python3
"""Round F45-07: Brace-checked, 2-pass idempotent end-to-end patcher for SM8150 Venus
Hardware VideoToolbox, /dev/vayu-venus cdev, venus_vt_ctl, libhakios_venus_vt.m, and
vayu_screenrec.m on iOS 27 (XNU-12377, arm64e -fno-ptrauth-returns, pac_ret=0).

Fixes every gap found in the F45-07 end-to-end audit:
  1. vayu_venus_ioctl.h:
     - Lifts VAYU_VENUS_MAX_HEIGHT from 2160u to 2400u (zero ABI struct size/offset change)
       so native POCO X3 Pro portrait recording (1080x2400 & 540x1200) validates cleanly.
  2. bsd/dev/vayu_venus.c (post-N03 / F41 / F42 / F43 / F44):
     - Lifts Phase-1 GET_CAPS & vt_session_open_locked limits to 1920x2400 (pixel cap
       <= 1080*2400 = 2.59 MP), unlocking portrait vayu_screenrec (540x1200) & replayd
       (1080x1920 / 1080x2400) alongside landscape 1920x1080!
     - Fixes vt_process_frame_locked() FTB priming: primes all g_output[0..g_output_n-1]
       buffers once (and re-primes after FLUSH/RESET), then re-queues ONLY the exact buffer
       returned by FBD (zero firmware buffer double-ownership, satisfies count_actual).
     - Fixes vt_process_frame_locked() stale f->flags bug: captures in_flags and clears
       f->flags = 0u before setting output KEYFRAME/CSD/PORT_RECFG flags.
     - Safe atomic reads for GET_CAPS active_sessions / smmu_faults.
  3. venus_vt_ctl.c:
     - Exact out_cap sizing + O_CLOEXEC on open().
     - Adds --out-es PATH (raw Annex-B .h265/.h264) & --out-mp4 PATH (builds ISO 14496-15
       hvcC/avcC from extracted VPS/SPS/PPS, muxes VCL-only samples via vayu_mp4_mux.h,
       and validates the output MP4 via vayu_mp4_validate_boxes()).
     - Enforces strict header verification (SPS+PPS [+VPS for HEVC] + >=1 IDR + >=1 VCL).
     - Adds --sessions N (multi-session open/encode/flush/close reuse) and --flush.
  4. libhakios_venus_vt.m (post-F44-09):
     - Strictly gates HW encoder registration on vt_mode >= 2 && hw_ok (zero fake HW
       entries in VTCopyVideoEncoderList when vayu_venus_vt=0/1).
     - Adds 32BGRA -> linear NV12 conversion via venus_e2e_bgra_to_nv12() so vayu_screenrec
       and AVAssetWriter 32BGRA pixel buffers encode cleanly alongside '420v'/'420f' NV12.
     - Uses venus_e2e_annexb_to_avcc_vcl() so 'hvc1'/'avc1' CMSampleBuffers contain ONLY
       VCL NALs (VPS/SPS/PPS stay in CMVideoFormatDescription) and CSD-only packets cache
       fmt_desc without emitting empty samples.
     - Preserves caller CMTime presentationTimeStamp & duration via
       hakios_venus_vt_encode_pixelbuffer_timed().
     - Fixes mutex races in venus_cm_copy_property() and hakios_venus_vt_encoder_create(),
       passes keyframe_interval, and avoids extra same-process open/close probe fds.
  5. vayu_screenrec.m:
     - Adds `vthw` subcommand testing VTCompressionSession with
       EnableHardwareAcceleratedVideoEncoder=@YES (safe automatic SW fallback), NV12 & BGRA
       inputs, UsingHardwareAcceleratedVideoEncoder telemetry, NotSync attachment counts,
       and AVAssetWriter MP4 atom inspection.

Usage:
  python3 apply_f45_07_venus_vt_e2e.py --self-test
  python3 apply_f45_07_venus_vt_e2e.py [--ioctl-h ...] [--venus-c ...] [--venus-vt-ctl ...] \\
      [--venus-vt-m ...] [--screenrec-m ...] [--check]

SPDX-License-Identifier: MIT
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))

M_IOCTL_H      = "/* F45_07_PORTRAIT_HEIGHT_2400 */"
M_VENUS_C_FTB  = "/* F45_07_VENUS_C_FTB_AND_PORTRAIT */"
M_CTL_E2E      = "/* F45_07_VENUS_VT_CTL_E2E */"
M_VT_M_E2E     = "/* F45_07_VENUS_VT_M_E2E */"
M_SCREENREC_HW = "/* F45_07_SCREENREC_VTHW */"


def check_brace_balance(src: str, label: str) -> None:
    """Lexer-aware C/ObjC curly-brace balance check ignoring comments & string/char literals."""
    depth = 0
    i = 0
    n = len(src)
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
            continue
        if c == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                i += 1
            i += 2
            continue
        if c in ('"', "'"):
            q = c
            i += 1
            while i < n:
                if src[i] == "\\" and i + 1 < n:
                    i += 2
                    continue
                if src[i] == q:
                    i += 1
                    break
                i += 1
            continue
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth < 0:
                raise RuntimeError(f"{label}: negative brace depth at offset {i}")
        i += 1
    if depth != 0:
        raise RuntimeError(f"{label}: unbalanced braces (final delta={depth})")


def atomic_write(path: str, content: str) -> None:
    p = Path(path)
    fd, tmp = tempfile.mkstemp(prefix=p.name + ".", dir=str(p.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as f:
            f.write(content)
        os.replace(tmp, path)
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def patch_ioctl_h(path: str, check_only: bool = False) -> str:
    src = open(path, "r", encoding="utf-8").read()
    if M_IOCTL_H in src:
        check_brace_balance(src, path)
        return "ALREADY_APPLIED"

    anchor = "#define VAYU_VENUS_MAX_HEIGHT           2160u"
    repl = (
        f"{M_IOCTL_H}\n"
        "#define VAYU_VENUS_MAX_HEIGHT           2400u /* supports portrait 1080x2400 & 540x1200 */"
    )
    if anchor not in src:
        raise RuntimeError(f"{path}: cannot locate VAYU_VENUS_MAX_HEIGHT anchor")
    src = src.replace(anchor, repl, 1)
    check_brace_balance(src, path)
    if not check_only:
        atomic_write(path, src)
    return "PATCHED"


def patch_vayu_venus_c(path: str, check_only: bool = False) -> str:
    src = open(path, "r", encoding="utf-8").read()
    if M_VENUS_C_FTB in src:
        check_brace_balance(src, path)
        return "ALREADY_APPLIED"

    # 1. Add FTB output priming state right after g_vt_recfg_w/h
    a1 = "static uint32_t g_vt_recfg_w, g_vt_recfg_h;"
    r1 = (
        "static uint32_t g_vt_recfg_w, g_vt_recfg_h;\n"
        f"{M_VENUS_C_FTB}\n"
        "static bool g_vt_out_primed;\n"
        "static uint32_t g_vt_requeue_idx;\n"
        "static bool g_vt_need_requeue;"
    )
    if a1 not in src:
        raise RuntimeError(f"{path}: cannot locate g_vt_recfg_w/h anchor")
    src = src.replace(a1, r1, 1)

    # 2. Lift portrait-compatible resolution limits in vt_session_open_locked() + reset FTB priming
    a2 = (
        "\tif (vayu_venus_validate_cfg(cfg, 1920u, 1080u) != VAYU_VENUS_VAL_OK) {\n"
        "\t\treturn EINVAL;\n"
        "\t}\n"
        "\n"
        "\t/* Reclaim pool cleanly before every new session. */\n"
        "\tpool_reset();"
    )
    r2 = (
        "\tif (vayu_venus_validate_cfg(cfg, 1920u, 2400u) != VAYU_VENUS_VAL_OK ||\n"
        "\t    (uint64_t)cfg->width * (uint64_t)cfg->height > (1080ull * 2400ull)) {\n"
        "\t\treturn EINVAL;\n"
        "\t}\n"
        "\n"
        "\t/* Reclaim pool cleanly before every new session & reset FTB priming state. */\n"
        "\tg_vt_out_primed = false;\n"
        "\tg_vt_need_requeue = false;\n"
        "\tg_vt_requeue_idx = 0u;\n"
        "\tpool_reset();"
    )
    if a2 not in src:
        raise RuntimeError(f"{path}: cannot locate vt_session_open_locked validate_cfg anchor")
    src = src.replace(a2, r2, 1)

    # 3. Fix stale f->flags leak + proper multi-buffer FTB priming in vt_process_frame_locked()
    a3 = (
        "\tif ((f->flags & VAYU_VENUS_FRAME_EOS) != 0u) {\n"
        "\t\thfi_flags |= VAYU_HFI_BUFFERFLAG_EOS;\n"
        "\t}\n"
        "\n"
        "\tif (!hfi_command(\"VT FILL_BUFFER\",\n"
        "\t    vayu_hfi_session_fill_buffer((uint32_t *)g_packet, packet_words, g_session,\n"
        "\t    0u, g_output[0].iova, g_output[0].bytes, 0u), true)) {\n"
        "\t\treturn EIO;\n"
        "\t}"
    )
    r3 = (
        "\tuint32_t in_flags = f->flags;\n"
        "\tf->flags = 0u; /* F45-07: clear input request flags before writing output flags */\n"
        "\tif ((in_flags & VAYU_VENUS_FRAME_EOS) != 0u) {\n"
        "\t\thfi_flags |= VAYU_HFI_BUFFERFLAG_EOS;\n"
        "\t}\n"
        "\n"
        "\t/* F45-07: prime all g_output[] buffers once (or post-FLUSH), then re-queue only returned slot */\n"
        "\tif (!g_vt_out_primed) {\n"
        "\t\tfor (uint32_t oi = 0u; oi < g_output_n; oi++) {\n"
        "\t\t\tif (!hfi_command(\"VT FILL_BUFFER_PRIME\",\n"
        "\t\t\t    vayu_hfi_session_fill_buffer((uint32_t *)g_packet, packet_words, g_session,\n"
        "\t\t\t    0u, g_output[oi].iova, g_output[oi].bytes, oi), true)) {\n"
        "\t\t\t\treturn EIO;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tg_vt_out_primed = true;\n"
        "\t\tg_vt_need_requeue = false;\n"
        "\t} else if (g_vt_need_requeue && g_vt_requeue_idx < g_output_n) {\n"
        "\t\tuint32_t ri = g_vt_requeue_idx;\n"
        "\t\tif (!hfi_command(\"VT FILL_BUFFER\",\n"
        "\t\t    vayu_hfi_session_fill_buffer((uint32_t *)g_packet, packet_words, g_session,\n"
        "\t\t    0u, g_output[ri].iova, g_output[ri].bytes, ri), true)) {\n"
        "\t\t\treturn EIO;\n"
        "\t\t}\n"
        "\t\tg_vt_need_requeue = false;\n"
        "\t}"
    )
    if a3 not in src:
        raise RuntimeError(f"{path}: cannot locate VT FILL_BUFFER anchor")
    src = src.replace(a3, r3, 1)

    # 3b. If F41_07_VENUS_VT_KEYFRAME already patched f->flags check, update it to use in_flags!
    f41_kf_old = "\t\tif ((f->flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u) {\n\t\t\t/* HFI_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME"
    f41_kf_new = "\t\tif ((in_flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u) {\n\t\t\t/* HFI_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME"
    if f41_kf_old in src:
        src = src.replace(f41_kf_old, f41_kf_new, 1)
    else:
        # Also honor VAYU_VENUS_FRAME_KEYFRAME if applying onto a pre-F41 N03 tree
        pre_f41_etb = '\tif (g_vt_cfg.dir == VAYU_VENUS_DIR_ENC) {\n\t\tif (!hfi_command("VT EMPTY_BUFFER",'
        if pre_f41_etb in src:
            src = src.replace(
                pre_f41_etb,
                '\tif (g_vt_cfg.dir == VAYU_VENUS_DIR_ENC) {\n'
                '\t\tif ((in_flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u) {\n'
                '\t\t\t(void)hfi_property("vt req_sync", 0x02006004u,\n'
                '\t\t\t    vayu_hfi_session_property((uint32_t *)g_packet, packet_words, g_session,\n'
                '\t\t\t    0x02006004u, NULL, 0u));\n'
                '\t\t}\n'
                '\t\tif (!hfi_command("VT EMPTY_BUFFER",',
                1,
            )

    # 3c. Ensure out_capacity validation uses VAYU_VENUS_MAX_FRAME_BYTES even on pre-F41 copy
    old_val = (
        "\tif (vayu_venus_validate_frame(f, &g_vt_cfg, g_input[0].bytes, g_output[0].bytes) !=\n"
        "\t    VAYU_VENUS_VAL_OK) {\n"
    )
    if old_val in src:
        src = src.replace(
            old_val,
            "\tif (vayu_venus_validate_frame(f, &g_vt_cfg, g_input[0].bytes, VAYU_VENUS_MAX_FRAME_BYTES) !=\n"
            "\t    VAYU_VENUS_VAL_OK) {\n",
            1,
        )

    # 4. Record exact returned output buffer index for next frame's FTB re-queue (ENC & DEC)
    a4 = (
        "\t\tfor (uint32_t i = 0u; i < g_output_n; i++) {\n"
        "\t\t\tif (g_output[i].iova == fbd.packet_buffer) {\n"
        "\t\t\t\tout_buf = &g_output[i];\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t}"
    )
    r4 = (
        "\t\tfor (uint32_t i = 0u; i < g_output_n; i++) {\n"
        "\t\t\tif (g_output[i].iova == fbd.packet_buffer) {\n"
        "\t\t\t\tout_buf = &g_output[i];\n"
        "\t\t\t\tg_vt_requeue_idx = i;\n"
        "\t\t\t\tg_vt_need_requeue = true;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t}"
    )
    if src.count(a4) < 1:
        raise RuntimeError(f"{path}: cannot locate FBD output buffer lookup anchor")
    src = src.replace(a4, r4)

    # 5. Lift GET_CAPS max_height to 2400u and read active_sessions / smmu_faults atomically
    a5 = (
        "\t\tcaps->max_width = 1920u;\n"
        "\t\tcaps->max_height = 1080u;\n"
        "\t\tcaps->max_sessions = 1u;\n"
        "\t\tcaps->pool_bytes = (uint32_t)(g_pool_bytes > UINT32_MAX ? UINT32_MAX : g_pool_bytes);\n"
        "\t\tcaps->hw_version = g_vt_hw_version;\n"
        "\t\tcaps->smmu_faults = g_vt_smmu_fault_cnt;\n"
        "\t\tcaps->active_sessions = g_vt_session_active ? 1u : 0u;"
    )
    r5 = (
        "\t\tcaps->max_width = 1920u;\n"
        "\t\tcaps->max_height = 2400u;\n"
        "\t\tcaps->max_sessions = 1u;\n"
        "\t\tcaps->pool_bytes = (uint32_t)(g_pool_bytes > UINT32_MAX ? UINT32_MAX : g_pool_bytes);\n"
        "\t\tcaps->hw_version = g_vt_hw_version;\n"
        "\t\tcaps->smmu_faults = __atomic_load_n(&g_vt_smmu_fault_cnt, __ATOMIC_RELAXED);\n"
        "\t\tcaps->active_sessions = __atomic_load_n(&g_vt_session_active, __ATOMIC_ACQUIRE) ? 1u : 0u;"
    )
    if a5 not in src:
        raise RuntimeError(f"{path}: cannot locate GET_CAPS max_height anchor")
    src = src.replace(a5, r5, 1)

    # 6. Reset g_vt_out_primed on FLUSH, SESSION_CLOSE, and RESET
    a6 = (
        "\t\tif (!hfi_wait(VAYU_HFI_MSG_SESSION_FLUSH, 1000u, &sz)) {\n"
        "\t\t\terr = g_hfi_fatal ? EIO : ETIMEDOUT;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\terr = 0;"
    )
    r6 = (
        "\t\tg_vt_out_primed = false;\n"
        "\t\tg_vt_need_requeue = false;\n"
        "\t\tif (!hfi_wait(VAYU_HFI_MSG_SESSION_FLUSH, 1000u, &sz)) {\n"
        "\t\t\terr = g_hfi_fatal ? EIO : ETIMEDOUT;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\terr = 0;"
    )
    if a6 not in src:
        raise RuntimeError(f"{path}: cannot locate VAYU_VENUS_IOC_FLUSH wait anchor")
    src = src.replace(a6, r6, 1)

    a7 = (
        "\t\tvenus_session_close();\n"
        "\t\tg_vt_session_active = false;\n"
        "\t\tg_vt_owner_proc = NULL;"
    )
    r7 = (
        "\t\tvenus_session_close();\n"
        "\t\tg_vt_out_primed = false;\n"
        "\t\tg_vt_need_requeue = false;\n"
        "\t\t__atomic_store_n(&g_vt_session_active, false, __ATOMIC_RELEASE);\n"
        "\t\tg_vt_owner_proc = NULL;"
    )
    if src.count(a7) < 1:
        raise RuntimeError(f"{path}: cannot locate venus_session_close cleanup anchor")
    src = src.replace(a7, r7)

    check_brace_balance(src, path)
    if not check_only:
        atomic_write(path, src)
    return "PATCHED"


def patch_venus_vt_ctl_c(path: str, check_only: bool = False) -> str:
    src = open(path, "r", encoding="utf-8").read()
    if M_CTL_E2E in src:
        check_brace_balance(src, path)
        return "ALREADY_APPLIED"

    # Full clean upgrade of venus_vt_ctl.c with ES + MP4 output, strict VPS/SPS/PPS/IDR check,
    # multi-session reuse (--sessions N), --flush, exact out_cap, and O_CLOEXEC.
    new_src = f"""/*
 * Copyright (c) 2026 HakiOS (vayu port). All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 * This file is distributed under the terms of the Apple Public Source License Version 2.0 (APSL-2.0), as the rest of
 * this tree; see APPLE_LICENSE at the top of the tree.
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */
{M_CTL_E2E}
/*
 * venus_vt_ctl -- standalone live hardware smoke test for /dev/vayu-venus (Round F45-07).
 *
 * Encodes real animated NV12 frames on SM8150 Venus VPU5 into:
 *   - raw Annex-B elementary stream (--out-es out.h265 / out.h264)
 *   - QuickTime/Photos-playable ISO BMFF MP4 (--out-mp4 out.mp4) with self-verified boxes
 * and strictly verifies NAL units, SPS/PPS/VPS parameter sets, IDR keyframes, AVCC/HVCC
 * round-trip, FLUSH, multi-session pool reuse (--sessions N), and zero fd leaks.
 */

#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "vayu_venus_ioctl.h"
#include "venus_vt_conv.h"
#include "vayu_venus_vt_e2e.h"
#include "vayu_mp4_mux.h"

#define VENUS_CTL_MAC_EPOCH_OFFSET 2082844800ull

struct ctl_opts {{
\tconst char *dev_path;
\tconst char *out_es_path;
\tconst char *out_mp4_path;
\tuint32_t codec;
\tuint32_t width;
\tuint32_t height;
\tuint32_t fps;
\tuint32_t bitrate;
\tuint32_t frames;
\tuint32_t sessions;
\tuint32_t keyframe_interval;
\tuint32_t timeout_ms;
\tbool probe_only;
\tbool do_reset;
\tbool do_flush;
\tbool allow_fallback;
\tbool selftest_fallback;
}};

static void
fill_synthetic_nv12(uint8_t *buf, uint32_t w, uint32_t h, uint32_t frame_idx)
{{
\tuint8_t *y = buf;
\tuint8_t *uv = buf + (size_t)w * (size_t)h;
\tuint32_t shift = (frame_idx * 7u) & 0xffu;
\tuint32_t bar_x = (frame_idx * 13u) % (w > 24u ? (w - 24u) : 1u);

\tfor (uint32_t r = 0u; r < h; r++) {{
\t\tuint8_t *row = y + (size_t)r * (size_t)w;
\t\tuint32_t v_grad = (r * 32u) / h;

\t\tfor (uint32_t c = 0u; c < w; c++) {{
\t\t\tif (c >= bar_x && c < bar_x + 24u) {{
\t\t\t\trow[c] = 235u;
\t\t\t}} else {{
\t\t\t\tuint32_t val = 16u + (((c * 200u) / (w > 1u ? (w - 1u) : 1u) + v_grad + shift) % 219u);
\t\t\t\trow[c] = (uint8_t)val;
\t\t\t}}
\t\t}}
\t}}
\tmemset(uv, (int)(128u + (frame_idx & 0x0fu)), (size_t)w * (size_t)(h / 2u));
}}

static bool
probe_device(const char *path, struct vayu_venus_caps *caps_out, int *err_out)
{{
\tint fd;
\tstruct vayu_venus_caps caps;

\tmemset(&caps, 0, sizeof(caps));
\tfd = open(path, O_RDWR | O_CLOEXEC);
\tif (fd < 0) {{
\t\tif (err_out != NULL) {{
\t\t\t*err_out = errno;
\t\t}}
\t\treturn false;
\t}}
\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_GET_CAPS, &caps) != 0) {{
\t\tif (err_out != NULL) {{
\t\t\t*err_out = errno;
\t\t}}
\t\tclose(fd);
\t\treturn false;
\t}}
\tclose(fd);

\tif (caps.magic != VAYU_VENUS_MAGIC || caps.abi_version != VAYU_VENUS_ABI_VER) {{
\t\tif (err_out != NULL) {{
\t\t\t*err_out = EPROTO;
\t\t}}
\t\treturn false;
\t}}
\tif (caps_out != NULL) {{
\t\t*caps_out = caps;
\t}}
\tif (err_out != NULL) {{
\t\t*err_out = 0;
\t}}
\treturn caps.state == VAYU_VENUS_STATE_READY;
}}

static int
run_fallback_selftest(void)
{{
\tstruct vayu_venus_caps caps;
\tint err = 0;
\tconst char *missing = "/dev/vayu-venus-nonexistent-selftest";

\tif (probe_device(missing, &caps, &err)) {{
\t\tfprintf(stderr, "venus_vt_ctl: FAIL: nonexistent device unexpectedly probed READY\\n");
\t\treturn 1;
\t}}
\tprintf("venus_vt_ctl: fallback selftest OK (%s absent, errno=%d -> silent SW fallback VCPHEVC/H264SW)\\n",
\t    missing, err);
\treturn 0;
}}

static bool
verify_mp4_file(const char *path, uint32_t expect_codec_fourcc, uint32_t expect_w, uint32_t expect_h)
{{
\tstruct stat st;
\tstruct vayu_mp4_validate_info info;
\tint fd;
\tuint8_t *buf;
\tssize_t rd;
\tint rc;

\tfd = open(path, O_RDONLY | O_CLOEXEC);
\tif (fd < 0) {{
\t\tfprintf(stderr, "venus_vt_ctl: open(%s) verify failed: %s\\n", path, strerror(errno));
\t\treturn false;
\t}}
\tif (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 256 * 1024 * 1024) {{
\t\tclose(fd);
\t\treturn false;
\t}}
\tbuf = (uint8_t *)malloc((size_t)st.st_size);
\tif (buf == NULL) {{
\t\tclose(fd);
\t\treturn false;
\t}}
\trd = read(fd, buf, (size_t)st.st_size);
\tclose(fd);
\tif (rd != st.st_size) {{
\t\tfree(buf);
\t\treturn false;
\t}}
\trc = vayu_mp4_validate_boxes_ex(buf, (size_t)st.st_size, &info, true);
\tfree(buf);
\tif (rc != VAYU_MP4_OK) {{
\t\tfprintf(stderr, "venus_vt_ctl: MP4 validation failed (%d) on %s\\n", rc, path);
\t\treturn false;
\t}}
\tif (info.codec_fourcc != expect_codec_fourcc || info.width != expect_w || info.height != expect_h ||
\t    info.sample_count == 0u || info.sync_count == 0u) {{
\t\tfprintf(stderr, "venus_vt_ctl: MP4 metadata mismatch on %s (samples=%u sync=%u %ux%u)\\n",
\t\t    path, info.sample_count, info.sync_count, info.width, info.height);
\t\treturn false;
\t}}
\tprintf("venus_vt_ctl: MP4 VERIFIED %s: %lld bytes, %u boxes, %u samples (%u sync), %ux%u\\n",
\t    path, (long long)st.st_size, info.box_count, info.sample_count, info.sync_count,
\t    info.width, info.height);
\treturn true;
}}

static int
run_one_session(const struct ctl_opts *opt, const struct vayu_venus_caps *caps, uint32_t session_idx)
{{
\tstruct vayu_venus_session_cfg cfg;
\tstruct vayu_venus_session_ctl ctl;
\tstruct vayu_mp4_mux mux;
\tuint64_t nv12_sz = 0;
\tuint8_t *nv12 = NULL, *out_annexb = NULL, *avcc = NULL, *vcl_avcc = NULL, *rt_annexb = NULL;
\tsize_t out_cap, avcc_cap;
\tint fd = -1, es_fd = -1, rc = 1;
\tbool session_open = false, mux_open = false, mp4_cfg_set = false;
\tbool vps_seen = false, sps_seen = false, pps_seen = false;
\tuint32_t total_nals = 0, idr_frames = 0, vcl_frames = 0;
\tuint64_t total_es_bytes = 0;
\tbool write_files = (session_idx == 0u);

\tmemset(&mux, 0, sizeof(mux));
\tmux.fd = -1;

\tfd = open(opt->dev_path, O_RDWR | O_CLOEXEC);
\tif (fd < 0) {{
\t\tfprintf(stderr, "venus_vt_ctl: open(%s) failed: %s\\n", opt->dev_path, strerror(errno));
\t\treturn opt->allow_fallback ? 0 : 1;
\t}}

\tif (opt->do_reset && session_idx == 0u) {{
\t\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_RESET) != 0) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: RESET failed: %s\\n", strerror(errno));
\t\t\tclose(fd);
\t\t\treturn 1;
\t\t}}
\t\tprintf("venus_vt_ctl: RESET OK\\n");
\t}}

\tmemset(&cfg, 0, sizeof(cfg));
\tcfg.magic = VAYU_VENUS_MAGIC;
\tcfg.abi_version = VAYU_VENUS_ABI_VER;
\tcfg.dir = VAYU_VENUS_DIR_ENC;
\tcfg.codec = opt->codec;
\tcfg.pixfmt = VAYU_VENUS_PIXFMT_NV12;
\tcfg.width = opt->width;
\tcfg.height = opt->height;
\tcfg.fps = opt->fps;
\tcfg.bitrate = opt->bitrate;
\tcfg.keyframe_interval = opt->keyframe_interval;

\tif (vayu_venus_validate_cfg(&cfg, caps->max_width, caps->max_height) != VAYU_VENUS_VAL_OK) {{
\t\tfprintf(stderr, "venus_vt_ctl: invalid session config (%ux%u @ %u fps, %u bps, max %ux%u)\\n",
\t\t    cfg.width, cfg.height, cfg.fps, cfg.bitrate, caps->max_width, caps->max_height);
\t\tgoto cleanup;
\t}}
\tif (!vayu_venus_nv12_bytes(cfg.width, cfg.width, cfg.height, cfg.height, &nv12_sz)) {{
\t\tfprintf(stderr, "venus_vt_ctl: NV12 size overflow\\n");
\t\tgoto cleanup;
\t}}

\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_SESSION_OPEN, &cfg) != 0) {{
\t\tfprintf(stderr, "venus_vt_ctl: SESSION_OPEN[%u] failed: %s\\n", session_idx, strerror(errno));
\t\tif (errno == EBUSY && opt->allow_fallback) {{
\t\t\trc = 0;
\t\t}}
\t\tgoto cleanup;
\t}}
\tsession_open = true;
\tprintf("venus_vt_ctl: SESSION_OPEN[%u] OK (sid=%#x, out_min=%u bytes)\\n",
\t    session_idx, cfg.session_id, cfg.out_min_buf_bytes);

\t/* F41_07_CTL_OUTCAP_EXACT */
\tout_cap = cfg.out_min_buf_bytes > 0u ?
\t    (size_t)cfg.out_min_buf_bytes : (size_t)(1024u * 1024u);
\tavcc_cap = out_cap + 4096u;

\tnv12 = (uint8_t *)malloc((size_t)nv12_sz);
\tout_annexb = (uint8_t *)malloc(out_cap);
\tavcc = (uint8_t *)malloc(avcc_cap);
\tvcl_avcc = (uint8_t *)malloc(avcc_cap);
\trt_annexb = (uint8_t *)malloc(avcc_cap);
\tif (nv12 == NULL || out_annexb == NULL || avcc == NULL || vcl_avcc == NULL || rt_annexb == NULL) {{
\t\tfprintf(stderr, "venus_vt_ctl: out of memory\\n");
\t\tgoto cleanup;
\t}}

\tif (write_files && opt->out_es_path != NULL) {{
\t\tes_fd = open(opt->out_es_path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
\t\tif (es_fd < 0) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: open(%s) failed: %s\\n", opt->out_es_path, strerror(errno));
\t\t\tgoto cleanup;
\t\t}}
\t}}
\tif (write_files && opt->out_mp4_path != NULL) {{
\t\tuint32_t fourcc = (cfg.codec == VAYU_VENUS_CODEC_HEVC) ?
\t\t    VAYU_MP4_CODEC_HVC1 : VAYU_MP4_CODEC_AVC1;
\t\tuint64_t mac_now = (uint64_t)time(NULL) + VENUS_CTL_MAC_EPOCH_OFFSET;
\t\tif (vayu_mp4_mux_open_path(&mux, opt->out_mp4_path, fourcc,
\t\t    cfg.width, cfg.height, false, mac_now) != VAYU_MP4_OK) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: vayu_mp4_mux_open_path(%s) failed\\n", opt->out_mp4_path);
\t\t\tgoto cleanup;
\t\t}}
\t\tmux_open = true;
\t}}

\tfor (uint32_t i = 0u; i < opt->frames; i++) {{
\t\tstruct vayu_venus_frame fr;
\t\tstruct venus_e2e_sample_stats vcl_st;
\t\tsize_t avcc_len = 0, vcl_len = 0, rt_len = 0;
\t\tuint32_t nals = 0, rt_nals = 0;
\t\tbool force_kf = (i == 0u) ||
\t\t    (opt->keyframe_interval > 0u && (i % opt->keyframe_interval) == 0u);

\t\tfill_synthetic_nv12(nv12, cfg.width, cfg.height, i);

\t\tmemset(&fr, 0, sizeof(fr));
\t\tfr.magic = VAYU_VENUS_MAGIC;
\t\tfr.abi_version = VAYU_VENUS_ABI_VER;
\t\tfr.session_id = cfg.session_id;
\t\tfr.flags = force_kf ? VAYU_VENUS_FRAME_KEYFRAME : 0u;
\t\tfr.pts_us = (uint64_t)i * (1000000ull / cfg.fps);
\t\tfr.in_ptr = (uint64_t)(uintptr_t)nv12;
\t\tfr.in_bytes = (uint32_t)nv12_sz;
\t\tfr.in_stride_y = cfg.width;
\t\tfr.out_ptr = (uint64_t)(uintptr_t)out_annexb;
\t\tfr.out_capacity = (uint32_t)out_cap;
\t\tfr.timeout_ms = opt->timeout_ms;

\t\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_PROCESS_FRAME, &fr) != 0) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: session %u frame %u PROCESS_FRAME failed: %s\\n",
\t\t\t    session_idx, i, strerror(errno));
\t\t\tgoto cleanup;
\t\t}}
\t\tif (fr.out_bytes == 0u || fr.out_bytes > out_cap) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: frame %u bad out_bytes=%u\\n", i, fr.out_bytes);
\t\t\tgoto cleanup;
\t\t}}

\t\tif (es_fd >= 0) {{
\t\t\tif (vayu_mp4_write_all(es_fd, out_annexb, fr.out_bytes) != VAYU_MP4_OK) {{
\t\t\t\tfprintf(stderr, "venus_vt_ctl: write(%s) failed\\n", opt->out_es_path);
\t\t\t\tgoto cleanup;
\t\t\t}}
\t\t}}
\t\ttotal_es_bytes += fr.out_bytes;

\t\tif (venus_conv_annexb_to_avcc(out_annexb, fr.out_bytes, avcc, avcc_cap,
\t\t    &avcc_len, &nals) != VENUS_CONV_OK || nals == 0u) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: frame %u invalid Annex-B bitstream (%u bytes)\\n",
\t\t\t    i, fr.out_bytes);
\t\t\tgoto cleanup;
\t\t}}
\t\tif (venus_conv_avcc_to_annexb(avcc, avcc_len, rt_annexb, avcc_cap,
\t\t    &rt_len, &rt_nals) != VENUS_CONV_OK || rt_nals != nals) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: frame %u AVCC->Annex-B round-trip mismatch\\n", i);
\t\t\tgoto cleanup;
\t\t}}
\t\ttotal_nals += nals;

\t\tif (cfg.codec == VAYU_VENUS_CODEC_HEVC) {{
\t\t\tstruct venus_hevc_ps ps;
\t\t\tif (venus_conv_extract_hevc_ps(out_annexb, fr.out_bytes, &ps) == VENUS_CONV_OK) {{
\t\t\t\tif (ps.has_vps) vps_seen = true;
\t\t\t\tif (ps.has_sps) sps_seen = true;
\t\t\t\tif (ps.has_pps) pps_seen = true;
\t\t\t\tif (ps.has_idr) idr_frames++;
\t\t\t\tif (mux_open && !mp4_cfg_set && ps.has_vps && ps.has_sps && ps.has_pps) {{
\t\t\t\t\tuint8_t hvcc[4096];
\t\t\t\t\tsize_t hvcc_len = 0;
\t\t\t\t\tif (venus_e2e_build_hvcc_config(
\t\t\t\t\t    out_annexb + ps.vps.offset, ps.vps.length,
\t\t\t\t\t    out_annexb + ps.sps.offset, ps.sps.length,
\t\t\t\t\t    out_annexb + ps.pps.offset, ps.pps.length,
\t\t\t\t\t    hvcc, sizeof(hvcc), &hvcc_len) == VENUS_CONV_OK &&
\t\t\t\t\t    vayu_mp4_mux_set_config(&mux, hvcc, hvcc_len) == VAYU_MP4_OK) {{
\t\t\t\t\t\tmp4_cfg_set = true;
\t\t\t\t\t}}
\t\t\t\t}}
\t\t\t}}
\t\t}} else {{
\t\t\tstruct venus_h264_ps ps;
\t\t\tif (venus_conv_extract_h264_ps(out_annexb, fr.out_bytes, &ps) == VENUS_CONV_OK) {{
\t\t\t\tif (ps.has_sps) sps_seen = true;
\t\t\t\tif (ps.has_pps) pps_seen = true;
\t\t\t\tif (ps.has_idr) idr_frames++;
\t\t\t\tif (mux_open && !mp4_cfg_set && ps.has_sps && ps.has_pps) {{
\t\t\t\t\tuint8_t avcc_cfg[4096];
\t\t\t\t\tsize_t avcc_cfg_len = 0;
\t\t\t\t\tif (venus_e2e_build_avcc_config(
\t\t\t\t\t    out_annexb + ps.sps.offset, ps.sps.length,
\t\t\t\t\t    out_annexb + ps.pps.offset, ps.pps.length,
\t\t\t\t\t    avcc_cfg, sizeof(avcc_cfg), &avcc_cfg_len) == VENUS_CONV_OK &&
\t\t\t\t\t    vayu_mp4_mux_set_config(&mux, avcc_cfg, avcc_cfg_len) == VAYU_MP4_OK) {{
\t\t\t\t\t\tmp4_cfg_set = true;
\t\t\t\t\t}}
\t\t\t\t}}
\t\t\t}}
\t\t}}

\t\tif (venus_e2e_annexb_to_avcc_vcl(out_annexb, fr.out_bytes, cfg.codec,
\t\t    vcl_avcc, avcc_cap, &vcl_len, &vcl_st) != VENUS_CONV_OK) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: frame %u VCL conversion failed\\n", i);
\t\t\tgoto cleanup;
\t\t}}
\t\tif (vcl_st.vcl_nals > 0u && vcl_len > 0u) {{
\t\t\tvcl_frames++;
\t\t\tif (mux_open) {{
\t\t\t\tint64_t pts90k = (int64_t)i * (int64_t)(VAYU_MP4_TIMESCALE / cfg.fps);
\t\t\t\tuint32_t dur90k = VAYU_MP4_TIMESCALE / cfg.fps;
\t\t\t\tif (vayu_mp4_mux_write_sample(&mux, vcl_avcc, vcl_len, pts90k, pts90k,
\t\t\t\t    dur90k, vcl_st.has_idr) != VAYU_MP4_OK) {{
\t\t\t\t\tfprintf(stderr, "venus_vt_ctl: MP4 write_sample failed at frame %u\\n", i);
\t\t\t\t\tgoto cleanup;
\t\t\t\t}}
\t\t\t}}
\t\t}}
\t}}

\tif (opt->do_flush) {{
\t\tmemset(&ctl, 0, sizeof(ctl));
\t\tctl.magic = VAYU_VENUS_MAGIC;
\t\tctl.abi_version = VAYU_VENUS_ABI_VER;
\t\tctl.session_id = cfg.session_id;
\t\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_FLUSH, &ctl) != 0) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: FLUSH[%u] failed: %s\\n", session_idx, strerror(errno));
\t\t\tgoto cleanup;
\t\t}}
\t}}

\tif (!sps_seen || !pps_seen || (cfg.codec == VAYU_VENUS_CODEC_HEVC && !vps_seen) ||
\t    idr_frames == 0u || vcl_frames == 0u) {{
\t\tfprintf(stderr, "venus_vt_ctl: FAIL: missing headers/IDR (vps=%d sps=%d pps=%d idr=%u vcl=%u)\\n",
\t\t    vps_seen ? 1 : 0, sps_seen ? 1 : 0, pps_seen ? 1 : 0, idr_frames, vcl_frames);
\t\tgoto cleanup;
\t}}

\tif (mux_open) {{
\t\tuint32_t fourcc = (cfg.codec == VAYU_VENUS_CODEC_HEVC) ?
\t\t    VAYU_MP4_CODEC_HVC1 : VAYU_MP4_CODEC_AVC1;
\t\tif (vayu_mp4_mux_finish(&mux) != VAYU_MP4_OK) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: MP4 finish failed on %s\\n", opt->out_mp4_path);
\t\t\tmux_open = false;
\t\t\tgoto cleanup;
\t\t}}
\t\tmux_open = false;
\t\tif (!verify_mp4_file(opt->out_mp4_path, fourcc, cfg.width, cfg.height)) {{
\t\t\tgoto cleanup;
\t\t}}
\t}}

\tprintf("venus_vt_ctl: PASS[%u]: encoded %u frames (%s %ux%u, %llu B), %u NALs "
\t    "(vps=%d sps=%d pps=%d idr=%u vcl=%u)%s%s\\n",
\t    session_idx, opt->frames, cfg.codec == VAYU_VENUS_CODEC_HEVC ? "HEVC" : "H.264",
\t    cfg.width, cfg.height, (unsigned long long)total_es_bytes, total_nals,
\t    vps_seen ? 1 : 0, sps_seen ? 1 : 0, pps_seen ? 1 : 0, idr_frames, vcl_frames,
\t    (write_files && opt->out_es_path != NULL) ? " ES=OK" : "",
\t    (write_files && opt->out_mp4_path != NULL) ? " MP4=OK" : "");
\trc = 0;

cleanup:
\tif (mux_open) {{
\t\tvayu_mp4_mux_abort(&mux);
\t}}
\tif (es_fd >= 0) {{
\t\tclose(es_fd);
\t}}
\tif (session_open && fd >= 0) {{
\t\tmemset(&ctl, 0, sizeof(ctl));
\t\tctl.magic = VAYU_VENUS_MAGIC;
\t\tctl.abi_version = VAYU_VENUS_ABI_VER;
\t\tctl.session_id = cfg.session_id;
\t\tif (ioctl(fd, (unsigned long)VAYU_VENUS_IOC_SESSION_CLOSE, &ctl) != 0) {{
\t\t\tfprintf(stderr, "venus_vt_ctl: SESSION_CLOSE warning: %s\\n", strerror(errno));
\t\t}}
\t}}
\tif (fd >= 0) {{
\t\tclose(fd);
\t}}
\tfree(nv12);
\tfree(out_annexb);
\tfree(avcc);
\tfree(vcl_avcc);
\tfree(rt_annexb);
\treturn rc;
}}

static int
run_encode_selftest(const struct ctl_opts *opt)
{{
\tstruct vayu_venus_caps caps;
\tint err = 0;

\tif (!probe_device(opt->dev_path, &caps, &err)) {{
\t\tprintf("venus_vt_ctl: %s unavailable (errno=%d, state=%u) -> clean fallback to VCPHEVC/H264SW\\n",
\t\t    opt->dev_path, err, caps.state);
\t\treturn opt->allow_fallback ? 0 : 2;
\t}}

\tprintf("venus_vt_ctl: %s READY: abi=%u codecs=%#x dirs=%#x pixfmts=%#x max=%ux%u pool=%uB hw=%#x fw=\\"%s\\"\\n",
\t    opt->dev_path, caps.abi_version, caps.codecs, caps.dirs, caps.pixfmts,
\t    caps.max_width, caps.max_height, caps.pool_bytes, caps.hw_version, caps.fw_version);

\tif (opt->probe_only) {{
\t\treturn 0;
\t}}

\tuint32_t sessions = opt->sessions > 0u ? opt->sessions : 1u;
\tfor (uint32_t s = 0u; s < sessions; s++) {{
\t\tint rc = run_one_session(opt, &caps, s);
\t\tif (rc != 0) {{
\t\t\treturn rc;
\t\t}}
\t}}
\treturn 0;
}}

static void
usage(const char *prog)
{{
\tfprintf(stderr,
\t    "Usage: %s [--dev PATH] [--h264|--hevc] [--width W] [--height H] [--frames N]\\n"
\t    "          [--fps N] [--bitrate BPS] [--gop N] [--sessions N] [--timeout MS]\\n"
\t    "          [--out-es PATH] [--out-mp4 PATH] [--probe] [--flush] [--reset]\\n"
\t    "          [--allow-fallback] [--selftest-fallback]\\n", prog);
}}

int
main(int argc, char **argv)
{{
\tstruct ctl_opts opt;

\tmemset(&opt, 0, sizeof(opt));
\topt.dev_path = VAYU_VENUS_DEV_PATH;
\topt.codec = VAYU_VENUS_CODEC_HEVC;
\topt.width = 1280u;
\topt.height = 720u;
\topt.fps = 30u;
\topt.bitrate = 4000000u;
\topt.frames = 30u;
\topt.sessions = 1u;
\topt.keyframe_interval = 30u;
\topt.timeout_ms = 1500u;

\tfor (int i = 1; i < argc; i++) {{
\t\tif (strcmp(argv[i], "--dev") == 0 && i + 1 < argc) {{
\t\t\topt.dev_path = argv[++i];
\t\t}} else if (strcmp(argv[i], "--out-es") == 0 && i + 1 < argc) {{
\t\t\topt.out_es_path = argv[++i];
\t\t}} else if (strcmp(argv[i], "--out-mp4") == 0 && i + 1 < argc) {{
\t\t\topt.out_mp4_path = argv[++i];
\t\t}} else if (strcmp(argv[i], "--h264") == 0) {{
\t\t\topt.codec = VAYU_VENUS_CODEC_H264;
\t\t}} else if (strcmp(argv[i], "--hevc") == 0) {{
\t\t\topt.codec = VAYU_VENUS_CODEC_HEVC;
\t\t}} else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {{
\t\t\topt.width = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {{
\t\t\topt.height = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {{
\t\t\topt.fps = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--bitrate") == 0 && i + 1 < argc) {{
\t\t\topt.bitrate = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--gop") == 0 && i + 1 < argc) {{
\t\t\topt.keyframe_interval = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {{
\t\t\topt.frames = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--sessions") == 0 && i + 1 < argc) {{
\t\t\topt.sessions = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {{
\t\t\topt.timeout_ms = (uint32_t)strtoul(argv[++i], NULL, 0);
\t\t}} else if (strcmp(argv[i], "--probe") == 0) {{
\t\t\topt.probe_only = true;
\t\t}} else if (strcmp(argv[i], "--flush") == 0) {{
\t\t\topt.do_flush = true;
\t\t}} else if (strcmp(argv[i], "--reset") == 0) {{
\t\t\topt.do_reset = true;
\t\t}} else if (strcmp(argv[i], "--allow-fallback") == 0) {{
\t\t\topt.allow_fallback = true;
\t\t}} else if (strcmp(argv[i], "--selftest-fallback") == 0) {{
\t\t\topt.selftest_fallback = true;
\t\t}} else {{
\t\t\tusage(argv[0]);
\t\t\treturn 2;
\t\t}}
\t}}

\tif (opt.selftest_fallback) {{
\t\treturn run_fallback_selftest();
\t}}
\treturn run_encode_selftest(&opt);
}}
"""
    check_brace_balance(new_src, path)
    if not check_only:
        atomic_write(path, new_src)
        dst_dir = os.path.dirname(os.path.abspath(path))
        for hdr_src in [
            os.path.join(HERE, "vayu_venus_vt_e2e.h"),
            os.path.join(ROOT, "f40-work", "n01_i27_replay_mux", "vayu_mp4_mux.h"),
        ]:
            if os.path.exists(hdr_src):
                dst_hdr = os.path.join(dst_dir, os.path.basename(hdr_src))
                if os.path.abspath(hdr_src) != os.path.abspath(dst_hdr):
                    shutil.copyfile(hdr_src, dst_hdr)
    return "PATCHED"


def patch_libhakios_venus_vt_m(path: str, check_only: bool = False) -> str:
    src = open(path, "r", encoding="utf-8").read()
    if M_VT_M_E2E in src:
        check_brace_balance(src, path)
        return "ALREADY_APPLIED"

    if "/* F44_09_VENUS_VT_BRIDGE */" not in src:
        raise RuntimeError(
            f"{path}: apply f44_09/apply_f44_09_i27_vt_and_calm.py --venus-vt first"
        )

    # 1. Include vayu_venus_vt_e2e.h
    a1 = '#include "vayu_venus_vt_f44_logic.h"'
    r1 = (
        f'{M_VT_M_E2E}\n'
        '#include "vayu_venus_vt_f44_logic.h"\n'
        '#include "vayu_venus_vt_e2e.h"'
    )
    if a1 not in src:
        raise RuntimeError(f"{path}: cannot locate vayu_venus_vt_f44_logic.h include")
    src = src.replace(a1, r1, 1)

    # 2. Support 32BGRA in addition to NV12 ('420v'/'420f') via venus_e2e_bgra_to_nv12()
    a2 = (
        "static bool\n"
        "venus_nv12_pack(const struct venus_nv12_view *v, uint8_t *dst, size_t dst_cap, size_t *out_bytes)\n"
        "{\n"
        "\tuint64_t need = 0;\n"
        "\tuint32_t uv_h;\n"
        "\n"
        "\tif (v == NULL || dst == NULL || out_bytes == NULL) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tif (!vayu_venus_nv12_bytes(v->width, v->width, v->height, v->height, &need) ||\n"
        "\t    need > (uint64_t)dst_cap) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tfor (uint32_t r = 0u; r < v->height; r++) {\n"
        "\t\tmemcpy(dst + (size_t)r * v->width,\n"
        "\t\t    v->y_ptr + (size_t)r * v->y_stride, v->width);\n"
        "\t}\n"
        "\tuv_h = v->height / 2u;\n"
        "\tfor (uint32_t r = 0u; r < uv_h; r++) {\n"
        "\t\tmemcpy(dst + (size_t)v->height * v->width + (size_t)r * v->width,\n"
        "\t\t    v->uv_ptr + (size_t)r * v->uv_stride, v->width);\n"
        "\t}\n"
        "\t*out_bytes = (size_t)need;\n"
        "\treturn true;\n"
        "}"
    )
    r2 = a2 + (
        "\n\n"
        "static bool\n"
        "venus_pxbuf_to_nv12(CVPixelBufferRef pxbuf, uint8_t *dst, size_t dst_cap,\n"
        "    uint32_t expect_w, uint32_t expect_h, size_t *out_bytes, uint32_t *out_surf_id)\n"
        "{\n"
        "\tstruct venus_nv12_view view;\n"
        "\tif (out_surf_id != NULL) {\n"
        "\t\t*out_surf_id = 0u;\n"
        "\t}\n"
        "\tif (venus_nv12_lock(pxbuf, &view)) {\n"
        "\t\tbool ok = (view.width == expect_w && view.height == expect_h) &&\n"
        "\t\t    venus_nv12_pack(&view, dst, dst_cap, out_bytes);\n"
        "\t\tif (ok && out_surf_id != NULL) {\n"
        "\t\t\t*out_surf_id = view.iosurface_id;\n"
        "\t\t}\n"
        "\t\tvenus_nv12_unlock(&view);\n"
        "\t\treturn ok;\n"
        "\t}\n"
        "\t/* F45-07: accept 32BGRA frames from vayu_screenrec / AVAssetWriter */\n"
        "\tif (CVPixelBufferGetPixelFormatType(pxbuf) != kCVPixelFormatType_32BGRA) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tif (CVPixelBufferLockBaseAddress(pxbuf, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tuint32_t w = (uint32_t)CVPixelBufferGetWidth(pxbuf);\n"
        "\tuint32_t h = (uint32_t)CVPixelBufferGetHeight(pxbuf);\n"
        "\tuint32_t stride = (uint32_t)CVPixelBufferGetBytesPerRow(pxbuf);\n"
        "\tconst uint8_t *base = (const uint8_t *)CVPixelBufferGetBaseAddress(pxbuf);\n"
        "\tIOSurfaceRef surf = CVPixelBufferGetIOSurface(pxbuf);\n"
        "\tif (surf != NULL && out_surf_id != NULL) {\n"
        "\t\t*out_surf_id = (uint32_t)IOSurfaceGetID(surf);\n"
        "\t}\n"
        "\tbool ok = (w == expect_w && h == expect_h) &&\n"
        "\t    venus_e2e_bgra_to_nv12(base, w, h, stride, false, dst, dst_cap, out_bytes);\n"
        "\tCVPixelBufferUnlockBaseAddress(pxbuf, kCVPixelBufferLock_ReadOnly);\n"
        "\treturn ok;\n"
        "}"
    )
    if a2 not in src:
        raise RuntimeError(f"{path}: cannot locate venus_nv12_pack anchor")
    src = src.replace(a2, r2, 1)

    # 3. Fix g_vt_caps snapshot under g_vt_mu in hakios_venus_vt_encoder_create()
    a3 = (
        "\tpthread_mutex_lock(&g_vt_mu);\n"
        "\tif (!g_vt_hw_available || g_vt_fallback_latched) {\n"
        "\t\tpthread_mutex_unlock(&g_vt_mu);\n"
        "\t\treturn NULL;\n"
        "\t}\n"
        "\tpthread_mutex_unlock(&g_vt_mu);"
    )
    r3 = (
        "\tstruct vayu_venus_caps caps_snap;\n"
        "\tpthread_mutex_lock(&g_vt_mu);\n"
        "\tif (!g_vt_hw_available || g_vt_fallback_latched) {\n"
        "\t\tpthread_mutex_unlock(&g_vt_mu);\n"
        "\t\treturn NULL;\n"
        "\t}\n"
        "\tcaps_snap = g_vt_caps;\n"
        "\tpthread_mutex_unlock(&g_vt_mu);"
    )
    if a3 not in src:
        raise RuntimeError(f"{path}: cannot locate encoder_create g_vt_mu anchor")
    src = src.replace(a3, r3, 1)

    a3b = "vayu_venus_validate_cfg(&enc->cfg, g_vt_caps.max_width, g_vt_caps.max_height)"
    r3b = "vayu_venus_validate_cfg(&enc->cfg, caps_snap.max_width, caps_snap.max_height)"
    if a3b not in src:
        raise RuntimeError(f"{path}: cannot locate encoder_create validate_cfg anchor")
    src = src.replace(a3b, r3b, 1)

    # 4. Upgrade hakios_venus_vt_encode_pixelbuffer() -> timed helper + VCL-only AVCC/HVCC + BGRA
    a4 = (
        '__attribute__((visibility("default")))\n'
        "OSStatus\n"
        "hakios_venus_vt_encode_pixelbuffer(struct venus_hw_encoder *enc, CVPixelBufferRef pxbuf,\n"
        "    uint64_t pts_us, bool force_keyframe, CMSampleBufferRef *out_sbuf)\n"
        "{\n"
        "\tstruct venus_nv12_view view;\n"
        "\tstruct vayu_venus_frame fr;\n"
        "\tsize_t in_bytes = 0, avcc_len = 0;\n"
        "\tuint32_t nal_count = 0;\n"
        "\tCMBlockBufferRef bbuf = NULL;\n"
        "\tCMSampleTimingInfo timing;\n"
        "\tOSStatus st;\n"
        "\n"
        "\tif (enc == NULL || pxbuf == NULL || out_sbuf == NULL) {\n"
        "\t\treturn kVTParameterErr;\n"
        "\t}\n"
        "\t*out_sbuf = NULL;\n"
        "\n"
        "\tif (!venus_nv12_lock(pxbuf, &view)) {\n"
        "\t\treturn kVTPixelTransferNotSupportedErr;\n"
        "\t}\n"
        "\tif (!venus_nv12_pack(&view, enc->in_stage, enc->in_stage_cap, &in_bytes)) {\n"
        "\t\tvenus_nv12_unlock(&view);\n"
        "\t\treturn kVTParameterErr;\n"
        "\t}\n"
        "\n"
        "\tmemset(&fr, 0, sizeof(fr));\n"
        "\tfr.magic = VAYU_VENUS_MAGIC;\n"
        "\tfr.abi_version = VAYU_VENUS_ABI_VER;\n"
        "\tfr.session_id = enc->cfg.session_id;\n"
        "\tfr.flags = force_keyframe ? VAYU_VENUS_FRAME_KEYFRAME : 0u;\n"
        "\tfr.pts_us = pts_us;\n"
        "\tfr.in_ptr = (uint64_t)(uintptr_t)enc->in_stage;\n"
        "\tfr.in_bytes = (uint32_t)in_bytes;\n"
        "\tfr.in_stride_y = view.width;\n"
        "\tfr.out_ptr = (uint64_t)(uintptr_t)enc->annexb_buf;\n"
        "\tfr.out_capacity = (uint32_t)enc->annexb_cap;\n"
        "\tfr.iosurface_id = view.iosurface_id;    /* populated for Phase-2; Phase 1 uses in_ptr */\n"
        "\tfr.timeout_ms = VENUS_VT_TIMEOUT_MS;\n"
        "\tvenus_nv12_unlock(&view);\n"
        "\n"
        "\tif (ioctl(enc->fd, (unsigned long)VAYU_VENUS_IOC_PROCESS_FRAME, &fr) != 0) {\n"
        "\t\tif (errno == EIO || errno == ENODEV || errno == ETIMEDOUT) {\n"
        "\t\t\tpthread_mutex_lock(&g_vt_mu);\n"
        "\t\t\tg_vt_fallback_latched = true;\n"
        "\t\t\tpthread_mutex_unlock(&g_vt_mu);\n"
        "\t\t}\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\tif (fr.out_bytes == 0u || fr.out_bytes > enc->annexb_cap) {\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\n"
        "\tbool out_has_idr = false;\n"
        "\tbool bitstream_scanned = false;\n"
        "\tif (!venus_hw_update_format_desc(enc, enc->annexb_buf, fr.out_bytes,\n"
        "\t    &out_has_idr, &bitstream_scanned)) {\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\tif (venus_conv_annexb_to_avcc(enc->annexb_buf, fr.out_bytes,\n"
        "\t    enc->avcc_buf, enc->avcc_cap, &avcc_len, &nal_count) != VENUS_CONV_OK ||\n"
        "\t    avcc_len == 0u) {\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\n"
        "\tst = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, avcc_len,\n"
        "\t    kCFAllocatorDefault, NULL, 0, avcc_len, kCMBlockBufferAssureMemoryNowFlag, &bbuf);\n"
        "\tif (st != noErr || bbuf == NULL) {\n"
        "\t\treturn kVTAllocationFailedErr;\n"
        "\t}\n"
        "\tst = CMBlockBufferReplaceDataBytes(enc->avcc_buf, bbuf, 0, avcc_len);\n"
        "\tif (st != noErr) {\n"
        "\t\tCFRelease(bbuf);\n"
        "\t\treturn st;\n"
        "\t}\n"
        "\n"
        "\ttiming.duration = CMTimeMake(1, (int32_t)enc->cfg.fps);\n"
        "\ttiming.presentationTimeStamp = CMTimeMake((int64_t)pts_us, 1000000);\n"
        "\ttiming.decodeTimeStamp = kCMTimeInvalid;\n"
        "\n"
        "\tst = CMSampleBufferCreateReady(kCFAllocatorDefault, bbuf, enc->fmt_desc,\n"
        "\t    1, 1, &timing, 1, &avcc_len, out_sbuf);\n"
        "\tCFRelease(bbuf);\n"
        "\t/* F44_09_NOTSYNC_ATTACHMENT */\n"
        "\tif (st == noErr && *out_sbuf != NULL) {\n"
        "\t\tstruct vayu_vt_sync_decision sync_dec =\n"
        "\t\t    vayu_venus_vt_classify_sync(fr.flags, out_has_idr, bitstream_scanned);\n"
        "\t\tCFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(*out_sbuf, true);\n"
        "\t\tif (attachments != NULL && CFArrayGetCount(attachments) > 0) {\n"
        "\t\t\tCFMutableDictionaryRef att =\n"
        "\t\t\t    (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);\n"
        "\t\t\tif (att != NULL) {\n"
        "\t\t\t\tif (sync_dec.attach_not_sync_true) {\n"
        "\t\t\t\t\tCFDictionarySetValue(att, kCMSampleAttachmentKey_NotSync,\n"
        "\t\t\t\t\t    kCFBooleanTrue);\n"
        "\t\t\t\t} else {\n"
        "\t\t\t\t\tCFDictionaryRemoveValue(att, kCMSampleAttachmentKey_NotSync);\n"
        "\t\t\t\t\tif (sync_dec.attach_depends_on_others_false) {\n"
        "\t\t\t\t\t\tCFDictionarySetValue(att,\n"
        "\t\t\t\t\t\t    kCMSampleAttachmentKey_DependsOnOthers,\n"
        "\t\t\t\t\t\t    kCFBooleanFalse);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn st;\n"
        "}"
    )
    r4 = (
        '__attribute__((visibility("default")))\n'
        "OSStatus\n"
        "hakios_venus_vt_encode_pixelbuffer_timed(struct venus_hw_encoder *enc, CVPixelBufferRef pxbuf,\n"
        "    CMTime pts, CMTime duration, uint64_t frame_index, bool force_keyframe,\n"
        "    CMSampleBufferRef *out_sbuf)\n"
        "{\n"
        "\tstruct vayu_venus_frame fr;\n"
        "\tstruct venus_e2e_sample_stats vcl_st;\n"
        "\tstruct vayu_venus_e2e_timing plan;\n"
        "\tsize_t in_bytes = 0, avcc_len = 0;\n"
        "\tuint32_t surf_id = 0u;\n"
        "\tCMBlockBufferRef bbuf = NULL;\n"
        "\tCMSampleTimingInfo timing;\n"
        "\tOSStatus st;\n"
        "\n"
        "\tif (enc == NULL || pxbuf == NULL || out_sbuf == NULL) {\n"
        "\t\treturn kVTParameterErr;\n"
        "\t}\n"
        "\t*out_sbuf = NULL;\n"
        "\n"
        "\tif (!venus_pxbuf_to_nv12(pxbuf, enc->in_stage, enc->in_stage_cap,\n"
        "\t    enc->cfg.width, enc->cfg.height, &in_bytes, &surf_id)) {\n"
        "\t\treturn kVTPixelTransferNotSupportedErr;\n"
        "\t}\n"
        "\n"
        "\tplan = vayu_venus_e2e_plan_timing(\n"
        "\t    pts.value, pts.timescale, CMTIME_IS_NUMERIC(pts),\n"
        "\t    duration.value, duration.timescale, CMTIME_IS_NUMERIC(duration),\n"
        "\t    frame_index, enc->cfg.fps);\n"
        "\n"
        "\tmemset(&fr, 0, sizeof(fr));\n"
        "\tfr.magic = VAYU_VENUS_MAGIC;\n"
        "\tfr.abi_version = VAYU_VENUS_ABI_VER;\n"
        "\tfr.session_id = enc->cfg.session_id;\n"
        "\tfr.flags = force_keyframe ? VAYU_VENUS_FRAME_KEYFRAME : 0u;\n"
        "\tfr.pts_us = plan.pts_us;\n"
        "\tfr.in_ptr = (uint64_t)(uintptr_t)enc->in_stage;\n"
        "\tfr.in_bytes = (uint32_t)in_bytes;\n"
        "\tfr.in_stride_y = enc->cfg.width;\n"
        "\tfr.out_ptr = (uint64_t)(uintptr_t)enc->annexb_buf;\n"
        "\tfr.out_capacity = (uint32_t)enc->annexb_cap;\n"
        "\tfr.iosurface_id = surf_id;\n"
        "\tfr.timeout_ms = VENUS_VT_TIMEOUT_MS;\n"
        "\n"
        "\tif (ioctl(enc->fd, (unsigned long)VAYU_VENUS_IOC_PROCESS_FRAME, &fr) != 0) {\n"
        "\t\tif (vayu_venus_vt_errno_latches_fallback(errno)) {\n"
        "\t\t\tpthread_mutex_lock(&g_vt_mu);\n"
        "\t\t\tg_vt_fallback_latched = true;\n"
        "\t\t\tpthread_mutex_unlock(&g_vt_mu);\n"
        "\t\t}\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\tif (fr.out_bytes == 0u || fr.out_bytes > enc->annexb_cap) {\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\n"
        "\tbool out_has_idr = false;\n"
        "\tbool bitstream_scanned = false;\n"
        "\tif (!venus_hw_update_format_desc(enc, enc->annexb_buf, fr.out_bytes,\n"
        "\t    &out_has_idr, &bitstream_scanned)) {\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\tif (venus_e2e_annexb_to_avcc_vcl(enc->annexb_buf, fr.out_bytes, enc->cfg.codec,\n"
        "\t    enc->avcc_buf, enc->avcc_cap, &avcc_len, &vcl_st) != VENUS_CONV_OK) {\n"
        "\t\treturn kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\t/* CSD-only packet (VPS/SPS/PPS without VCL slice): fmt_desc cached, no sample emitted. */\n"
        "\tif (vcl_st.vcl_nals == 0u || avcc_len == 0u) {\n"
        "\t\treturn vcl_st.has_csd ? noErr : kVTVideoEncoderMalfunctionErr;\n"
        "\t}\n"
        "\n"
        "\tst = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, avcc_len,\n"
        "\t    kCFAllocatorDefault, NULL, 0, avcc_len, kCMBlockBufferAssureMemoryNowFlag, &bbuf);\n"
        "\tif (st != noErr || bbuf == NULL) {\n"
        "\t\treturn kVTAllocationFailedErr;\n"
        "\t}\n"
        "\tst = CMBlockBufferReplaceDataBytes(enc->avcc_buf, bbuf, 0, avcc_len);\n"
        "\tif (st != noErr) {\n"
        "\t\tCFRelease(bbuf);\n"
        "\t\treturn st;\n"
        "\t}\n"
        "\n"
        "\ttiming.duration = CMTimeMake(plan.dur_val, plan.dur_scale);\n"
        "\ttiming.presentationTimeStamp = CMTimeMake(plan.pts_val, plan.pts_scale);\n"
        "\ttiming.decodeTimeStamp = kCMTimeInvalid;\n"
        "\n"
        "\tst = CMSampleBufferCreateReady(kCFAllocatorDefault, bbuf, enc->fmt_desc,\n"
        "\t    1, 1, &timing, 1, &avcc_len, out_sbuf);\n"
        "\tCFRelease(bbuf);\n"
        "\t/* F44_09_NOTSYNC_ATTACHMENT */\n"
        "\tif (st == noErr && *out_sbuf != NULL) {\n"
        "\t\tstruct vayu_vt_sync_decision sync_dec =\n"
        "\t\t    vayu_venus_vt_classify_sync(fr.flags, out_has_idr || vcl_st.has_idr, bitstream_scanned);\n"
        "\t\tCFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(*out_sbuf, true);\n"
        "\t\tif (attachments != NULL && CFArrayGetCount(attachments) > 0) {\n"
        "\t\t\tCFMutableDictionaryRef att =\n"
        "\t\t\t    (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);\n"
        "\t\t\tif (att != NULL) {\n"
        "\t\t\t\tif (sync_dec.attach_not_sync_true) {\n"
        "\t\t\t\t\tCFDictionarySetValue(att, kCMSampleAttachmentKey_NotSync,\n"
        "\t\t\t\t\t    kCFBooleanTrue);\n"
        "\t\t\t\t} else {\n"
        "\t\t\t\t\tCFDictionaryRemoveValue(att, kCMSampleAttachmentKey_NotSync);\n"
        "\t\t\t\t\tif (sync_dec.attach_depends_on_others_false) {\n"
        "\t\t\t\t\t\tCFDictionarySetValue(att,\n"
        "\t\t\t\t\t\t    kCMSampleAttachmentKey_DependsOnOthers,\n"
        "\t\t\t\t\t\t    kCFBooleanFalse);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn st;\n"
        "}\n"
        "\n"
        '__attribute__((visibility("default")))\n'
        "OSStatus\n"
        "hakios_venus_vt_encode_pixelbuffer(struct venus_hw_encoder *enc, CVPixelBufferRef pxbuf,\n"
        "    uint64_t pts_us, bool force_keyframe, CMSampleBufferRef *out_sbuf)\n"
        "{\n"
        "\treturn hakios_venus_vt_encode_pixelbuffer_timed(enc, pxbuf,\n"
        "\t    CMTimeMake((int64_t)pts_us, 1000000), kCMTimeInvalid, 0u, force_keyframe, out_sbuf);\n"
        "}"
    )
    if a4 not in src:
        raise RuntimeError(f"{path}: cannot locate hakios_venus_vt_encode_pixelbuffer anchor")
    src = src.replace(a4, r4, 1)

    # 5. Lock st->lock in venus_cm_copy_property()
    a5 = (
        "static OSStatus\n"
        "venus_cm_copy_property(vayu_cm_base_obj_t obj, CFStringRef key, CFAllocatorRef alloc, void *out_val)\n"
        "{\n"
        "\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n"
        "\tif (st == NULL || key == NULL || out_val == NULL) {\n"
        "\t\treturn kVTParameterErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, CFSTR(\"UsingHardwareAcceleratedVideoEncoder\"))) {\n"
        "\t\t*(CFBooleanRef *)out_val = kCFBooleanTrue;\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate)) {\n"
        "\t\tint32_t br = (int32_t)st->bitrate;\n"
        "\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &br);\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate)) {\n"
        "\t\tint32_t fps = (int32_t)st->fps;\n"
        "\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &fps);\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {\n"
        "\t\tint32_t kf = (int32_t)st->max_kf_interval;\n"
        "\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &kf);\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_RealTime)) {\n"
        "\t\t*(CFBooleanRef *)out_val = st->realtime ? kCFBooleanTrue : kCFBooleanFalse;\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\treturn kVTPropertyNotSupportedErr;\n"
        "}"
    )
    r5 = (
        "static OSStatus\n"
        "venus_cm_copy_property(vayu_cm_base_obj_t obj, CFStringRef key, CFAllocatorRef alloc, void *out_val)\n"
        "{\n"
        "\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n"
        "\tif (st == NULL || !st->lock_inited || key == NULL || out_val == NULL) {\n"
        "\t\treturn kVTParameterErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, CFSTR(\"UsingHardwareAcceleratedVideoEncoder\"))) {\n"
        "\t\t*(CFBooleanRef *)out_val = kCFBooleanTrue;\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tpthread_mutex_lock(&st->lock);\n"
        "\tint32_t br = (int32_t)st->bitrate;\n"
        "\tint32_t fps = (int32_t)st->fps;\n"
        "\tint32_t kf = (int32_t)st->max_kf_interval;\n"
        "\tbool rt = st->realtime;\n"
        "\tpthread_mutex_unlock(&st->lock);\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate)) {\n"
        "\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &br);\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate)) {\n"
        "\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &fps);\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {\n"
        "\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &kf);\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\tif (CFEqual(key, kVTCompressionPropertyKey_RealTime)) {\n"
        "\t\t*(CFBooleanRef *)out_val = rt ? kCFBooleanTrue : kCFBooleanFalse;\n"
        "\t\treturn noErr;\n"
        "\t}\n"
        "\treturn kVTPropertyNotSupportedErr;\n"
        "}"
    )
    if a5 not in src:
        raise RuntimeError(f"{path}: cannot locate venus_cm_copy_property anchor")
    src = src.replace(a5, r5, 1)

    # 6. Wire exact CMTime pts + duration into venus_vt_encode_frame()
    a6 = (
        "\t(void)duration;\n"
        "\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);"
    )
    r6 = "\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);"
    if a6 not in src:
        raise RuntimeError(f"{path}: cannot locate venus_vt_encode_frame duration anchor")
    src = src.replace(a6, r6, 1)

    a6b = (
        "\tuint64_t fallback_pts = st->frame_index * (1000000ull / (uint64_t)vayu_venus_vt_clamp_fps(st->fps));\n"
        "\tuint64_t pts_us = vayu_venus_vt_cmtime_to_us(pts.value, pts.timescale, fallback_pts);\n"
        "\terr = hakios_venus_vt_encode_pixelbuffer(st->hw, image_buffer, pts_us, force_kf, &sbuf);"
    )
    r6b = (
        "\terr = hakios_venus_vt_encode_pixelbuffer_timed(st->hw, image_buffer,\n"
        "\t    pts, duration, st->frame_index, force_kf, &sbuf);"
    )
    if a6b not in src:
        raise RuntimeError(f"{path}: cannot locate venus_vt_encode_frame call anchor")
    src = src.replace(a6b, r6b, 1)

    # 7. Avoid redundant extra open/close probe fd in venus_vt_create_cm_encoder()
    a7 = (
        "\tstruct vayu_venus_caps probe;\n"
        "\tvayu_cm_base_obj_t obj = NULL;\n"
        "\tstruct venus_vt_cm_storage *st;\n"
        "\tOSStatus err;\n"
        "\n"
        "\tif (out_inst == NULL) {\n"
        "\t\treturn kVTParameterErr;\n"
        "\t}\n"
        "\t*out_inst = NULL;\n"
        "\n"
        "\tpthread_mutex_lock(&g_vt_mu);\n"
        "\tbool use_hw = vayu_venus_vt_should_use_hw_bridge(g_vt_mode, g_vt_hw_available,\n"
        "\t    g_vt_fallback_latched);\n"
        "\tpthread_mutex_unlock(&g_vt_mu);\n"
        "\tif (!use_hw) {\n"
        "\t\treturn kVTCouldNotFindVideoEncoderErr;\n"
        "\t}\n"
        "\tif (!hakios_venus_vt_probe(&probe) || (probe.codecs & codec_ioctl) == 0u) {\n"
        "\t\tpthread_mutex_lock(&g_vt_mu);\n"
        "\t\tg_vt_fallback_latched = true;\n"
        "\t\tpthread_mutex_unlock(&g_vt_mu);\n"
        "\t\treturn kVTCouldNotFindVideoEncoderErr;\n"
        "\t}"
    )
    r7 = (
        "\tvayu_cm_base_obj_t obj = NULL;\n"
        "\tstruct venus_vt_cm_storage *st;\n"
        "\tOSStatus err;\n"
        "\n"
        "\tif (out_inst == NULL) {\n"
        "\t\treturn kVTParameterErr;\n"
        "\t}\n"
        "\t*out_inst = NULL;\n"
        "\n"
        "\tpthread_mutex_lock(&g_vt_mu);\n"
        "\tbool use_hw = vayu_venus_vt_should_use_hw_bridge(g_vt_mode, g_vt_hw_available,\n"
        "\t    g_vt_fallback_latched);\n"
        "\tuint32_t codecs_mask = g_vt_caps.codecs;\n"
        "\tpthread_mutex_unlock(&g_vt_mu);\n"
        "\tif (!use_hw || (codecs_mask & codec_ioctl) == 0u) {\n"
        "\t\treturn kVTCouldNotFindVideoEncoderErr;\n"
        "\t}"
    )
    if a7 not in src:
        raise RuntimeError(f"{path}: cannot locate venus_vt_create_cm_encoder probe anchor")
    src = src.replace(a7, r7, 1)

    # 8. Strictly gate HW registration in hakios_venus_vt_init() on vt_mode >= 2 && hw_ok
    a8 = (
        "\tif (!hw_ok) {\n"
        "\t\t/* Silent software fallback: register VCPHEVC for 'hvc1' (H264SW is built-in). */\n"
        "\t\tif (g_vcp_hevc_enc_create != NULL) {\n"
        "\t\t\tregister_one_encoder(register_encoder, *id_key, *name_key, *hw_key,\n"
        "\t\t\t    VENUS_VT_CODEC_HVC1,\n"
        "\t\t\t    CFSTR(\"com.apple.videotoolbox.videoencoder.hevc.vcp\"),\n"
        "\t\t\t    CFSTR(\"HEVC (VCPHEVC, software)\"),\n"
        "\t\t\t    kCFBooleanFalse, (void *)g_vcp_hevc_enc_create);\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
        "\n"
        "\tif ((caps.codecs & VAYU_VENUS_CODEC_HEVC) != 0u) {"
    )
    r8 = (
        "\tif (!vayu_venus_e2e_should_register_hw(vt_mode, hw_ok, caps.codecs,\n"
        "\t    VAYU_VENUS_CODEC_HEVC | VAYU_VENUS_CODEC_H264)) {\n"
        "\t\t/* Silent software fallback when vayu_venus_vt < 2 or /dev/vayu-venus unavailable. */\n"
        "\t\tif (g_vcp_hevc_enc_create != NULL) {\n"
        "\t\t\tregister_one_encoder(register_encoder, *id_key, *name_key, *hw_key,\n"
        "\t\t\t    VENUS_VT_CODEC_HVC1,\n"
        "\t\t\t    CFSTR(\"com.apple.videotoolbox.videoencoder.hevc.vcp\"),\n"
        "\t\t\t    CFSTR(\"HEVC (VCPHEVC, software)\"),\n"
        "\t\t\t    kCFBooleanFalse, (void *)g_vcp_hevc_enc_create);\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
        "\n"
        "\tif (vayu_venus_e2e_should_register_hw(vt_mode, hw_ok, caps.codecs, VAYU_VENUS_CODEC_HEVC)) {"
    )
    if a8 not in src:
        raise RuntimeError(f"{path}: cannot locate hakios_venus_vt_init registration anchor")
    src = src.replace(a8, r8, 1)

    check_brace_balance(src, path)
    if not check_only:
        atomic_write(path, src)
        dst_hdr = os.path.join(os.path.dirname(os.path.abspath(path)), "vayu_venus_vt_e2e.h")
        src_hdr = os.path.join(HERE, "vayu_venus_vt_e2e.h")
        if os.path.exists(src_hdr) and os.path.abspath(src_hdr) != os.path.abspath(dst_hdr):
            shutil.copyfile(src_hdr, dst_hdr)
    return "PATCHED"


def patch_vayu_screenrec_m(path: str, check_only: bool = False) -> str:
    src = open(path, "r", encoding="utf-8").read()
    if M_SCREENREC_HW in src:
        check_brace_balance(src, path)
        return "ALREADY_APPLIED"

    a_usage = (
        '\t    "       vayu_screenrec [--root] vt [out.mp4]\\n"\n'
        '\t    "       vayu_screenrec [--root] replay [seconds] [out.mp4]\\n");'
    )
    r_usage = (
        '\t    "       vayu_screenrec [--root] vt [out.mp4]\\n"\n'
        '\t    "       vayu_screenrec [--root] vtraw [out.mp4]\\n"\n'
        '\t    "       vayu_screenrec [--root] vthw [--hevc|--h264] [--nv12|--bgra] [--width W] [--height H] [--frames N] [out.mp4]\\n"\n'
        '\t    "       vayu_screenrec [--root] replay [seconds] [out.mp4]\\n");'
    )
    if a_usage not in src:
        raise RuntimeError(f"{path}: cannot locate vayu_usage anchor")
    src = src.replace(a_usage, r_usage, 1)

    a_run = (
        "static int\n"
        "vayu_run(const char *command, int argument, int argc, char **argv)\n"
        "{\n"
        '\tif (strcmp(command, "list") == 0) {'
    )
    r_run = (
        f"{M_SCREENREC_HW}\n"
        "/* ---- vthw: VTCompressionSession HW (SM8150 Venus vayu_venus_vt=2) + clean SW fallback ---- */\n"
        "struct vayu_vthw_ctx {\n"
        "\tAVAssetWriter *writer;\n"
        "\tAVAssetWriterInput *input;\n"
        "\tint encoded_frames;\n"
        "\tint sync_frames;\n"
        "\tint nonsync_frames;\n"
        "\tunsigned long long encoded_bytes;\n"
        "\tbool writer_started;\n"
        "\tbool failed;\n"
        "};\n"
        "\n"
        "static void\n"
        "vayu_fill_nv12_frame(CVPixelBufferRef pixel, int frame)\n"
        "{\n"
        "\tCVPixelBufferLockBaseAddress(pixel, 0);\n"
        "\tuint8_t *y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel, 0);\n"
        "\tuint8_t *uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel, 1);\n"
        "\tsize_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, 0);\n"
        "\tsize_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, 1);\n"
        "\tsize_t w = CVPixelBufferGetWidth(pixel);\n"
        "\tsize_t h = CVPixelBufferGetHeight(pixel);\n"
        "\tsize_t bar = (size_t)((frame * 9) % (int)(w > 24 ? w - 24 : 1));\n"
        "\tfor (size_t r = 0; r < h; r++) {\n"
        "\t\tuint8_t *row = y + r * y_stride;\n"
        "\t\tfor (size_t c = 0; c < w; c++) {\n"
        "\t\t\trow[c] = (c >= bar && c < bar + 24) ? 235 :\n"
        "\t\t\t    (uint8_t)(16 + (((c * 200) / (w > 1 ? w - 1 : 1) + (r * 32) / h + (size_t)frame * 7) % 219));\n"
        "\t\t}\n"
        "\t}\n"
        "\tfor (size_t r = 0; r < h / 2; r++) {\n"
        "\t\tmemset(uv + r * uv_stride, 128 + (frame & 0x0f), w);\n"
        "\t}\n"
        "\tCVPixelBufferUnlockBaseAddress(pixel, 0);\n"
        "}\n"
        "\n"
        "static void\n"
        "vayu_vthw_cb(void *refcon, void *source_refcon, OSStatus status, VTEncodeInfoFlags flags,\n"
        "    CMSampleBufferRef sample)\n"
        "{\n"
        "\tstruct vayu_vthw_ctx *ctx = (struct vayu_vthw_ctx *)refcon;\n"
        "\t(void)source_refcon;\n"
        "\t(void)flags;\n"
        "\tif (status != noErr || sample == NULL) {\n"
        "\t\tif (!ctx->failed) {\n"
        "\t\t\tvayu_say(\"vthw cb: status=%d sample=%p\", (int)status, (void *)sample);\n"
        "\t\t\tctx->failed = true;\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tctx->encoded_frames++;\n"
        "\tbool not_sync = false;\n"
        "\tCFArrayRef atts = CMSampleBufferGetSampleAttachmentsArray(sample, false);\n"
        "\tif (atts != NULL && CFArrayGetCount(atts) > 0) {\n"
        "\t\tCFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(atts, 0);\n"
        "\t\tif (d != NULL) {\n"
        "\t\t\tCFTypeRef ns = CFDictionaryGetValue(d, kCMSampleAttachmentKey_NotSync);\n"
        "\t\t\tif (ns != NULL && CFGetTypeID(ns) == CFBooleanGetTypeID() &&\n"
        "\t\t\t    CFBooleanGetValue((CFBooleanRef)ns)) {\n"
        "\t\t\t\tnot_sync = true;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (not_sync) {\n"
        "\t\tctx->nonsync_frames++;\n"
        "\t} else {\n"
        "\t\tctx->sync_frames++;\n"
        "\t}\n"
        "\tCMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sample);\n"
        "\tif (bb != NULL) {\n"
        "\t\tctx->encoded_bytes += (unsigned long long)CMBlockBufferGetDataLength(bb);\n"
        "\t}\n"
        "\tif (ctx->writer != nil && !ctx->writer_started) {\n"
        "\t\tCMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sample);\n"
        "\t\tctx->input = [[AVAssetWriterInput alloc] initWithMediaType:AVMediaTypeVideo\n"
        "\t\t    outputSettings:nil sourceFormatHint:fmt];\n"
        "\t\tctx->input.expectsMediaDataInRealTime = NO;\n"
        "\t\tif ([ctx->writer canAddInput:ctx->input]) {\n"
        "\t\t\t[ctx->writer addInput:ctx->input];\n"
        "\t\t\tif ([ctx->writer startWriting]) {\n"
        "\t\t\t\t[ctx->writer startSessionAtSourceTime:kCMTimeZero];\n"
        "\t\t\t\tctx->writer_started = true;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (ctx->writer_started && ctx->input != nil && ctx->input.readyForMoreMediaData) {\n"
        "\t\t[ctx->input appendSampleBuffer:sample];\n"
        "\t}\n"
        "}\n"
        "\n"
        "static int\n"
        "vayu_vthw_command(int argument, int argc, char **argv)\n"
        "{\n"
        "\tCMVideoCodecType codec = kCMVideoCodecType_HEVC;\n"
        "\tOSType pixfmt = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;\n"
        "\tint width = VAYU_WIDTH;\n"
        "\tint height = VAYU_HEIGHT;\n"
        "\tint nframes = 60;\n"
        "\tconst char *output = \"/private/var/mobile/Media/vayu-vthw.mp4\";\n"
        "\twhile (argument < argc) {\n"
        "\t\tif (strcmp(argv[argument], \"--h264\") == 0) {\n"
        "\t\t\tcodec = kCMVideoCodecType_H264;\n"
        "\t\t\targument++;\n"
        "\t\t} else if (strcmp(argv[argument], \"--hevc\") == 0) {\n"
        "\t\t\tcodec = kCMVideoCodecType_HEVC;\n"
        "\t\t\targument++;\n"
        "\t\t} else if (strcmp(argv[argument], \"--nv12\") == 0) {\n"
        "\t\t\tpixfmt = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;\n"
        "\t\t\targument++;\n"
        "\t\t} else if (strcmp(argv[argument], \"--bgra\") == 0) {\n"
        "\t\t\tpixfmt = kCVPixelFormatType_32BGRA;\n"
        "\t\t\targument++;\n"
        "\t\t} else if (strcmp(argv[argument], \"--width\") == 0 && argument + 1 < argc) {\n"
        "\t\t\twidth = atoi(argv[argument + 1]);\n"
        "\t\t\targument += 2;\n"
        "\t\t} else if (strcmp(argv[argument], \"--height\") == 0 && argument + 1 < argc) {\n"
        "\t\t\theight = atoi(argv[argument + 1]);\n"
        "\t\t\targument += 2;\n"
        "\t\t} else if (strcmp(argv[argument], \"--frames\") == 0 && argument + 1 < argc) {\n"
        "\t\t\tnframes = atoi(argv[argument + 1]);\n"
        "\t\t\targument += 2;\n"
        "\t\t} else {\n"
        "\t\t\toutput = argv[argument++];\n"
        "\t\t}\n"
        "\t}\n"
        "\tNSDictionary *pb_attrs = @{\n"
        "\t\t(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(pixfmt),\n"
        "\t\t(__bridge NSString *)kCVPixelBufferWidthKey: @(width),\n"
        "\t\t(__bridge NSString *)kCVPixelBufferHeightKey: @(height),\n"
        "\t\t(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{},\n"
        "\t};\n"
        "\tNSDictionary *enc_spec = @{\n"
        "\t\t@\"EnableHardwareAcceleratedVideoEncoder\": @YES,\n"
        "\t\t@\"RequireHardwareAcceleratedVideoEncoder\": @NO,\n"
        "\t};\n"
        "\tNSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:output]];\n"
        "\t[[NSFileManager defaultManager] removeItemAtURL:url error:NULL];\n"
        "\tstruct vayu_vthw_ctx ctx = { 0 };\n"
        "\tNSError *werr = nil;\n"
        "\tctx.writer = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:&werr];\n"
        "\tVTCompressionSessionRef sess = NULL;\n"
        "\tOSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, width, height, codec,\n"
        "\t    (__bridge CFDictionaryRef)enc_spec, (__bridge CFDictionaryRef)pb_attrs, NULL,\n"
        "\t    vayu_vthw_cb, &ctx, &sess);\n"
        "\tif (st != noErr || sess == NULL) {\n"
        "\t\tvayu_say(\"vthw: VTCompressionSessionCreate(%dx%d) failed: %d\", width, height, (int)st);\n"
        "\t\treturn 1;\n"
        "\t}\n"
        "\tCFBooleanRef using_hw = NULL;\n"
        "\tbool hw_active = false;\n"
        "\tif (VTSessionCopyProperty(sess, CFSTR(\"UsingHardwareAcceleratedVideoEncoder\"),\n"
        "\t    kCFAllocatorDefault, &using_hw) == noErr && using_hw != NULL) {\n"
        "\t\tif (CFGetTypeID(using_hw) == CFBooleanGetTypeID()) {\n"
        "\t\t\thw_active = CFBooleanGetValue(using_hw);\n"
        "\t\t}\n"
        "\t\tCFRelease(using_hw);\n"
        "\t}\n"
        "\tint32_t gop = 30, br = 6000000;\n"
        "\tCFNumberRef cfGop = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &gop);\n"
        "\tCFNumberRef cfBr = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &br);\n"
        "\t(void)VTSessionSetProperty(sess, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);\n"
        "\tif (cfGop != NULL) { (void)VTSessionSetProperty(sess, kVTCompressionPropertyKey_MaxKeyFrameInterval, cfGop); CFRelease(cfGop); }\n"
        "\tif (cfBr != NULL) { (void)VTSessionSetProperty(sess, kVTCompressionPropertyKey_AverageBitRate, cfBr); CFRelease(cfBr); }\n"
        "\t(void)VTCompressionSessionPrepareToEncodeFrames(sess);\n"
        "\tvayu_say(\"vthw: session open codec=%s fmt=%s %dx%d frames=%d hw_active=%d\",\n"
        "\t    codec == kCMVideoCodecType_HEVC ? \"hvc1\" : \"avc1\",\n"
        "\t    pixfmt == kCVPixelFormatType_32BGRA ? \"BGRA\" : \"NV12\", width, height, nframes, hw_active ? 1 : 0);\n"
        "\tCFAbsoluteTime t0 = CFAbsoluteTimeGetCurrent();\n"
        "\tfor (int f = 0; f < nframes; f++) {\n"
        "\t\tCVPixelBufferRef px = NULL;\n"
        "\t\tif (CVPixelBufferCreate(kCFAllocatorDefault, width, height, pixfmt,\n"
        "\t\t    (__bridge CFDictionaryRef)pb_attrs, &px) != kCVReturnSuccess || px == NULL) {\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tif (pixfmt == kCVPixelFormatType_32BGRA) {\n"
        "\t\t\tvayu_fill_frame(px, f);\n"
        "\t\t} else {\n"
        "\t\t\tvayu_fill_nv12_frame(px, f);\n"
        "\t\t}\n"
        "\t\tOSStatus est = VTCompressionSessionEncodeFrame(sess, px, CMTimeMake(f, VAYU_FRAME_RATE),\n"
        "\t\t    CMTimeMake(1, VAYU_FRAME_RATE), NULL, NULL, NULL);\n"
        "\t\tCVPixelBufferRelease(px);\n"
        "\t\tif (est != noErr) {\n"
        "\t\t\tvayu_say(\"vthw: EncodeFrame(%d) -> %d\", f, (int)est);\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t}\n"
        "\tOSStatus cst = VTCompressionSessionCompleteFrames(sess, kCMTimeInvalid);\n"
        "\tVTCompressionSessionInvalidate(sess);\n"
        "\tCFRelease(sess);\n"
        "\tdouble dt = CFAbsoluteTimeGetCurrent() - t0;\n"
        "\tvayu_say(\"vthw: complete=%d encoded=%d (sync=%d nonsync=%d) bytes=%llu elapsed=%.2fs (%.1f fps) hw_active=%d\",\n"
        "\t    (int)cst, ctx.encoded_frames, ctx.sync_frames, ctx.nonsync_frames,\n"
        "\t    ctx.encoded_bytes, dt, dt > 0 ? ctx.encoded_frames / dt : 0.0, hw_active ? 1 : 0);\n"
        "\tif (ctx.writer_started) {\n"
        "\t\t[ctx.input markAsFinished];\n"
        "\t\tdispatch_semaphore_t sem = dispatch_semaphore_create(0);\n"
        "\t\t[ctx.writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(sem); }];\n"
        "\t\tdispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC));\n"
        "\t\tunsigned long long fsz = 0;\n"
        "\t\tbool has_moov = false;\n"
        "\t\tint natoms = 0;\n"
        "\t\tvayu_inspect_movie(output, &fsz, &has_moov, &natoms);\n"
        "\t\tvayu_say(\"vthw: MP4 status=%ld size=%llu moov=%d atoms=%d\",\n"
        "\t\t    (long)ctx.writer.status, fsz, has_moov ? 1 : 0, natoms);\n"
        "\t\tif (ctx.writer.status == AVAssetWriterStatusCompleted && has_moov && ctx.sync_frames > 0) {\n"
        "\t\t\treturn 0;\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn 1;\n"
        "}\n"
        "\n"
        "static int\n"
        "vayu_run(const char *command, int argument, int argc, char **argv)\n"
        "{\n"
        '\tif (strcmp(command, "vthw") == 0) {\n'
        "\t\talarm(180);\n"
        "\t\tint rc = vayu_vthw_command(argument, argc, argv);\n"
        "\t\talarm(0);\n"
        "\t\treturn rc;\n"
        "\t}\n"
        '\tif (strcmp(command, "list") == 0) {'
    )
    if a_run not in src:
        raise RuntimeError(f"{path}: cannot locate vayu_run anchor")
    src = src.replace(a_run, r_run, 1)

    a_cmd = (
        '\tif (strcmp(command, "list") != 0 && strcmp(command, "vt") != 0 && '
        'strcmp(command, "vtraw") != 0 && strcmp(command, "replay") != 0) {'
    )
    r_cmd = (
        '\tif (strcmp(command, "list") != 0 && strcmp(command, "vt") != 0 && '
        'strcmp(command, "vtraw") != 0 && strcmp(command, "vthw") != 0 && '
        'strcmp(command, "replay") != 0) {'
    )
    if a_cmd not in src:
        raise RuntimeError(f"{path}: cannot locate command dispatch anchor")
    src = src.replace(a_cmd, r_cmd, 1)

    check_brace_balance(src, path)
    if not check_only:
        atomic_write(path, src)
    return "PATCHED"


def run_self_test() -> int:
    n03_dir = os.path.join(ROOT, "f40-work", "n03_venus_hw_vt")
    f44_09_py = os.path.join(ROOT, "f44-work", "f44_09_i27_vt_and_calm", "apply_f44_09_i27_vt_and_calm.py")
    n03_dev_py = os.path.join(n03_dir, "apply_n03_venus_dev.py")
    i27_k_dir = os.path.join(ROOT, "f38-work", "ctx", "i27_k")
    screenrec_src = os.path.join(ROOT, "f38-work", "ctx", "i27_ul", "f32", "vayu_screenrec.m")
    checks = 0

    with tempfile.TemporaryDirectory() as td:
        # 1. Test vayu_venus_ioctl.h 2-pass idempotency
        ih = os.path.join(td, "vayu_venus_ioctl.h")
        shutil.copyfile(os.path.join(n03_dir, "vayu_venus_ioctl.h"), ih)
        assert patch_ioctl_h(ih, check_only=True) == "PATCHED"
        assert patch_ioctl_h(ih, check_only=False) == "PATCHED"
        p1 = open(ih, "rb").read()
        assert b"2400u" in p1 and b"F45_07_PORTRAIT_HEIGHT_2400" in p1
        assert patch_ioctl_h(ih, check_only=False) == "ALREADY_APPLIED"
        assert open(ih, "rb").read() == p1
        checks += 4

        # 2. Test vayu_venus.c (real i27_k -> N03 -> F45-07) 2-pass idempotency
        vc = os.path.join(td, "vayu_venus.c")
        vh = os.path.join(td, "vayu_venus.h")
        shutil.copyfile(os.path.join(i27_k_dir, "vayu_venus.c"), vc)
        shutil.copyfile(os.path.join(i27_k_dir, "vayu_venus.h"), vh)
        subprocess.run([sys.executable, n03_dev_py, "--venus-c", vc, "--venus-h", vh], check=True, stdout=subprocess.DEVNULL)
        assert patch_vayu_venus_c(vc, check_only=True) == "PATCHED"
        assert patch_vayu_venus_c(vc, check_only=False) == "PATCHED"
        p_vc = open(vc, "rb").read()
        for tok in [b"F45_07_VENUS_C_FTB_AND_PORTRAIT", b"g_vt_out_primed", b"in_flags", b"2400u", b"VT FILL_BUFFER_PRIME"]:
            assert tok in p_vc, f"vayu_venus.c missing {tok!r}"
            checks += 1
        assert patch_vayu_venus_c(vc, check_only=False) == "ALREADY_APPLIED"
        assert open(vc, "rb").read() == p_vc
        checks += 2

        # 3. Test venus_vt_ctl.c 2-pass idempotency
        ctl_c = os.path.join(td, "venus_vt_ctl.c")
        shutil.copyfile(os.path.join(n03_dir, "venus_vt_ctl.c"), ctl_c)
        assert patch_venus_vt_ctl_c(ctl_c, check_only=True) == "PATCHED"
        assert patch_venus_vt_ctl_c(ctl_c, check_only=False) == "PATCHED"
        p_ctl = open(ctl_c, "rb").read()
        for tok in [b"F45_07_VENUS_VT_CTL_E2E", b"--out-es", b"--out-mp4", b"--sessions", b"vayu_mp4_validate_boxes_ex", b"O_CLOEXEC"]:
            assert tok in p_ctl, f"venus_vt_ctl.c missing {tok!r}"
            checks += 1
        assert patch_venus_vt_ctl_c(ctl_c, check_only=False) == "ALREADY_APPLIED"
        assert open(ctl_c, "rb").read() == p_ctl
        checks += 2

        # 4. Test libhakios_venus_vt.m (f40 -> F44-09 -> F45-07) 2-pass idempotency
        vt_m = os.path.join(td, "libhakios_venus_vt.m")
        shutil.copyfile(os.path.join(n03_dir, "libhakios_venus_vt.m"), vt_m)
        subprocess.run([sys.executable, f44_09_py, "--venus-vt", vt_m], check=True, stdout=subprocess.DEVNULL)
        assert patch_libhakios_venus_vt_m(vt_m, check_only=True) == "PATCHED"
        assert patch_libhakios_venus_vt_m(vt_m, check_only=False) == "PATCHED"
        p_m = open(vt_m, "rb").read()
        for tok in [
            b"F45_07_VENUS_VT_M_E2E",
            b"venus_pxbuf_to_nv12",
            b"kCVPixelFormatType_32BGRA",
            b"hakios_venus_vt_encode_pixelbuffer_timed",
            b"venus_e2e_annexb_to_avcc_vcl",
            b"vayu_venus_e2e_should_register_hw",
        ]:
            assert tok in p_m, f"libhakios_venus_vt.m missing {tok!r}"
            checks += 1
        assert patch_libhakios_venus_vt_m(vt_m, check_only=False) == "ALREADY_APPLIED"
        assert open(vt_m, "rb").read() == p_m
        checks += 2

        # 5. Test vayu_screenrec.m 2-pass idempotency
        sr_m = os.path.join(td, "vayu_screenrec.m")
        shutil.copyfile(screenrec_src, sr_m)
        assert patch_vayu_screenrec_m(sr_m, check_only=True) == "PATCHED"
        assert patch_vayu_screenrec_m(sr_m, check_only=False) == "PATCHED"
        p_sr = open(sr_m, "rb").read()
        for tok in [b"F45_07_SCREENREC_VTHW", b"vayu_vthw_command", b"UsingHardwareAcceleratedVideoEncoder", b"kCMSampleAttachmentKey_NotSync"]:
            assert tok in p_sr, f"vayu_screenrec.m missing {tok!r}"
            checks += 1
        assert patch_vayu_screenrec_m(sr_m, check_only=False) == "ALREADY_APPLIED"
        assert open(sr_m, "rb").read() == p_sr
        checks += 2

    check_brace_balance(open(os.path.join(HERE, "vayu_venus_vt_e2e.h"), "r", encoding="utf-8").read(), "vayu_venus_vt_e2e.h")
    checks += 1
    print(f"[apply_f45_07_venus_vt_e2e] self-test PASS ({checks} checks, all 5 targets 2-pass idempotent, braces balanced)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Round F45-07 idempotent end-to-end Venus VT patcher")
    ap.add_argument("--ioctl-h", help="Path to vayu_venus_ioctl.h")
    ap.add_argument("--venus-c", help="Path to bsd/dev/vayu_venus.c")
    ap.add_argument("--venus-vt-ctl", help="Path to venus_vt_ctl.c")
    ap.add_argument("--venus-vt-m", help="Path to libhakios_venus_vt.m (post-F44-09)")
    ap.add_argument("--screenrec-m", help="Path to vayu_screenrec.m")
    ap.add_argument("--check", action="store_true", help="Dry-run anchor & idempotency check")
    ap.add_argument("--self-test", action="store_true", help="Run 2-pass idempotency self-test")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    did = False
    if args.ioctl_h:
        print(f"vayu_venus_ioctl.h: {patch_ioctl_h(args.ioctl_h, args.check)}")
        did = True
    if args.venus_c:
        print(f"vayu_venus.c: {patch_vayu_venus_c(args.venus_c, args.check)}")
        did = True
    if args.venus_vt_ctl:
        print(f"venus_vt_ctl.c: {patch_venus_vt_ctl_c(args.venus_vt_ctl, args.check)}")
        did = True
    if args.venus_vt_m:
        print(f"libhakios_venus_vt.m: {patch_libhakios_venus_vt_m(args.venus_vt_m, args.check)}")
        did = True
    if args.screenrec_m:
        print(f"vayu_screenrec.m: {patch_vayu_screenrec_m(args.screenrec_m, args.check)}")
        did = True
    if not did:
        ap.error("Specify at least one target flag or --self-test")
    return 0


if __name__ == "__main__":
    sys.exit(main())

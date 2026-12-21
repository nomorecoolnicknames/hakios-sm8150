#!/usr/bin/env python3
"""Round f44 (Track F44-09) brace-checked, 2-pass idempotent patcher for:
  1. libhakios_venus_vt.m (R44-02 Gaps #1 & #6, strictly opt-in vayu_venus_vt=2):
       - Gap #1: Proper VTVideoEncoder / CMBaseObject derived-object frame-submission
         wrapper (CMDerivedObjectCreate + VTVideoEncoderGetClassID) calling /dev/vayu-venus
         (VAYU_VENUS_IOC_GET_CAPS / _SESSION_OPEN / _PROCESS_FRAME / _FLUSH / _SESSION_CLOSE)
         with automatic safe fallback to SW VCPHEVC (HEVC) / H264SW (H.264) on ENODEV/EIO/
         ETIMEDOUT/EBUSY and ZERO regressions to ReplayKit screencast when vayu_venus_vt<2!
       - Gap #6: Attaches kCMSampleAttachmentKey_NotSync = kCFBooleanTrue on non-IDR frames
         and omits/clears it (+ kCMSampleAttachmentKey_DependsOnOthers = kCFBooleanFalse) on
         IDR keyframes (cross-checked against Annex-B NAL IDR/IRAP scan) so QuickTime / Photos /
         AVAssetWriter seek & scrub cleanly!
  2. Optional vayu_i27_perf_sleep_logic.h preboot disable table sync (35 -> 41 daemons, adding
     the final 6 non-essential iOS 27 CPU hogs spotted in i27-f43 ps aux: fitcored,
     audioaccessoryd, homed, biomed, cloudd, modelmanagerd).

Usage:
  python3 apply_f44_09_i27_vt_and_calm.py --self-test
  python3 apply_f44_09_i27_vt_and_calm.py --venus-vt /path/to/libhakios_venus_vt.m [--check]
  python3 apply_f44_09_i27_vt_and_calm.py --venus-vt /path/to/libhakios_venus_vt.m \
      --perf-logic /path/to/vayu_i27_perf_sleep_logic.h [--check]

SPDX-License-Identifier: MIT
"""
import argparse
import os
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

M_VT_HDR = "/* F44_09_VENUS_VT_BRIDGE */"
M_VT_NOTSYNC = "/* F44_09_NOTSYNC_ATTACHMENT */"
M_VT_VTABLE = "/* F44_09_VTVIDEOENCODER_CMBASEOBJECT */"
M_VT_INIT = "/* F44_09_VT_MODE_OPTIN */"
M_PERF_F44 = "/* F44_09_FINAL6_CPU_HOGS */"


def check_brace_balance(src: str, label: str) -> None:
    """Verify curly-brace balance outside C comments, strings, and char literals."""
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
        if c == '"' or c == "'":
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


def patch_libhakios_venus_vt_m(path: str, check_only: bool = False) -> str:
    src = open(path, "r", encoding="utf-8").read()
    if M_VT_HDR in src and M_VT_NOTSYNC in src and M_VT_VTABLE in src and M_VT_INIT in src:
        check_brace_balance(src, path)
        return "ALREADY_APPLIED"

    # 1. Include <sys/sysctl.h> and vayu_venus_vt_f44_logic.h + update arm64e build comment
    hdr_anchor = (
        '#include <sys/ioctl.h>\n'
        '#include <unistd.h>\n'
        '\n'
        '#include "vayu_venus_ioctl.h"\n'
        '#include "venus_vt_conv.h"'
    )
    hdr_repl = (
        f"{M_VT_HDR}\n"
        '#include <sys/ioctl.h>\n'
        '#include <sys/sysctl.h>\n'
        '#include <unistd.h>\n'
        '\n'
        '#include "vayu_venus_ioctl.h"\n'
        '#include "venus_vt_conv.h"\n'
        '#include "vayu_venus_vt_f44_logic.h"'
    )
    if hdr_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate include anchor")
    src = src.replace(hdr_anchor, hdr_repl, 1)

    # 2. Add global g_vt_mode state alongside g_vt_mu / g_vt_caps
    state_anchor = (
        'static bool g_vt_hw_available = false;\n'
        'static bool g_vt_fallback_latched = false;\n'
        'static struct vayu_venus_caps g_vt_caps;'
    )
    state_repl = (
        'static uint32_t g_vt_mode = VAYU_VENUS_VT_MODE_OFF;\n'
        'static bool g_vt_hw_available = false;\n'
        'static bool g_vt_fallback_latched = false;\n'
        'static struct vayu_venus_caps g_vt_caps;'
    )
    if state_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate global state anchor")
    src = src.replace(state_anchor, state_repl, 1)

    # 3. Ensure F41_07_OUTCAP_EXACT sizing even if patching directly from f40-work copy
    f40_cap_anchor = (
        '\tenc->annexb_cap = enc->cfg.out_min_buf_bytes >= (1024u * 1024u) ?\n'
        '\t    (size_t)enc->cfg.out_min_buf_bytes : (size_t)(2u * 1024u * 1024u);'
    )
    if f40_cap_anchor in src:
        src = src.replace(
            f40_cap_anchor,
            '\t/* F41_07_OUTCAP_EXACT */\n'
            '\tenc->annexb_cap = enc->cfg.out_min_buf_bytes > 0u ?\n'
            '\t    (size_t)enc->cfg.out_min_buf_bytes : (size_t)(1024u * 1024u);',
            1,
        )

    # 4. Gap #6: Track Annex-B IDR presence in venus_hw_update_format_desc() & attach
    #    kCMSampleAttachmentKey_NotSync in hakios_venus_vt_encode_pixelbuffer()
    fmt_anchor = (
        'static bool\n'
        'venus_hw_update_format_desc(struct venus_hw_encoder *enc, const uint8_t *annexb, size_t len)\n'
        '{\n'
        '\tCMVideoFormatDescriptionRef desc = NULL;\n'
        '\tOSStatus st = noErr;\n'
        '\n'
        '\tif (enc->cfg.codec == VAYU_VENUS_CODEC_H264) {\n'
        '\t\tstruct venus_h264_ps ps;\n'
        '\n'
        '\t\tif (venus_conv_extract_h264_ps(annexb, len, &ps) != VENUS_CONV_OK ||\n'
        '\t\t    !ps.has_sps || !ps.has_pps) {\n'
        '\t\t\treturn enc->fmt_desc != NULL;\n'
        '\t\t}\n'
        '\t\tconst uint8_t *sets[2] = { annexb + ps.sps.offset, annexb + ps.pps.offset };\n'
        '\t\tconst size_t sizes[2] = { ps.sps.length, ps.pps.length };\n'
        '\t\tst = CMVideoFormatDescriptionCreateFromH264ParameterSets(\n'
        '\t\t    kCFAllocatorDefault, 2, sets, sizes, 4, &desc);\n'
        '\t} else {\n'
        '\t\tstruct venus_hevc_ps ps;\n'
        '\n'
        '\t\tif (venus_conv_extract_hevc_ps(annexb, len, &ps) != VENUS_CONV_OK ||\n'
        '\t\t    !ps.has_vps || !ps.has_sps || !ps.has_pps) {\n'
        '\t\t\treturn enc->fmt_desc != NULL;\n'
        '\t\t}\n'
        '\t\tconst uint8_t *sets[3] = {\n'
        '\t\t\tannexb + ps.vps.offset, annexb + ps.sps.offset, annexb + ps.pps.offset\n'
        '\t\t};\n'
        '\t\tconst size_t sizes[3] = { ps.vps.length, ps.sps.length, ps.pps.length };\n'
        '\t\tst = CMVideoFormatDescriptionCreateFromHEVCParameterSets(\n'
        '\t\t    kCFAllocatorDefault, 3, sets, sizes, 4, NULL, &desc);\n'
        '\t}\n'
        '\tif (st == noErr && desc != NULL) {\n'
        '\t\tif (enc->fmt_desc != NULL) {\n'
        '\t\t\tCFRelease(enc->fmt_desc);\n'
        '\t\t}\n'
        '\t\tenc->fmt_desc = desc;\n'
        '\t\treturn true;\n'
        '\t}\n'
        '\treturn enc->fmt_desc != NULL;\n'
        '}'
    )
    fmt_repl = (
        'static bool\n'
        'venus_hw_update_format_desc(struct venus_hw_encoder *enc, const uint8_t *annexb, size_t len,\n'
        '    bool *out_has_idr, bool *out_scanned)\n'
        '{\n'
        '\tCMVideoFormatDescriptionRef desc = NULL;\n'
        '\tOSStatus st = noErr;\n'
        '\n'
        '\tif (out_has_idr != NULL) {\n'
        '\t\t*out_has_idr = false;\n'
        '\t}\n'
        '\tif (out_scanned != NULL) {\n'
        '\t\t*out_scanned = false;\n'
        '\t}\n'
        '\tif (enc->cfg.codec == VAYU_VENUS_CODEC_H264) {\n'
        '\t\tstruct venus_h264_ps ps;\n'
        '\n'
        '\t\tif (venus_conv_extract_h264_ps(annexb, len, &ps) != VENUS_CONV_OK) {\n'
        '\t\t\treturn enc->fmt_desc != NULL;\n'
        '\t\t}\n'
        '\t\tif (out_has_idr != NULL) {\n'
        '\t\t\t*out_has_idr = ps.has_idr;\n'
        '\t\t}\n'
        '\t\tif (out_scanned != NULL) {\n'
        '\t\t\t*out_scanned = true;\n'
        '\t\t}\n'
        '\t\tif (!ps.has_sps || !ps.has_pps) {\n'
        '\t\t\treturn enc->fmt_desc != NULL;\n'
        '\t\t}\n'
        '\t\tconst uint8_t *sets[2] = { annexb + ps.sps.offset, annexb + ps.pps.offset };\n'
        '\t\tconst size_t sizes[2] = { ps.sps.length, ps.pps.length };\n'
        '\t\tst = CMVideoFormatDescriptionCreateFromH264ParameterSets(\n'
        '\t\t    kCFAllocatorDefault, 2, sets, sizes, 4, &desc);\n'
        '\t} else {\n'
        '\t\tstruct venus_hevc_ps ps;\n'
        '\n'
        '\t\tif (venus_conv_extract_hevc_ps(annexb, len, &ps) != VENUS_CONV_OK) {\n'
        '\t\t\treturn enc->fmt_desc != NULL;\n'
        '\t\t}\n'
        '\t\tif (out_has_idr != NULL) {\n'
        '\t\t\t*out_has_idr = ps.has_idr;\n'
        '\t\t}\n'
        '\t\tif (out_scanned != NULL) {\n'
        '\t\t\t*out_scanned = true;\n'
        '\t\t}\n'
        '\t\tif (!ps.has_vps || !ps.has_sps || !ps.has_pps) {\n'
        '\t\t\treturn enc->fmt_desc != NULL;\n'
        '\t\t}\n'
        '\t\tconst uint8_t *sets[3] = {\n'
        '\t\t\tannexb + ps.vps.offset, annexb + ps.sps.offset, annexb + ps.pps.offset\n'
        '\t\t};\n'
        '\t\tconst size_t sizes[3] = { ps.vps.length, ps.sps.length, ps.pps.length };\n'
        '\t\tst = CMVideoFormatDescriptionCreateFromHEVCParameterSets(\n'
        '\t\t    kCFAllocatorDefault, 3, sets, sizes, 4, NULL, &desc);\n'
        '\t}\n'
        '\tif (st == noErr && desc != NULL) {\n'
        '\t\tif (enc->fmt_desc != NULL) {\n'
        '\t\t\tCFRelease(enc->fmt_desc);\n'
        '\t\t}\n'
        '\t\tenc->fmt_desc = desc;\n'
        '\t\treturn true;\n'
        '\t}\n'
        '\treturn enc->fmt_desc != NULL;\n'
        '}'
    )
    if fmt_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate venus_hw_update_format_desc anchor")
    src = src.replace(fmt_anchor, fmt_repl, 1)

    enc_tail_anchor = (
        '\tif (!venus_hw_update_format_desc(enc, enc->annexb_buf, fr.out_bytes)) {\n'
        '\t\treturn kVTVideoEncoderMalfunctionErr;\n'
        '\t}\n'
        '\tif (venus_conv_annexb_to_avcc(enc->annexb_buf, fr.out_bytes,\n'
        '\t    enc->avcc_buf, enc->avcc_cap, &avcc_len, &nal_count) != VENUS_CONV_OK ||\n'
        '\t    avcc_len == 0u) {\n'
        '\t\treturn kVTVideoEncoderMalfunctionErr;\n'
        '\t}\n'
        '\n'
        '\tst = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, avcc_len,\n'
        '\t    kCFAllocatorDefault, NULL, 0, avcc_len, kCMBlockBufferAssureMemoryNowFlag, &bbuf);\n'
        '\tif (st != noErr || bbuf == NULL) {\n'
        '\t\treturn kVTAllocationFailedErr;\n'
        '\t}\n'
        '\tst = CMBlockBufferReplaceDataBytes(enc->avcc_buf, bbuf, 0, avcc_len);\n'
        '\tif (st != noErr) {\n'
        '\t\tCFRelease(bbuf);\n'
        '\t\treturn st;\n'
        '\t}\n'
        '\n'
        '\ttiming.duration = CMTimeMake(1, (int32_t)enc->cfg.fps);\n'
        '\ttiming.presentationTimeStamp = CMTimeMake((int64_t)pts_us, 1000000);\n'
        '\ttiming.decodeTimeStamp = kCMTimeInvalid;\n'
        '\n'
        '\tst = CMSampleBufferCreateReady(kCFAllocatorDefault, bbuf, enc->fmt_desc,\n'
        '\t    1, 1, &timing, 1, &avcc_len, out_sbuf);\n'
        '\tCFRelease(bbuf);\n'
        '\treturn st;'
    )
    enc_tail_repl = (
        '\tbool out_has_idr = false;\n'
        '\tbool bitstream_scanned = false;\n'
        '\tif (!venus_hw_update_format_desc(enc, enc->annexb_buf, fr.out_bytes,\n'
        '\t    &out_has_idr, &bitstream_scanned)) {\n'
        '\t\treturn kVTVideoEncoderMalfunctionErr;\n'
        '\t}\n'
        '\tif (venus_conv_annexb_to_avcc(enc->annexb_buf, fr.out_bytes,\n'
        '\t    enc->avcc_buf, enc->avcc_cap, &avcc_len, &nal_count) != VENUS_CONV_OK ||\n'
        '\t    avcc_len == 0u) {\n'
        '\t\treturn kVTVideoEncoderMalfunctionErr;\n'
        '\t}\n'
        '\n'
        '\tst = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, avcc_len,\n'
        '\t    kCFAllocatorDefault, NULL, 0, avcc_len, kCMBlockBufferAssureMemoryNowFlag, &bbuf);\n'
        '\tif (st != noErr || bbuf == NULL) {\n'
        '\t\treturn kVTAllocationFailedErr;\n'
        '\t}\n'
        '\tst = CMBlockBufferReplaceDataBytes(enc->avcc_buf, bbuf, 0, avcc_len);\n'
        '\tif (st != noErr) {\n'
        '\t\tCFRelease(bbuf);\n'
        '\t\treturn st;\n'
        '\t}\n'
        '\n'
        '\ttiming.duration = CMTimeMake(1, (int32_t)enc->cfg.fps);\n'
        '\ttiming.presentationTimeStamp = CMTimeMake((int64_t)pts_us, 1000000);\n'
        '\ttiming.decodeTimeStamp = kCMTimeInvalid;\n'
        '\n'
        '\tst = CMSampleBufferCreateReady(kCFAllocatorDefault, bbuf, enc->fmt_desc,\n'
        '\t    1, 1, &timing, 1, &avcc_len, out_sbuf);\n'
        '\tCFRelease(bbuf);\n'
        f"\t{M_VT_NOTSYNC}\n"
        '\tif (st == noErr && *out_sbuf != NULL) {\n'
        '\t\tstruct vayu_vt_sync_decision sync_dec =\n'
        '\t\t    vayu_venus_vt_classify_sync(fr.flags, out_has_idr, bitstream_scanned);\n'
        '\t\tCFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(*out_sbuf, true);\n'
        '\t\tif (attachments != NULL && CFArrayGetCount(attachments) > 0) {\n'
        '\t\t\tCFMutableDictionaryRef att =\n'
        '\t\t\t    (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);\n'
        '\t\t\tif (att != NULL) {\n'
        '\t\t\t\tif (sync_dec.attach_not_sync_true) {\n'
        '\t\t\t\t\tCFDictionarySetValue(att, kCMSampleAttachmentKey_NotSync,\n'
        '\t\t\t\t\t    kCFBooleanTrue);\n'
        '\t\t\t\t} else {\n'
        '\t\t\t\t\tCFDictionaryRemoveValue(att, kCMSampleAttachmentKey_NotSync);\n'
        '\t\t\t\t\tif (sync_dec.attach_depends_on_others_false) {\n'
        '\t\t\t\t\t\tCFDictionarySetValue(att,\n'
        '\t\t\t\t\t\t    kCMSampleAttachmentKey_DependsOnOthers,\n'
        '\t\t\t\t\t\t    kCFBooleanFalse);\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n'
        '\treturn st;'
    )
    if enc_tail_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate hakios_venus_vt_encode_pixelbuffer tail anchor")
    src = src.replace(enc_tail_anchor, enc_tail_repl, 1)

    # 5. Gap #1: Replace stub CreateInstance functions with full opt-in (vayu_venus_vt=2)
    #    VTVideoEncoder / CMBaseObject derived-object wrapper + safe SW VCPHEVC/H264SW fallback.
    factory_anchor = (
        'static OSStatus\n'
        'venus_hevc_encoder_create_instance(CFAllocatorRef allocator, CFDictionaryRef spec, void **out_inst)\n'
        '{\n'
        '\tstruct vayu_venus_caps probe;\n'
        '\n'
        '\tpthread_mutex_lock(&g_vt_mu);\n'
        '\tbool use_hw = g_vt_hw_available && !g_vt_fallback_latched;\n'
        '\tpthread_mutex_unlock(&g_vt_mu);\n'
        '\n'
        '\tif (use_hw && hakios_venus_vt_probe(&probe)) {\n'
        '\t\t/*\n'
        '\t\t * Note: Full CMBaseObject / VTVideoEncoder vtable wrapping on iOS 16.5\n'
        '\t\t * delegates frame submission through hakios_venus_vt_encoder_create() and\n'
        '\t\t * hakios_venus_vt_encode_pixelbuffer() above. If the active HW session cannot be\n'
        '\t\t * opened (e.g. EBUSY), fall straight through to VCPHEVC below.\n'
        '\t\t */\n'
        '\t\tstruct venus_hw_encoder *test_enc = hakios_venus_vt_encoder_create(\n'
        '\t\t    VAYU_VENUS_CODEC_HEVC, 1920u, 1080u, VENUS_VT_DEFAULT_FPS, VENUS_VT_DEFAULT_BR);\n'
        '\t\tif (test_enc != NULL) {\n'
        '\t\t\t/* Keep ready for verified encoder vtable hook; clean close until bound. */\n'
        '\t\t\thakios_venus_vt_encoder_destroy(test_enc);\n'
        '\t\t}\n'
        '\t}\n'
        '\n'
        '\t/* Silent software fallback to Apple VCPHEVC.videocodec. */\n'
        '\tif (g_vcp_hevc_enc_create != NULL) {\n'
        '\t\treturn g_vcp_hevc_enc_create(allocator, spec, out_inst);\n'
        '\t}\n'
        '\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_h264_encoder_create_instance(CFAllocatorRef allocator, CFDictionaryRef spec, void **out_inst)\n'
        '{\n'
        '\t(void)allocator;\n'
        '\t(void)spec;\n'
        '\t(void)out_inst;\n'
        '\t/*\n'
        '\t * Returning kVTCouldNotFindVideoEncoderErr causes VideoToolbox to fall back\n'
        '\t * transparently to Apple\'s built-in H264SW software encoder whenever Venus HW\n'
        '\t * is unavailable, busy, or faulted.\n'
        '\t */\n'
        '\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '}'
    )
    factory_repl = (
        f"{M_VT_VTABLE}\n"
        '/*\n'
        ' * CoreMedia CMBaseObject / VTVideoEncoder derived-object wrapper (opt-in vayu_venus_vt=2).\n'
        ' * Dynamically resolves CMDerivedObjectCreate, CMBaseObjectGetDerivedStorage, and\n'
        ' * VTVideoEncoderGetClassID via dlsym (identical pattern to HakiOS camera_device.c).\n'
        ' * Falls back cleanly to SW VCPHEVC (HEVC) or Apple built-in H264SW (H.264) on any\n'
        ' * missing symbol, ENODEV/EIO/EBUSY/ETIMEDOUT, or whenever vayu_venus_vt < 2.\n'
        ' */\n'
        'typedef struct OpaqueVayuCMBaseObject *vayu_cm_base_obj_t;\n'
        'typedef const void *vayu_cm_class_id_t;\n'
        '\n'
        'struct vayu_cm_base_class {\n'
        '\tuint64_t    version;\n'
        '\tuint64_t    storage_size;\n'
        '\tBoolean     (*equal)(vayu_cm_base_obj_t, vayu_cm_base_obj_t);\n'
        '\tOSStatus    (*invalidate)(vayu_cm_base_obj_t);\n'
        '\tvoid        (*finalize)(vayu_cm_base_obj_t);\n'
        '\tCFStringRef (*copy_debug_description)(vayu_cm_base_obj_t);\n'
        '\tOSStatus    (*copy_property)(vayu_cm_base_obj_t, CFStringRef, CFAllocatorRef, void *);\n'
        '\tOSStatus    (*set_property)(vayu_cm_base_obj_t, CFStringRef, CFTypeRef);\n'
        '\tOSStatus    (*notification_barrier)(vayu_cm_base_obj_t);\n'
        '\tconst void *protocols;\n'
        '\tconst void *reserved;\n'
        '};\n'
        '\n'
        'struct vayu_vt_encoder_callback_rec {\n'
        '\tVTCompressionOutputCallback callback;\n'
        '\tvoid                       *refcon;\n'
        '};\n'
        '\n'
        'struct vayu_vt_encoder_class {\n'
        '\tuint64_t version;\n'
        '\tOSStatus (*begin_session)(vayu_cm_base_obj_t, int32_t, int32_t,\n'
        '\t    CFDictionaryRef, const struct vayu_vt_encoder_callback_rec *, void *);\n'
        '\tOSStatus (*encode_frame)(vayu_cm_base_obj_t, CVImageBufferRef, CMTime, CMTime,\n'
        '\t    CFDictionaryRef, void *, VTEncodeInfoFlags *);\n'
        '\tOSStatus (*complete_frames)(vayu_cm_base_obj_t, CMTime);\n'
        '\tOSStatus (*end_session)(vayu_cm_base_obj_t);\n'
        '\tOSStatus (*prepare_to_encode_frames)(vayu_cm_base_obj_t);\n'
        '\tOSStatus (*reset)(vayu_cm_base_obj_t);\n'
        '};\n'
        '\n'
        'struct vayu_cm_vtable {\n'
        '\tconst void                       *reserved;\n'
        '\tconst struct vayu_cm_base_class  *base;\n'
        '\tconst struct vayu_vt_encoder_class *derived;\n'
        '};\n'
        '\n'
        'struct venus_vt_cm_storage {\n'
        '\tpthread_mutex_t          lock;\n'
        '\tbool                     lock_inited;\n'
        '\tbool                     invalidated;\n'
        '\tuint32_t                 codec_ioctl;\n'
        '\tuint32_t                 width;\n'
        '\tuint32_t                 height;\n'
        '\tuint32_t                 fps;\n'
        '\tuint32_t                 bitrate;\n'
        '\tuint32_t                 max_kf_interval;\n'
        '\tbool                     realtime;\n'
        '\tuint64_t                 frame_index;\n'
        '\tVTCompressionOutputCallback out_cb;\n'
        '\tvoid                    *out_refcon;\n'
        '\tstruct venus_hw_encoder *hw;\n'
        '};\n'
        '\n'
        'static OSStatus (*g_cm_derived_create)(CFAllocatorRef, const struct vayu_cm_vtable *,\n'
        '    vayu_cm_class_id_t, vayu_cm_base_obj_t *) = NULL;\n'
        'static void *(*g_cm_derived_storage)(vayu_cm_base_obj_t) = NULL;\n'
        'static vayu_cm_class_id_t (*g_vt_encoder_class_id)(void) = NULL;\n'
        'static bool g_cm_symbols_resolved = false;\n'
        '\n'
        'static bool\n'
        'venus_vt_resolve_cm_symbols(void)\n'
        '{\n'
        '\tif (g_cm_symbols_resolved) {\n'
        '\t\treturn g_cm_derived_create != NULL && g_cm_derived_storage != NULL &&\n'
        '\t\t    g_vt_encoder_class_id != NULL;\n'
        '\t}\n'
        '\tg_cm_symbols_resolved = true;\n'
        '\tvoid *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia",\n'
        '\t    RTLD_NOW | RTLD_GLOBAL);\n'
        '\tvoid *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox",\n'
        '\t    RTLD_NOW | RTLD_GLOBAL);\n'
        '\tif (cm != NULL) {\n'
        '\t\tg_cm_derived_create = (OSStatus (*)(CFAllocatorRef, const struct vayu_cm_vtable *,\n'
        '\t\t    vayu_cm_class_id_t, vayu_cm_base_obj_t *))dlsym(cm, "CMDerivedObjectCreate");\n'
        '\t\tg_cm_derived_storage = (void *(*)(vayu_cm_base_obj_t))\n'
        '\t\t    dlsym(cm, "CMBaseObjectGetDerivedStorage");\n'
        '\t}\n'
        '\tif (vt != NULL) {\n'
        '\t\tg_vt_encoder_class_id = (vayu_cm_class_id_t (*)(void))\n'
        '\t\t    dlsym(vt, "VTVideoEncoderGetClassID");\n'
        '\t}\n'
        '\treturn g_cm_derived_create != NULL && g_cm_derived_storage != NULL &&\n'
        '\t    g_vt_encoder_class_id != NULL;\n'
        '}\n'
        '\n'
        'static uint32_t\n'
        'venus_vt_read_mode(void)\n'
        '{\n'
        '\tchar bootargs[4096];\n'
        '\tsize_t len = sizeof(bootargs) - 1u;\n'
        '\tconst char *env = getenv("VAYU_VENUS_VT_MODE");\n'
        '\n'
        '\tmemset(bootargs, 0, sizeof(bootargs));\n'
        '\tif (sysctlbyname("kern.bootargs", bootargs, &len, NULL, 0) != 0) {\n'
        '\t\tbootargs[0] = \'\\0\';\n'
        '\t} else {\n'
        '\t\tbootargs[len < sizeof(bootargs) ? len : sizeof(bootargs) - 1u] = \'\\0\';\n'
        '\t}\n'
        '\treturn vayu_venus_vt_effective_mode(bootargs, env);\n'
        '}\n'
        '\n'
        'static void\n'
        'venus_cm_close_hw_locked(struct venus_vt_cm_storage *st)\n'
        '{\n'
        '\tif (st->hw != NULL) {\n'
        '\t\thakios_venus_vt_encoder_destroy(st->hw);\n'
        '\t\tst->hw = NULL;\n'
        '\t}\n'
        '}\n'
        '\n'
        'static Boolean\n'
        'venus_cm_equal(vayu_cm_base_obj_t a, vayu_cm_base_obj_t b)\n'
        '{\n'
        '\treturn a == b ? true : false;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_cm_invalidate(vayu_cm_base_obj_t obj)\n'
        '{\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL || !st->lock_inited) {\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tpthread_mutex_lock(&st->lock);\n'
        '\tst->invalidated = true;\n'
        '\tvenus_cm_close_hw_locked(st);\n'
        '\tpthread_mutex_unlock(&st->lock);\n'
        '\treturn noErr;\n'
        '}\n'
        '\n'
        'static void\n'
        'venus_cm_finalize(vayu_cm_base_obj_t obj)\n'
        '{\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL) {\n'
        '\t\treturn;\n'
        '\t}\n'
        '\tif (st->lock_inited) {\n'
        '\t\tpthread_mutex_lock(&st->lock);\n'
        '\t\tst->invalidated = true;\n'
        '\t\tvenus_cm_close_hw_locked(st);\n'
        '\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\tpthread_mutex_destroy(&st->lock);\n'
        '\t\tst->lock_inited = false;\n'
        '\t}\n'
        '}\n'
        '\n'
        'static CFStringRef\n'
        'venus_cm_copy_debug_desc(vayu_cm_base_obj_t obj)\n'
        '{\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tconst char *cname = (st != NULL && st->codec_ioctl == VAYU_VENUS_CODEC_H264) ? "H264" : "HEVC";\n'
        '\treturn CFStringCreateWithFormat(kCFAllocatorDefault, NULL,\n'
        '\t    CFSTR("<HakiOSVenusVTEncoder %p codec=%s>"), (void *)obj, cname);\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_cm_copy_property(vayu_cm_base_obj_t obj, CFStringRef key, CFAllocatorRef alloc, void *out_val)\n'
        '{\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL || key == NULL || out_val == NULL) {\n'
        '\t\treturn kVTParameterErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, CFSTR("UsingHardwareAcceleratedVideoEncoder"))) {\n'
        '\t\t*(CFBooleanRef *)out_val = kCFBooleanTrue;\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate)) {\n'
        '\t\tint32_t br = (int32_t)st->bitrate;\n'
        '\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &br);\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate)) {\n'
        '\t\tint32_t fps = (int32_t)st->fps;\n'
        '\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &fps);\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {\n'
        '\t\tint32_t kf = (int32_t)st->max_kf_interval;\n'
        '\t\t*(CFNumberRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt32Type, &kf);\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_RealTime)) {\n'
        '\t\t*(CFBooleanRef *)out_val = st->realtime ? kCFBooleanTrue : kCFBooleanFalse;\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\treturn kVTPropertyNotSupportedErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_cm_set_property(vayu_cm_base_obj_t obj, CFStringRef key, CFTypeRef value)\n'
        '{\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL || key == NULL) {\n'
        '\t\treturn kVTParameterErr;\n'
        '\t}\n'
        '\tif (value == NULL) {\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tpthread_mutex_lock(&st->lock);\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate) &&\n'
        '\t    CFGetTypeID(value) == CFNumberGetTypeID()) {\n'
        '\t\tint32_t v = 0;\n'
        '\t\tif (CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type, &v) && v > 0) {\n'
        '\t\t\tst->bitrate = vayu_venus_vt_clamp_bitrate((uint32_t)v);\n'
        '\t\t}\n'
        '\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate) &&\n'
        '\t    CFGetTypeID(value) == CFNumberGetTypeID()) {\n'
        '\t\tdouble dv = 0.0;\n'
        '\t\tif (CFNumberGetValue((CFNumberRef)value, kCFNumberFloat64Type, &dv) && dv > 0.5) {\n'
        '\t\t\tst->fps = vayu_venus_vt_clamp_fps((uint32_t)(dv + 0.5));\n'
        '\t\t}\n'
        '\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval) &&\n'
        '\t    CFGetTypeID(value) == CFNumberGetTypeID()) {\n'
        '\t\tint32_t v = 0;\n'
        '\t\tif (CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type, &v) && v >= 0) {\n'
        '\t\t\tst->max_kf_interval = (uint32_t)v;\n'
        '\t\t}\n'
        '\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tif (CFEqual(key, kVTCompressionPropertyKey_RealTime) &&\n'
        '\t    CFGetTypeID(value) == CFBooleanGetTypeID()) {\n'
        '\t\tst->realtime = CFBooleanGetValue((CFBooleanRef)value) ? true : false;\n'
        '\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tpthread_mutex_unlock(&st->lock);\n'
        '\treturn kVTPropertyNotSupportedErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_cm_notification_barrier(vayu_cm_base_obj_t obj)\n'
        '{\n'
        '\t(void)obj;\n'
        '\treturn noErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_vt_begin_session(vayu_cm_base_obj_t obj, int32_t width, int32_t height,\n'
        '    CFDictionaryRef props, const struct vayu_vt_encoder_callback_rec *cb_rec, void *reserved)\n'
        '{\n'
        '\t(void)props;\n'
        '\t(void)reserved;\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL || width <= 0 || height <= 0) {\n'
        '\t\treturn kVTParameterErr;\n'
        '\t}\n'
        '\tpthread_mutex_lock(&st->lock);\n'
        '\tif (st->invalidated) {\n'
        '\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\treturn kVTVideoEncoderMalfunctionErr;\n'
        '\t}\n'
        '\tvenus_cm_close_hw_locked(st);\n'
        '\tst->width = (uint32_t)width;\n'
        '\tst->height = (uint32_t)height;\n'
        '\tst->frame_index = 0u;\n'
        '\tif (cb_rec != NULL) {\n'
        '\t\tst->out_cb = cb_rec->callback;\n'
        '\t\tst->out_refcon = cb_rec->refcon;\n'
        '\t}\n'
        '\tst->hw = hakios_venus_vt_encoder_create(st->codec_ioctl, st->width, st->height,\n'
        '\t    st->fps, st->bitrate);\n'
        '\tOSStatus ret = (st->hw != NULL) ? noErr : kVTVideoEncoderMalfunctionErr;\n'
        '\tpthread_mutex_unlock(&st->lock);\n'
        '\treturn ret;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_vt_encode_frame(vayu_cm_base_obj_t obj, CVImageBufferRef image_buffer,\n'
        '    CMTime pts, CMTime duration, CFDictionaryRef frame_props,\n'
        '    void *source_frame_refcon, VTEncodeInfoFlags *info_flags_out)\n'
        '{\n'
        '\t(void)duration;\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tCMSampleBufferRef sbuf = NULL;\n'
        '\tVTCompressionOutputCallback cb = NULL;\n'
        '\tvoid *refcon = NULL;\n'
        '\tbool req_kf = false;\n'
        '\tOSStatus err;\n'
        '\n'
        '\tif (info_flags_out != NULL) {\n'
        '\t\t*info_flags_out = 0;\n'
        '\t}\n'
        '\tif (st == NULL || image_buffer == NULL) {\n'
        '\t\treturn kVTParameterErr;\n'
        '\t}\n'
        '\tif (frame_props != NULL) {\n'
        '\t\tCFTypeRef fk = CFDictionaryGetValue(frame_props, kVTEncodeFrameOptionKey_ForceKeyFrame);\n'
        '\t\tif (fk != NULL && CFGetTypeID(fk) == CFBooleanGetTypeID() &&\n'
        '\t\t    CFBooleanGetValue((CFBooleanRef)fk)) {\n'
        '\t\t\treq_kf = true;\n'
        '\t\t}\n'
        '\t}\n'
        '\n'
        '\tpthread_mutex_lock(&st->lock);\n'
        '\tif (st->invalidated) {\n'
        '\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\treturn kVTVideoEncoderMalfunctionErr;\n'
        '\t}\n'
        '\tif (st->hw == NULL) {\n'
        '\t\tuint32_t w = st->width != 0u ? st->width : (uint32_t)CVPixelBufferGetWidth(image_buffer);\n'
        '\t\tuint32_t h = st->height != 0u ? st->height : (uint32_t)CVPixelBufferGetHeight(image_buffer);\n'
        '\t\tst->width = w;\n'
        '\t\tst->height = h;\n'
        '\t\tst->hw = hakios_venus_vt_encoder_create(st->codec_ioctl, w, h, st->fps, st->bitrate);\n'
        '\t\tif (st->hw == NULL) {\n'
        '\t\t\tpthread_mutex_unlock(&st->lock);\n'
        '\t\t\treturn kVTVideoEncoderMalfunctionErr;\n'
        '\t\t}\n'
        '\t}\n'
        '\tbool force_kf = vayu_venus_vt_should_force_keyframe(st->frame_index,\n'
        '\t    st->max_kf_interval, req_kf);\n'
        '\tuint64_t fallback_pts = st->frame_index * (1000000ull / (uint64_t)vayu_venus_vt_clamp_fps(st->fps));\n'
        '\tuint64_t pts_us = vayu_venus_vt_cmtime_to_us(pts.value, pts.timescale, fallback_pts);\n'
        '\terr = hakios_venus_vt_encode_pixelbuffer(st->hw, image_buffer, pts_us, force_kf, &sbuf);\n'
        '\tif (err == noErr) {\n'
        '\t\tst->frame_index++;\n'
        '\t} else if (err == kVTVideoEncoderMalfunctionErr) {\n'
        '\t\t/* Close faulted HW handle cleanly so subsequent VT sessions fall back to SW VCPHEVC. */\n'
        '\t\tvenus_cm_close_hw_locked(st);\n'
        '\t}\n'
        '\tcb = st->out_cb;\n'
        '\trefcon = st->out_refcon;\n'
        '\tpthread_mutex_unlock(&st->lock);\n'
        '\n'
        '\tif (err == noErr && cb != NULL && sbuf != NULL) {\n'
        '\t\tcb(refcon, source_frame_refcon, noErr, 0, sbuf);\n'
        '\t}\n'
        '\tif (sbuf != NULL) {\n'
        '\t\tCFRelease(sbuf);\n'
        '\t}\n'
        '\treturn err;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_vt_complete_frames(vayu_cm_base_obj_t obj, CMTime complete_until_pts)\n'
        '{\n'
        '\t(void)complete_until_pts;\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL || !st->lock_inited) {\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tpthread_mutex_lock(&st->lock);\n'
        '\tif (st->hw != NULL && st->hw->fd >= 0 && st->hw->open && st->hw->cfg.session_id != 0u) {\n'
        '\t\tstruct vayu_venus_session_ctl ctl;\n'
        '\t\tmemset(&ctl, 0, sizeof(ctl));\n'
        '\t\tctl.magic = VAYU_VENUS_MAGIC;\n'
        '\t\tctl.abi_version = VAYU_VENUS_ABI_VER;\n'
        '\t\tctl.session_id = st->hw->cfg.session_id;\n'
        '\t\tif (ioctl(st->hw->fd, (unsigned long)VAYU_VENUS_IOC_FLUSH, &ctl) != 0) {\n'
        '\t\t\tif (vayu_venus_vt_errno_latches_fallback(errno)) {\n'
        '\t\t\t\tpthread_mutex_lock(&g_vt_mu);\n'
        '\t\t\t\tg_vt_fallback_latched = true;\n'
        '\t\t\t\tpthread_mutex_unlock(&g_vt_mu);\n'
        '\t\t\t\tvenus_cm_close_hw_locked(st);\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n'
        '\tpthread_mutex_unlock(&st->lock);\n'
        '\treturn noErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_vt_end_session(vayu_cm_base_obj_t obj)\n'
        '{\n'
        '\tstruct venus_vt_cm_storage *st = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL || !st->lock_inited) {\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\tpthread_mutex_lock(&st->lock);\n'
        '\tvenus_cm_close_hw_locked(st);\n'
        '\tpthread_mutex_unlock(&st->lock);\n'
        '\treturn noErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_vt_prepare_to_encode(vayu_cm_base_obj_t obj)\n'
        '{\n'
        '\t(void)obj;\n'
        '\treturn noErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_vt_reset(vayu_cm_base_obj_t obj)\n'
        '{\n'
        '\treturn venus_vt_end_session(obj);\n'
        '}\n'
        '\n'
        'static const struct vayu_cm_base_class g_venus_vt_base_class = {\n'
        '\t.version                = 0u,\n'
        '\t.storage_size           = sizeof(struct venus_vt_cm_storage),\n'
        '\t.equal                  = venus_cm_equal,\n'
        '\t.invalidate             = venus_cm_invalidate,\n'
        '\t.finalize               = venus_cm_finalize,\n'
        '\t.copy_debug_description = venus_cm_copy_debug_desc,\n'
        '\t.copy_property          = venus_cm_copy_property,\n'
        '\t.set_property           = venus_cm_set_property,\n'
        '\t.notification_barrier   = venus_cm_notification_barrier,\n'
        '\t.protocols              = NULL,\n'
        '\t.reserved               = NULL\n'
        '};\n'
        '\n'
        'static const struct vayu_vt_encoder_class g_venus_vt_encoder_class = {\n'
        '\t.version                  = 1u,\n'
        '\t.begin_session            = venus_vt_begin_session,\n'
        '\t.encode_frame             = venus_vt_encode_frame,\n'
        '\t.complete_frames          = venus_vt_complete_frames,\n'
        '\t.end_session              = venus_vt_end_session,\n'
        '\t.prepare_to_encode_frames = venus_vt_prepare_to_encode,\n'
        '\t.reset                    = venus_vt_reset\n'
        '};\n'
        '\n'
        'static const struct vayu_cm_vtable g_venus_vt_vtable = {\n'
        '\t.reserved = NULL,\n'
        '\t.base     = &g_venus_vt_base_class,\n'
        '\t.derived  = &g_venus_vt_encoder_class\n'
        '};\n'
        '\n'
        'static OSStatus\n'
        'venus_vt_create_cm_encoder(CFAllocatorRef allocator, uint32_t codec_ioctl, void **out_inst)\n'
        '{\n'
        '\tstruct vayu_venus_caps probe;\n'
        '\tvayu_cm_base_obj_t obj = NULL;\n'
        '\tstruct venus_vt_cm_storage *st;\n'
        '\tOSStatus err;\n'
        '\n'
        '\tif (out_inst == NULL) {\n'
        '\t\treturn kVTParameterErr;\n'
        '\t}\n'
        '\t*out_inst = NULL;\n'
        '\n'
        '\tpthread_mutex_lock(&g_vt_mu);\n'
        '\tbool use_hw = vayu_venus_vt_should_use_hw_bridge(g_vt_mode, g_vt_hw_available,\n'
        '\t    g_vt_fallback_latched);\n'
        '\tpthread_mutex_unlock(&g_vt_mu);\n'
        '\tif (!use_hw) {\n'
        '\t\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '\t}\n'
        '\tif (!hakios_venus_vt_probe(&probe) || (probe.codecs & codec_ioctl) == 0u) {\n'
        '\t\tpthread_mutex_lock(&g_vt_mu);\n'
        '\t\tg_vt_fallback_latched = true;\n'
        '\t\tpthread_mutex_unlock(&g_vt_mu);\n'
        '\t\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '\t}\n'
        '\tif (!venus_vt_resolve_cm_symbols()) {\n'
        '\t\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '\t}\n'
        '\terr = g_cm_derived_create(allocator != NULL ? allocator : kCFAllocatorDefault,\n'
        '\t    &g_venus_vt_vtable, g_vt_encoder_class_id(), &obj);\n'
        '\tif (err != noErr || obj == NULL) {\n'
        '\t\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '\t}\n'
        '\tst = (struct venus_vt_cm_storage *)g_cm_derived_storage(obj);\n'
        '\tif (st == NULL) {\n'
        '\t\tCFRelease(obj);\n'
        '\t\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '\t}\n'
        '\tmemset(st, 0, sizeof(*st));\n'
        '\tpthread_mutex_init(&st->lock, NULL);\n'
        '\tst->lock_inited = true;\n'
        '\tst->codec_ioctl = codec_ioctl;\n'
        '\tst->fps = VAYU_VENUS_VT_DEFAULT_FPS;\n'
        '\tst->bitrate = VAYU_VENUS_VT_DEFAULT_BITRATE;\n'
        '\tst->max_kf_interval = VAYU_VENUS_VT_DEFAULT_GOP;\n'
        '\tst->realtime = true;\n'
        '\t*out_inst = (void *)obj;\n'
        '\treturn noErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_hevc_encoder_create_instance(CFAllocatorRef allocator, CFDictionaryRef spec, void **out_inst)\n'
        '{\n'
        '\t/* Strictly opt-in vayu_venus_vt=2: try Venus HW CMBaseObject wrapper first. */\n'
        '\tif (venus_vt_create_cm_encoder(allocator, VAYU_VENUS_CODEC_HEVC, out_inst) == noErr) {\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\t/* Safe SW fallback to Apple VCPHEVC.videocodec (ZERO ReplayKit regressions!). */\n'
        '\tif (g_vcp_hevc_enc_create != NULL) {\n'
        '\t\treturn g_vcp_hevc_enc_create(allocator, spec, out_inst);\n'
        '\t}\n'
        '\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '}\n'
        '\n'
        'static OSStatus\n'
        'venus_h264_encoder_create_instance(CFAllocatorRef allocator, CFDictionaryRef spec, void **out_inst)\n'
        '{\n'
        '\t(void)spec;\n'
        '\t/* Strictly opt-in vayu_venus_vt=2: try Venus HW CMBaseObject wrapper first. */\n'
        '\tif (venus_vt_create_cm_encoder(allocator, VAYU_VENUS_CODEC_H264, out_inst) == noErr) {\n'
        '\t\treturn noErr;\n'
        '\t}\n'
        '\t/* Transparent fallback to Apple built-in H264SW encoder. */\n'
        '\treturn kVTCouldNotFindVideoEncoderErr;\n'
        '}'
    )
    if factory_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate encoder CreateInstance factory anchor")
    src = src.replace(factory_anchor, factory_repl, 1)

    # 6. Update hakios_venus_vt_init() to strictly gate on vayu_venus_vt boot-arg mode
    init_anchor = (
        '\t/* Probe /dev/vayu-venus; if absent/busy/wrong ABI/faulted, fall back silently! */\n'
        '\thw_ok = hakios_venus_vt_probe(&caps);\n'
        '\tpthread_mutex_lock(&g_vt_mu);\n'
        '\tg_vt_hw_available = hw_ok;\n'
        '\tg_vt_fallback_latched = !hw_ok;\n'
        '\tif (hw_ok) {\n'
        '\t\tg_vt_caps = caps;\n'
        '\t}\n'
        '\tpthread_mutex_unlock(&g_vt_mu);'
    )
    init_repl = (
        f"\t{M_VT_INIT}\n"
        '\tuint32_t vt_mode = venus_vt_read_mode();\n'
        '\t/* Only probe /dev/vayu-venus when vayu_venus_vt >= 1; full VT wrapper requires == 2. */\n'
        '\thw_ok = (vt_mode >= VAYU_VENUS_VT_MODE_CDEV) ? hakios_venus_vt_probe(&caps) : false;\n'
        '\tpthread_mutex_lock(&g_vt_mu);\n'
        '\tg_vt_mode = vt_mode;\n'
        '\tg_vt_hw_available = hw_ok;\n'
        '\tg_vt_fallback_latched = !hw_ok;\n'
        '\tif (hw_ok) {\n'
        '\t\tg_vt_caps = caps;\n'
        '\t}\n'
        '\tpthread_mutex_unlock(&g_vt_mu);'
    )
    if init_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate hakios_venus_vt_init probe anchor")
    src = src.replace(init_anchor, init_repl, 1)

    check_brace_balance(src, path)
    if not check_only:
        with open(path, "w", encoding="utf-8") as f:
            f.write(src)
        # Stage vayu_venus_vt_f44_logic.h next to libhakios_venus_vt.m if not already there
        dst_logic = os.path.join(os.path.dirname(os.path.abspath(path)), "vayu_venus_vt_f44_logic.h")
        src_logic = os.path.join(HERE, "vayu_venus_vt_f44_logic.h")
        if os.path.exists(src_logic) and os.path.abspath(src_logic) != os.path.abspath(dst_logic):
            shutil.copyfile(src_logic, dst_logic)
    return "PATCHED"


def patch_vayu_i27_perf_sleep_logic_h(path: str, check_only: bool = False) -> str:
    src = open(path, "r", encoding="utf-8").read()
    if M_PERF_F44 in src:
        check_brace_balance(src, path)
        return "ALREADY_APPLIED"

    cnt_anchor = "#define VAYU_CALM27_PREBOOT_COUNT      35u"
    cnt_repl = f"{M_PERF_F44}\n#define VAYU_CALM27_PREBOOT_COUNT      41u"
    if cnt_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate VAYU_CALM27_PREBOOT_COUNT 35u anchor")
    src = src.replace(cnt_anchor, cnt_repl, 1)

    tbl_anchor = (
        '        { "com.apple.watchdogd",\n'
        '          "/System/Library/LaunchDaemons/com.apple.watchdogd.plist",\n'
        '          "watchdogd" },\n'
        '    };'
    )
    tbl_repl = (
        '        { "com.apple.watchdogd",\n'
        '          "/System/Library/LaunchDaemons/com.apple.watchdogd.plist",\n'
        '          "watchdogd" },\n'
        '        /* F44-09: final 6 non-essential iOS 27 background CPU hogs spotted in i27-f43 ps aux */\n'
        '        { "com.apple.fitcored",\n'
        '          "/System/Library/LaunchDaemons/com.apple.fitcored.plist",\n'
        '          "fitcored" },\n'
        '        { "com.apple.audioaccessoryd",\n'
        '          "/System/Library/LaunchDaemons/com.apple.audioaccessoryd.plist",\n'
        '          "audioaccessoryd" },\n'
        '        { "com.apple.homed",\n'
        '          "/System/Library/LaunchDaemons/com.apple.homed.plist",\n'
        '          "homed" },\n'
        '        { "com.apple.biomed",\n'
        '          "/System/Library/LaunchDaemons/com.apple.biomed.plist",\n'
        '          "biomed" },\n'
        '        { "com.apple.cloudd",\n'
        '          "/System/Library/LaunchDaemons/com.apple.cloudd.plist",\n'
        '          "cloudd" },\n'
        '        { "com.apple.modelmanagerd",\n'
        '          "/System/Library/LaunchDaemons/com.apple.modelmanagerd.plist",\n'
        '          "modelmanagerd" },\n'
        '    };'
    )
    if tbl_anchor not in src:
        raise RuntimeError(f"{path}: cannot locate watchdogd preboot table anchor")
    src = src.replace(tbl_anchor, tbl_repl, 1)

    check_brace_balance(src, path)
    if not check_only:
        with open(path, "w", encoding="utf-8") as f:
            f.write(src)
    return "PATCHED"


def run_self_test() -> int:
    root = os.path.abspath(os.path.join(HERE, "..", ".."))
    n03_vt = os.path.join(root, "f40-work", "n03_venus_hw_vt", "libhakios_venus_vt.m")
    f43_perf = os.path.join(root, "f43-work", "f43_04_i27_launchd_cpu_gnss", "vayu_i27_perf_sleep_logic.h")
    checks = 0

    with tempfile.TemporaryDirectory() as td:
        # 1. Test libhakios_venus_vt.m (f40 baseline) 2-pass idempotency
        vt_m = os.path.join(td, "libhakios_venus_vt.m")
        shutil.copyfile(n03_vt, vt_m)
        assert patch_libhakios_venus_vt_m(vt_m, check_only=True) == "PATCHED"
        assert patch_libhakios_venus_vt_m(vt_m, check_only=False) == "PATCHED"
        p1 = open(vt_m, "rb").read()
        for tok in [
            b"F44_09_VENUS_VT_BRIDGE",
            b"F44_09_NOTSYNC_ATTACHMENT",
            b"F44_09_VTVIDEOENCODER_CMBASEOBJECT",
            b"F44_09_VT_MODE_OPTIN",
            b"kCMSampleAttachmentKey_NotSync",
            b"kCMSampleAttachmentKey_DependsOnOthers",
            b"CMDerivedObjectCreate",
            b"VTVideoEncoderGetClassID",
            b"VAYU_VENUS_IOC_FLUSH",
            b"vayu_venus_vt_classify_sync",
            b"vayu_venus_vt_should_use_hw_bridge",
        ]:
            assert tok in p1, f"missing expected token {tok!r}"
            checks += 1
        assert os.path.exists(os.path.join(td, "vayu_venus_vt_f44_logic.h"))
        assert patch_libhakios_venus_vt_m(vt_m, check_only=False) == "ALREADY_APPLIED"
        assert open(vt_m, "rb").read() == p1
        checks += 3

        # 2. Test libhakios_venus_vt.m (f41 post-F41_07_OUTCAP_EXACT copy) 2-pass idempotency
        vt_f41 = os.path.join(td, "libhakios_venus_vt.f41.m")
        raw_f40 = open(n03_vt, "r", encoding="utf-8").read().replace(
            '\tenc->annexb_cap = enc->cfg.out_min_buf_bytes >= (1024u * 1024u) ?\n'
            '\t    (size_t)enc->cfg.out_min_buf_bytes : (size_t)(2u * 1024u * 1024u);',
            '\t/* F41_07_OUTCAP_EXACT */\n'
            '\tenc->annexb_cap = enc->cfg.out_min_buf_bytes > 0u ?\n'
            '\t    (size_t)enc->cfg.out_min_buf_bytes : (size_t)(1024u * 1024u);',
            1,
        )
        open(vt_f41, "w", encoding="utf-8").write(raw_f40)
        assert patch_libhakios_venus_vt_m(vt_f41, check_only=False) == "PATCHED"
        p_f41 = open(vt_f41, "rb").read()
        assert patch_libhakios_venus_vt_m(vt_f41, check_only=False) == "ALREADY_APPLIED"
        assert open(vt_f41, "rb").read() == p_f41
        checks += 2

        # 3. Test vayu_i27_perf_sleep_logic.h 2-pass idempotency
        perf_h = os.path.join(td, "vayu_i27_perf_sleep_logic.h")
        shutil.copyfile(f43_perf, perf_h)
        assert patch_vayu_i27_perf_sleep_logic_h(perf_h, check_only=True) == "PATCHED"
        assert patch_vayu_i27_perf_sleep_logic_h(perf_h, check_only=False) == "PATCHED"
        p_perf = open(perf_h, "rb").read()
        for hog in [
            b"com.apple.fitcored",
            b"com.apple.audioaccessoryd",
            b"com.apple.homed",
            b"com.apple.biomed",
            b"com.apple.cloudd",
            b"com.apple.modelmanagerd",
        ]:
            assert hog in p_perf, f"missing hog {hog!r}"
            checks += 1
        assert patch_vayu_i27_perf_sleep_logic_h(perf_h, check_only=False) == "ALREADY_APPLIED"
        assert open(perf_h, "rb").read() == p_perf
        checks += 2

    # 4. Verify brace balance on our deliverable C/H files in HERE
    for fname in [
        "vayu_venus_vt_f44_logic.h",
        "vayu_launchd_merge_rules.f44.h",
        "vayu_launchd_merge_rules.f44.c",
    ]:
        fpath = os.path.join(HERE, fname)
        if os.path.exists(fpath):
            check_brace_balance(open(fpath, "r", encoding="utf-8").read(), fpath)
            checks += 1

    print(f"[apply_f44_09_i27_vt_and_calm] self-test PASS ({checks} checks, 2-pass idempotent, braces balanced)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Round F44-09 idempotent patcher for Venus VT bridge & Calm27")
    ap.add_argument("--venus-vt", help="Path to libhakios_venus_vt.m")
    ap.add_argument("--perf-logic", help="Optional path to vayu_i27_perf_sleep_logic.h")
    ap.add_argument("--check", action="store_true", help="Dry-run anchor & status verification")
    ap.add_argument("--self-test", action="store_true", help="Run 2-pass idempotency self-test")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()
    if not args.venus_vt and not args.perf_logic:
        ap.error("Specify --venus-vt, --perf-logic, or --self-test")

    if args.venus_vt:
        st = patch_libhakios_venus_vt_m(args.venus_vt, check_only=args.check)
        print(f"libhakios_venus_vt.m: {st}")
    if args.perf_logic:
        st = patch_vayu_i27_perf_sleep_logic_h(args.perf_logic, check_only=args.check)
        print(f"vayu_i27_perf_sleep_logic.h: {st}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

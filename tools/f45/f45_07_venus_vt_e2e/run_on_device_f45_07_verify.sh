#!/usr/bin/env bash
# run_on_device_f45_07_verify.sh -- Automated on-device verification harness for SM8150
# Venus Hardware VideoToolbox & vayu_screenrec on iOS 27 (POCO X3 Pro vayu).
#
# Run ON DEVICE (after booting i27-f44c+ with vayu_venus_nc=1 vayu_venus_vt=2):
#   sh /private/var/tmp/run_on_device_f45_07_verify.sh
#
# Verifies:
#   Phase 1: /dev/vayu-venus live hardware encode via venus_vt_ctl.f45:
#     - --probe (magic=0x564e5553, abi=1, state=1 READY)
#     - HEVC 1920x1080 -> .h265 ES + self-verified .mp4 (VPS/SPS/PPS/IDR + MP4 boxes)
#     - HEVC 540x1200 portrait -> .h265 ES + self-verified .mp4
#     - H.264 1280x720 -> .h264 ES + self-verified .mp4 (SPS/PPS/IDR + MP4 boxes)
#     - Multi-session reuse (--sessions 3 --flush) verifying pool reset & zero fd leak
#     - Clean SW fallback selftest (--selftest-fallback)
#   Phase 2: VideoToolbox VTCompressionSession via vayu_screenrec.f45 + libhakios-venus-vt.f45.dylib:
#     - `list` confirming com.hakios.videotoolbox.videoencoder.{hevc,h264}.venus (hw=yes)
#     - `vthw --hevc --nv12` (540x1200 portrait -> MP4 + hw_active=1 + sync/nonsync)
#     - `vthw --hevc --bgra` (540x1200 BGRA->NV12 -> MP4 + hw_active=1)
#     - `vthw --h264 --nv12` (1280x720 -> MP4 + hw_active=1)
#     - Safe SW fallback check with VAYU_VENUS_VT_MODE=0 (hw_active=0, zero crash/hang)
#
# SPDX-License-Identifier: MIT
set -euo pipefail

CTL="${CTL:-/private/bootstrap/bin/venus_vt_ctl.f45}"
SCREENREC="${SCREENREC:-/private/bootstrap/bin/vayu_screenrec.f45}"
VT_DYLIB="${VT_DYLIB:-/private/bootstrap/lib/libhakios-venus-vt.f45.dylib}"
OUT="${OUT:-/private/var/tmp/f45_07_verify}"
mkdir -p "$OUT"

PASS=0
FAIL=0

run_step() {
    local label="$1"
    shift
    echo "=== [F45-07] $label ==="
    if "$@"; then
        echo "[PASS] $label"
        PASS=$((PASS + 1))
    else
        echo "[FAIL] $label (rc=$?)" >&2
        FAIL=$((FAIL + 1))
    fi
}

echo "[F45-07] Starting on-device SM8150 Venus VideoToolbox E2E verification"
echo "[F45-07] CTL=$CTL SCREENREC=$SCREENREC VT_DYLIB=$VT_DYLIB OUT=$OUT"

# Phase 1: Direct /dev/vayu-venus smoke tests
run_step "1.1 venus_vt_ctl --selftest-fallback" \
    "$CTL" --selftest-fallback

run_step "1.2 venus_vt_ctl --probe" \
    "$CTL" --probe

run_step "1.3 venus_vt_ctl HEVC 1920x1080 ES+MP4" \
    "$CTL" --hevc --width 1920 --height 1080 --frames 30 --fps 30 --bitrate 8000000 \
    --out-es "$OUT/venus_1080p.h265" --out-mp4 "$OUT/venus_1080p_hevc.mp4"

run_step "1.4 venus_vt_ctl HEVC 540x1200 portrait ES+MP4" \
    "$CTL" --hevc --width 540 --height 1200 --frames 30 --fps 30 --bitrate 4000000 \
    --out-es "$OUT/venus_540x1200.h265" --out-mp4 "$OUT/venus_540x1200_hevc.mp4"

run_step "1.5 venus_vt_ctl H.264 1280x720 ES+MP4" \
    "$CTL" --h264 --width 1280 --height 720 --frames 30 --fps 30 --bitrate 4000000 \
    --out-es "$OUT/venus_720p.h264" --out-mp4 "$OUT/venus_720p_h264.mp4"

run_step "1.6 venus_vt_ctl multi-session reuse + FLUSH (3 sessions x 15 frames)" \
    "$CTL" --hevc --width 1280 --height 720 --frames 15 --sessions 3 --flush

# Phase 2: VideoToolbox VTCompressionSession + vayu_screenrec
run_step "2.1 vayu_screenrec list (VAYU_VENUS_VT_MODE=2)" \
    env DYLD_INSERT_LIBRARIES="$VT_DYLIB" VAYU_VENUS_VT_MODE=2 \
    "$SCREENREC" --root list

run_step "2.2 vayu_screenrec vthw HEVC NV12 540x1200 (HW)" \
    env DYLD_INSERT_LIBRARIES="$VT_DYLIB" VAYU_VENUS_VT_MODE=2 \
    "$SCREENREC" --root vthw --hevc --nv12 --width 540 --height 1200 --frames 45 \
    "$OUT/vthw_hevc_nv12.mp4"

run_step "2.3 vayu_screenrec vthw HEVC BGRA 540x1200 (HW)" \
    env DYLD_INSERT_LIBRARIES="$VT_DYLIB" VAYU_VENUS_VT_MODE=2 \
    "$SCREENREC" --root vthw --hevc --bgra --width 540 --height 1200 --frames 45 \
    "$OUT/vthw_hevc_bgra.mp4"

run_step "2.4 vayu_screenrec vthw H.264 NV12 1280x720 (HW)" \
    env DYLD_INSERT_LIBRARIES="$VT_DYLIB" VAYU_VENUS_VT_MODE=2 \
    "$SCREENREC" --root vthw --h264 --nv12 --width 1280 --height 720 --frames 45 \
    "$OUT/vthw_h264_nv12.mp4"

run_step "2.5 vayu_screenrec vthw SW fallback (VAYU_VENUS_VT_MODE=0)" \
    env DYLD_INSERT_LIBRARIES="$VT_DYLIB" VAYU_VENUS_VT_MODE=0 \
    "$SCREENREC" --root vthw --hevc --bgra --width 540 --height 1200 --frames 30 \
    "$OUT/vthw_sw_fallback.mp4"

echo "=== [F45-07] SUMMARY: ${PASS} PASS, ${FAIL} FAIL ==="
ls -lh "$OUT"
if [[ "$FAIL" -ne 0 ]]; then
    exit 1
fi
exit 0

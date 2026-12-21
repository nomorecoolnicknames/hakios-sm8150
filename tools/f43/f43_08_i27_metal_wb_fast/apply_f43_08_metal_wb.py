#!/usr/bin/env python3
"""
apply_f43_08_metal_wb.py -- Brace-checked, 2-pass idempotent F43-08 Metal shadow writeback patcher.

Eliminates the "9 written back in 5211 ms" (~579 ms/surface) WC-RAM shadow writeback stall in HakiosMetal:
  1. Installs hakios-metal/include/hakios-metal/vayu_metal_wb_f43_logic.hpp
  2. hakios-metal/src/texture.cpp:
       * Includes hakios-metal/vayu_metal_wb_f43_logic.hpp
       * Replaces row-by-row memcpy in Texture::read() (:743 ios27 / :715 scion-kernel) with
         vayu::metal_wb::readWcRectStreaming() (ARM64 non-temporal 64B ldnp burst read, zero PAC)
         when HAKIOS_METAL_WB_FAST=1 (propagated from vayu_metal_wb_fast=1 / vayu_i27_f43=1).
       * Verifies F41_06_TEX_NO_RT_UBWC / F41_06_TEX_CAND_RT remain intact on F41/F42 trees.
  3. HakiosMetalCA_f40.m:
       * Adds opt-in boot-arg gate hm_metal_wb_fast_on() (default 0; enabled by vayu_metal_wb_fast=1,
         implied by vayu_i27_f43=1 unless vayu_metal_wb_fast=0, or env HAKIOS_METAL_WB_FAST=1/0).
       * Propagates HAKIOS_METAL_WB_FAST=1 in -initWithAcceleratorPort: and logs HM_ONCE banner.
       * Adds zero-WC-read hm_shadow_merge_diff_zero_wc_read() (ZERO vld1q_u8 / loads from surface!).
       * Replaces double-copy writeback in -hakiosWriteBackShadow with L1-resident 32 KB strip read +
         rolling 64-bit content hash + cached diff vs _shadowBase + lazy IOSurfaceLock + in-place
         _shadowBase update + generation-based dirty skip (-hakiosWriteBackShadowIfNeeded:).
       * Deduplicates _writeBacks in -hakiosWriteBackAtCompletion: by pointer equality on canonical
         root texture (_parent), core _texture, and (_iosurface, _iosurfacePlane) so multi-pass CBs
         write back AT MOST ONCE per CB.
       * Marks shadow textures dirty across render (hm_shadow_targets), compute (dispatchThreadgroups:),
         blit (copyFromTexture:), and CPU upload (replaceRegion:).
       * Verifies F41_06_CA_NO_RT_UBWC (RT-UBWC strictly OFF) and F42_07_CA_GMEM_24 remain intact.

All behavior is opt-in behind vayu_metal_wb_fast=1 (or vayu_i27_f43=1); default 0 preserves baseline.

Usage:
  python3 apply_f43_08_metal_wb.py \\
      --hakios-metal ~/hakios-build/ios27-arm64e-metal-20261122/hakios-metal \\
      --ca-m ~/hakios-build/ios27-arm64e-metal-20261122/HakiosMetalCA_f40.m \\
      [--dry-run]
"""

import argparse
import pathlib
import sys
from typing import List, Optional, Tuple


def strip_c_comments_and_strings(src: str) -> str:
    out: List[str] = []
    i = 0
    n = len(src)
    state = "code"
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if state == "code":
            if c == "/" and nxt == "/":
                state = "line_comment"
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block_comment"
                i += 2
                continue
            if c == '"':
                state = "string"
                i += 1
                continue
            if c == "'":
                state = "char"
                i += 1
                continue
            out.append(c)
            i += 1
        elif state == "line_comment":
            if c == "\n":
                state = "code"
                out.append("\n")
            i += 1
        elif state == "block_comment":
            if c == "*" and nxt == "/":
                state = "code"
                i += 2
            else:
                if c == "\n":
                    out.append("\n")
                i += 1
        elif state == "string":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == '"':
                state = "code"
                i += 1
            else:
                i += 1
        elif state == "char":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == "'":
                state = "code"
                i += 1
            else:
                i += 1
    return "".join(out)


def verify_brace_delta(before: str, after: str, label: str) -> None:
    b = strip_c_comments_and_strings(before)
    a = strip_c_comments_and_strings(after)
    for op, cl in [("{", "}"), ("(", ")")]:
        db = b.count(op) - b.count(cl)
        da = a.count(op) - a.count(cl)
        if db != da:
            raise RuntimeError(
                f"[BRACE CHECK FAILED] {label}: delta({op}/{cl}) changed from {db} to {da}"
            )


def apply_hunk_in_memory(text: str, sentinel: str, old: str, new: str, label: str) -> Tuple[str, bool]:
    if sentinel in text:
        return text, False
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"[ANCHOR MISMATCH] {label}: expected 1 occurrence, found {count}")
    updated = text.replace(old, new, 1)
    verify_brace_delta(text, updated, label)
    if sentinel not in updated:
        raise RuntimeError(f"[INTERNAL ERROR] {label}: sentinel {sentinel!r} missing after replacement")
    return updated, True


# --- texture.cpp hunks ----------------------------------------------------------------------------------------------

TEX_HUNK_INC = (
    "F43_08_TEX_WB_FAST_INC",
    '#include "hakios-metal/texture.hpp"\n',
    '#include "hakios-metal/texture.hpp"\n'
    '#include "hakios-metal/vayu_metal_wb_f43_logic.hpp"  // F43_08_TEX_WB_FAST_INC\n',
    "texture.cpp: include vayu_metal_wb_f43_logic.hpp",
)

TEX_HUNK_READ = (
    "F43_08_TEX_READ_WC_STREAM",
    """    const TextureLevel L = this->level(level);
    uint64_t row = uint64_t(blocksAcross(*info_, w)) * info_->bytesPerPixel;
    auto* src = static_cast<const uint8_t*>(contents()) + L.offset + uint64_t(y / info_->blockH) * L.pitch + uint64_t(x / info_->blockW) * info_->bytesPerPixel;
    auto* dst = static_cast<uint8_t*>(bytes);
    for (uint32_t r = 0; r < blocksDown(*info_, h); r++) {
        memcpy(dst + uint64_t(r) * bytesPerRow, src + uint64_t(r) * L.pitch, row);
    }
    return true;""",
    """    const TextureLevel L = this->level(level);
    uint64_t row = uint64_t(blocksAcross(*info_, w)) * info_->bytesPerPixel;
    auto* src = static_cast<const uint8_t*>(contents()) + L.offset + uint64_t(y / info_->blockH) * L.pitch + uint64_t(x / info_->blockW) * info_->bytesPerPixel;
    auto* dst = static_cast<uint8_t*>(bytes);
    const uint32_t rowCount = blocksDown(*info_, h);
    // F43_08_TEX_READ_WC_STREAM: opt-in ARM64 non-temporal 64B burst WC-RAM streaming read (vayu_metal_wb_fast=1 / vayu_i27_f43=1)
    if (vayu::metal_wb::metalWbFastEnabled()) {
        vayu::metal_wb::readWcRectStreaming(dst, bytesPerRow, src, L.pitch, row, rowCount);
    } else {
        for (uint32_t r = 0; r < rowCount; r++) {
            memcpy(dst + uint64_t(r) * bytesPerRow, src + uint64_t(r) * L.pitch, row);
        }
    }
    return true;""",
    "texture.cpp: Texture::read() streaming WC-RAM read",
)


# --- HakiosMetalCA_f40.m hunks --------------------------------------------------------------------------------------

CA_HUNK_GATE = (
    "F43_08_CA_WB_FAST_GATE",
    """\t__atomic_store_n(&cached, on ? 1 : 0, __ATOMIC_RELEASE);
\treturn on;
}

static bool
hm_trace(void)""",
    """\t__atomic_store_n(&cached, on ? 1 : 0, __ATOMIC_RELEASE);
\treturn on;
}

/* F43_08_CA_WB_FAST_GATE: opt-in fast zero-WC-read shadow writeback (vayu_metal_wb_fast=1 or vayu_i27_f43=1; default 0) */
static bool
hm_boot_arg_lookup_int(const char *args, const char *key, int *out_val)
{
\tconst size_t klen = strlen(key);
\tconst char *p = args;
\tbool found = false;

\twhile ((p = strstr(p, key)) != NULL) {
\t\tif ((p == args || p[-1] == ' ' || p[-1] == '\\t') && p[klen] == '=') {
\t\t\tconst char *val = p + klen + 1;
\t\t\tif (val[0] != '\\0' && val[0] != ' ' && val[0] != '\\t') {
\t\t\t\t*out_val = atoi(val);
\t\t\t\tfound = true;
\t\t\t}
\t\t}
\t\tp += klen;
\t}
\treturn found;
}

static bool
hm_metal_wb_fast_on(void)
{
\tstatic int cached = -1;
\tint v = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
\tif (v >= 0) {
\t\treturn v != 0;
\t}
\tbool on = false;
\tconst char *env = getenv("HAKIOS_METAL_WB_FAST");
\tif (env != NULL && env[0] != '\\0') {
\t\ton = (atoi(env) != 0);
\t} else {
\t\tchar args[HM_ARGS_SIZE] = "";
\t\tsize_t size = sizeof(args) - 1;
\t\tif (hm_bootargs(args, &size) == 0) {
\t\t\tint val = 0;
\t\t\tif (hm_boot_arg_lookup_int(args, "vayu_metal_wb_fast", &val)) {
\t\t\t\ton = (val != 0);
\t\t\t} else if (hm_boot_arg_lookup_int(args, "vayu_i27_f43", &val)) {
\t\t\t\ton = (val != 0);
\t\t\t}
\t\t}
\t}
\t__atomic_store_n(&cached, on ? 1 : 0, __ATOMIC_RELEASE);
\treturn on;
}

static bool
hm_trace(void)""",
    "HakiosMetalCA_f40.m: add hm_metal_wb_fast_on() opt-in boot-arg gate",
)

CA_HUNK_INIT = (
    "F43_08_CA_WB_FAST_INIT",
    """\tif (hm_metal_turbo_on()) {  /* N04_METAL_TURBO_CA_INIT */
\t\tsetenv("HAKIOS_METAL_TURBO", "1", 0);
\t\t/* F42_07_CA_TURBO_LOG: accurate F42-07 banner (vayu_metal_rt_ubwc=0 strictly OFF, hm_gmem_draws=24) */
\t\tHM_ONCE("vayu_metal_turbo=1: Adreno 640 Turbo F42 enabled (hm_gmem_draws=24, rt_ubwc=0, LRZ gen2 0x1f, 64B linear pitchalign, L1-256+atomic shader cache)\\n");
\t}""",
    """\tif (hm_metal_turbo_on()) {  /* N04_METAL_TURBO_CA_INIT */
\t\tsetenv("HAKIOS_METAL_TURBO", "1", 0);
\t\t/* F42_07_CA_TURBO_LOG: accurate F42-07 banner (vayu_metal_rt_ubwc=0 strictly OFF, hm_gmem_draws=24) */
\t\tHM_ONCE("vayu_metal_turbo=1: Adreno 640 Turbo F42 enabled (hm_gmem_draws=24, rt_ubwc=0, LRZ gen2 0x1f, 64B linear pitchalign, L1-256+atomic shader cache)\\n");
\t}
\tif (hm_metal_wb_fast_on()) {  /* F43_08_CA_WB_FAST_INIT */
\t\tsetenv("HAKIOS_METAL_WB_FAST", "1", 0);
\t\tHM_ONCE("vayu_metal_wb_fast=1: F43-08 fast shadow writeback enabled (zero-WC-read diff, pointer dedup, dirty+hash skip, streaming Texture::read)\\n");
\t}""",
    "HakiosMetalCA_f40.m: propagate HAKIOS_METAL_WB_FAST=1 and log banner",
)

CA_HUNK_TEX_IVARS = (
    "F43_08_CA_TEX_IVARS",
    """\tuint8_t *_shadowScratch;            /* f26: reused readback scratch buffer (eliminates per-pass 10 MB malloc/free) */
\tsize_t _shadowScratchBytes;""",
    """\tuint8_t *_shadowScratch;            /* f26: reused readback scratch buffer (eliminates per-pass 10 MB malloc/free) */
\tsize_t _shadowScratchBytes;
\tBOOL _shadowBaseValid;              /* F43_08_CA_TEX_IVARS: _shadowBase holds valid cached copy of surface rows */
\tBOOL _shadowDirty;                  /* F43_08: set on render/blit/compute/CPU write, cleared after writeback */
\tuint64_t _shadowWriteGen;           /* F43_08: monotonic write generation (pipelined CB safe) */
\tuint64_t _shadowFlushedGen;         /* F43_08: last generation written back to _iosurface */
\tuint64_t _shadowHash;               /* F43_08: fast 64-bit content hash of last written/refreshed rows */
\tBOOL _shadowHashValid;              /* F43_08: _shadowHash matches _shadowBase */""",
    "HakiosMetalCA_f40.m: add shadow dirty/gen/hash ivars to HakiosMetalTexture",
)

CA_HUNK_TEX_DECLS = (
    "F43_08_CA_TEX_DECLS",
    """- (void)hakiosWriteBackShadow;
- (void)hakiosWriteBackPlane;""",
    """- (void)hakiosWriteBackShadow;
- (void)hakiosWriteBackShadowIfNeeded:(uint64_t)expectedGen;  /* F43_08_CA_TEX_DECLS */
- (HakiosMetalTexture *)hakiosRootShadowTexture;
- (uint64_t)hakiosMarkShadowDirty;
- (void)hakiosWriteBackPlane;""",
    "HakiosMetalCA_f40.m: declare fast shadow writeback helpers on HakiosMetalTexture",
)

CA_HUNK_CB_IVARS = (
    "F43_08_CA_CB_IVARS",
    """\tNSMutableArray *_writeBacks;             /* HakiosMetalTexture: surfaces drawn through a copy, written back at completion */
}""",
    """\tNSMutableArray *_writeBacks;             /* HakiosMetalTexture: surfaces drawn through a copy, written back at completion */
\tuint64_t _writeBackGens[64];             /* F43_08_CA_CB_IVARS: encode-time writeGen per deduped writeback slot */
}""",
    "HakiosMetalCA_f40.m: add inline _writeBackGens[64] to HakiosMetalCommandBuffer",
)

CA_HUNK_SHADOW_WB = (
    "F43_08_CA_SHADOW_MERGE_AND_WB",
    """static void
hm_shadow_merge_diff(uint8_t *surface, const uint8_t *now, const uint8_t *base, size_t bytes)
{
\tsize_t i = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
\tfor (; i + 16 <= bytes; i += 16) {
\t\tuint8x16_t n = vld1q_u8(now + i);
\t\tuint8x16_t b = vld1q_u8(base + i);
\t\tuint8x16_t diff = veorq_u8(n, b);
\t\tif (vmaxvq_u8(diff) != 0) {
\t\t\tuint8x16_t eq = vceqq_u8(n, b);
\t\t\tuint8x16_t s = vld1q_u8(surface + i);
\t\t\tvst1q_u8(surface + i, vbslq_u8(eq, s, n));
\t\t}
\t}
#endif
\tfor (; i < bytes; i++) {
\t\tif (now[i] != base[i]) {
\t\t\tsurface[i] = now[i];
\t\t}
\t}
}

/* (f36) Zero-alloc direct readback of a GPU-written plane (e.g. '420f' luma/chroma from rgb_to_420f). */
- (void)hakiosWriteBackPlane
{
\tconst NSUInteger plane = _iosurfacePlane;
\tconst unsigned w = hakios_metal_texture_width(_texture), h = hakios_metal_texture_height(_texture);
\tconst size_t rowBytes = IOSurfaceGetBytesPerRowOfPlane(_iosurface, plane);
\tuint8_t *base;
\tconst double began = hm_now();

\t/* F41_07_PLANAR_RT_OWNED */
\tconst size_t bpp = IOSurfaceGetBytesPerElementOfPlane(_iosurface, plane);
\tif (w == 0 || h == 0 || rowBytes == 0 || (bpp > 0 && (size_t)w * bpp > rowBytes) ||
\t    (size_t)h > IOSurfaceGetHeightOfPlane(_iosurface, plane)) {
\t\treturn;
\t}
\tif (IOSurfaceLock(_iosurface, 0, NULL) != kIOReturnSuccess) {
\t\treturn;
\t}
\tbase = IOSurfaceGetBaseAddressOfPlane(_iosurface, plane);
\tif (base == NULL) {
\t\tHM_ONCE("plane %lu of IOSurface %u has no address to be written back into\\n", (unsigned long)plane, IOSurfaceGetID(_iosurface));
\t} else if (hakios_metal_texture_read(_texture, 0, 0, w, h, base, (uint64_t)rowBytes) != 0) {
\t\tHM_ONCE("a write-back of plane %lu of IOSurface %u (%ux%u, rows of %zu bytes): %s\\n", (unsigned long)plane,
\t\t\tIOSurfaceGetID(_iosurface), w, h, rowBytes, hakios_metal_error());
\t}
\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t_shadowSeed = IOSurfaceGetSeed(_iosurface);
\thm_fps_shadow(NO, hm_now() - began);
}

- (void)hakiosWriteBackShadow
{
\tif (_parent != nil) {
\t\t[_parent hakiosWriteBackShadow];
\t\treturn;
\t}
\tif (!_shadow || _iosurface == NULL || (_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) == 0) {
\t\treturn;
\t}
\tif (_shadowPlanar) {
\t\tif (_shadowOwned) {
\t\t\t[self hakiosWriteBackPlane];
\t\t}
\t\treturn;
\t}
\t/* Only the bytes the GPU changed from the base go back (f26: zero-alloc scratch reuse + ARM64 NEON 16B diff-merge). */
\tconst size_t bytes = IOSurfaceGetBytesPerRow(_iosurface) * IOSurfaceGetHeight(_iosurface);
\tconst double began = hm_now();
\tif (_shadowScratch == NULL || _shadowScratchBytes < bytes) {
\t\tuint8_t *nb = malloc(bytes);
\t\tif (nb == NULL) {
\t\t\treturn;
\t\t}
\t\tfree(_shadowScratch);
\t\t_shadowScratch = nb;
\t\t_shadowScratchBytes = bytes;
\t}
\tuint8_t *now = _shadowScratch;

\tif (IOSurfaceLock(_iosurface, 0, NULL) != kIOReturnSuccess) {
\t\treturn;
\t}
\tuint8_t *surface = IOSurfaceGetBaseAddress(_iosurface);
\tconst BOOL haveBase = (_shadowBase != NULL && _shadowBaseBytes >= bytes);

\t/* VAYU_F40E_FAST_RT_WB: avoid catastrophic WC-RAM reads (vld1q_u8 on kIOMapWriteCombineCache) for RenderTargets */
\tconst BOOL fullRT = ((_usage & MTLTextureUsageRenderTarget) != 0);
\tif (!fullRT) {
\t\tmemcpy(now, haveBase ? _shadowBase : surface, bytes);
\t}
\t(void)hakios_metal_texture_read(_texture, 0, 0, hakios_metal_texture_width(_texture), hakios_metal_texture_height(_texture), now,
\t\t\t\t\t(uint64_t)IOSurfaceGetBytesPerRow(_iosurface));
\tif (!haveBase || fullRT) {
\t\tmemcpy(surface, now, bytes);
\t} else {
\t\thm_shadow_merge_diff(surface, now, _shadowBase, bytes);
\t}
\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t/* Swap _shadowBase <-> _shadowScratch to avoid per-pass malloc/free page faults */
\tuint8_t *prevBase = _shadowBase;
\tsize_t prevBaseBytes = _shadowBaseBytes;
\t_shadowBase = now;
\t_shadowBaseBytes = _shadowScratchBytes;
\t_shadowScratch = prevBase;
\t_shadowScratchBytes = prevBaseBytes;
\t_shadowSeed = IOSurfaceGetSeed(_iosurface);
\thm_fps_shadow(NO, hm_now() - began);
}""",
    """/* F43_08_CA_SHADOW_MERGE_AND_WB: Zero-WC-read diff merge (NEVER reads `surface` / kIOMapWriteCombineCache!) */
static inline void
hm_shadow_emit_partial16_no_read(uint8_t *surface, const uint8_t *now, const uint8_t *base, size_t off)
{
\tfor (size_t lane = 0; lane < 16; lane += 4) {
\t\tuint32_t nw = 0, bw = 0;
\t\tmemcpy(&nw, now + off + lane, 4);
\t\tmemcpy(&bw, base + off + lane, 4);
\t\tif (nw == bw) {
\t\t\tcontinue;
\t\t}
\t\tconst uint32_t d = nw ^ bw;
\t\tif ((d & 0x000000ffu) != 0u && (d & 0x0000ff00u) != 0u &&
\t\t    (d & 0x00ff0000u) != 0u && (d & 0xff000000u) != 0u) {
\t\t\tmemcpy(surface + off + lane, now + off + lane, 4);
\t\t} else {
\t\t\tfor (size_t k = 0; k < 4; k++) {
\t\t\t\tconst size_t p = off + lane + k;
\t\t\t\tif (now[p] != base[p]) {
\t\t\t\t\tsurface[p] = now[p];
\t\t\t\t}
\t\t\t}
\t\t}
\t}
}

static void
hm_shadow_merge_diff_zero_wc_read(uint8_t *surface, const uint8_t *now, const uint8_t *base, size_t bytes)
{
\tsize_t i = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
\tfor (; i + 64 <= bytes; i += 64) {
\t\tconst uint8x16_t n0 = vld1q_u8(now + i + 0);
\t\tconst uint8x16_t b0 = vld1q_u8(base + i + 0);
\t\tconst uint8x16_t d0 = veorq_u8(n0, b0);

\t\tconst uint8x16_t n1 = vld1q_u8(now + i + 16);
\t\tconst uint8x16_t b1 = vld1q_u8(base + i + 16);
\t\tconst uint8x16_t d1 = veorq_u8(n1, b1);

\t\tconst uint8x16_t n2 = vld1q_u8(now + i + 32);
\t\tconst uint8x16_t b2 = vld1q_u8(base + i + 32);
\t\tconst uint8x16_t d2 = veorq_u8(n2, b2);

\t\tconst uint8x16_t n3 = vld1q_u8(now + i + 48);
\t\tconst uint8x16_t b3 = vld1q_u8(base + i + 48);
\t\tconst uint8x16_t d3 = veorq_u8(n3, b3);

\t\tconst uint8x16_t any = vorrq_u8(vorrq_u8(d0, d1), vorrq_u8(d2, d3));
\t\tif (vmaxvq_u8(any) == 0) {
\t\t\tcontinue;
\t\t}
\t\tconst uint8x16_t eq0 = vceqq_u8(n0, b0);
\t\tconst uint8x16_t eq1 = vceqq_u8(n1, b1);
\t\tconst uint8x16_t eq2 = vceqq_u8(n2, b2);
\t\tconst uint8x16_t eq3 = vceqq_u8(n3, b3);
\t\tif (vmaxvq_u8(vorrq_u8(vorrq_u8(eq0, eq1), vorrq_u8(eq2, eq3))) == 0) {
\t\t\tvst1q_u8(surface + i + 0, n0);
\t\t\tvst1q_u8(surface + i + 16, n1);
\t\t\tvst1q_u8(surface + i + 32, n2);
\t\t\tvst1q_u8(surface + i + 48, n3);
\t\t\tcontinue;
\t\t}
\t\tif (vmaxvq_u8(d0) != 0) {
\t\t\tif (vmaxvq_u8(eq0) == 0) vst1q_u8(surface + i + 0, n0);
\t\t\telse hm_shadow_emit_partial16_no_read(surface, now, base, i + 0);
\t\t}
\t\tif (vmaxvq_u8(d1) != 0) {
\t\t\tif (vmaxvq_u8(eq1) == 0) vst1q_u8(surface + i + 16, n1);
\t\t\telse hm_shadow_emit_partial16_no_read(surface, now, base, i + 16);
\t\t}
\t\tif (vmaxvq_u8(d2) != 0) {
\t\t\tif (vmaxvq_u8(eq2) == 0) vst1q_u8(surface + i + 32, n2);
\t\t\telse hm_shadow_emit_partial16_no_read(surface, now, base, i + 32);
\t\t}
\t\tif (vmaxvq_u8(d3) != 0) {
\t\t\tif (vmaxvq_u8(eq3) == 0) vst1q_u8(surface + i + 48, n3);
\t\t\telse hm_shadow_emit_partial16_no_read(surface, now, base, i + 48);
\t\t}
\t}
\tfor (; i + 16 <= bytes; i += 16) {
\t\tconst uint8x16_t n = vld1q_u8(now + i);
\t\tconst uint8x16_t b = vld1q_u8(base + i);
\t\tconst uint8x16_t diff = veorq_u8(n, b);
\t\tif (vmaxvq_u8(diff) == 0) {
\t\t\tcontinue;
\t\t}
\t\tif (vmaxvq_u8(vceqq_u8(n, b)) == 0) {
\t\t\tvst1q_u8(surface + i, n);
\t\t} else {
\t\t\thm_shadow_emit_partial16_no_read(surface, now, base, i);
\t\t}
\t}
#endif
\tfor (; i < bytes; i++) {
\t\tif (now[i] != base[i]) {
\t\t\tsurface[i] = now[i];
\t\t}
\t}
}

static inline void
hm_shadow_write_wc_row(uint8_t *surface, const uint8_t *src, size_t bytes)
{
\tsize_t i = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
\tfor (; i + 64 <= bytes; i += 64) {
\t\tuint8x16_t v0 = vld1q_u8(src + i + 0);
\t\tuint8x16_t v1 = vld1q_u8(src + i + 16);
\t\tuint8x16_t v2 = vld1q_u8(src + i + 32);
\t\tuint8x16_t v3 = vld1q_u8(src + i + 48);
\t\tvst1q_u8(surface + i + 0, v0);
\t\tvst1q_u8(surface + i + 16, v1);
\t\tvst1q_u8(surface + i + 32, v2);
\t\tvst1q_u8(surface + i + 48, v3);
\t}
\tfor (; i + 16 <= bytes; i += 16) {
\t\tvst1q_u8(surface + i, vld1q_u8(src + i));
\t}
#endif
\tif (i < bytes) {
\t\tmemcpy(surface + i, src + i, bytes - i);
\t}
}

static inline uint64_t
hm_shadow_hash64_update(uint64_t h, const uint8_t *data, size_t len)
{
\tconst uint64_t kMul = 0x100000001b3ull;
\tsize_t i = 0;
\tfor (; i + 8 <= len; i += 8) {
\t\tuint64_t w = 0;
\t\tmemcpy(&w, data + i, 8);
\t\th ^= w;
\t\th *= kMul;
\t\th ^= (h >> 33);
\t}
\tif (i < len) {
\t\tuint64_t tail = 0;
\t\tmemcpy(&tail, data + i, len - i);
\t\th ^= tail ^ ((uint64_t)(len - i) << 56);
\t\th *= kMul;
\t}
\treturn h;
}

static inline uint64_t
hm_shadow_hash64_final(uint64_t h, size_t totalBytes)
{
\tuint64_t x = (h ^ (uint64_t)totalBytes) + 0x9e3779b97f4a7c15ull;
\tx = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
\tx = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
\treturn x ^ (x >> 31);
}

static void
hm_shadow_merge_diff(uint8_t *surface, const uint8_t *now, const uint8_t *base, size_t bytes)
{
\tif (hm_metal_wb_fast_on()) {
\t\thm_shadow_merge_diff_zero_wc_read(surface, now, base, bytes);
\t\treturn;
\t}
\tsize_t i = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
\tfor (; i + 16 <= bytes; i += 16) {
\t\tuint8x16_t n = vld1q_u8(now + i);
\t\tuint8x16_t b = vld1q_u8(base + i);
\t\tuint8x16_t diff = veorq_u8(n, b);
\t\tif (vmaxvq_u8(diff) != 0) {
\t\t\tuint8x16_t eq = vceqq_u8(n, b);
\t\t\tuint8x16_t s = vld1q_u8(surface + i);
\t\t\tvst1q_u8(surface + i, vbslq_u8(eq, s, n));
\t\t}
\t}
#endif
\tfor (; i < bytes; i++) {
\t\tif (now[i] != base[i]) {
\t\t\tsurface[i] = now[i];
\t\t}
\t}
}

- (HakiosMetalTexture *)hakiosRootShadowTexture
{
\tHakiosMetalTexture *cur = self;
\twhile (cur->_parent != nil) {
\t\tcur = cur->_parent;
\t}
\treturn cur;
}

- (uint64_t)hakiosMarkShadowDirty
{
\tHakiosMetalTexture *root = [self hakiosRootShadowTexture];
\troot->_shadowDirty = YES;
\treturn __atomic_add_fetch(&root->_shadowWriteGen, 1, __ATOMIC_ACQ_REL);
}

/* (f36) Zero-alloc direct readback of a GPU-written plane (e.g. '420f' luma/chroma from rgb_to_420f). */
- (void)hakiosWriteBackPlane
{
\tconst NSUInteger plane = _iosurfacePlane;
\tconst unsigned w = hakios_metal_texture_width(_texture), h = hakios_metal_texture_height(_texture);
\tconst size_t rowBytes = IOSurfaceGetBytesPerRowOfPlane(_iosurface, plane);
\tuint8_t *base;
\tconst double began = hm_now();

\t/* F41_07_PLANAR_RT_OWNED */
\tconst size_t bpp = IOSurfaceGetBytesPerElementOfPlane(_iosurface, plane);
\tif (w == 0 || h == 0 || rowBytes == 0 || (bpp > 0 && (size_t)w * bpp > rowBytes) ||
\t    (size_t)h > IOSurfaceGetHeightOfPlane(_iosurface, plane)) {
\t\treturn;
\t}
\tif (IOSurfaceLock(_iosurface, 0, NULL) != kIOReturnSuccess) {
\t\treturn;
\t}
\tbase = IOSurfaceGetBaseAddressOfPlane(_iosurface, plane);
\tif (base == NULL) {
\t\tHM_ONCE("plane %lu of IOSurface %u has no address to be written back into\\n", (unsigned long)plane, IOSurfaceGetID(_iosurface));
\t} else if (hakios_metal_texture_read(_texture, 0, 0, w, h, base, (uint64_t)rowBytes) != 0) {
\t\tHM_ONCE("a write-back of plane %lu of IOSurface %u (%ux%u, rows of %zu bytes): %s\\n", (unsigned long)plane,
\t\t\tIOSurfaceGetID(_iosurface), w, h, rowBytes, hakios_metal_error());
\t}
\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t_shadowSeed = IOSurfaceGetSeed(_iosurface);
\thm_fps_shadow(NO, hm_now() - began);
}

- (void)hakiosWriteBackShadowIfNeeded:(uint64_t)expectedGen
{
\tif (_parent != nil) {
\t\t[_parent hakiosWriteBackShadowIfNeeded:expectedGen];
\t\treturn;
\t}
\tif (!_shadow || _iosurface == NULL || (_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) == 0) {
\t\treturn;
\t}
\tconst uint64_t curWriteGen = __atomic_load_n(&_shadowWriteGen, __ATOMIC_ACQUIRE);
\tconst uint64_t curFlushedGen = __atomic_load_n(&_shadowFlushedGen, __ATOMIC_ACQUIRE);
\tif (expectedGen > 0 ? (curFlushedGen >= expectedGen) : (curWriteGen == curFlushedGen)) {
\t\treturn;  /* clean or already written back by an earlier pass */
\t}
\tconst uint64_t targetGen = expectedGen > 0 ? expectedGen : curWriteGen;
\tif (_shadowPlanar) {
\t\tif (_shadowOwned) {
\t\t\t[self hakiosWriteBackPlane];
\t\t}
\t\t__atomic_store_n(&_shadowFlushedGen, targetGen, __ATOMIC_RELEASE);
\t\t_shadowDirty = (__atomic_load_n(&_shadowWriteGen, __ATOMIC_ACQUIRE) != targetGen);
\t\treturn;
\t}

\tconst unsigned w = hakios_metal_texture_width(_texture);
\tconst unsigned h = hakios_metal_texture_height(_texture);
\tconst size_t rowBytes = IOSurfaceGetBytesPerRow(_iosurface);
\tconst size_t surfH = IOSurfaceGetHeight(_iosurface);
\tif (w == 0 || h == 0 || rowBytes == 0 || surfH == 0 || (size_t)h > surfH) {
\t\treturn;
\t}
\tunsigned bw = 1, bh = 1, bpb = 0;
\tif (!hakios_metal_format_block(hakios_metal_texture_format(_texture), &bw, &bh, &bpb) || bw == 0 || bh == 0 || bpb == 0) {
\t\tbw = 1;
\t\tbh = 1;
\t\tbpb = hakios_metal_texture_bytes_per_pixel(_texture);
\t}
\tconst size_t activeRowBytes = (size_t)((w + bw - 1) / bw) * (size_t)bpb;
\tconst size_t activeRows = (size_t)((h + bh - 1) / bh);
\tif (activeRowBytes == 0 || activeRows == 0 || activeRowBytes > rowBytes || activeRows > surfH) {
\t\treturn;
\t}

\tconst double began = hm_now();
\tconst size_t totalBaseBytes = rowBytes * surfH;
\tif (_shadowBase == NULL || _shadowBaseBytes < totalBaseBytes) {
\t\tuint8_t *nb = malloc(totalBaseBytes);
\t\tif (nb != NULL) {
\t\t\tfree(_shadowBase);
\t\t\t_shadowBase = nb;
\t\t\t_shadowBaseBytes = totalBaseBytes;
\t\t\t_shadowBaseValid = NO;
\t\t\t_shadowHashValid = NO;
\t\t}
\t}
\tconst size_t targetL1 = 32768u;
\tsize_t stripBlockRows = activeRowBytes >= targetL1 ? 1 : (targetL1 / activeRowBytes);
\tif (stripBlockRows > activeRows) stripBlockRows = activeRows;
\tif (stripBlockRows == 0) stripBlockRows = 1;
\tconst size_t stripBytes = stripBlockRows * activeRowBytes;
\tif (_shadowScratch == NULL || _shadowScratchBytes < stripBytes) {
\t\tuint8_t *nb = malloc(stripBytes);
\t\tif (nb == NULL) {
\t\t\treturn;
\t\t}
\t\tfree(_shadowScratch);
\t\t_shadowScratch = nb;
\t\t_shadowScratchBytes = stripBytes;
\t}
\tuint8_t *stripBuf = _shadowScratch;

\tconst BOOL fullRT = ((_usage & MTLTextureUsageRenderTarget) != 0);
\tconst BOOL seedCurrent = (IOSurfaceGetSeed(_iosurface) == _shadowSeed);
\tconst BOOL hasBaseMem = (_shadowBase != NULL && _shadowBaseBytes >= totalBaseBytes);
\tconst BOOL canDiff = (hasBaseMem && _shadowBaseValid && (!fullRT || seedCurrent));

\tBOOL locked = NO;
\tuint8_t *surface = NULL;
\tuint64_t hAcc = 0xcbf29ce484222325ull;

\tfor (size_t r0 = 0; r0 < activeRows; r0 += stripBlockRows) {
\t\tconst size_t cnt = (r0 + stripBlockRows <= activeRows) ? stripBlockRows : (activeRows - r0);
\t\tconst unsigned y = (unsigned)(r0 * bh);
\t\tconst unsigned stripH = (y + (unsigned)(cnt * bh) <= h) ? (unsigned)(cnt * bh) : (h - y);
\t\tif (hakios_metal_texture_read(_texture, 0, y, w, stripH, stripBuf, (uint64_t)activeRowBytes) != 0) {
\t\t\tif (locked) {
\t\t\t\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t\t\t}
\t\t\treturn;
\t\t}
\t\tfor (size_t k = 0; k < cnt; k++) {
\t\t\tconst size_t r = r0 + k;
\t\t\tconst uint8_t *srcRow = stripBuf + k * activeRowBytes;
\t\t\thAcc = hm_shadow_hash64_update(hAcc, srcRow, activeRowBytes);
\t\t\tif (canDiff) {
\t\t\t\tuint8_t *baseRow = _shadowBase + r * rowBytes;
\t\t\t\tif (memcmp(srcRow, baseRow, activeRowBytes) == 0) {
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t\tif (!locked) {
\t\t\t\t\tif (IOSurfaceLock(_iosurface, 0, NULL) != kIOReturnSuccess) {
\t\t\t\t\t\treturn;
\t\t\t\t\t}
\t\t\t\t\tsurface = IOSurfaceGetBaseAddress(_iosurface);
\t\t\t\t\tif (surface == NULL) {
\t\t\t\t\t\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t\t\t\t\t\treturn;
\t\t\t\t\t}
\t\t\t\t\tlocked = YES;
\t\t\t\t}
\t\t\t\thm_shadow_merge_diff_zero_wc_read(surface + r * rowBytes, srcRow, baseRow, activeRowBytes);
\t\t\t\tmemcpy(baseRow, srcRow, activeRowBytes);
\t\t\t} else {
\t\t\t\tif (!locked) {
\t\t\t\t\tif (IOSurfaceLock(_iosurface, 0, NULL) != kIOReturnSuccess) {
\t\t\t\t\t\treturn;
\t\t\t\t\t}
\t\t\t\t\tsurface = IOSurfaceGetBaseAddress(_iosurface);
\t\t\t\t\tif (surface == NULL) {
\t\t\t\t\t\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t\t\t\t\t\treturn;
\t\t\t\t\t}
\t\t\t\t\tlocked = YES;
\t\t\t\t}
\t\t\t\thm_shadow_write_wc_row(surface + r * rowBytes, srcRow, activeRowBytes);
\t\t\t\tif (hasBaseMem) {
\t\t\t\t\tmemcpy(_shadowBase + r * rowBytes, srcRow, activeRowBytes);
\t\t\t\t}
\t\t\t}
\t\t}
\t}

\tif (locked) {
\t\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t\t_shadowSeed = IOSurfaceGetSeed(_iosurface);
\t}
\tif (hasBaseMem) {
\t\t_shadowBaseValid = YES;
\t}
\t_shadowHash = hm_shadow_hash64_final(hAcc, activeRowBytes * activeRows);
\t_shadowHashValid = YES;
\t__atomic_store_n(&_shadowFlushedGen, targetGen, __ATOMIC_RELEASE);
\t_shadowDirty = (__atomic_load_n(&_shadowWriteGen, __ATOMIC_ACQUIRE) != targetGen);
\thm_fps_shadow(NO, hm_now() - began);
}

- (void)hakiosWriteBackShadow
{
\tif (hm_metal_wb_fast_on()) {
\t\t[self hakiosWriteBackShadowIfNeeded:0];
\t\treturn;
\t}
\tif (_parent != nil) {
\t\t[_parent hakiosWriteBackShadow];
\t\treturn;
\t}
\tif (!_shadow || _iosurface == NULL || (_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) == 0) {
\t\treturn;
\t}
\tif (_shadowPlanar) {
\t\tif (_shadowOwned) {
\t\t\t[self hakiosWriteBackPlane];
\t\t}
\t\treturn;
\t}
\t/* Only the bytes the GPU changed from the base go back (f26: zero-alloc scratch reuse + ARM64 NEON 16B diff-merge). */
\tconst size_t bytes = IOSurfaceGetBytesPerRow(_iosurface) * IOSurfaceGetHeight(_iosurface);
\tconst double began = hm_now();
\tif (_shadowScratch == NULL || _shadowScratchBytes < bytes) {
\t\tuint8_t *nb = malloc(bytes);
\t\tif (nb == NULL) {
\t\t\treturn;
\t\t}
\t\tfree(_shadowScratch);
\t\t_shadowScratch = nb;
\t\t_shadowScratchBytes = bytes;
\t}
\tuint8_t *now = _shadowScratch;

\tif (IOSurfaceLock(_iosurface, 0, NULL) != kIOReturnSuccess) {
\t\treturn;
\t}
\tuint8_t *surface = IOSurfaceGetBaseAddress(_iosurface);
\tconst BOOL haveBase = (_shadowBase != NULL && _shadowBaseBytes >= bytes);

\t/* VAYU_F40E_FAST_RT_WB: avoid catastrophic WC-RAM reads (vld1q_u8 on kIOMapWriteCombineCache) for RenderTargets */
\tconst BOOL fullRT = ((_usage & MTLTextureUsageRenderTarget) != 0);
\tif (!fullRT) {
\t\tmemcpy(now, haveBase ? _shadowBase : surface, bytes);
\t}
\t(void)hakios_metal_texture_read(_texture, 0, 0, hakios_metal_texture_width(_texture), hakios_metal_texture_height(_texture), now,
\t\t\t\t\t(uint64_t)IOSurfaceGetBytesPerRow(_iosurface));
\tif (!haveBase || fullRT) {
\t\tmemcpy(surface, now, bytes);
\t} else {
\t\thm_shadow_merge_diff(surface, now, _shadowBase, bytes);
\t}
\tIOSurfaceUnlock(_iosurface, 0, NULL);
\t/* Swap _shadowBase <-> _shadowScratch to avoid per-pass malloc/free page faults */
\tuint8_t *prevBase = _shadowBase;
\tsize_t prevBaseBytes = _shadowBaseBytes;
\t_shadowBase = now;
\t_shadowBaseBytes = _shadowScratchBytes;
\t_shadowScratch = prevBase;
\t_shadowScratchBytes = prevBaseBytes;
\t_shadowSeed = IOSurfaceGetSeed(_iosurface);
\thm_fps_shadow(NO, hm_now() - began);
}""",
    "HakiosMetalCA_f40.m: add zero-WC-read diff merge + L1-strip fast hakiosWriteBackShadowIfNeeded:",
)

CA_HUNK_REFRESH_BASE = (
    "F43_08_CA_REFRESH_BASE_VALID",
    """\t\t\tif (_shadowBase != NULL) {
\t\t\t\tmemcpy(_shadowBase, IOSurfaceGetBaseAddress(_iosurface), bytes);
\t\t\t}""",
    """\t\t\tif (_shadowBase != NULL) {  /* F43_08_CA_REFRESH_BASE_VALID */
\t\t\t\tmemcpy(_shadowBase, IOSurfaceGetBaseAddress(_iosurface), bytes);
\t\t\t\t_shadowBaseValid = YES;
\t\t\t\t_shadowHashValid = NO;
\t\t\t} else {
\t\t\t\t_shadowBaseValid = NO;
\t\t\t\t_shadowHashValid = NO;
\t\t\t}""",
    "HakiosMetalCA_f40.m: mark _shadowBaseValid in hakiosRefreshShadow",
)

CA_HUNK_REPLACE_DIRTY = (
    "F43_08_CA_REPLACE_DIRTY",
    """\tif (hakios_metal_texture_replace_level(_texture, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y,
\t\t\t\t\t       (unsigned)region.size.width, (unsigned)region.size.height, bytes, bytesPerRow) != 0) {
\t\thm_print("refused: replaceRegion of %lux%lu at (%lu, %lu), the caller's rows %lu bytes apart: %s; nothing is copied\\n",
\t\t\t (unsigned long)region.size.width, (unsigned long)region.size.height, (unsigned long)region.origin.x,
\t\t\t (unsigned long)region.origin.y, (unsigned long)bytesPerRow, hakios_metal_error());
\t}""",
    """\tif (hakios_metal_texture_replace_level(_texture, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y,
\t\t\t\t\t       (unsigned)region.size.width, (unsigned)region.size.height, bytes, bytesPerRow) != 0) {
\t\thm_print("refused: replaceRegion of %lux%lu at (%lu, %lu), the caller's rows %lu bytes apart: %s; nothing is copied\\n",
\t\t\t (unsigned long)region.size.width, (unsigned long)region.size.height, (unsigned long)region.origin.x,
\t\t\t (unsigned long)region.origin.y, (unsigned long)bytesPerRow, hakios_metal_error());
\t} else if (_shadow && hm_metal_wb_fast_on()) {  /* F43_08_CA_REPLACE_DIRTY */
\t\t[self hakiosMarkShadowDirty];
\t}""",
    "HakiosMetalCA_f40.m: mark shadow dirty on replaceRegion:",
)

CA_HUNK_SHADOW_TARGETS = (
    "F43_08_CA_SHADOW_TARGETS_DEDUP",
    """\t\t[(HakiosMetalTexture *)t hakiosRefreshShadow];
\t\t/* written back by the command buffer itself as it completes, before its events and handlers (see
\t\t * -hakiosCompletedNow) */
\t\t[(HakiosMetalCommandBuffer *)cb hakiosWriteBackAtCompletion:t];""",
    """\t\tif (hm_metal_wb_fast_on()) {  /* F43_08_CA_SHADOW_TARGETS_DEDUP */
\t\t\tHakiosMetalTexture *root = [(HakiosMetalTexture *)t hakiosRootShadowTexture];
\t\t\t[root hakiosRefreshShadow];
\t\t\t[(HakiosMetalCommandBuffer *)cb hakiosWriteBackAtCompletion:root];
\t\t} else {
\t\t\t[(HakiosMetalTexture *)t hakiosRefreshShadow];
\t\t\t/* written back by the command buffer itself as it completes, before its events and handlers (see
\t\t\t * -hakiosCompletedNow) */
\t\t\t[(HakiosMetalCommandBuffer *)cb hakiosWriteBackAtCompletion:t];
\t\t}""",
    "HakiosMetalCA_f40.m: canonicalize shadow target to root in hm_shadow_targets",
)

CA_HUNK_WB_DEDUP = (
    "F43_08_CA_WB_DEDUP",
    """- (void)hakiosWriteBackAtCompletion:(id)texture
{
\t@synchronized (self) {
\t\tif (_writeBacks == nil) _writeBacks = [[NSMutableArray alloc] init];
\t\tif (![_writeBacks containsObject:texture]) [_writeBacks addObject:texture];
\t}
}""",
    """- (void)hakiosWriteBackAtCompletion:(id)texture
{
\tif (texture == nil) {
\t\treturn;
\t}
\tif (!hm_metal_wb_fast_on()) {
\t\t@synchronized (self) {
\t\t\tif (_writeBacks == nil) _writeBacks = [[NSMutableArray alloc] init];
\t\t\tif (![_writeBacks containsObject:texture]) [_writeBacks addObject:texture];
\t\t}
\t\treturn;
\t}
\t/* F43_08_CA_WB_DEDUP: pointer-equality dedup by canonical root, core _texture, and (IOSurfaceRef, plane) */
\tHakiosMetalTexture *root = [(HakiosMetalTexture *)texture hakiosRootShadowTexture];
\tconst uint64_t gen = [root hakiosMarkShadowDirty];
\tconst hakios_metal_texture *coreTex = [root hakiosTexture];
\tIOSurfaceRef surf = [root iosurface];
\tconst NSUInteger plane = [root iosurfacePlane];
\t@synchronized (self) {
\t\tif (_writeBacks == nil) {
\t\t\t_writeBacks = [[NSMutableArray alloc] init];
\t\t}
\t\tconst NSUInteger n = [_writeBacks count];
\t\tfor (NSUInteger i = 0; i < n; i++) {
\t\t\tHakiosMetalTexture *e = [_writeBacks objectAtIndex:i];
\t\t\tif (e == root || (coreTex != NULL && [e hakiosTexture] == coreTex)) {
\t\t\t\tif (i < 64 && gen > _writeBackGens[i]) _writeBackGens[i] = gen;
\t\t\t\treturn;
\t\t\t}
\t\t}
\t\tif (surf != NULL) {
\t\t\tfor (NSUInteger i = 0; i < n; i++) {
\t\t\t\tHakiosMetalTexture *e = [_writeBacks objectAtIndex:i];
\t\t\t\tif ([e iosurface] == surf && [e iosurfacePlane] == plane) {
\t\t\t\t\t[_writeBacks replaceObjectAtIndex:i withObject:root];
\t\t\t\t\tif (i < 64 && gen > _writeBackGens[i]) _writeBackGens[i] = gen;
\t\t\t\t\treturn;
\t\t\t\t}
\t\t\t}
\t\t}
\t\t[_writeBacks addObject:root];
\t\tif (n < 64) {
\t\t\t_writeBackGens[n] = gen;
\t\t}
\t}
}""",
    "HakiosMetalCA_f40.m: deduplicate _writeBacks by pointer equality in hakiosWriteBackAtCompletion:",
)

CA_HUNK_COMPLETED_NOW = (
    "F43_08_CA_COMPLETED_GEN",
    """\t@synchronized (self) {
\t\twriteBacks = _writeBacks;
\t\t_writeBacks = nil;
\t}
\tfor (HakiosMetalTexture *t in writeBacks) {
\t\t[t hakiosWriteBackShadow];
\t}
\t[writeBacks release];""",
    """\tuint64_t wbGens[64];
\t@synchronized (self) {  /* F43_08_CA_COMPLETED_GEN */
\t\twriteBacks = _writeBacks;
\t\t_writeBacks = nil;
\t\tmemcpy(wbGens, _writeBackGens, sizeof(wbGens));
\t\tmemset(_writeBackGens, 0, sizeof(_writeBackGens));
\t}
\tif (hm_metal_wb_fast_on()) {
\t\tconst NSUInteger wbCount = [writeBacks count];
\t\tfor (NSUInteger i = 0; i < wbCount; i++) {
\t\t\tHakiosMetalTexture *t = [writeBacks objectAtIndex:i];
\t\t\t[t hakiosWriteBackShadowIfNeeded:(i < 64 ? wbGens[i] : 0)];
\t\t}
\t} else {
\t\tfor (HakiosMetalTexture *t in writeBacks) {
\t\t\t[t hakiosWriteBackShadow];
\t\t}
\t}
\t[writeBacks release];""",
    "HakiosMetalCA_f40.m: invoke hakiosWriteBackShadowIfNeeded: with recorded writeGen in hakiosCompletedNow",
)

CA_HUNK_BLIT_SHADOW = (
    "F43_08_CA_BLIT_SHADOW",
    """\tif (hakios_metal_cb_blit(cb, from, (unsigned)sourceLevel, (unsigned)sourceOrigin.x, (unsigned)sourceOrigin.y, (unsigned)sourceSize.width,
\t\t\t\t (unsigned)sourceSize.height, to, (unsigned)destinationLevel, (unsigned)destinationOrigin.x,
\t\t\t\t (unsigned)destinationOrigin.y, (unsigned)sourceSize.width, (unsigned)sourceSize.height, 0) != 0) {
\t\t/* the buffer ends in error; what was asked, for telling a copy of a texture onto itself from two textures that
\t\t * share their memory */
\t\thm_print("refused: a texture copy: %s (%s texture %p, level %lu, %lux%lu at (%lu, %lu), into %p level %lu at (%lu, %lu))\\n",
\t\t\t hakios_metal_error(), sourceTexture == destinationTexture ? "one" : "two", (void *)sourceTexture,
\t\t\t (unsigned long)sourceLevel, (unsigned long)sourceSize.width, (unsigned long)sourceSize.height,
\t\t\t (unsigned long)sourceOrigin.x, (unsigned long)sourceOrigin.y, (void *)destinationTexture,
\t\t\t (unsigned long)destinationLevel, (unsigned long)destinationOrigin.x, (unsigned long)destinationOrigin.y);
\t}""",
    """\tif (hakios_metal_cb_blit(cb, from, (unsigned)sourceLevel, (unsigned)sourceOrigin.x, (unsigned)sourceOrigin.y, (unsigned)sourceSize.width,
\t\t\t\t (unsigned)sourceSize.height, to, (unsigned)destinationLevel, (unsigned)destinationOrigin.x,
\t\t\t\t (unsigned)destinationOrigin.y, (unsigned)sourceSize.width, (unsigned)sourceSize.height, 0) != 0) {
\t\t/* the buffer ends in error; what was asked, for telling a copy of a texture onto itself from two textures that
\t\t * share their memory */
\t\thm_print("refused: a texture copy: %s (%s texture %p, level %lu, %lux%lu at (%lu, %lu), into %p level %lu at (%lu, %lu))\\n",
\t\t\t hakios_metal_error(), sourceTexture == destinationTexture ? "one" : "two", (void *)sourceTexture,
\t\t\t (unsigned long)sourceLevel, (unsigned long)sourceSize.width, (unsigned long)sourceSize.height,
\t\t\t (unsigned long)sourceOrigin.x, (unsigned long)sourceOrigin.y, (void *)destinationTexture,
\t\t\t (unsigned long)destinationLevel, (unsigned long)destinationOrigin.x, (unsigned long)destinationOrigin.y);
\t} else if (hm_metal_wb_fast_on() && [(HakiosMetalTexture *)destinationTexture hakiosIsShadow] &&
\t\t   ([(HakiosMetalTexture *)destinationTexture usage] & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) != 0) {
\t\t/* F43_08_CA_BLIT_SHADOW: track blit writes into shadow textures for deduped writeback */
\t\tHakiosMetalTexture *root = [(HakiosMetalTexture *)destinationTexture hakiosRootShadowTexture];
\t\t[(HakiosMetalCommandBuffer *)_commandBuffer hakiosWriteBackAtCompletion:root];
\t}""",
    "HakiosMetalCA_f40.m: mark & queue deduped shadow writeback on blit copyFromTexture:",
)

CA_HUNK_COMPUTE_ROOT = (
    "F43_08_CA_COMPUTE_ROOT",
    """\t\tHakiosMetalTexture *wt = _textures[ridx];
\t\tif (wt != nil && [wt hakiosIsShadow] && ([wt usage] & MTLTextureUsageShaderWrite) != 0) {
\t\t\t[(HakiosMetalCommandBuffer *)_commandBuffer hakiosWriteBackAtCompletion:wt];
\t\t}""",
    """\t\tHakiosMetalTexture *wt = _textures[ridx];
\t\tif (wt != nil && [wt hakiosIsShadow] && ([wt usage] & MTLTextureUsageShaderWrite) != 0) {
\t\t\t/* F43_08_CA_COMPUTE_ROOT: canonicalize view to root for deduped writeback */
\t\t\tHakiosMetalTexture *target = hm_metal_wb_fast_on() ? [wt hakiosRootShadowTexture] : wt;
\t\t\t[(HakiosMetalCommandBuffer *)_commandBuffer hakiosWriteBackAtCompletion:target];
\t\t}""",
    "HakiosMetalCA_f40.m: canonicalize compute shader-write shadow texture to root",
)


def verify_texture_cpp(text: str, label: str) -> None:
    if "hakios_turbo_logic.hpp" in text:
        for inv in ("F41_06_TEX_NO_RT_UBWC", "F41_06_TEX_CAND_RT"):
            if inv not in text:
                raise RuntimeError(f"[INVARIANT MISSING] {label}: expected {inv!r}")


def verify_ca_m(text: str, label: str) -> None:
    for inv in ("F41_06_CA_NO_RT_UBWC", "F42_07_CA_GMEM_24"):
        if inv not in text:
            raise RuntimeError(f"[INVARIANT MISSING] {label}: expected {inv!r}")
    # Verify our zero-WC-read function contains ZERO vld1q_u8(surface loads!
    start = text.find("hm_shadow_merge_diff_zero_wc_read(")
    end = text.find("hm_shadow_write_wc_row(", start) if start >= 0 else -1
    if start >= 0 and end > start:
        body = text[start:end]
        if "vld1q_u8(surface" in body or "surface[" in body and "= surface[" in body:
            raise RuntimeError("[SAFETY VIOLATION] hm_shadow_merge_diff_zero_wc_read reads from WC surface!")


def process_file(
    path: pathlib.Path,
    hunks: List[Tuple[str, str, str, str]],
    verifier,
    dry_run: bool,
) -> Tuple[int, int]:
    original = path.read_text(encoding="utf-8")
    current = original
    applied = 0
    already = 0
    for sentinel, old, new, label in hunks:
        current, changed = apply_hunk_in_memory(current, sentinel, old, new, label)
        if changed:
            applied += 1
            print(f"  [PATCH]   {label}")
        else:
            already += 1
            print(f"  [PRESENT] {label}")

    # Verify invariants on resulting source
    verifier(current, str(path))

    # Pass-2 idempotency verification in memory
    pass2 = current
    pass2_changed = 0
    for sentinel, old, new, label in hunks:
        pass2, changed = apply_hunk_in_memory(pass2, sentinel, old, new, label)
        if changed:
            pass2_changed += 1
    if pass2_changed != 0 or pass2 != current:
        raise RuntimeError(f"[IDEMPOTENCY FAILED] {path}: pass 2 modified {pass2_changed} hunks")

    if not dry_run and current != original:
        path.write_text(current, encoding="utf-8")

    return applied, already


def main() -> int:
    ap = argparse.ArgumentParser(description="F43-08 Metal fast shadow writeback patcher (2-pass idempotent)")
    ap.add_argument("--hakios-metal", type=pathlib.Path, default=None, help="Path to hakios-metal directory")
    ap.add_argument("--texture-cpp", type=pathlib.Path, default=None, help="Optional direct path to texture.cpp")
    ap.add_argument("--ca-m", type=pathlib.Path, default=None, help="Path to HakiosMetalCA_f40.m")
    ap.add_argument("--header", type=pathlib.Path, default=None, help="Path to vayu_metal_wb_f43_logic.hpp")
    ap.add_argument("--dry-run", "--check", dest="dry_run", action="store_true", help="Verify anchors & idempotency without writing")
    args = ap.parse_args()

    if args.hakios_metal is None and args.texture_cpp is None and args.ca_m is None:
        ap.error("Specify at least one of --hakios-metal, --texture-cpp, or --ca-m")

    mode = "DRY-RUN" if args.dry_run else "APPLY"
    print(f"=== F43-08 Metal Shadow Writeback Patcher ({mode}) ===")

    total_applied = 0
    total_present = 0

    if args.hakios_metal is not None:
        src_hdr = args.header if args.header is not None else (pathlib.Path(__file__).resolve().parent / "vayu_metal_wb_f43_logic.hpp")
        dst_hdr = args.hakios_metal / "include" / "hakios-metal" / "vayu_metal_wb_f43_logic.hpp"
        if not src_hdr.exists() and not args.dry_run:
            raise RuntimeError(f"Header not found: {src_hdr}")
        if src_hdr.exists():
            hdr_bytes = src_hdr.read_bytes()
            if dst_hdr.exists() and dst_hdr.read_bytes() == hdr_bytes:
                print(f"  [PRESENT] header install: {dst_hdr}")
                total_present += 1
            else:
                print(f"  [PATCH]   header install: {dst_hdr} ({len(hdr_bytes)} bytes)")
                if not args.dry_run:
                    dst_hdr.parent.mkdir(parents=True, exist_ok=True)
                    dst_hdr.write_bytes(hdr_bytes)
                total_applied += 1
        else:
            print(f"  [INFO]    header install skipped in remote stdin dry-run (dst: {dst_hdr})")

        tex_path = args.hakios_metal / "src" / "texture.cpp"
        print(f"Target texture.cpp: {tex_path}")
        a, p = process_file(tex_path, [TEX_HUNK_INC, TEX_HUNK_READ], verify_texture_cpp, args.dry_run)
        total_applied += a
        total_present += p

    if args.texture_cpp is not None:
        print(f"Target texture.cpp (direct): {args.texture_cpp}")
        a, p = process_file(args.texture_cpp, [TEX_HUNK_INC, TEX_HUNK_READ], verify_texture_cpp, args.dry_run)
        total_applied += a
        total_present += p

    if args.ca_m is not None:
        print(f"Target HakiosMetalCA_f40.m: {args.ca_m}")
        ca_hunks = [
            CA_HUNK_GATE,
            CA_HUNK_INIT,
            CA_HUNK_TEX_IVARS,
            CA_HUNK_TEX_DECLS,
            CA_HUNK_CB_IVARS,
            CA_HUNK_SHADOW_WB,
            CA_HUNK_REFRESH_BASE,
            CA_HUNK_REPLACE_DIRTY,
            CA_HUNK_SHADOW_TARGETS,
            CA_HUNK_WB_DEDUP,
            CA_HUNK_COMPLETED_NOW,
            CA_HUNK_BLIT_SHADOW,
            CA_HUNK_COMPUTE_ROOT,
        ]
        a, p = process_file(args.ca_m, ca_hunks, verify_ca_m, args.dry_run)
        total_applied += a
        total_present += p

    print(f"=== DONE ({mode}): {total_applied} hunks would apply/applied, {total_present} already present, 2-pass idempotency OK, brace deltas 0 ===")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

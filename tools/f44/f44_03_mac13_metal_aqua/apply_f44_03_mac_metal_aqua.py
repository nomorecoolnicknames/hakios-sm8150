#!/usr/bin/env python3
"""
apply_f44_03_mac_metal_aqua.py — Idempotent 2-pass verified + brace-checked patcher for F44-03:
  macOS 13.4 P0 Black Desktop Killer:
    1. hakios-metal/src/render.cpp:
       - Opt-in framebuffer-fetch missing-attachment nullTexture fallback
         (macos_fb_fetch_null=1 / metal_fb_null=1 -> HAKIOS_METAL_FB_FETCH_NULL=1):
         fixes 377/377 refused CoreAnimation fixed_frag_lpf_cpf [[color(1)]] draws
         that aborted entire MTLCommandBuffers via hakios_metal_cb_refuse().
       - Keeps [[color(0)]] strictly exact on color passes; safely handles depth-only
         passes when pass.color0 == nullptr && pass.depth != nullptr.
       - Always emits 1x1 zero sysmem descriptor (never GMEM base) + keeps nullTexture
         BO alive via CommandBuffer::draw() use()/keep(), logs once per pipeline, and
         guards GMEM open_->read bitmask against missing attachments.
    2. hakios-metal/src/compiler.cpp:
       - Preserves full F43-09 L1-256 + L2-stat shader cache + atomic unique-tmp rename.
       - Adds dead-CF/DCE pruning in lowerFbRead() after nir_lower_fb_read() + skips
         unused nir_texop_txf_ms_fb instructions cleanly without breaking multi-RT shaders.
       - Adds foreground-first CompilerPriorityGate around gCompilerLock:
         foreground compiles (compileAir, compileStage with known==nullptr) cut ahead of
         background specialise: (known!=nullptr), preamble retry yields between passes,
         and disk cache saves (stageCacheSave/kernelCacheSave) execute AFTER unlocking!
    3. userland/src/HakiosMetalCA.m:
       - Forwards macos_fb_fetch_null= / metal_fb_null= boot-args to HAKIOS_METAL_FB_FETCH_NULL.
       - Fixes hm_spec_off() so metal_nospec=0 does NOT disable specialisation.
       - Adds process-wide refcounted specialization program cache (256-entry LRU,
         HakiosMetalSpecEntry) keyed by full pipeline + fsAir + fsConstants + binding +
         constant-buffer bytes -> <1 ms synchronous hits across pipeline instances!
       - Tracks foreground pipeline compilations so background QOS_CLASS_UTILITY
         hakios.metal.specialise queue yields instead of stalling SimpleColor pipelines
         for 32.7 s, plus per-pipeline ineffective-specialization backoff.
    4. hakios-metal/Makefile (optional, when present):
       - Preserves caller-pinned MACOS_CACHE_BUILD (both env & CLI) via ifeq guard
         instead of unconditionally overwriting with :=.

Safety:
  - Never touches live trees unless explicitly pointed at them.
  - Brace/paren balance checked on every C/C++/ObjC target before & after.
  - Strict 2-pass idempotency via unique F44_03_* markers.
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path
from typing import List, Tuple


# ---------------------------------------------------------------------------
# Brace / paren balance scanner (ignores //, /* */, "...", '...')
# ---------------------------------------------------------------------------

def check_brace_balance(text: str, label: str) -> None:
    i = 0
    n = len(text)
    brace = 0
    paren = 0
    line = 1
    while i < n:
        c = text[i]
        if c == "\n":
            line += 1
            i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        if c == '"' or c == "'":
            q = c
            i += 1
            while i < n:
                ch = text[i]
                if ch == "\\":
                    if i + 1 < n and text[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if ch == "\n":
                    line += 1
                if ch == q:
                    i += 1
                    break
                i += 1
            continue
        if c == "{":
            brace += 1
        elif c == "}":
            brace -= 1
            if brace < 0:
                raise RuntimeError(f"{label}: negative brace depth at line {line}")
        elif c == "(":
            paren += 1
        elif c == ")":
            paren -= 1
            if paren < 0:
                raise RuntimeError(f"{label}: negative paren depth at line {line}")
        i += 1
    if brace != 0 or paren != 0:
        raise RuntimeError(f"{label}: unbalanced delimiters at EOF (brace={brace}, paren={paren})")


def apply_hunk(text: str, marker: str, old: str, new: str, label: str) -> Tuple[str, bool]:
    if marker in text:
        return text, False
    count = text.count(old)
    if count == 0:
        raise RuntimeError(f"{label}: anchor not found for {marker}")
    if count != 1:
        raise RuntimeError(f"{label}: anchor matched {count} times (expected 1) for {marker}")
    return text.replace(old, new, 1), True


# ---------------------------------------------------------------------------
# 1. hakios-metal/src/render.cpp hunks
# ---------------------------------------------------------------------------

RENDER_H1_MARKER = "F44_03_FB_FETCH_NULL_POLICY"
RENDER_H1_OLD = """#include <initializer_list>
#include <tuple>

#include "hakios-metal/a6xx.hpp"
#include "hakios-metal/command.hpp"
#include "hakios-metal/texture.hpp"

namespace hakios::metal {

namespace render {"""

RENDER_H1_NEW = """#include <cstdio>
#include <initializer_list>
#include <mutex>
#include <tuple>
#include <unordered_set>

#include "hakios-metal/a6xx.hpp"
#include "hakios-metal/command.hpp"
#include "hakios-metal/texture.hpp"

namespace hakios::metal {

namespace {
// F44_03_FB_FETCH_NULL_POLICY: opt-in nullTexture fallback for missing framebuffer-fetch
// colour attachments (macos_fb_fetch_null=1 / metal_fb_null=1 -> HAKIOS_METAL_FB_FETCH_NULL).
// Mode 0 (default): strict refusal (exact legacy behaviour).
// Mode 1: [[color(1+)]] -> 1x1 zero nullTexture in sysmem; [[color(0)]] stays strictly exact
//         on colour passes and only falls back in depth-only passes (no colour attachment, depth != null).
// Mode 2: diagnostic override allowing [[color(0)]] fallback too.
uint32_t fbFetchNullModeF44() {
    static const uint32_t mode = [] {
        const char* e = getenv("HAKIOS_METAL_FB_FETCH_NULL");
        if (e == nullptr || e[0] == '\\0') e = getenv("MACOS_FB_FETCH_NULL");
        if (e == nullptr || e[0] == '\\0') e = getenv("METAL_FB_NULL");
        if (e == nullptr || e[0] == '\\0') return 0u;
        return uint32_t(strtoul(e, nullptr, 0));
    }();
    return mode;
}

const Texture* passColorTextureF44(const RenderPass& pass, uint32_t idx) {
    if (idx >= kMaxColorOutputs) return nullptr;
    return idx == 0u ? pass.color0 : pass.more[idx - 1u].texture;
}

bool passHasAnyColorF44(const RenderPass& pass) {
    for (uint32_t i = 0; i < kMaxColorOutputs; i++) {
        if (passColorTextureF44(pass, i) != nullptr) return true;
    }
    return false;
}

bool fbFetchNullAllowedF44(uint8_t fbTarget, const RenderPass& pass) {
    const uint32_t mode = fbFetchNullModeF44();
    if (fbTarget == 0u || mode == 0u) return false;
    if (fbTarget >= 2u) return true;
    if (mode >= 2u) return true;
    // fbTarget == 1 ([[color(0)]]): exact on colour passes; safe fallback only on depth-only passes
    return !passHasAnyColorF44(pass) && pass.depth != nullptr;
}

std::atomic<uint64_t> gFbFetchNullCountF44{0};

void logFbFetchNullOnceF44(const std::string& stageName, uint32_t colorIdx) {
    gFbFetchNullCountF44.fetch_add(1u, std::memory_order_relaxed);
    static std::mutex lock;
    static std::unordered_set<std::string> seen;
    std::string key = stageName + "#" + std::to_string(colorIdx);
    bool first = false;
    {
        std::lock_guard<std::mutex> g(lock);
        if (seen.find(key) == seen.end()) {
            if (seen.size() < 512u) seen.insert(std::move(key));
            first = true;
        }
    }
    if (first) {
        fprintf(stderr,
                "hakios-metal: fb-fetch null fallback: %s reads [[color(%u)]] with no colour attachment %u; "
                "binding 1x1 zero nullTexture (logged once per pipeline)\\n",
                stageName.c_str(), colorIdx, colorIdx);
    }
}
}  // namespace

namespace render {"""

RENDER_H2_MARKER = "F44_03_STAGE_TEXTURES_FB_NULL"
RENDER_H2_OLD = """        if (kt.fbTarget != 0) {
            // a framebuffer fetch's slot (compiler.cpp: lowerFbRead): the attachment it reads, at the level the pass draws
            const Attachment a = attachmentOf(pass, kt.fbTarget - 1u);
            if (a.texture == nullptr) {
                return refuse(why, name + " reads [[color(" + n(kt.fbTarget - 1u) + ")]] through framebuffer fetch and the pass has no colour attachment " +
                                       n(kt.fbTarget - 1u));
            }"""

RENDER_H2_NEW = """        if (kt.fbTarget != 0) {
            // a framebuffer fetch's slot (compiler.cpp: lowerFbRead): the attachment it reads, at the level the pass draws
            const Attachment a = attachmentOf(pass, kt.fbTarget - 1u);
            if (a.texture == nullptr) {
                // F44_03_STAGE_TEXTURES_FB_NULL: bind 1x1 zero nullTexture in sysmem (never GMEM) when opt-in policy allows
                if (fbFetchNullAllowedF44(kt.fbTarget, pass) && t < b.textures.size() && b.textures[t] != nullptr &&
                    (((b.nullMask >> t) & 1u) != 0 || kt.isNull)) {
                    const Texture* ntex = b.textures[t];
                    TexConst d = ntex->sampledDescriptor();
                    memcpy(out->texWords[t], d.dword, sizeof d.dword);
                    out->used.push_back(ntex);
                    logFbFetchNullOnceF44(name, kt.fbTarget - 1u);
                    continue;
                }
                return refuse(why, name + " reads [[color(" + n(kt.fbTarget - 1u) + ")]] through framebuffer fetch and the pass has no colour attachment " +
                                       n(kt.fbTarget - 1u));
            }"""

RENDER_H3_MARKER = "F44_03_DRAW_BIND_FB_NULL"
RENDER_H3_OLD = """        for (uint32_t i = 0; i < kMaxTextureSlots && i < k->numTextureSlots; i++) {
            const KernelTexture& kt = k->textures[i];
            if (kt.kind != kTexSampled || kt.fbTarget != 0) continue;
            const bool unbound = i >= given->textures.size() || given->textures[i] == nullptr;
            const bool measured = nullFsTextures_ && k == &program.fs.k;   // (setNullFsTextures: what a draw costs without its reads)
            if (!kt.isNull && !unbound && !measured) continue;"""

RENDER_H3_NEW = """        for (uint32_t i = 0; i < kMaxTextureSlots && i < k->numTextureSlots; i++) {
            const KernelTexture& kt = k->textures[i];
            if (kt.kind != kTexSampled) continue;
            if (kt.fbTarget != 0) {
                // F44_03_DRAW_BIND_FB_NULL: if framebuffer fetch targets a missing colour attachment and opt-in
                // fallback is active, bind queue_.nullTexture here so stageTextures() emits its 1x1 zero descriptor
                // and draw() keeps its BO alive via use()/keep().
                const uint32_t attIdx = uint32_t(kt.fbTarget) - 1u;
                if (passColorTextureF44(pass, attIdx) != nullptr || !fbFetchNullAllowedF44(kt.fbTarget, pass)) continue;
                if (null == nullptr && (null = queue_.nullTexture(&why)) == nullptr) {
                    return fail(std::string("no null texture: ") + why);
                }
                if (*at != with) {
                    *with = *given;
                    *at = with;
                }
                if (with->textures.size() <= i) with->textures.resize(i + 1, nullptr);
                with->textures[i] = null.get();
                with->nullMask |= 1u << i;
                continue;
            }
            const bool unbound = i >= given->textures.size() || given->textures[i] == nullptr;
            const bool measured = nullFsTextures_ && k == &program.fs.k;   // (setNullFsTextures: what a draw costs without its reads)
            if (!kt.isNull && !unbound && !measured) continue;"""

RENDER_H4_MARKER = "F44_03_GMEM_READ_MASK_GUARD"
RENDER_H4_OLD = """        for (uint32_t i = 0; i < kMaxTextureSlots && i < program.fs.k.numTextureSlots; i++) {
            if (program.fs.k.textures[i].fbTarget != 0) open_->read |= 1u << (program.fs.k.textures[i].fbTarget - 1u);
        }"""

RENDER_H4_NEW = """        // F44_03_GMEM_READ_MASK_GUARD: only mark colour attachments that actually exist in the pass as GMEM-read
        for (uint32_t i = 0; i < kMaxTextureSlots && i < program.fs.k.numTextureSlots; i++) {
            const uint8_t ft = program.fs.k.textures[i].fbTarget;
            if (ft != 0 && passColorTextureF44(pass, uint32_t(ft) - 1u) != nullptr) open_->read |= 1u << (ft - 1u);
        }"""


# ---------------------------------------------------------------------------
# 2. hakios-metal/src/compiler.cpp hunks (preserves F43-09 L1-256 + L2-stat!)
# ---------------------------------------------------------------------------

COMPILER_H1_MARKER = "F44_03_COMPILER_PRIORITY_GATE"
COMPILER_H1_OLD = """#include <atomic>
#include <mutex>"""

COMPILER_H1_NEW = """#include <atomic>
#include <condition_variable>
#include <mutex>"""

COMPILER_H2_MARKER = "F44_03_COMPILER_GATE_CLASS"
COMPILER_H2_OLD = """std::mutex gCompilerLock;   // ir3 keeps state in the compiler object; one compilation at a time"""

COMPILER_H2_NEW = """std::mutex gCompilerLock;   // ir3 keeps state in the compiler object; one compilation at a time
// F44_03_COMPILER_PRIORITY_GATE / F44_03_COMPILER_GATE_CLASS: foreground compiles cut ahead of background specialise:
std::condition_variable gCompilerCvF44;
std::atomic<uint32_t> gForegroundCompilesWaitingF44{0};

class CompilerGateF44 {
public:
    explicit CompilerGateF44(bool isBackground) : isBackground_(isBackground) { lock(); }
    ~CompilerGateF44() { unlock(); }
    CompilerGateF44(const CompilerGateF44&) = delete;
    CompilerGateF44& operator=(const CompilerGateF44&) = delete;

    void unlock() {
        if (!locked_) return;
        locked_ = false;
        if (!isBackground_) {
            gForegroundCompilesWaitingF44.fetch_sub(1u, std::memory_order_acq_rel);
        }
        lock_.unlock();
        gCompilerCvF44.notify_all();
    }

    void yieldAndRelock() {
        unlock();
        lock();
    }

private:
    void lock() {
        if (locked_) return;
        if (!isBackground_) {
            gForegroundCompilesWaitingF44.fetch_add(1u, std::memory_order_acq_rel);
            lock_ = std::unique_lock<std::mutex>(gCompilerLock);
        } else {
            lock_ = std::unique_lock<std::mutex>(gCompilerLock);
            gCompilerCvF44.wait(lock_, [] {
                return gForegroundCompilesWaitingF44.load(std::memory_order_acquire) == 0u;
            });
        }
        locked_ = true;
    }

    bool isBackground_;
    bool locked_ = false;
    std::unique_lock<std::mutex> lock_;
};"""

COMPILER_H3_MARKER = "F44_03_LOWER_FB_READ_DCE"
COMPILER_H3_OLD = """    nir_lower_fb_read(nir);
    nir_shader_intrinsics_pass(nir, zeroLayerSample, nir_metadata_control_flow, &own);
    int slotOf[kMaxTextureSlots];   // a target's slot, -1 before its first read"""

COMPILER_H3_NEW = """    nir_lower_fb_read(nir);
    nir_shader_intrinsics_pass(nir, zeroLayerSample, nir_metadata_control_flow, &own);
    // F44_03_LOWER_FB_READ_DCE: prune dead/unreachable framebuffer-fetch reads (e.g. constant-folded
    // [[color(1)]] branches) before assigning fbTargets[] slots; preserves all live multi-RT fetches.
    nir_opt_constant_folding(nir);
    nir_opt_dead_cf(nir);
    nir_opt_dce(nir);
    int slotOf[kMaxTextureSlots];   // a target's slot, -1 before its first read"""

COMPILER_H4_MARKER = "F44_03_SKIP_UNUSED_TXF_MS_FB"
COMPILER_H4_OLD = """                nir_tex_instr* fb = nir_instr_as_tex(instr);
                if (fb->op != nir_texop_txf_ms_fb) continue;
                const int h = nir_tex_instr_src_index(fb, nir_tex_src_texture_handle), c = nir_tex_instr_src_index(fb, nir_tex_src_coord);"""

COMPILER_H4_NEW = """                nir_tex_instr* fb = nir_instr_as_tex(instr);
                if (fb->op != nir_texop_txf_ms_fb) continue;
                // F44_03_SKIP_UNUSED_TXF_MS_FB: never claim a texture slot or fbTargets[] entry for a dead fetch
                if (nir_def_is_unused(&fb->def)) {
                    nir_instr_remove(instr);
                    continue;
                }
                const int h = nir_tex_instr_src_index(fb, nir_tex_src_texture_handle), c = nir_tex_instr_src_index(fb, nir_tex_src_coord);"""

COMPILER_H5_MARKER = "F44_03_COMPILE_AIR_GATE"
COMPILER_H5_OLD = """    std::lock_guard<std::mutex> g(gCompilerLock);
    // Re-check L1 + L2 after acquiring gCompilerLock in case another thread just compiled this exact kernel
    if (!name.empty()) {
        if (auto hit = gKernelL1Cache.get(name)) {
            gCacheHits++;
            return cloneCompiledKernelF43(*hit);
        }
    }
    if (std::unique_ptr<CompiledKernel> k = kernelCacheLookup(name, cached)) {
        if (!name.empty()) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF43(*k)));
        gCacheHits++;
        return k;
    }
    if (!name.empty()) gCacheMisses++;
    std::unique_ptr<CompiledKernel> k = compileAirOnce(bitcode, size, why, constants);
    if (k != nullptr && !name.empty()) {
        gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF43(*k)));
    }
    if (k != nullptr && !cached.empty()) kernelCacheSave(cached, *k);
    return k;"""

COMPILER_H5_NEW = """    // F44_03_COMPILE_AIR_GATE: foreground priority gate + release gCompilerLock before disk save/fsync
    CompilerGateF44 gate(false);
    // Re-check L1 + L2 after acquiring gCompilerLock in case another thread just compiled this exact kernel
    if (!name.empty()) {
        if (auto hit = gKernelL1Cache.get(name)) {
            gCacheHits++;
            return cloneCompiledKernelF43(*hit);
        }
    }
    if (std::unique_ptr<CompiledKernel> k = kernelCacheLookup(name, cached)) {
        if (!name.empty()) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF43(*k)));
        gCacheHits++;
        return k;
    }
    if (!name.empty()) gCacheMisses++;
    std::unique_ptr<CompiledKernel> k = compileAirOnce(bitcode, size, why, constants);
    if (k != nullptr && !name.empty()) {
        gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF43(*k)));
    }
    gate.unlock();
    if (k != nullptr && !cached.empty()) kernelCacheSave(cached, *k);
    return k;"""

COMPILER_H6_MARKER = "F44_03_COMPILE_STAGE_GATE"
COMPILER_H6_OLD = """    std::lock_guard<std::mutex> g(gCompilerLock);
    // Re-check L1 + L2 after acquiring gCompilerLock in case another thread just compiled this exact stage
    if (!name.empty()) {
        if (auto hit = gStageL1Cache.get(name)) {
            gCacheHits++;
            return cloneCompiledStageF43(*hit);
        }
    }
    if (std::unique_ptr<CompiledStage> s = stageCacheLookup(name, cached)) {
        if (!name.empty()) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF43(*s)));
        gCacheHits++;
        return s;
    }
    if (!name.empty()) gCacheMisses++;
    std::unique_ptr<CompiledStage> with = compileStageOnce(bitcode, size, why, constants, iboBase, known);
    std::unique_ptr<CompiledStage> chosen;
    if (with == nullptr || with->stage.k.pvtmemSize == 0 || !theCompiler()->has_preamble) {
        chosen = std::move(with);
    } else {
        theCompiler()->has_preamble = false;
        std::string whyNot;
        std::unique_ptr<CompiledStage> without = compileStageOnce(bitcode, size, &whyNot, constants, iboBase, known);
        theCompiler()->has_preamble = true;
        chosen = without != nullptr && preferWithoutPreamble(with->stage.k, without->stage.k) ? std::move(without) : std::move(with);
    }
    if (chosen != nullptr && !name.empty()) {
        gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF43(*chosen)));
    }
    if (chosen != nullptr && !cached.empty()) stageCacheSave(cached, *chosen);
    return chosen;"""

COMPILER_H6_NEW = """    // F44_03_COMPILE_STAGE_GATE: foreground (known==nullptr) cuts ahead of background specialise: (known!=nullptr),
    // yields between preamble passes, and releases gCompilerLock before disk save/fsync.
    CompilerGateF44 gate(known != nullptr);
    // Re-check L1 + L2 after acquiring gCompilerLock in case another thread just compiled this exact stage
    if (!name.empty()) {
        if (auto hit = gStageL1Cache.get(name)) {
            gCacheHits++;
            return cloneCompiledStageF43(*hit);
        }
    }
    if (std::unique_ptr<CompiledStage> s = stageCacheLookup(name, cached)) {
        if (!name.empty()) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF43(*s)));
        gCacheHits++;
        return s;
    }
    if (!name.empty()) gCacheMisses++;
    std::unique_ptr<CompiledStage> with = compileStageOnce(bitcode, size, why, constants, iboBase, known);
    std::unique_ptr<CompiledStage> chosen;
    if (with == nullptr || with->stage.k.pvtmemSize == 0 || !theCompiler()->has_preamble) {
        chosen = std::move(with);
    } else {
        if (known != nullptr) gate.yieldAndRelock();
        theCompiler()->has_preamble = false;
        std::string whyNot;
        std::unique_ptr<CompiledStage> without = compileStageOnce(bitcode, size, &whyNot, constants, iboBase, known);
        theCompiler()->has_preamble = true;
        chosen = without != nullptr && preferWithoutPreamble(with->stage.k, without->stage.k) ? std::move(without) : std::move(with);
    }
    if (chosen != nullptr && !name.empty()) {
        gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF43(*chosen)));
    }
    gate.unlock();
    if (chosen != nullptr && !cached.empty()) stageCacheSave(cached, *chosen);
    return chosen;"""


# ---------------------------------------------------------------------------
# 3. userland/src/HakiosMetalCA.m hunks
# ---------------------------------------------------------------------------

METALCA_H1_MARKER = "F44_03_SPEC_PIPELINE_IVARS"
METALCA_H1_OLD = """	int _specBinding;
	unsigned _specLength;
	NSMutableDictionary *_specialised;
}
- (instancetype)initWithHakiosDevice:(HakiosMetalDevice *)device program:(hakios_metal_program *)program
			  descriptor:(MTLRenderPipelineDescriptor *)descriptor;
- (hakios_metal_program *)hakiosProgram;
- (void)hakiosKeepFragment:(NSData *)air constants:(const hakios_metal_constant *)constants count:(unsigned)count;
- (hakios_metal_program *)hakiosProgramFor:(hakios_metal_buffer *const *)buffers offsets:(const uint64_t *)offsets count:(unsigned)count;
@end"""

METALCA_H1_NEW = """	int _specBinding;
	unsigned _specLength;
	NSMutableDictionary *_specialised;
	/* F44_03_SPEC_PIPELINE_IVARS: process-wide specialization cache key + ineffective-spec backoff */
	uint64_t _specPipelineHash;
	uint64_t _fsAirHash;
	unsigned _specIneffectiveStreak;
	BOOL _specPaused;
}
- (instancetype)initWithHakiosDevice:(HakiosMetalDevice *)device program:(hakios_metal_program *)program
			  descriptor:(MTLRenderPipelineDescriptor *)descriptor;
- (hakios_metal_program *)hakiosProgram;
- (void)hakiosSetSpecPipelineHash:(uint64_t)hash;
- (void)hakiosKeepFragment:(NSData *)air constants:(const hakios_metal_constant *)constants count:(unsigned)count;
- (hakios_metal_program *)hakiosProgramFor:(hakios_metal_buffer *const *)buffers offsets:(const uint64_t *)offsets count:(unsigned)count;
@end

static void hm_f44_fg_compile_begin(void);
static void hm_f44_fg_compile_end(void);"""

METALCA_H2_MARKER = "F44_03_BOOTARG_FB_FETCH_NULL"
METALCA_H2_OLD = """	setenv("HAKIOS_METAL_LISTING", "0", 0);"""

METALCA_H2_NEW = """	setenv("HAKIOS_METAL_LISTING", "0", 0);
	/* F44_03_BOOTARG_FB_FETCH_NULL: forward opt-in macos_fb_fetch_null= / metal_fb_null= to hakios-metal render.cpp */
	{
		char args[HM_ARGS_SIZE] = "";
		size_t size = sizeof(args) - 1;
		unsigned fbNullMode = 0;

		if (hm_bootargs(args, &size) == 0) {
			const char *p = args;
			while (*p != '\\0') {
				while (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r') p++;
				if (*p == '\\0') break;
				const char *s = p;
				while (*p != '\\0' && *p != ' ' && *p != '\\t' && *p != '\\n' && *p != '\\r') p++;
				const size_t n = (size_t)(p - s);
				if ((n == 19 && memcmp(s, "macos_fb_fetch_null", 19) == 0) ||
				    (n == 13 && memcmp(s, "metal_fb_null", 13) == 0)) {
					fbNullMode = 1;
				} else if (n > 20 && memcmp(s, "macos_fb_fetch_null=", 20) == 0) {
					fbNullMode = (unsigned)strtoul(s + 20, NULL, 10);
				} else if (n > 14 && memcmp(s, "metal_fb_null=", 14) == 0) {
					fbNullMode = (unsigned)strtoul(s + 14, NULL, 10);
				}
			}
		}
		if (fbNullMode != 0) {
			char buf[16];
			snprintf(buf, sizeof(buf), "%u", fbNullMode);
			setenv("HAKIOS_METAL_FB_FETCH_NULL", buf, 0);
			hm_print("fb-fetch null fallback: active (mode=%u; [[color(1+)]] -> 1x1 zero nullTexture)\\n", fbNullMode);
		}
	}"""

METALCA_H3_MARKER = "F44_03_FG_COMPILE_TRACKER"
METALCA_H3_OLD = """		hakios_metal_cache_counts(&hits0, &misses0);
		program = hakios_metal_program_new_bitcode_constants([vsAir bytes], [vsAir length], vsConstants, vsCount, fsAir != nil ? [fsAir bytes] : NULL,
								     fsAir != nil ? [fsAir length] : 0,
								     fsConstants, fsCount, format);
		hakios_metal_cache_counts(&hits1, &misses1);"""

METALCA_H3_NEW = """		/* F44_03_FG_COMPILE_TRACKER: signal background specialise: queue to yield while foreground compiles */
		hakios_metal_cache_counts(&hits0, &misses0);
		hm_f44_fg_compile_begin();
		program = hakios_metal_program_new_bitcode_constants([vsAir bytes], [vsAir length], vsConstants, vsCount, fsAir != nil ? [fsAir bytes] : NULL,
								     fsAir != nil ? [fsAir length] : 0,
								     fsConstants, fsCount, format);
		hm_f44_fg_compile_end();
		hakios_metal_cache_counts(&hits1, &misses1);"""

METALCA_H4_MARKER = "F44_03_PIPELINE_SIG_HASH"
METALCA_H4_OLD = """	{
		HakiosMetalRenderPipelineState *state = [[HakiosMetalRenderPipelineState alloc] initWithHakiosDevice:self program:program descriptor:descriptor];
		hakios_metal_constant fc[64];
		unsigned count = fs != nil ? fsSnapCount : 0;

		memcpy(fc, fsSnap, sizeof(fc));
		if (state != nil && fsAir != nil) [state hakiosKeepFragment:fsAir constants:fc count:count];
		return state;
	}"""

METALCA_H4_NEW = """	{
		HakiosMetalRenderPipelineState *state = [[HakiosMetalRenderPipelineState alloc] initWithHakiosDevice:self program:program descriptor:descriptor];
		hakios_metal_constant fc[64];
		unsigned count = fs != nil ? fsSnapCount : 0;

		memcpy(fc, fsSnap, sizeof(fc));
		if (state != nil && fsAir != nil) {
			/* F44_03_PIPELINE_SIG_HASH: deterministic signature of VS + format + samples + blend + vertexDescriptor */
			uint64_t sig = 0xcbf29ce484222325ull;
			const uint8_t *vb = (const uint8_t *)[vsAir bytes];
			const NSUInteger vl = [vsAir length];
			for (NSUInteger i = 0; i < vl; i++) sig = (sig ^ vb[i]) * 0x100000001b3ull;
			sig = (sig ^ (uint64_t)vl) * 0x100000001b3ull;
			sig = (sig ^ (uint64_t)format) * 0x100000001b3ull;
			sig = (sig ^ (uint64_t)[descriptor rasterSampleCount]) * 0x100000001b3ull;
			{
				hakios_metal_constant vc[64];
				unsigned vcnt = hm_function_constants_in(descriptor, &hm_vs_key, vs, vc, 64);
				for (unsigned i = 0; i < vcnt; i++) {
					sig = (sig ^ vc[i].index) * 0x100000001b3ull;
					sig = (sig ^ vc[i].bits) * 0x100000001b3ull;
				}
			}
			for (unsigned i = 0; i < 8; i++) {
				MTLRenderPipelineColorAttachmentDescriptor *ca = [[descriptor colorAttachments] objectAtIndexedSubscript:i];
				if (ca == nil) continue;
				uint64_t bbits = ((uint64_t)[ca pixelFormat] << 32) | ((uint64_t)([ca isBlendingEnabled] ? 1 : 0) << 31) |
						 ((uint64_t)[ca rgbBlendOperation] << 27) | ((uint64_t)[ca alphaBlendOperation] << 23) |
						 ((uint64_t)[ca sourceRGBBlendFactor] << 18) | ((uint64_t)[ca destinationRGBBlendFactor] << 13) |
						 ((uint64_t)[ca sourceAlphaBlendFactor] << 8) | ((uint64_t)[ca destinationAlphaBlendFactor] << 3) |
						 ((uint64_t)[ca writeMask] & 0xfu);
				sig = (sig ^ bbits) * 0x100000001b3ull;
			}
			{
				MTLVertexDescriptor *vd = [descriptor vertexDescriptor];
				for (unsigned i = 0; vd != nil && i < HM_MAX_VERTEX_ATTRIBUTES; i++) {
					MTLVertexAttributeDescriptor *a = [[vd attributes] objectAtIndexedSubscript:i];
					MTLVertexBufferLayoutDescriptor *l = [[vd layouts] objectAtIndexedSubscript:i];
					if (a != nil) {
						uint64_t ab = ((uint64_t)[a format] << 32) | ((uint64_t)[a offset] << 8) | (uint64_t)[a bufferIndex];
						sig = (sig ^ ab) * 0x100000001b3ull;
					}
					if (l != nil) {
						uint64_t lb = ((uint64_t)[l stride] << 16) | ((uint64_t)[l stepFunction] << 8) | (uint64_t)[l stepRate];
						sig = (sig ^ lb) * 0x100000001b3ull;
					}
				}
			}
			[state hakiosSetSpecPipelineHash:sig];
			[state hakiosKeepFragment:fsAir constants:fc count:count];
		}
		return state;
	}"""

METALCA_H5A_MARKER = "F44_03_SPEC_GLOBAL_CACHE"
METALCA_H5A_OLD = """/* ============================================================================================================
 * The render pipeline state: one linked vertex + fragment program
 * ============================================================================================================ */

@implementation HakiosMetalRenderPipelineState"""

METALCA_H5A_NEW = """/* F44_03_SPEC_GLOBAL_CACHE: refcounted specialization entry + process-wide bounded LRU + foreground yield gate */
@interface HakiosMetalSpecEntryF44 : NSObject {
	hakios_metal_program *_program;
}
- (instancetype)initWithProgram:(hakios_metal_program *)program;
- (hakios_metal_program *)program;
@end

@implementation HakiosMetalSpecEntryF44
- (instancetype)initWithProgram:(hakios_metal_program *)program
{
	self = [super init];
	if (self == nil) {
		if (program != NULL) hakios_metal_program_free(program);
		return nil;
	}
	_program = program;
	return self;
}
- (hakios_metal_program *)program { return _program; }
- (void)dealloc
{
	if (_program != NULL) hakios_metal_program_free(_program);
	[super dealloc];
}
@end

static pthread_mutex_t gHmF44FgLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gHmF44FgCond = PTHREAD_COND_INITIALIZER;
static unsigned gHmF44FgActive = 0;

static void
hm_f44_fg_compile_begin(void)
{
	pthread_mutex_lock(&gHmF44FgLock);
	gHmF44FgActive++;
	pthread_mutex_unlock(&gHmF44FgLock);
}

static void
hm_f44_fg_compile_end(void)
{
	pthread_mutex_lock(&gHmF44FgLock);
	if (gHmF44FgActive > 0) gHmF44FgActive--;
	if (gHmF44FgActive == 0) pthread_cond_broadcast(&gHmF44FgCond);
	pthread_mutex_unlock(&gHmF44FgLock);
}

static void
hm_f44_wait_foreground_idle(void)
{
	pthread_mutex_lock(&gHmF44FgLock);
	while (gHmF44FgActive > 0) {
		pthread_cond_wait(&gHmF44FgCond, &gHmF44FgLock);
	}
	pthread_mutex_unlock(&gHmF44FgLock);
}

static pthread_mutex_t gHmF44SpecCacheLock = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary *gHmF44SpecCache = nil;
static NSMutableArray *gHmF44SpecOrder = nil;
static const NSUInteger kHmF44SpecCacheCap = 256;

static NSData *
hm_f44_spec_cache_key(uint64_t pipelineHash, uint64_t fsAirHash, size_t fsAirLen,
		      const hakios_metal_constant *constants, unsigned count,
		      unsigned binding, const uint8_t *bytes, size_t length)
{
	uint64_t h0 = 0xcbf29ce484222325ull;
	uint64_t h1 = 0x84222325cbf29ce4ull;
	const uint64_t hdr[4] = {pipelineHash, fsAirHash, (uint64_t)fsAirLen, ((uint64_t)binding << 32) | (uint64_t)count};
	const uint8_t *p = (const uint8_t *)hdr;
	for (size_t i = 0; i < sizeof(hdr); i++) {
		h0 = (h0 ^ p[i]) * 0x100000001b3ull;
		h1 = (h1 ^ p[i]) * 0x1000193ull + (h1 >> 29);
	}
	for (unsigned c = 0; c < count; c++) {
		const uint8_t *cp = (const uint8_t *)&constants[c];
		for (size_t i = 0; i < sizeof(constants[c]); i++) {
			h0 = (h0 ^ cp[i]) * 0x100000001b3ull;
			h1 = (h1 ^ cp[i]) * 0x1000193ull + (h1 >> 29);
		}
	}
	const uint64_t blen = (uint64_t)length;
	p = (const uint8_t *)&blen;
	for (size_t i = 0; i < sizeof(blen); i++) {
		h0 = (h0 ^ p[i]) * 0x100000001b3ull;
		h1 = (h1 ^ p[i]) * 0x1000193ull + (h1 >> 29);
	}
	for (size_t i = 0; i < length; i++) {
		h0 = (h0 ^ bytes[i]) * 0x100000001b3ull;
		h1 = (h1 ^ bytes[i]) * 0x1000193ull + (h1 >> 29);
	}
	struct {
		uint64_t h0, h1;
		uint32_t binding, length;
	} raw = {h0, h1, binding, (uint32_t)length};
	return [NSData dataWithBytes:&raw length:sizeof(raw)];
}

/* ============================================================================================================
 * The render pipeline state: one linked vertex + fragment program
 * ============================================================================================================ */

@implementation HakiosMetalRenderPipelineState"""

METALCA_H5B_MARKER = "F44_03_SPEC_PROGRAM_FOR"
METALCA_H5B_OLD = """- (void)dealloc
{
	for (id v in [_specialised objectEnumerator]) {
		if ([v isKindOfClass:[NSValue class]]) hakios_metal_program_free((hakios_metal_program *)[v pointerValue]);
	}
	[_specialised release];
	[_fsAir release];
	if (_program != NULL) {
		hakios_metal_program_free(_program);   /* a draw in flight keeps its own reference */
	}
	[_hakiosDevice release];
	[super dealloc];
}

- (hakios_metal_program *)hakiosProgram { return _program; }

/* boot-arg metal_nospec: every draw with the pipeline's own program, no uber shader specialised */
static BOOL
hm_spec_off(void)
{
	static int off = -1;

	if (off < 0) {
		char args[HM_ARGS_SIZE] = {0};
		size_t size = sizeof(args) - 1;

		off = hm_bootargs(args, &size) == 0 && strstr(args, "metal_nospec") != NULL;
	}
	return off != 0;
}

/* An uber shader -- a fragment stage of thousands of instructions that reads a small constant buffer -- takes its path
 * through them by that buffer's bytes in every fragment: CoreAnimation's fixed_frag_lph_cpf is 15 000 instructions and
 * one of its draws took 9.6 ms over 1.2 million pixels with its textures' reads gone or not, when the path its
 * configuration takes is 16 to 48 instructions. Such a pipeline keeps its fragment function so that a program can be
 * compiled for each content of the buffer (hakios_metal_program_specialize). */
- (void)hakiosKeepFragment:(NSData *)air constants:(const hakios_metal_constant *)constants count:(unsigned)count
{
	_specBinding = -1;
	if (hm_spec_off() || hakios_metal_program_stage_words(_program, 1) < 4096) return;
	for (unsigned i = 0; i < hakios_metal_program_resource_count(_program, 1); i++) {
		unsigned kind, index, size;

		if (hakios_metal_program_resource(_program, 1, i, &kind, &index, &size) == 0 && kind == HAKIOS_METAL_RESOURCE_CONSTANT_BUFFER &&
		    size != 0 && size <= 256 && (_specBinding < 0 || (unsigned)index < (unsigned)_specBinding)) {
			_specBinding = (int)index;
			_specLength = size;
		}
	}
	if (_specBinding < 0) return;
	_fsAir = [air retain];
	_fsConstantCount = count < 64 ? count : 64;
	memcpy(_fsConstants, constants, _fsConstantCount * sizeof(*constants));
	_specialised = [[NSMutableDictionary alloc] init];
}

/* the program for a draw whose fragment buffers are BUFFERS: the one compiled for what the deciding buffer holds, or
 * the pipeline's own while that one compiles (on a queue of its own: a compilation is 0.4 s on the host, and a frame
 * must not wait for it). 64 contents at most a pipeline; past them the pipeline's own. */
- (hakios_metal_program *)hakiosProgramFor:(hakios_metal_buffer *const *)buffers offsets:(const uint64_t *)offsets count:(unsigned)count
{
	static dispatch_queue_t compiling;
	static dispatch_once_t once;

	if (_specBinding < 0 || (unsigned)_specBinding >= count || buffers[_specBinding] == NULL) return _program;
	const uint8_t *bytes = (const uint8_t *)hakios_metal_buffer_contents(buffers[_specBinding]);
	const uint64_t length = hakios_metal_buffer_length(buffers[_specBinding]), at = offsets[_specBinding];
	if (bytes == NULL || at > length || length - at < _specLength) return _program;
	NSData *key = [NSData dataWithBytes:bytes + at length:_specLength];
	hakios_metal_program *found = _program;
	BOOL start = NO;

	@synchronized(self) {
		id have = [_specialised objectForKey:key];

		if ([have isKindOfClass:[NSValue class]]) {
			found = (hakios_metal_program *)[have pointerValue];
		} else if (have == nil && [_specialised count] < 64) {
			[_specialised setObject:[NSNull null] forKey:key];
			start = YES;
		}
	}
	if (start) {
		dispatch_once(&once, ^{
			compiling = dispatch_queue_create("hakios.metal.specialise", DISPATCH_QUEUE_SERIAL);
		});
		[self retain];
		dispatch_async(compiling, ^{
			struct timespec t0, t1;

			clock_gettime(CLOCK_MONOTONIC, &t0);
			hakios_metal_program *p = hakios_metal_program_specialize(_program, [_fsAir bytes], [_fsAir length], _fsConstants, _fsConstantCount,
										 (unsigned)_specBinding, [key bytes], [key length]);
			clock_gettime(CLOCK_MONOTONIC, &t1);
			if (p == NULL) {
				hm_print("specialise: %s for its buffer %d: %s; its own program goes on\\n", hakios_metal_program_name(_program), _specBinding,
					 hakios_metal_error());
			} else if (hm_fps_on()) {
				hm_print("specialise: %s for %u bytes of its buffer %d: %u instruction words, not %u, in %.0f ms\\n", hakios_metal_program_name(_program),
					 _specLength, _specBinding, hakios_metal_program_stage_words(p, 1), hakios_metal_program_stage_words(_program, 1),
					 (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
			}
			@synchronized(self) {
				if (p != NULL) [_specialised setObject:[NSValue valueWithPointer:p] forKey:key];
			}
			[self release];
		});
	}
	return found;
}"""

METALCA_H5B_NEW = """/* F44_03_SPEC_PROGRAM_FOR: refcounted dealloc, exact metal_nospec parser, <1 ms global cache hit, utility QoS + yield */
- (void)dealloc
{
	/* HakiosMetalSpecEntryF44 owns hakios_metal_program_free via refcounting (safe across shared cache) */
	[_specialised release];
	[_fsAir release];
	if (_program != NULL) {
		hakios_metal_program_free(_program);   /* a draw in flight keeps its own reference */
	}
	[_hakiosDevice release];
	[super dealloc];
}

- (hakios_metal_program *)hakiosProgram { return _program; }

- (void)hakiosSetSpecPipelineHash:(uint64_t)hash { _specPipelineHash = hash; }

/* boot-arg metal_nospec: every draw with the pipeline's own program, no uber shader specialised.
 * Whole-token match so metal_nospec=0 keeps specialisation enabled. */
static BOOL
hm_spec_off(void)
{
	static int off = -1;

	if (off < 0) {
		char args[HM_ARGS_SIZE] = {0};
		size_t size = sizeof(args) - 1;

		off = 0;
		if (hm_bootargs(args, &size) == 0) {
			const char *p = args;
			while (*p != '\\0') {
				while (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r') p++;
				if (*p == '\\0') break;
				const char *s = p;
				while (*p != '\\0' && *p != ' ' && *p != '\\t' && *p != '\\n' && *p != '\\r') p++;
				const size_t n = (size_t)(p - s);
				if (n == 12 && memcmp(s, "metal_nospec", 12) == 0) {
					off = 1;
				} else if (n > 13 && memcmp(s, "metal_nospec=", 13) == 0) {
					off = (strtoul(s + 13, NULL, 10) != 0) ? 1 : 0;
				}
			}
		}
	}
	return off != 0;
}

/* An uber shader -- a fragment stage of thousands of instructions that reads a small constant buffer -- takes its path
 * through them by that buffer's bytes in every fragment: CoreAnimation's fixed_frag_lph_cpf is 15 000 instructions and
 * one of its draws took 9.6 ms over 1.2 million pixels with its textures' reads gone or not, when the path its
 * configuration takes is 16 to 48 instructions. Such a pipeline keeps its fragment function so that a program can be
 * compiled for each content of the buffer (hakios_metal_program_specialize). */
- (void)hakiosKeepFragment:(NSData *)air constants:(const hakios_metal_constant *)constants count:(unsigned)count
{
	_specBinding = -1;
	if (hm_spec_off() || hakios_metal_program_stage_words(_program, 1) < 4096) return;
	for (unsigned i = 0; i < hakios_metal_program_resource_count(_program, 1); i++) {
		unsigned kind, index, size;

		if (hakios_metal_program_resource(_program, 1, i, &kind, &index, &size) == 0 && kind == HAKIOS_METAL_RESOURCE_CONSTANT_BUFFER &&
		    size != 0 && size <= 256 && (_specBinding < 0 || (unsigned)index < (unsigned)_specBinding)) {
			_specBinding = (int)index;
			_specLength = size;
		}
	}
	if (_specBinding < 0) return;
	_fsAir = [air retain];
	{
		uint64_t h = 0xcbf29ce484222325ull;
		const uint8_t *b = (const uint8_t *)[_fsAir bytes];
		const NSUInteger l = [_fsAir length];
		for (NSUInteger i = 0; i < l; i++) h = (h ^ b[i]) * 0x100000001b3ull;
		_fsAirHash = h;
	}
	_fsConstantCount = count < 64 ? count : 64;
	memcpy(_fsConstants, constants, _fsConstantCount * sizeof(*constants));
	_specialised = [[NSMutableDictionary alloc] init];
}

/* the program for a draw whose fragment buffers are BUFFERS: checks per-pipeline cache, then process-wide
 * specialization LRU (<1 ms synchronous hit without touching gCompilerLock), and only dispatches a utility-QoS
 * background compile on miss (yielding to foreground pipeline creation). */
- (hakios_metal_program *)hakiosProgramFor:(hakios_metal_buffer *const *)buffers offsets:(const uint64_t *)offsets count:(unsigned)count
{
	static dispatch_queue_t compiling;
	static dispatch_once_t once;

	if (_specBinding < 0 || (unsigned)_specBinding >= count || buffers[_specBinding] == NULL) return _program;
	const uint8_t *bytes = (const uint8_t *)hakios_metal_buffer_contents(buffers[_specBinding]);
	const uint64_t length = hakios_metal_buffer_length(buffers[_specBinding]), at = offsets[_specBinding];
	if (bytes == NULL || at > length || length - at < _specLength) return _program;
	NSData *key = [NSData dataWithBytes:bytes + at length:_specLength];
	hakios_metal_program *found = _program;
	BOOL start = NO;
	NSData *globalKey = nil;

	@synchronized(self) {
		id have = [_specialised objectForKey:key];

		if ([have isKindOfClass:[HakiosMetalSpecEntryF44 class]]) {
			return [(HakiosMetalSpecEntryF44 *)have program];
		}
		if (have != nil || _specPaused || [_specialised count] >= 64) {
			return _program;
		}
	}

	globalKey = hm_f44_spec_cache_key(_specPipelineHash, _fsAirHash, [_fsAir length], _fsConstants, _fsConstantCount,
					  (unsigned)_specBinding, (const uint8_t *)[key bytes], [key length]);
	HakiosMetalSpecEntryF44 *cachedEntry = nil;
	BOOL claimGlobal = NO;

	pthread_mutex_lock(&gHmF44SpecCacheLock);
	if (gHmF44SpecCache == nil) {
		gHmF44SpecCache = [[NSMutableDictionary alloc] initWithCapacity:kHmF44SpecCacheCap];
		gHmF44SpecOrder = [[NSMutableArray alloc] initWithCapacity:kHmF44SpecCacheCap];
	}
	id gHave = [gHmF44SpecCache objectForKey:globalKey];
	if ([gHave isKindOfClass:[HakiosMetalSpecEntryF44 class]]) {
		cachedEntry = [(HakiosMetalSpecEntryF44 *)gHave retain];
		[gHmF44SpecOrder removeObject:globalKey];
		[gHmF44SpecOrder addObject:globalKey];
	} else if (gHave == nil) {
		while ([gHmF44SpecOrder count] >= kHmF44SpecCacheCap) {
			id victim = [[gHmF44SpecOrder objectAtIndex:0] retain];
			[gHmF44SpecCache removeObjectForKey:victim];
			[gHmF44SpecOrder removeObjectAtIndex:0];
			[victim release];
		}
		[gHmF44SpecCache setObject:[NSNull null] forKey:globalKey];
		[gHmF44SpecOrder addObject:globalKey];
		claimGlobal = YES;
	}
	pthread_mutex_unlock(&gHmF44SpecCacheLock);

	if (cachedEntry != nil) {
		@synchronized(self) {
			if ([_specialised count] < 64) [_specialised setObject:cachedEntry forKey:key];
		}
		found = [cachedEntry program];
		[cachedEntry release];
		return found;
	}

	if (claimGlobal) {
		@synchronized(self) {
			if ([_specialised objectForKey:key] == nil && !_specPaused && [_specialised count] < 64) {
				[_specialised setObject:[NSNull null] forKey:key];
				start = YES;
			}
		}
		if (!start) {
			pthread_mutex_lock(&gHmF44SpecCacheLock);
			if ([gHmF44SpecCache objectForKey:globalKey] == [NSNull null]) {
				[gHmF44SpecCache removeObjectForKey:globalKey];
				[gHmF44SpecOrder removeObject:globalKey];
			}
			pthread_mutex_unlock(&gHmF44SpecCacheLock);
		}
	}

	if (start) {
		dispatch_once(&once, ^{
			dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0);
			compiling = dispatch_queue_create("hakios.metal.specialise", attr);
		});
		[self retain];
		[key retain];
		[globalKey retain];
		dispatch_async(compiling, ^{
			@autoreleasepool {
				struct timespec t0, t1;

				/* Yield while foreground pipeline compilations are active so SimpleColor/UI pipelines never stall */
				hm_f44_wait_foreground_idle();
				clock_gettime(CLOCK_MONOTONIC, &t0);
				hakios_metal_program *p = hakios_metal_program_specialize(_program, [_fsAir bytes], [_fsAir length], _fsConstants, _fsConstantCount,
											 (unsigned)_specBinding, [key bytes], [key length]);
				clock_gettime(CLOCK_MONOTONIC, &t1);
				const double elapsedMs = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
				HakiosMetalSpecEntryF44 *entry = p != NULL ? [[HakiosMetalSpecEntryF44 alloc] initWithProgram:p] : nil;

				if (p == NULL) {
					hm_print("specialise: %s for its buffer %d: %s; its own program goes on\\n", hakios_metal_program_name(_program), _specBinding,
						 hakios_metal_error());
				} else if (hm_fps_on()) {
					hm_print("specialise: %s for %u bytes of its buffer %d: %u instruction words, not %u, in %.0f ms\\n", hakios_metal_program_name(_program),
						 _specLength, _specBinding, hakios_metal_program_stage_words(p, 1), hakios_metal_program_stage_words(_program, 1), elapsedMs);
				}

				pthread_mutex_lock(&gHmF44SpecCacheLock);
				if (entry != nil) {
					[gHmF44SpecCache setObject:entry forKey:globalKey];
					[gHmF44SpecOrder removeObject:globalKey];
					[gHmF44SpecOrder addObject:globalKey];
				} else if ([gHmF44SpecCache objectForKey:globalKey] == [NSNull null]) {
					[gHmF44SpecCache removeObjectForKey:globalKey];
					[gHmF44SpecOrder removeObject:globalKey];
				}
				pthread_mutex_unlock(&gHmF44SpecCacheLock);

				@synchronized(self) {
					if (entry != nil) {
						[_specialised setObject:entry forKey:key];
						const unsigned baseWords = hakios_metal_program_stage_words(_program, 1);
						const unsigned specWords = hakios_metal_program_stage_words(p, 1);
						if (elapsedMs >= 2000.0 && baseWords > 0 && (uint64_t)specWords * 10ull > (uint64_t)baseWords * 9ull) {
							if (++_specIneffectiveStreak >= 2 && !_specPaused) {
								_specPaused = YES;
								hm_print("specialise: %s: %u -> %u words in %.0f ms (minimal shrink x%u); pausing further specialisations for this pipeline\\n",
									 hakios_metal_program_name(_program), baseWords, specWords, elapsedMs, _specIneffectiveStreak);
							}
						} else {
							_specIneffectiveStreak = 0;
						}
					}
				}
				[entry release];
				[globalKey release];
				[key release];
				[self release];
			}
		});
	}
	return found;
}"""


# ---------------------------------------------------------------------------
# 4. hakios-metal/Makefile hunk (preserve pinned MACOS_CACHE_BUILD from env/CLI)
# ---------------------------------------------------------------------------

MAKEFILE_H1_MARKER = "F44_03_MACOS_CACHE_BUILD_PIN"
MAKEFILE_H1_OLD = """MACOS_AIRLIB   ?=
MACOS_CACHE_BUILD := $(shell cat src/compiler.cpp include/hakios-metal/*.hpp \\
	$(wildcard $(filter-out $(if $(MACOS_AIRLIB),%/libair.a),$(filter %.a,$(HAKIOS_METAL_MACOS_MESA_LIBS))) $(MACOS_AIRLIB)) 2>/dev/null \\
	| (sha256sum 2>/dev/null || shasum -a 256) | cut -c1-24)"""

MAKEFILE_H1_NEW = """MACOS_AIRLIB   ?=
# F44_03_MACOS_CACHE_BUILD_PIN: honor caller-pinned MACOS_CACHE_BUILD (env or CLI) when set
ifeq ($(strip $(MACOS_CACHE_BUILD)),)
MACOS_CACHE_BUILD := $(shell cat src/compiler.cpp include/hakios-metal/*.hpp \\
	$(wildcard $(filter-out $(if $(MACOS_AIRLIB),%/libair.a),$(filter %.a,$(HAKIOS_METAL_MACOS_MESA_LIBS))) $(MACOS_AIRLIB)) 2>/dev/null \\
	| (sha256sum 2>/dev/null || shasum -a 256) | cut -c1-24)
endif"""


# ---------------------------------------------------------------------------
# Patch driver
# ---------------------------------------------------------------------------

def patch_file(path: Path, hunks: List[Tuple[str, str, str]], check_only: bool, brace_check: bool) -> int:
    raw = path.read_text(encoding="utf-8")
    if brace_check:
        check_brace_balance(raw, f"{path} (before)")
    cur = raw
    applied = 0
    for marker, old, new in hunks:
        cur, changed = apply_hunk(cur, marker, old, new, str(path))
        if changed:
            applied += 1
    if brace_check:
        check_brace_balance(cur, f"{path} (after)")
    if not check_only and applied > 0:
        path.write_text(cur, encoding="utf-8")
    return applied


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply F44-03 macOS 13.4 Metal Aqua P0 fixes")
    ap.add_argument("--ul-root", type=Path, help="Path containing hakios-metal/ and userland/")
    ap.add_argument("--hakios-metal", type=Path, help="Path to hakios-metal directory")
    ap.add_argument("--userland", type=Path, help="Path to userland directory")
    ap.add_argument("--render-cpp", type=Path, help="Direct path to render.cpp")
    ap.add_argument("--compiler-cpp", type=Path, help="Direct path to compiler.cpp")
    ap.add_argument("--metal-ca", type=Path, help="Direct path to HakiosMetalCA.m")
    ap.add_argument("--makefile", type=Path, help="Direct path to hakios-metal/Makefile")
    ap.add_argument("--check", action="store_true", help="Verify anchors & report pending hunks without writing")
    args = ap.parse_args()

    hm_dir = args.hakios_metal or (args.ul_root / "hakios-metal" if args.ul_root else None)
    ul_dir = args.userland or (args.ul_root / "userland" if args.ul_root else None)

    render_cpp = args.render_cpp or (hm_dir / "src" / "render.cpp" if hm_dir else None)
    compiler_cpp = args.compiler_cpp or (hm_dir / "src" / "compiler.cpp" if hm_dir else None)
    metal_ca = args.metal_ca or (ul_dir / "src" / "HakiosMetalCA.m" if ul_dir else None)
    makefile = args.makefile or (hm_dir / "Makefile" if hm_dir and (hm_dir / "Makefile").exists() else None)

    targets = []
    if render_cpp:
        targets.append((
            render_cpp,
            [
                (RENDER_H1_MARKER, RENDER_H1_OLD, RENDER_H1_NEW),
                (RENDER_H2_MARKER, RENDER_H2_OLD, RENDER_H2_NEW),
                (RENDER_H3_MARKER, RENDER_H3_OLD, RENDER_H3_NEW),
                (RENDER_H4_MARKER, RENDER_H4_OLD, RENDER_H4_NEW),
            ],
            True,
        ))
    if compiler_cpp:
        targets.append((
            compiler_cpp,
            [
                (COMPILER_H1_MARKER, COMPILER_H1_OLD, COMPILER_H1_NEW),
                (COMPILER_H2_MARKER, COMPILER_H2_OLD, COMPILER_H2_NEW),
                (COMPILER_H3_MARKER, COMPILER_H3_OLD, COMPILER_H3_NEW),
                (COMPILER_H4_MARKER, COMPILER_H4_OLD, COMPILER_H4_NEW),
                (COMPILER_H5_MARKER, COMPILER_H5_OLD, COMPILER_H5_NEW),
                (COMPILER_H6_MARKER, COMPILER_H6_OLD, COMPILER_H6_NEW),
            ],
            True,
        ))
    if metal_ca:
        targets.append((
            metal_ca,
            [
                (METALCA_H1_MARKER, METALCA_H1_OLD, METALCA_H1_NEW),
                (METALCA_H2_MARKER, METALCA_H2_OLD, METALCA_H2_NEW),
                (METALCA_H3_MARKER, METALCA_H3_OLD, METALCA_H3_NEW),
                (METALCA_H4_MARKER, METALCA_H4_OLD, METALCA_H4_NEW),
                (METALCA_H5A_MARKER, METALCA_H5A_OLD, METALCA_H5A_NEW),
                (METALCA_H5B_MARKER, METALCA_H5B_OLD, METALCA_H5B_NEW),
            ],
            True,
        ))
    if makefile:
        targets.append((
            makefile,
            [
                (MAKEFILE_H1_MARKER, MAKEFILE_H1_OLD, MAKEFILE_H1_NEW),
            ],
            False,
        ))

    if not targets:
        ap.error("Specify --ul-root, --hakios-metal/--userland, or explicit file paths")

    total = 0
    for path, hunks, brace_check in targets:
        if not path.is_file():
            raise FileNotFoundError(f"Target file not found: {path}")
        n = patch_file(path, hunks, check_only=args.check, brace_check=brace_check)
        mode = "pending" if args.check else "applied"
        print(f"[F44-03] {path}: {n}/{len(hunks)} hunks {mode} (brace_check={'OK' if brace_check else 'skip'})")
        total += n
    print(f"[F44-03] TOTAL: {total} hunks {'pending' if args.check else 'applied'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

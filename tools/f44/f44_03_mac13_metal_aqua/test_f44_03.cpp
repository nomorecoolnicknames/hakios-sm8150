// test_f44_03.cpp — C++17 ASan+UBSan host test suite for F44-03:
//   - Boot-arg & env parsing (macos_fb_fetch_null, metal_fb_null, metal_nospec, MACOS_CACHE_BUILD pin)
//   - Framebuffer-fetch nullTexture fallback policy ([[color(1+)]], [[color(0)]] exact vs depth-only, GMEM vs sysmem)
//   - GMEM open_->read mask guarding against missing attachments
//   - Once-per-(pipeline, colorIdx) thread-safe logger deduplication & cap
//   - Process-wide specialization cache key sensitivity, LRU eviction, in-flight dedup, multi-thread contention
//   - Per-pipeline ineffective-specialization backoff (spc 24,160->23,872 in 32.7s vs gen 32,000->288)
//   - Foreground-first CompilerPriorityGate: foreground cuts ahead of background specialise:,
//     preamble retry yield lets SimpleColor cut in immediately, lock-free cache hits never wait
//
// SPDX-License-Identifier: MIT

#include "vayu_mac_metal_f44_logic.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace vayu::mac_metal_f44;

namespace {

int gPass = 0;
int gFail = 0;

void check(bool cond, const char* expr, int line) {
    if (cond) {
        ++gPass;
    } else {
        ++gFail;
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testBootArgAndEnvParsing() {
    // Default is strictly opt-in (kStrict)
    CHECK(parseFbFetchNullMode(nullptr, nullptr) == FbFetchNullMode::kStrict);
    CHECK(parseFbFetchNullMode("", nullptr) == FbFetchNullMode::kStrict);
    CHECK(parseFbFetchNullMode("gpu=1 metal_cc=220 macos_display_fix=1", nullptr) == FbFetchNullMode::kStrict);

    // Exact whole-token matching: no substring false positives
    CHECK(parseFbFetchNullMode("foo_macos_fb_fetch_null=1 xmetal_fb_null=1", nullptr) == FbFetchNullMode::kStrict);
    CHECK(parseFbFetchNullMode("macos_fb_fetch_null=0 metal_fb_null=0", nullptr) == FbFetchNullMode::kStrict);

    // Opt-in modes via bootargs
    CHECK(parseFbFetchNullMode("gpu=1 macos_fb_fetch_null=1 metal_cc=220", nullptr) == FbFetchNullMode::kSecondaryAndDepthOnly);
    CHECK(parseFbFetchNullMode("gpu=1 metal_fb_null=1", nullptr) == FbFetchNullMode::kSecondaryAndDepthOnly);
    CHECK(parseFbFetchNullMode("macos_fb_fetch_null", nullptr) == FbFetchNullMode::kSecondaryAndDepthOnly);
    CHECK(parseFbFetchNullMode("metal_fb_null", nullptr) == FbFetchNullMode::kSecondaryAndDepthOnly);
    CHECK(parseFbFetchNullMode("macos_fb_fetch_null=2", nullptr) == FbFetchNullMode::kAllColorTargets);
    // Later token wins when duplicated
    CHECK(parseFbFetchNullMode("macos_fb_fetch_null=1 macos_fb_fetch_null=0", nullptr) == FbFetchNullMode::kStrict);
    CHECK(parseFbFetchNullMode("macos_fb_fetch_null=0 macos_fb_fetch_null=1", nullptr) == FbFetchNullMode::kSecondaryAndDepthOnly);

    // Explicit env override takes precedence over bootargs
    CHECK(parseFbFetchNullMode("macos_fb_fetch_null=1", "0") == FbFetchNullMode::kStrict);
    CHECK(parseFbFetchNullMode("", "1") == FbFetchNullMode::kSecondaryAndDepthOnly);
    CHECK(parseFbFetchNullMode("", "2") == FbFetchNullMode::kAllColorTargets);

    // metal_nospec exact parsing (fixes upstream strstr("metal_nospec") treating =0 as disabled)
    CHECK(!parseSpecDisabled(nullptr));
    CHECK(!parseSpecDisabled("gpu=1 metal_cc=220"));
    CHECK(!parseSpecDisabled("metal_nospec=0"));
    CHECK(!parseSpecDisabled("xmetal_nospec=1"));
    CHECK(parseSpecDisabled("metal_nospec"));
    CHECK(parseSpecDisabled("gpu=1 metal_nospec=1 metal_cc=220"));
    CHECK(!parseSpecDisabled("metal_nospec=1 metal_nospec=0"));

    // MACOS_CACHE_BUILD pin validator
    CHECK(isValidCacheBuildPin("e3c879ece65d8b89f3a3623e"));
    CHECK(isValidCacheBuildPin("1f6f31ed14d979eb6889ce44"));
    CHECK(isValidCacheBuildPin("f44_03-mac13_pinned"));
    CHECK(!isValidCacheBuildPin(nullptr));
    CHECK(!isValidCacheBuildPin(""));
    CHECK(!isValidCacheBuildPin("e3c879ec bad"));
    CHECK(!isValidCacheBuildPin("e3c879ec;rm"));
    std::string tooLong(65, 'a');
    CHECK(!isValidCacheBuildPin(tooLong.c_str()));
}

void testFbFetchNullFallbackPolicy() {
    // Reproduces the exact 377/377 macOS 13.4 fixed_frag_lpf_cpf failure:
    //   fbTarget == 2 ([[color(1)]]), color0 present, color1 nullptr!
    FbFetchPassState caLpfCpf{};
    caLpfCpf.fbTarget = 2;
    caLpfCpf.attachmentPresent = false;
    caLpfCpf.hasAnyColorAttachment = true;
    caLpfCpf.hasDepthAttachment = false;
    caLpfCpf.gmemActive = false;
    caLpfCpf.nullTextureBound = true;

    // Mode 0 (strict default): still refuses (opt-in invariant!)
    CHECK(decideFbFetchBinding(FbFetchNullMode::kStrict, caLpfCpf) == FbFetchAction::kRefuseMissingAttachment);

    // Mode 1 (macos_fb_fetch_null=1 / metal_fb_null=1): binds 1x1 zero nullTexture in sysmem!
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, caLpfCpf) == FbFetchAction::kUseNullTextureSysmem);

    // Even when GMEM tiling is active, missing [[color(1)]] MUST use sysmem nullTexture (NEVER GMEM base!)
    caLpfCpf.gmemActive = true;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, caLpfCpf) == FbFetchAction::kUseNullTextureSysmem);

    // Safety: if caller didn't bind nullTexture (e.g. direct encodeDraw without CommandBuffer::draw), safely refuse
    caLpfCpf.nullTextureBound = false;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, caLpfCpf) == FbFetchAction::kRefuseMissingAttachment);

    // Real multi-RT pass where [[color(1)]] IS attached: MUST use real attachment (sysmem or GMEM)!
    FbFetchPassState realMrt{};
    realMrt.fbTarget = 2;
    realMrt.attachmentPresent = true;
    realMrt.attachmentSlice = 0;
    realMrt.hasAnyColorAttachment = true;
    realMrt.gmemActive = false;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, realMrt) == FbFetchAction::kUseRealAttachmentSysmem);
    realMrt.gmemActive = true;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, realMrt) == FbFetchAction::kUseRealAttachmentGmem);

    // Non-zero slice on real attachment is still refused
    realMrt.attachmentSlice = 1;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, realMrt) == FbFetchAction::kRefuseNonZeroSlice);

    // [[color(0)]] (fbTarget == 1) on a normal color pass where color0 is missing (e.g. only color1 bound):
    // Mode 1 keeps [[color(0)]] strictly exact -> REFUSE!
    FbFetchPassState missingColor0InColorPass{};
    missingColor0InColorPass.fbTarget = 1;
    missingColor0InColorPass.attachmentPresent = false;
    missingColor0InColorPass.hasAnyColorAttachment = true;
    missingColor0InColorPass.hasDepthAttachment = false;
    missingColor0InColorPass.nullTextureBound = true;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, missingColor0InColorPass) == FbFetchAction::kRefuseMissingAttachment);
    // Mode 2 diagnostic override allows it
    CHECK(decideFbFetchBinding(FbFetchNullMode::kAllColorTargets, missingColor0InColorPass) == FbFetchAction::kUseNullTextureSysmem);

    // [[color(0)]] (fbTarget == 1) in a depth-only pass (no color attachments at all, depth != nullptr):
    // Mode 1 handles depth-only passes safely!
    FbFetchPassState depthOnlyPass{};
    depthOnlyPass.fbTarget = 1;
    depthOnlyPass.attachmentPresent = false;
    depthOnlyPass.hasAnyColorAttachment = false;
    depthOnlyPass.hasDepthAttachment = true;
    depthOnlyPass.nullTextureBound = true;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kStrict, depthOnlyPass) == FbFetchAction::kRefuseMissingAttachment);
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, depthOnlyPass) == FbFetchAction::kUseNullTextureSysmem);

    // Normal sampled texture (fbTarget == 0)
    FbFetchPassState normalTex{};
    normalTex.fbTarget = 0;
    CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, normalTex) == FbFetchAction::kNotFbFetch);

    // Simulate all 377 refused draws from mac13_f43_5140.log:
    // 304 spc + 72 gen + 1 spc = 377 draws, all succeed, only 2 unique log lines emitted!
    FbFetchLogOnce logger;
    int loggedCount = 0;
    for (int i = 0; i < 305; ++i) {
        FbFetchPassState s = caLpfCpf;
        s.nullTextureBound = true;
        CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, s) == FbFetchAction::kUseNullTextureSysmem);
        if (logger.shouldLog("fixed_vert_lpf_spc+fixed_frag_lpf_cpf", 1)) ++loggedCount;
    }
    for (int i = 0; i < 72; ++i) {
        FbFetchPassState s = caLpfCpf;
        s.nullTextureBound = true;
        CHECK(decideFbFetchBinding(FbFetchNullMode::kSecondaryAndDepthOnly, s) == FbFetchAction::kUseNullTextureSysmem);
        if (logger.shouldLog("fixed_vert_lpf_gen+fixed_frag_lpf_cpf", 1)) ++loggedCount;
    }
    CHECK(loggedCount == 2);
    CHECK(logger.totalFallbacks() == 377u);
    CHECK(logger.uniquePipelinesLogged() == 2u);
}

void testGmemReadMaskGuard() {
    uint8_t fbTargets[16] = {};
    fbTargets[2] = 1;  // [[color(0)]]
    fbTargets[5] = 2;  // [[color(1)]]
    fbTargets[7] = 3;  // [[color(2)]]

    // Single-attachment pass (only color0 present = bit 0): ONLY bit 0 must be marked read!
    CHECK(computeGmemReadMask(fbTargets, 16, 0x1u) == 0x1u);
    // Two-attachment MRT pass (color0 + color1 = 0x3): bits 0 and 1 marked read
    CHECK(computeGmemReadMask(fbTargets, 16, 0x3u) == 0x3u);
    // Depth-only pass (no color attachments = 0x0): 0 marked read
    CHECK(computeGmemReadMask(fbTargets, 16, 0x0u) == 0x0u);
    // Only color1 read when only color0 present -> 0 marked read (no spurious GMEM fetch flag)
    uint8_t onlyColor1[16] = {};
    onlyColor1[3] = 2;
    CHECK(computeGmemReadMask(onlyColor1, 16, 0x1u) == 0x0u);
}

void testSpecCacheKeyAndLru() {
    const SpecConstantValue fcA[2] = {{0, 1}, {4, 0xdeadbeefull}};
    const SpecConstantValue fcB[2] = {{0, 1}, {4, 0xdeadbeeeull}};
    const uint8_t bufA[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const uint8_t bufB[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17};

    const SpecCacheKey k1 = computeSpecCacheKey(0x1111ull, 0xaaaau, 4096, fcA, 2, 0, bufA, sizeof(bufA));
    const SpecCacheKey k1Dup = computeSpecCacheKey(0x1111ull, 0xaaaau, 4096, fcA, 2, 0, bufA, sizeof(bufA));
    const SpecCacheKey kDiffPipe = computeSpecCacheKey(0x2222ull, 0xaaaau, 4096, fcA, 2, 0, bufA, sizeof(bufA));
    const SpecCacheKey kDiffAir = computeSpecCacheKey(0x1111ull, 0xbbbbu, 4096, fcA, 2, 0, bufA, sizeof(bufA));
    const SpecCacheKey kDiffConst = computeSpecCacheKey(0x1111ull, 0xaaaau, 4096, fcB, 2, 0, bufA, sizeof(bufA));
    const SpecCacheKey kDiffBind = computeSpecCacheKey(0x1111ull, 0xaaaau, 4096, fcA, 2, 1, bufA, sizeof(bufA));
    const SpecCacheKey kDiffBytes = computeSpecCacheKey(0x1111ull, 0xaaaau, 4096, fcA, 2, 0, bufB, sizeof(bufB));

    CHECK(k1 == k1Dup);
    CHECK(!(k1 == kDiffPipe));
    CHECK(!(k1 == kDiffAir));
    CHECK(!(k1 == kDiffConst));
    CHECK(!(k1 == kDiffBind));
    CHECK(!(k1 == kDiffBytes));

    // Bounded LRU + in-flight dedup + cross-pipeline hit
    SpecProgramCache<int> cache(4);
    std::shared_ptr<int> out;

    // First pipeline claims compile
    CHECK(cache.acquire(k1, &out) == SpecAcquireResult::kStartCompile);
    // Second pipeline requesting same key sees kInFlight (zero duplicate compile!)
    CHECK(cache.acquire(k1, &out) == SpecAcquireResult::kInFlight);
    CHECK(cache.dedupInFlight() == 1u);

    // First pipeline finishes compile
    cache.finishCompile(k1, std::make_shared<int>(42));
    // Third pipeline gets immediate synchronous hit!
    CHECK(cache.acquire(k1, &out) == SpecAcquireResult::kHit);
    CHECK(out != nullptr && *out == 42);
    CHECK(cache.hits() == 1u);

    // Failed compile is cached cleanly so broken variants aren't spammed
    CHECK(cache.acquire(kDiffBytes, &out) == SpecAcquireResult::kStartCompile);
    cache.failCompile(kDiffBytes);
    CHECK(cache.acquire(kDiffBytes, &out) == SpecAcquireResult::kFailedCached);

    // LRU capacity cap (4) evicts oldest untouched entry while keeping hot k1
    CHECK(cache.acquire(kDiffPipe, &out) == SpecAcquireResult::kStartCompile);
    cache.finishCompile(kDiffPipe, std::make_shared<int>(10));
    CHECK(cache.acquire(kDiffAir, &out) == SpecAcquireResult::kStartCompile);
    cache.finishCompile(kDiffAir, std::make_shared<int>(20));
    // Refresh k1 so kDiffBytes is LRU victim
    CHECK(cache.acquire(k1, &out) == SpecAcquireResult::kHit);
    CHECK(cache.acquire(kDiffConst, &out) == SpecAcquireResult::kStartCompile);
    cache.finishCompile(kDiffConst, std::make_shared<int>(30));
    CHECK(cache.size() == 4u);
    // k1 must still be hot in cache
    CHECK(cache.acquire(k1, &out) == SpecAcquireResult::kHit);
    CHECK(out != nullptr && *out == 42);

    // Multi-threaded concurrent access under ASan/UBSan
    SpecProgramCache<int> mtCache(256);
    std::atomic<int> starts{0};
    std::atomic<int> hits{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < 8; ++t) {
        workers.emplace_back([&, t] {
            for (int i = 0; i < 64; ++i) {
                uint8_t b[8] = {static_cast<uint8_t>(i), 0, 0, 0, 0, 0, 0, 0};
                SpecCacheKey k = computeSpecCacheKey(0x5555ull, 0x9999ull, 2048, fcA, 2, 0, b, sizeof(b));
                std::shared_ptr<int> v;
                auto res = mtCache.acquire(k, &v);
                if (res == SpecAcquireResult::kStartCompile) {
                    starts.fetch_add(1, std::memory_order_relaxed);
                    mtCache.finishCompile(k, std::make_shared<int>(i * 10 + t));
                } else if (res == SpecAcquireResult::kHit) {
                    if (v != nullptr) hits.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& w : workers) w.join();
    CHECK(starts.load() == 64);  // Exactly 1 compile per unique key across 8 threads!
    CHECK(mtCache.size() == 64u);
    CHECK(hits.load() > 0);
}

void testSpecEfficiencyBackoff() {
    // fixed_vert_lpf_gen+fixed_frag_lpf_cpf: 32,000 -> 288 words (99.1% shrink) in 12s -> NEVER paused!
    SpecEfficiencyTracker genTracker;
    for (int i = 0; i < 10; ++i) {
        CHECK(!genTracker.recordResult(32000, 288, 12000.0));
    }
    CHECK(!genTracker.isPaused());
    CHECK(genTracker.streak() == 0u);

    // Fast cached compile (< 2000 ms) even with minimal shrink -> NEVER paused!
    SpecEfficiencyTracker fastTracker;
    for (int i = 0; i < 10; ++i) {
        CHECK(!fastTracker.recordResult(24160, 23872, 1.5));
    }
    CHECK(!fastTracker.isPaused());

    // fixed_vert_lpf_spc+fixed_frag_lpf_cpf: 24,160 -> 23,872 words (1.2% shrink) in 12-32s ->
    // 1st time streak=1 (still active), 2nd consecutive time -> paused!
    SpecEfficiencyTracker spcTracker;
    CHECK(!spcTracker.recordResult(24160, 23872, 12291.0));
    CHECK(spcTracker.streak() == 1u);
    CHECK(!spcTracker.isPaused());
    CHECK(spcTracker.recordResult(24160, 23872, 32713.0));
    CHECK(spcTracker.isPaused());
    CHECK(spcTracker.streak() == 2u);
}

void testCompilerPriorityGate() {
    CompilerPriorityGate gate;

    // 1. Background specialise: runs pass 1, foreground SimpleColor arrives during pass 1,
    //    background yields between preamble pass 1 and pass 2 -> foreground MUST execute BEFORE pass 2!
    std::atomic<bool> bgInPass1{false};
    std::atomic<bool> fgArrived{false};
    std::vector<int> order;
    std::mutex orderMu;

    std::thread bg([&] {
        CompilerPriorityGate::Guard g(gate, /*isBackground=*/true);
        {
            std::lock_guard<std::mutex> og(orderMu);
            order.push_back(1);  // bg pass 1
        }
        bgInPass1.store(true, std::memory_order_release);
        // Wait until foreground is queued on the gate
        while (!fgArrived.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        // Small grace so fg increments foregroundWaiting_ before yieldAndRelock
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        g.yieldAndRelock();
        {
            std::lock_guard<std::mutex> og(orderMu);
            order.push_back(3);  // bg pass 2 MUST run after fg!
        }
        g.unlock();  // Disk save happens outside lock
    });

    while (!bgInPass1.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::thread fg([&] {
        fgArrived.store(true, std::memory_order_release);
        CompilerPriorityGate::Guard g(gate, /*isBackground=*/false);
        {
            std::lock_guard<std::mutex> og(orderMu);
            order.push_back(2);  // fg SimpleColor MUST cut in between pass 1 and pass 2!
        }
    });

    bg.join();
    fg.join();

    CHECK(order.size() == 3u);
    if (order.size() == 3u) {
        CHECK(order[0] == 1);
        CHECK(order[1] == 2);
        CHECK(order[2] == 3);
    }
    CHECK(gate.foregroundWaiting() == 0u);

    // 2. While a foreground compile holds the gate, 4 queued background specialises wait,
    //    and a 2nd foreground compile still completes ahead of them (zero starvation).
    std::atomic<int> fgDone{0};
    std::atomic<int> bgStartedWhileFgActive{0};
    std::atomic<bool> fg1Locked{false};

    std::thread fg1([&] {
        CompilerPriorityGate::Guard g(gate, false);
        fg1Locked.store(true, std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        fgDone.fetch_add(1, std::memory_order_release);
    });

    while (!fg1Locked.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::vector<std::thread> bgs;
    for (int i = 0; i < 4; ++i) {
        bgs.emplace_back([&] {
            CompilerPriorityGate::Guard g(gate, true);
            if (fgDone.load(std::memory_order_acquire) < 2) {
                bgStartedWhileFgActive.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    std::thread fg2([&] {
        CompilerPriorityGate::Guard g(gate, false);
        fgDone.fetch_add(1, std::memory_order_release);
    });

    fg1.join();
    fg2.join();
    for (auto& t : bgs) t.join();
    CHECK(fgDone.load() == 2);
    CHECK(bgStartedWhileFgActive.load() == 0);
    CHECK(gate.foregroundWaiting() == 0u);
}

void testLogOnceThreadSafety() {
    FbFetchLogOnce logger(64);
    std::atomic<int> logTrueCount{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 100; ++i) {
                if (logger.shouldLog("fixed_frag_lpf_cpf", static_cast<uint32_t>(i % 4))) {
                    logTrueCount.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& t : threads) t.join();
    CHECK(logTrueCount.load() == 4);
    CHECK(logger.uniquePipelinesLogged() == 4u);
    CHECK(logger.totalFallbacks() == 800u);
}

}  // namespace

int main() {
    testBootArgAndEnvParsing();
    testFbFetchNullFallbackPolicy();
    testGmemReadMaskGuard();
    testSpecCacheKeyAndLru();
    testSpecEfficiencyBackoff();
    testCompilerPriorityGate();
    testLogOnceThreadSafety();

    std::printf("[F44-03] Host test suite complete: %d PASS, %d FAIL\n", gPass, gFail);
    return gFail == 0 ? 0 : 1;
}

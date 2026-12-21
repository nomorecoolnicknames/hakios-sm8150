// test_f43_08.cpp -- Host ASan+UBSan C++17 unit & fuzz tests for F43-08 Metal shadow writeback fast path.
//
// Verifies:
//   1. Boot-arg & env opt-in gate (default OFF; vayu_metal_wb_fast=1 / vayu_i27_f43=1 / override=0 / token bounds).
//   2. ZERO CPU reads from write-only/WC mock surface across ALL diff-merge branches (unchanged, 64B burst, 16B burst,
//      partial 4B pixel, partial 1B byte, unaligned tail, 1080x2400 full-res, 200-iter randomized fuzz).
//   3. Concurrent external CPU writes to untouched bytes in WC surface are preserved bit-exact with 0 surface reads.
//   4. Unaligned rowBytes (4500, 4512, 493, 23, 16) never clobber row-padding canary bytes and perform 0 surface reads.
//   5. Pointer dedup ring collapses 10 duplicate passes (same texObj, views sharing coreTexture, duplicate wrappers on
//      same IOSurface+plane) into 1 writeback, while keeping distinct planes separate and handling capacity overflow.
//   6. Dirty-flag & generation tracker: skips clean surfaces in O(1), handles pipelined in-flight CBs without losing
//      CB2's writeback, and skips unchanged frames via 64-bit hash + cached diff without acquiring IOSurfaceLock.
//   7. Streaming Texture::read() helper (`readWcRectStreaming`) matches bit-exact for packed, strided, and unaligned rects.
//   8. End-to-end `executeFastWriteBack` L1-strip pipeline verifies lazy lock, 0 WC reads, in-place base update, and
//      fullRT seed-changed full overwrite.
//
// Compile:
//   clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined test_f43_08.cpp -o test_f43_08
//
// SPDX-License-Identifier: MIT

#include "vayu_metal_wb_f43_logic.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

using namespace vayu::metal_wb;

namespace {

int gPass = 0;
int gFail = 0;

#define CHECK(cond, msg)                                                                  \
    do {                                                                                  \
        if (cond) {                                                                       \
            ++gPass;                                                                      \
        } else {                                                                          \
            ++gFail;                                                                      \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg));        \
        }                                                                                 \
    } while (0)

// Strict write-only WC-RAM mock surface wrapper.
// Counts every write operation and byte written, and explicitly traps/counts ANY read attempt!
// Because our WriteSink interface only exposes write64/write16/write4/write1/writeSpan,
// any attempt by the diff/writeback logic to read from WC memory is caught both at compile time AND runtime.
class WriteOnlyWcSurface {
public:
    explicit WriteOnlyWcSurface(size_t size, uint8_t initFill = 0xAA)
        : backing_(size, initFill) {}

    // Test-only harness inspection (never exposed to the production WriteSink concept).
    const std::vector<uint8_t>& inspectBackingForTestOnly() const noexcept { return backing_; }
    std::vector<uint8_t>& mutateForExternalWriterTestOnly() noexcept { return backing_; }

    // Explicit read trap if anything ever tries to read via this wrapper.
    uint8_t forbiddenRead(size_t offset) noexcept {
        ++readCount_;
        return backing_.at(offset);
    }

    // WriteSink methods (strictly write-only!)
    void write64(size_t offset, const uint8_t* src) noexcept {
        assertInBounds(offset, 64);
        std::memcpy(backing_.data() + offset, src, 64);
        ++write64Ops_;
        bytesWritten_ += 64;
    }

    void write16(size_t offset, const uint8_t* src) noexcept {
        assertInBounds(offset, 16);
        std::memcpy(backing_.data() + offset, src, 16);
        ++write16Ops_;
        bytesWritten_ += 16;
    }

    void write4(size_t offset, const uint8_t* src) noexcept {
        assertInBounds(offset, 4);
        std::memcpy(backing_.data() + offset, src, 4);
        ++write4Ops_;
        bytesWritten_ += 4;
    }

    void write1(size_t offset, uint8_t value) noexcept {
        assertInBounds(offset, 1);
        backing_[offset] = value;
        ++write1Ops_;
        bytesWritten_ += 1;
    }

    void writeSpan(size_t offset, const uint8_t* src, size_t len) noexcept {
        assertInBounds(offset, len);
        std::memcpy(backing_.data() + offset, src, len);
        ++writeSpanOps_;
        bytesWritten_ += len;
    }

    void resetStats() noexcept {
        readCount_ = 0;
        write64Ops_ = 0;
        write16Ops_ = 0;
        write4Ops_ = 0;
        write1Ops_ = 0;
        writeSpanOps_ = 0;
        bytesWritten_ = 0;
    }

    size_t readCount() const noexcept { return readCount_; }
    size_t write64Ops() const noexcept { return write64Ops_; }
    size_t write16Ops() const noexcept { return write16Ops_; }
    size_t write4Ops() const noexcept { return write4Ops_; }
    size_t write1Ops() const noexcept { return write1Ops_; }
    size_t writeSpanOps() const noexcept { return writeSpanOps_; }
    size_t totalWriteOps() const noexcept {
        return write64Ops_ + write16Ops_ + write4Ops_ + write1Ops_ + writeSpanOps_;
    }
    size_t bytesWritten() const noexcept { return bytesWritten_; }

private:
    void assertInBounds(size_t offset, size_t len) const noexcept {
        if (offset > backing_.size() || len > backing_.size() - offset) {
            std::fprintf(stderr, "[FATAL] WriteOnlyWcSurface OOB write: offset=%zu len=%zu size=%zu\n",
                         offset, len, backing_.size());
            std::abort();
        }
    }

    std::vector<uint8_t> backing_;
    size_t readCount_ = 0;
    size_t write64Ops_ = 0;
    size_t write16Ops_ = 0;
    size_t write4Ops_ = 0;
    size_t write1Ops_ = 0;
    size_t writeSpanOps_ = 0;
    size_t bytesWritten_ = 0;
};

// Reference ground truth of the original semantics (used ONLY for verification in tests).
void referenceMergeDiff(std::vector<uint8_t>& surface, const std::vector<uint8_t>& now,
                        const std::vector<uint8_t>& base) {
    for (size_t i = 0; i < now.size(); ++i) {
        if (now[i] != base[i]) {
            surface[i] = now[i];
        }
    }
}

void testBootArgGate() {
    CHECK(!parseWbFastBootArgs(nullptr, nullptr), "default OFF when null");
    CHECK(!parseWbFastBootArgs("", nullptr), "default OFF when empty");
    CHECK(!parseWbFastBootArgs("vayu27=1 vayu_metal_turbo=1 metal=4", nullptr),
          "default OFF when unrelated boot-args present");
    CHECK(parseWbFastBootArgs("vayu27=1 vayu_metal_wb_fast=1", nullptr),
          "enabled by vayu_metal_wb_fast=1");
    CHECK(parseWbFastBootArgs("vayu27=1 vayu_i27_f43=1", nullptr),
          "implied by vayu_i27_f43=1");
    CHECK(!parseWbFastBootArgs("vayu27=1 vayu_i27_f43=1 vayu_metal_wb_fast=0", nullptr),
          "explicit vayu_metal_wb_fast=0 overrides vayu_i27_f43=1");
    CHECK(parseWbFastBootArgs("vayu_metal_wb_fast=0 vayu_metal_wb_fast=1", nullptr),
          "last occurrence wins (0 then 1 -> ON)");
    CHECK(!parseWbFastBootArgs("vayu_metal_wb_fast=1 vayu_metal_wb_fast=0", nullptr),
          "last occurrence wins (1 then 0 -> OFF)");
    CHECK(!parseWbFastBootArgs("not_vayu_metal_wb_fast=1 xvayu_i27_f43=1", nullptr),
          "strict token boundary rejects substring matches");
    CHECK(parseWbFastBootArgs("vayu_metal_wb_fast=0", "1"),
          "env HAKIOS_METAL_WB_FAST=1 overrides boot-args");
    CHECK(!parseWbFastBootArgs("vayu_metal_wb_fast=1", "0"),
          "env HAKIOS_METAL_WB_FAST=0 disables even if boot-arg=1");
    CHECK(parseWbFastBootArgs("vayu_i27_f43=1", ""),
          "empty env falls back to boot-args");
}

void testZeroWcReadDiffAllBranches() {
    // 1. Completely unchanged 256-byte buffer -> 0 reads, 0 writes.
    {
        std::vector<uint8_t> base(256, 0x3C);
        std::vector<uint8_t> now = base;
        WriteOnlyWcSurface surf(256, 0x3C);
        const size_t w = mergeDiffZeroWcReadSink(surf, 0, now.data(), base.data(), 256);
        CHECK(w == 0, "unchanged buffer writes 0 bytes");
        CHECK(surf.readCount() == 0, "unchanged buffer performs 0 WC reads");
        CHECK(surf.totalWriteOps() == 0, "unchanged buffer performs 0 WC write ops");
    }

    // 2. Full 64-byte dirty chunk -> 0 reads, uses write64 burst.
    {
        std::vector<uint8_t> base(128, 0x10);
        std::vector<uint8_t> now(128, 0x20);  // every single byte differs
        WriteOnlyWcSurface surf(128, 0x10);
        const size_t w = mergeDiffZeroWcReadSink(surf, 0, now.data(), base.data(), 128);
        CHECK(w == 128, "full 128B diff writes 128 bytes");
        CHECK(surf.readCount() == 0, "full 64B burst performs 0 WC reads");
        CHECK(surf.write64Ops() == 2, "full 128B diff emits two 64B WC bursts");
        CHECK(surf.inspectBackingForTestOnly() == now, "full 128B diff is bit-exact");
    }

    // 3. Single 16B sub-chunk fully dirty inside a 64B line -> 0 reads, uses write16.
    {
        std::vector<uint8_t> base(64, 0x55);
        std::vector<uint8_t> now = base;
        for (size_t i = 16; i < 32; ++i) now[i] = static_cast<uint8_t>(0xA0 + i);
        WriteOnlyWcSurface surf(64, 0x55);
        // Simulate external concurrent writer touching untouched bytes at [0..15] and [48..63]!
        surf.mutateForExternalWriterTestOnly()[3] = 0xFE;
        surf.mutateForExternalWriterTestOnly()[60] = 0xED;

        std::vector<uint8_t> expected = surf.inspectBackingForTestOnly();
        referenceMergeDiff(expected, now, base);

        const size_t w = mergeDiffZeroWcReadSink(surf, 0, now.data(), base.data(), 64);
        CHECK(w == 16, "single 16B dirty chunk writes 16 bytes");
        CHECK(surf.readCount() == 0, "single 16B dirty chunk performs 0 WC reads");
        CHECK(surf.write16Ops() == 1, "single 16B dirty chunk emits one 16B store");
        CHECK(surf.inspectBackingForTestOnly() == expected,
              "single 16B dirty chunk preserves untouched concurrent surface bytes");
    }

    // 4. Partial 16B chunk: 1 full 4-byte BGRA pixel + 1 single byte changed -> 0 reads, exact preservation!
    {
        std::vector<uint8_t> base(77, 0x11);  // 64 + 13 tail
        std::vector<uint8_t> now = base;
        // Full 4B pixel at offset 4..7 (all 4 bytes differ)
        now[4] = 0x22; now[5] = 0x33; now[6] = 0x44; now[7] = 0x55;
        // Partial 4B pixel at offset 8..11 (only byte 9 differs)
        now[9] = 0x99;
        // Tail byte at offset 75
        now[75] = 0x77;

        WriteOnlyWcSurface surf(77, 0x11);
        // External concurrent writes to neighbor bytes inside the SAME 16B chunk & tail!
        surf.mutateForExternalWriterTestOnly()[0] = 0xC0;
        surf.mutateForExternalWriterTestOnly()[8] = 0xC1;
        surf.mutateForExternalWriterTestOnly()[10] = 0xC2;
        surf.mutateForExternalWriterTestOnly()[74] = 0xC3;
        surf.mutateForExternalWriterTestOnly()[76] = 0xC4;

        std::vector<uint8_t> expected = surf.inspectBackingForTestOnly();
        referenceMergeDiff(expected, now, base);

        const size_t w = mergeDiffZeroWcReadSink(surf, 0, now.data(), base.data(), 77);
        CHECK(w == 6, "4B pixel + 1B partial + 1B tail = 6 bytes written");
        CHECK(surf.readCount() == 0, "partial 16B + tail performs 0 WC reads");
        CHECK(surf.write4Ops() == 1 && surf.write1Ops() == 2,
              "partial 16B emits 1x4B + 2x1B stores");
        CHECK(surf.inspectBackingForTestOnly() == expected,
              "partial 16B + tail preserves EVERY adjacent untouched byte bit-exact");
    }

    // 5. Raw pointer `mergeDiffZeroWcRead` parity on 1080x2400 BGRA (10.368 MB) partial update.
    {
        constexpr size_t kFullSize = 1080u * 2400u * 4u;
        std::vector<uint8_t> base(kFullSize, 0x2A);
        std::vector<uint8_t> now = base;
        std::vector<uint8_t> surface = base;
        // Dirty a 200x100 rect in the middle (80 KB dirty out of 10.37 MB)
        for (size_t y = 1000; y < 1100; ++y) {
            for (size_t x = 400; x < 600; ++x) {
                const size_t off = (y * 1080u + x) * 4u;
                now[off + 0] = static_cast<uint8_t>(x & 0xFF);
                now[off + 1] = static_cast<uint8_t>(y & 0xFF);
                now[off + 2] = 0xEE;
                now[off + 3] = 0xFF;
            }
        }
        const size_t w = mergeDiffZeroWcRead(surface.data(), now.data(), base.data(), kFullSize);
        CHECK(w > 0 && w <= 200u * 100u * 4u, "1080x2400 partial diff writes only changed bytes");
        CHECK(surface == now, "1080x2400 partial diff matches bit-exact");
    }

    // 6. 200-iteration randomized fuzz test across arbitrary lengths & mutation patterns.
    {
        std::mt19937 rng(0xF4308u);
        bool allOk = true;
        for (int iter = 0; iter < 200; ++iter) {
            const size_t len = (iter < 32) ? static_cast<size_t>(iter) : (1u + (rng() % 4096u));
            std::vector<uint8_t> base(len);
            std::vector<uint8_t> now(len);
            WriteOnlyWcSurface surf(len, 0);
            for (size_t i = 0; i < len; ++i) {
                base[i] = static_cast<uint8_t>(rng() & 0xFFu);
                now[i] = base[i];
                // Distinct background in surface to catch ANY accidental overwrite of unchanged bytes!
                surf.mutateForExternalWriterTestOnly()[i] = static_cast<uint8_t>(base[i] ^ 0x5Au);
            }
            const int mode = iter % 5;
            if (mode == 1) {
                // Sparse single-byte mutations
                for (size_t k = 0; k < 16 && len > 0; ++k) {
                    const size_t idx = rng() % len;
                    now[idx] = static_cast<uint8_t>(now[idx] ^ (1u + (rng() % 255u)));
                }
            } else if (mode == 2) {
                // Dense full-frame mutation
                for (size_t i = 0; i < len; ++i) {
                    now[i] = static_cast<uint8_t>(base[i] + 1u + (rng() % 254u));
                }
            } else if (mode == 3) {
                // Mixed 4B pixels & 16B runs
                for (size_t i = 0; i + 4 <= len; i += 4) {
                    if ((rng() % 3u) == 0u) {
                        for (size_t b = 0; b < 4; ++b) {
                            now[i + b] = static_cast<uint8_t>(base[i + b] ^ 0xFFu);
                        }
                    }
                }
            } else if (mode == 4) {
                // Random 50% byte flip
                for (size_t i = 0; i < len; ++i) {
                    if ((rng() & 1u) != 0u) {
                        now[i] = static_cast<uint8_t>(rng() & 0xFFu);
                    }
                }
            }

            std::vector<uint8_t> expected = surf.inspectBackingForTestOnly();
            referenceMergeDiff(expected, now, base);

            const size_t written = mergeDiffZeroWcReadSink(surf, 0, now.data(), base.data(), len);
            size_t expectedWritten = 0;
            for (size_t i = 0; i < len; ++i) {
                if (now[i] != base[i]) ++expectedWritten;
            }
            if (surf.readCount() != 0 || written != expectedWritten || surf.inspectBackingForTestOnly() != expected) {
                allOk = false;
                break;
            }
        }
        CHECK(allOk, "200-iter randomized fuzz: 0 WC reads, exact written count, bit-exact preservation");
    }
}

void testUnalignedRowBytesAndPaddingCanary() {
    struct Case {
        size_t activeRowBytes;
        size_t surfaceRowBytes;
        size_t rows;
        const char* name;
    };
    const Case cases[] = {
        {4500, 4500, 32, "1125x32 BGRA packed unaligned 4500B"},
        {4500, 4512, 32, "1125x32 BGRA 4512B stride (12B pad)"},
        {480, 493, 40, "120x40 BGRA odd prime 493B stride (13B pad)"},
        {19, 23, 17, "19x17 R8 prime stride (4B pad)"},
        {4, 16, 1, "1x1 BGRA 16B stride (12B pad)"},
    };

    for (const auto& c : cases) {
        const size_t totalSurf = c.surfaceRowBytes * c.rows;
        constexpr uint8_t kPadCanary = 0xCD;
        std::vector<uint8_t> base(totalSurf, kPadCanary);
        std::vector<uint8_t> now(c.activeRowBytes * c.rows, 0);
        WriteOnlyWcSurface surf(totalSurf, kPadCanary);

        // Initialize active pixels in base, now, and surf.
        for (size_t r = 0; r < c.rows; ++r) {
            for (size_t x = 0; x < c.activeRowBytes; ++x) {
                const uint8_t v = static_cast<uint8_t>((r * 31u + x * 7u) & 0xFFu);
                base[r * c.surfaceRowBytes + x] = v;
                now[r * c.activeRowBytes + x] = v;
                surf.mutateForExternalWriterTestOnly()[r * c.surfaceRowBytes + x] = v;
            }
        }
        // Mutate a subset of active pixels on odd rows (or row 0 if rows == 1).
        size_t expectedChanged = 0;
        for (size_t r = 0; r < c.rows; ++r) {
            if (c.rows == 1 || (r % 2 == 1)) {
                for (size_t x = 0; x < c.activeRowBytes; x += 3) {
                    now[r * c.activeRowBytes + x] ^= 0x55u;
                    expectedChanged++;
                }
            }
        }

        const RowDiffStats stats = mergeDiffRowsZeroWcReadSink(
            surf, c.surfaceRowBytes, now.data(), c.activeRowBytes, base.data(), c.surfaceRowBytes,
            c.activeRowBytes, c.rows, /*updateBaseInPlace=*/true);

        bool pixelsMatch = true;
        bool canaryIntact = true;
        const auto& backing = surf.inspectBackingForTestOnly();
        for (size_t r = 0; r < c.rows; ++r) {
            for (size_t x = 0; x < c.activeRowBytes; ++x) {
                if (backing[r * c.surfaceRowBytes + x] != now[r * c.activeRowBytes + x] ||
                    base[r * c.surfaceRowBytes + x] != now[r * c.activeRowBytes + x]) {
                    pixelsMatch = false;
                }
            }
            for (size_t x = c.activeRowBytes; x < c.surfaceRowBytes; ++x) {
                if (backing[r * c.surfaceRowBytes + x] != kPadCanary ||
                    base[r * c.surfaceRowBytes + x] != kPadCanary) {
                    canaryIntact = false;
                }
            }
        }
        CHECK(surf.readCount() == 0, c.name);
        CHECK(stats.bytesWritten == expectedChanged, c.name);
        CHECK(pixelsMatch && canaryIntact, c.name);
    }
}

void testPointerDedupRing() {
    WriteBackDedupRing<64> ring;

    int texObjA = 1, texObjAView1 = 2, texObjAView2 = 3, texObjAWrapped = 4;
    int coreTexA = 10, coreTexA2 = 11;
    int surfA = 100, surfB = 200;

    // 10 duplicate passes on the same CB targeting the same shadow surface (same obj, views, same surface+plane):
    // Pass 1: original texture
    CHECK(ring.insert(&texObjA, &coreTexA, &surfA, 0, 1) == DedupInsertResult::kInserted,
          "pass 1 inserts entry");
    // Passes 2..4: exact same texObj
    for (uint64_t g = 2; g <= 4; ++g) {
        CHECK(ring.insert(&texObjA, &coreTexA, &surfA, 0, g) == DedupInsertResult::kDuplicateSkipped,
              "same texObj deduplicated");
    }
    // Passes 5..7: texture views with distinct ObjC wrappers but same underlying coreTexture
    CHECK(ring.insert(&texObjAView1, &coreTexA, &surfA, 0, 5) == DedupInsertResult::kDuplicateSkipped,
          "view 1 sharing coreTexture deduplicated");
    CHECK(ring.insert(&texObjAView2, &coreTexA, &surfA, 0, 6) == DedupInsertResult::kDuplicateSkipped,
          "view 2 sharing coreTexture deduplicated");
    CHECK(ring.insert(&texObjAView1, &coreTexA, &surfA, 0, 7) == DedupInsertResult::kDuplicateSkipped,
          "view 1 repeat deduplicated");
    // Passes 8..10: another wrapper over the exact same (IOSurfaceRef, plane 0) -> updates latest writer
    CHECK(ring.insert(&texObjAWrapped, &coreTexA2, &surfA, 0, 8) == DedupInsertResult::kUpdatedExisting,
          "same (surface, plane) updates existing slot");
    CHECK(ring.insert(&texObjAWrapped, &coreTexA2, &surfA, 0, 9) == DedupInsertResult::kDuplicateSkipped,
          "repeat of updated wrapper deduplicated");
    CHECK(ring.insert(&texObjAWrapped, &coreTexA2, &surfA, 0, 10) == DedupInsertResult::kDuplicateSkipped,
          "10th duplicate pass deduplicated");

    CHECK(ring.size() == 1, "10 duplicate passes collapse to exactly 1 writeback");
    CHECK(ring.dedupSkips() == 9, "9 duplicate passes skipped");
    CHECK(ring[0].texObj == &texObjAWrapped && ring[0].coreTexture == &coreTexA2 && ring[0].expectedGen == 10,
          "deduped entry retains latest writer and max expectedGen=10");

    // Same IOSurfaceRef but plane 1 (chroma plane of NV12/420f) MUST NOT collapse into plane 0!
    int texObjAPlane1 = 5, coreTexAPlane1 = 12;
    CHECK(ring.insert(&texObjAPlane1, &coreTexAPlane1, &surfA, 1, 11) == DedupInsertResult::kInserted,
          "plane 1 of same IOSurface kept distinct from plane 0");
    CHECK(ring.size() == 2, "two distinct planes produce 2 writebacks");

    // Distinct IOSurface B -> inserted
    int texObjB = 6, coreTexB = 13;
    CHECK(ring.insert(&texObjB, &coreTexB, &surfB, 0, 12) == DedupInsertResult::kInserted,
          "distinct IOSurface B inserted");
    CHECK(ring.size() == 3, "size is 3");

    // Capacity saturation & overflow check
    ring.clear();
    int dummyObjs[70];
    int dummyCores[70];
    int dummySurfs[70];
    for (int i = 0; i < 64; ++i) {
        CHECK(ring.insert(&dummyObjs[i], &dummyCores[i], &dummySurfs[i], 0, static_cast<uint64_t>(i + 1)) ==
                  DedupInsertResult::kInserted,
              "fill ring slot up to capacity 64");
    }
    CHECK(ring.size() == 64, "ring at exact capacity 64");
    CHECK(ring.insert(&dummyObjs[64], &dummyCores[64], &dummySurfs[64], 0, 65) == DedupInsertResult::kOverflow,
          "65th distinct texture reports kOverflow cleanly");
    CHECK(ring.insert(&dummyObjs[0], &dummyCores[0], &dummySurfs[0], 0, 99) == DedupInsertResult::kDuplicateSkipped,
          "duplicate of existing slot still deduplicated even when ring is full");
    CHECK(ring[0].expectedGen == 99, "full ring duplicate still updates expectedGen");
}

void testDirtyTrackerAndPipelinedCBs() {
    ShadowDirtyTracker tracker{};
    CHECK(!tracker.isDirty(), "fresh tracker is clean");
    CHECK(!tracker.needsWriteback(), "fresh tracker does not need writeback");

    // Pipelined CB1 & CB2 both encoded before CB1 finishes!
    const uint64_t gen1 = tracker.markDirty();
    const uint64_t gen2 = tracker.markDirty();
    CHECK(gen1 == 1 && gen2 == 2, "monotonic writeGen increments");
    CHECK(tracker.needsWriteback(gen1), "CB1 needs writeback");
    CHECK(tracker.needsWriteback(gen2), "CB2 needs writeback");

    // CB1 finishes and flushes gen1
    tracker.onWrittenBack(gen1, 0x1234ull, /*usedDiff=*/true, /*hasBase=*/true);
    CHECK(!tracker.needsWriteback(gen1), "CB1 gen1 is now flushed");
    CHECK(tracker.needsWriteback(gen2), "CB2 gen2 STILL needs writeback (no lost frame!)");
    CHECK(tracker.isDirty(), "tracker remains dirty until CB2 flushes");

    // CB2 finishes and flushes gen2
    tracker.onSkippedUnchangedContent(gen2, 0x1234ull);
    CHECK(!tracker.needsWriteback(gen2), "CB2 gen2 is now flushed");
    CHECK(!tracker.isDirty(), "tracker is clean after all CBs flushed");
    CHECK(tracker.diffWriteCount == 1 && tracker.skipUnchangedHashCount == 1, "telemetry counters accurate");
}

void testStreamingReadWcRect() {
    // 1. Packed contiguous rect (dstRowBytes == srcPitch == activeRowBytes)
    {
        constexpr uint32_t kRows = 48;
        constexpr uint64_t kRowBytes = 256;
        std::vector<uint8_t> src(kRows * kRowBytes);
        std::vector<uint8_t> dst(kRows * kRowBytes, 0);
        for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<uint8_t>((i * 17u + 3u) & 0xFFu);
        readWcRectStreaming(dst.data(), kRowBytes, src.data(), kRowBytes, kRowBytes, kRows);
        CHECK(dst == src, "readWcRectStreaming packed contiguous bit-exact");
    }

    // 2. Strided rect with unaligned source offset (+7) and unaligned dstRowBytes (480) vs GPU 512 pitch
    {
        constexpr uint32_t kRows = 35;
        constexpr uint64_t kActive = 480;
        constexpr uint64_t kSrcPitch = 512;
        constexpr uint64_t kDstRow = 492;
        std::vector<uint8_t> srcBuf(kRows * kSrcPitch + 16, 0);
        const uint8_t* unalignedSrc = srcBuf.data() + 7;
        for (uint32_t r = 0; r < kRows; ++r) {
            for (uint64_t x = 0; x < kActive; ++x) {
                srcBuf[7 + r * kSrcPitch + x] = static_cast<uint8_t>((r * 53u + x * 11u) & 0xFFu);
            }
        }
        std::vector<uint8_t> dst(kRows * kDstRow, 0xEE);
        readWcRectStreaming(dst.data(), kDstRow, unalignedSrc, kSrcPitch, kActive, kRows);

        bool ok = true;
        for (uint32_t r = 0; r < kRows; ++r) {
            for (uint64_t x = 0; x < kActive; ++x) {
                if (dst[r * kDstRow + x] != unalignedSrc[r * kSrcPitch + x]) ok = false;
            }
            for (uint64_t x = kActive; x < kDstRow; ++x) {
                if (dst[r * kDstRow + x] != 0xEE) ok = false;
            }
        }
        CHECK(ok, "readWcRectStreaming unaligned strided bit-exact with intact dst padding");
    }
}

void testEndToEndFastWriteBackPipeline() {
    constexpr size_t kActiveRow = 4500;   // 1125 px * 4B BGRA (unaligned to 64B!)
    constexpr size_t kSurfRow = 4512;     // 12B row padding
    constexpr size_t kRows = 48;          // 216 KB total -> exercises multiple 32 KB L1 strips!
    constexpr uint8_t kPadCanary = 0xA5;

    std::vector<uint8_t> gpuTex(kActiveRow * kRows, 0x20);
    std::vector<uint8_t> shadowBase(kSurfRow * kRows, kPadCanary);
    std::vector<uint8_t> stripScratch(32768u, 0);
    WriteOnlyWcSurface wcSurf(kSurfRow * kRows, kPadCanary);
    ShadowDirtyTracker tracker{};

    int lockCalls = 0;
    int unlockCalls = 0;
    int readStripCalls = 0;

    auto readStrip = [&](size_t r0, size_t cnt, uint8_t* dst) -> bool {
        ++readStripCalls;
        readWcRectStreaming(dst, kActiveRow, gpuTex.data() + r0 * kActiveRow, kActiveRow, kActiveRow,
                            static_cast<uint32_t>(cnt));
        return true;
    };
    auto lockSurf = [&]() -> bool {
        ++lockCalls;
        return true;
    };
    auto unlockSurf = [&]() { ++unlockCalls; };

    // Stage 0: Clean texture -> skipped in O(1), 0 strip reads, 0 locks, 0 WC reads/writes.
    {
        const auto res = executeFastWriteBack(tracker, 0, /*fullRT=*/false, /*seedCurrent=*/true, kActiveRow, kRows,
                                              kSurfRow, shadowBase.data(), shadowBase.size(), stripScratch.data(),
                                              stripScratch.size(), wcSurf, readStrip, lockSurf, unlockSurf);
        CHECK(res.skippedClean, "stage 0: clean texture skipped immediately");
        CHECK(readStripCalls == 0 && lockCalls == 0 && wcSurf.readCount() == 0 && wcSurf.bytesWritten() == 0,
              "stage 0: 0 GPU reads, 0 locks, 0 WC reads/writes");
    }

    // Stage 1: First writeback (!baseValid) -> writes all active rows, populates shadowBase, 0 WC reads!
    {
        for (size_t r = 0; r < kRows; ++r) {
            for (size_t x = 0; x < kActiveRow; ++x) {
                gpuTex[r * kActiveRow + x] = static_cast<uint8_t>((r + x) & 0xFFu);
            }
        }
        const uint64_t g1 = tracker.markDirty();
        const auto res = executeFastWriteBack(tracker, g1, /*fullRT=*/false, /*seedCurrent=*/true, kActiveRow, kRows,
                                              kSurfRow, shadowBase.data(), shadowBase.size(), stripScratch.data(),
                                              stripScratch.size(), wcSurf, readStrip, lockSurf, unlockSurf);
        CHECK(!res.skippedClean && !res.skippedUnchanged && res.surfaceLocked && !res.usedDiff,
              "stage 1: first writeback writes active rows and locks once");
        CHECK(res.stripsRead > 1, "stage 1: 216 KB surface streams in multiple <=32 KB L1 strips");
        CHECK(lockCalls == 1 && unlockCalls == 1, "stage 1: balanced single lock/unlock");
        CHECK(wcSurf.readCount() == 0, "stage 1: ZERO WC reads");
        CHECK(res.bytesWritten == kActiveRow * kRows, "stage 1: exact active bytes written");
        CHECK(tracker.baseValid && tracker.hashValid, "stage 1: baseValid & hashValid established");
    }

    // Stage 2: GPU re-rendered identical pixels -> 0 IOSurfaceLock, 0 WC writes, 0 WC reads!
    {
        wcSurf.resetStats();
        lockCalls = unlockCalls = readStripCalls = 0;
        const uint64_t g2 = tracker.markDirty();
        const auto res = executeFastWriteBack(tracker, g2, /*fullRT=*/true, /*seedCurrent=*/true, kActiveRow, kRows,
                                              kSurfRow, shadowBase.data(), shadowBase.size(), stripScratch.data(),
                                              stripScratch.size(), wcSurf, readStrip, lockSurf, unlockSurf);
        CHECK(res.skippedUnchanged && !res.surfaceLocked,
              "stage 2: unchanged frame skips IOSurfaceLock completely");
        CHECK(lockCalls == 0 && unlockCalls == 0, "stage 2: 0 locks/unlocks");
        CHECK(wcSurf.readCount() == 0 && wcSurf.bytesWritten() == 0, "stage 2: 0 WC reads and 0 WC writes");
        CHECK(res.contentHash == tracker.lastHash, "stage 2: 64-bit hash matches cached hash");
    }

    // Stage 3: Single 4-byte pixel modified on row 17 -> lazy lock once, 4 bytes written, 0 WC reads, padding intact!
    {
        wcSurf.resetStats();
        lockCalls = unlockCalls = readStripCalls = 0;
        const size_t pxOff = 17u * kActiveRow + 100u;
        gpuTex[pxOff + 0] ^= 0xFFu;
        gpuTex[pxOff + 1] ^= 0xFFu;
        gpuTex[pxOff + 2] ^= 0xFFu;
        gpuTex[pxOff + 3] ^= 0xFFu;

        const uint64_t prevHash = tracker.lastHash;
        const uint64_t g3 = tracker.markDirty();
        const auto res = executeFastWriteBack(tracker, g3, /*fullRT=*/true, /*seedCurrent=*/true, kActiveRow, kRows,
                                              kSurfRow, shadowBase.data(), shadowBase.size(), stripScratch.data(),
                                              stripScratch.size(), wcSurf, readStrip, lockSurf, unlockSurf);
        CHECK(res.surfaceLocked && res.usedDiff && res.rowsChanged == 1 && res.bytesWritten == 4,
              "stage 3: single 4B pixel diff writes only 4 bytes on 1 row");
        CHECK(res.contentHash != prevHash, "stage 3: 64-bit content hash detects 4-byte change");
        CHECK(lockCalls == 1 && unlockCalls == 1, "stage 3: lazy single lock/unlock");
        CHECK(wcSurf.readCount() == 0 && wcSurf.write4Ops() == 1, "stage 3: 0 WC reads, 1x4B write");

        bool padOk = true;
        const auto& backing = wcSurf.inspectBackingForTestOnly();
        for (size_t r = 0; r < kRows; ++r) {
            for (size_t x = kActiveRow; x < kSurfRow; ++x) {
                if (backing[r * kSurfRow + x] != kPadCanary) padOk = false;
            }
        }
        CHECK(padOk, "stage 3: row padding canary intact");
    }

    // Stage 4: fullRT with external seed change (seedCurrent=false) -> full active-row overwrite, 0 WC reads!
    {
        wcSurf.resetStats();
        lockCalls = unlockCalls = readStripCalls = 0;
        // External process overwrote WC surface with 0xEE while GPU rendered fullRT matching old shadowBase
        for (size_t r = 0; r < kRows; ++r) {
            for (size_t x = 0; x < kActiveRow; ++x) {
                wcSurf.mutateForExternalWriterTestOnly()[r * kSurfRow + x] = 0xEE;
            }
        }
        const uint64_t g4 = tracker.markDirty();
        const auto res = executeFastWriteBack(tracker, g4, /*fullRT=*/true, /*seedCurrent=*/false, kActiveRow, kRows,
                                              kSurfRow, shadowBase.data(), shadowBase.size(), stripScratch.data(),
                                              stripScratch.size(), wcSurf, readStrip, lockSurf, unlockSurf);
        CHECK(res.surfaceLocked && !res.usedDiff && res.bytesWritten == kActiveRow * kRows,
              "stage 4: fullRT with stale seed overwrites all active rows");
        CHECK(wcSurf.readCount() == 0, "stage 4: ZERO WC reads even on fullRT seed-changed overwrite");

        bool match = true;
        const auto& backing = wcSurf.inspectBackingForTestOnly();
        for (size_t r = 0; r < kRows; ++r) {
            if (std::memcmp(backing.data() + r * kSurfRow, gpuTex.data() + r * kActiveRow, kActiveRow) != 0) {
                match = false;
            }
        }
        CHECK(match, "stage 4: WC surface matches fullRT GPU texture bit-exact");
    }
}

}  // namespace

int main() {
    testBootArgGate();
    testZeroWcReadDiffAllBranches();
    testUnalignedRowBytesAndPaddingCanary();
    testPointerDedupRing();
    testDirtyTrackerAndPipelinedCBs();
    testStreamingReadWcRect();
    testEndToEndFastWriteBackPipeline();

    std::printf("F43-08 Metal shadow writeback tests: %d PASS, %d FAIL\n", gPass, gFail);
    return (gFail == 0) ? 0 : 1;
}

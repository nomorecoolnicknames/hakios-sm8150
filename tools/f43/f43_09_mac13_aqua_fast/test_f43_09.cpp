// test_f43_09.cpp -- ASan+UBSan C++17 host unit tests for Round F43-09 (macOS 13.4 Aqua Fast Boot).
//
// Compile & run:
//   g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g -pthread test_f43_09.cpp -o test_f43_09 && ./test_f43_09
//
// SPDX-License-Identifier: MIT

#include "vayu_mac13_f43_cpufreq_logic.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <list>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

int gChecks = 0;
int gFailures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        gChecks++;                                                                                 \
        if (!(cond)) {                                                                             \
            gFailures++;                                                                           \
            std::fprintf(stderr, "[FAIL] line %d: %s (%s)\n", __LINE__, (msg), #cond);             \
        }                                                                                          \
    } while (0)

// Realistic SM8150 (Snapdragon 855+/860, POCO X3 Pro vayu) OSM LUTs (ascending row index = ascending MHz)
static const vayu_f43_osm_row kSilverTable[] = {
    {0, 300000, 600, 4},   {1, 576000, 620, 4},   {2, 748800, 640, 4},
    {3, 998400, 668, 4},   {4, 1209600, 700, 4},  {5, 1324800, 720, 4},
    {6, 1516800, 760, 4},  {7, 1612800, 788, 4},  {8, 1708800, 820, 4},
    {9, 1785600, 860, 4},
};

static const vayu_f43_osm_row kGoldTable[] = {
    {0, 710400, 620, 3},   {1, 825600, 636, 3},   {2, 1056000, 664, 3},
    {3, 1286400, 700, 3},  {4, 1401600, 720, 3},  {5, 1555200, 756, 3},
    {6, 1785600, 800, 3},  {7, 2016000, 860, 3},  {8, 2227200, 912, 3},
    {9, 2419200, 960, 3},
};

static const vayu_f43_osm_row kPrimeTable[] = {
    {0, 825600, 636, 1},   {1, 1056000, 668, 0},  {2, 1286400, 700, 0},
    {3, 1555200, 756, 0},  {4, 1843200, 820, 0},  {5, 2131200, 892, 0},
    {6, 2419200, 960, 0},  {7, 2649600, 1020, 0}, {8, 2841600, 1080, 0},
    {9, 2956800, 1120, 1},  // single-core turbo row (excluded when turbo=false)
};

void testOsmLadderDirection() {
    vayu_f43_domain silver{}, gold{}, primeNoTurbo{}, primeTurbo{};
    CHECK(vayu_f43_build_domain(kSilverTable, 10, false, &silver), "build Silver domain");
    CHECK(vayu_f43_build_domain(kGoldTable, 10, false, &gold), "build Gold domain");
    CHECK(vayu_f43_build_domain(kPrimeTable, 10, false, &primeNoTurbo), "build Prime domain (no turbo)");
    CHECK(vayu_f43_build_domain(kPrimeTable, 10, true, &primeTurbo), "build Prime domain (turbo)");

    // Verify strictly descending ladder_khz[] (step 0 = FASTEST, step steps-1 = SLOWEST)
    for (uint32_t i = 1; i < silver.steps; i++) {
        CHECK(silver.ladder_khz[i - 1] > silver.ladder_khz[i], "Silver ladder_khz strictly descending");
        CHECK(silver.ladder_row[i - 1] > silver.ladder_row[i], "Silver OSM hardware row descending as ladder slows");
    }
    CHECK(silver.ladder_khz[0] == 1785600u && silver.ladder_row[0] == 9u, "Silver step 0 == top row 9 (1785.6 MHz)");
    CHECK(silver.ladder_khz[silver.steps - 1] == 300000u && silver.ladder_row[silver.steps - 1] == 0u,
          "Silver last step == slowest row 0 (300 MHz)");

    CHECK(gold.ladder_khz[0] == 2419200u && gold.ladder_row[0] == 9u, "Gold step 0 == top row 9 (2419.2 MHz)");
    CHECK(gold.ladder_khz[gold.steps - 1] == 710400u && gold.ladder_row[gold.steps - 1] == 0u,
          "Gold last step == slowest row 0 (710.4 MHz)");

    // Single-core turbo filtering on Prime
    CHECK(primeNoTurbo.ladder_khz[0] == 2841600u && primeNoTurbo.ladder_row[0] == 8u,
          "Prime no-turbo top == row 8 (2841.6 MHz)");
    CHECK(primeTurbo.ladder_khz[0] == 2956800u && primeTurbo.ladder_row[0] == 9u,
          "Prime turbo top == row 9 (2956.8 MHz)");

    // Verify scrambled & duplicated raw OSM table still builds identical descending ladder
    const vayu_f43_osm_row scrambled[] = {
        {3, 1516800, 760, 4},
        {0, 300000, 600, 4},
        {5, 1785600, 860, 4},
        {2, 998400, 668, 4},
        {4, 1516800, 760, 4},  // duplicate freq
        {1, 576000, 620, 4},
    };
    vayu_f43_domain sc{};
    CHECK(vayu_f43_build_domain(scrambled, 6, false, &sc), "build scrambled domain");
    CHECK(sc.steps == 5u, "duplicate frequency collapsed to 5 steps");
    CHECK(sc.ladder_khz[0] == 1785600u && sc.ladder_khz[1] == 1516800u && sc.ladder_khz[4] == 300000u,
          "scrambled table sorted strictly descending");

    // Verify ladder_step_for direction: higher requested kHz => smaller step index (faster!)
    const uint32_t s_1500 = vayu_f43_ladder_step_for(&silver, 1500000u);
    const uint32_t s_600 = vayu_f43_ladder_step_for(&silver, 600000u);
    const uint32_t s_over = vayu_f43_ladder_step_for(&silver, 2500000u);
    CHECK(s_1500 < s_600, "1500 MHz step index < 600 MHz step index (smaller step == faster)");
    CHECK(silver.ladder_khz[s_1500] == 1516800u && silver.ladder_row[s_1500] == 6u,
          "Silver ladder_step_for(1500 MHz) picks 1516.8 MHz (row 6)");
    CHECK(s_over == 0u && silver.ladder_khz[s_over] == 1785600u,
          "Requested floor above cluster max clamps cleanly to step 0 (top)");

    const uint32_t g_1500 = vayu_f43_ladder_step_for(&gold, 1500000u);
    CHECK(gold.ladder_khz[g_1500] == 1555200u && gold.ladder_row[g_1500] == 5u,
          "Gold ladder_step_for(1500 MHz) picks 1555.2 MHz (row 5)");
}

void testBusyFloorClampAndSafety() {
    // Boot-arg parsing & clamping
    CHECK(vayu_f43_parse_busy_floor_khz(0u) == 0u, "busy_floor=0 stays disabled (default-off)");
    CHECK(vayu_f43_parse_busy_floor_khz(150u) == 300000u, "busy_floor < 300 clamps to 300 MHz");
    CHECK(vayu_f43_parse_busy_floor_khz(1500u) == 1500000u, "busy_floor=1500 -> 1500000 kHz");
    CHECK(vayu_f43_parse_busy_floor_khz(9999u) == 3000000u, "busy_floor > 3000 clamps to 3000 MHz");

    vayu_f43_domain silver{}, gold{}, prime{};
    CHECK(vayu_f43_build_domain(kSilverTable, 10, false, &silver), "Silver ready");
    CHECK(vayu_f43_build_domain(kGoldTable, 10, false, &gold), "Gold ready");
    CHECK(vayu_f43_build_domain(kPrimeTable, 10, false, &prime), "Prime ready");

    // 1. Reproduce the cold WindowServer stall when busy_floor == 0 and display_frames == 0:
    //    Core starts idle (300 MHz Silver / 710 MHz Gold), WindowServer compiles shaders at 65% busy.
    vayu_f43_gov_cfg cfgOff{};
    cfgOff.prop = true;
    cfgOff.head = 125u;
    cfgOff.up = 1u;
    cfgOff.down = 3u;
    cfgOff.dwell_ms = 300u;
    cfgOff.boost_pct = 100u;
    cfgOff.ui_floor = 1u;
    cfgOff.ui_floor_ms = 200u;
    cfgOff.busy_floor_khz = 0u;  // OFF

    vayu_f43_gov_sample_in coldIn{};
    coldIn.now_step = silver.steps - 1u;  // idle 300 MHz
    coldIn.prev_share_x10 = 100u;         // was 10%
    coldIn.most_pct = 65u;                // cold WindowServer shader compile
    coldIn.now_ns = 10000000000ULL;
    coldIn.display_frames = 0u;           // ZERO frames presented yet!

    vayu_f43_gov_sample_out outOff{};
    CHECK(vayu_f43_prop_sample_want(&silver, &cfgOff, &coldIn, &outOff), "sample with busy_floor=0");
    CHECK(!outOff.ui_floor_applied, "ui_floor does NOT fire when display_frames == 0");
    CHECK(!outOff.busy_floor_applied, "busy_floor off does not fire");
    CHECK(outOff.want_khz == 300000u, "without busy_floor, Silver stays stuck at 300 MHz during 65% cold compile");

    // 2. Now enable cpufreq_busy_floor=1500 with display_frames == 0!
    vayu_f43_gov_cfg cfgOn = cfgOff;
    cfgOn.busy_floor_khz = vayu_f43_parse_busy_floor_khz(1500u);

    vayu_f43_gov_sample_out outSilver{}, outGold{}, outPrime{};
    CHECK(vayu_f43_prop_sample_want(&silver, &cfgOn, &coldIn, &outSilver), "Silver busy_floor=1500");
    CHECK(outSilver.busy_floor_applied, "Silver busy_floor applied with display_frames==0");
    CHECK(outSilver.want_step < outSilver.raw_want_step, "Silver want_step moved toward 0 (faster!)");
    CHECK(outSilver.want_khz >= 1500000u && outSilver.want_khz == 1516800u, "Silver jumps to 1516.8 MHz");

    coldIn.now_step = gold.steps - 1u;
    CHECK(vayu_f43_prop_sample_want(&gold, &cfgOn, &coldIn, &outGold), "Gold busy_floor=1500");
    CHECK(outGold.busy_floor_applied, "Gold busy_floor applied with display_frames==0");
    CHECK(outGold.want_khz == 1555200u, "Gold jumps from 710.4 MHz to 1555.2 MHz");

    coldIn.now_step = prime.steps - 1u;
    CHECK(vayu_f43_prop_sample_want(&prime, &cfgOn, &coldIn, &outPrime), "Prime busy_floor=1500");
    CHECK(outPrime.busy_floor_applied, "Prime busy_floor applied with display_frames==0");
    CHECK(outPrime.want_khz == 1555200u, "Prime jumps from 1056 MHz to 1555.2 MHz");

    // 3. Exact boundary most == 50 triggers, most == 49 does NOT trigger
    coldIn.now_step = gold.steps - 1u;
    coldIn.most_pct = 50u;
    vayu_f43_gov_sample_out out50{}, out49{};
    CHECK(vayu_f43_prop_sample_want(&gold, &cfgOn, &coldIn, &out50), "most=50");
    CHECK(out50.busy_floor_applied && out50.want_khz == 1555200u, "most=50 triggers busy_floor");

    coldIn.most_pct = 49u;
    CHECK(vayu_f43_prop_sample_want(&gold, &cfgOn, &coldIn, &out49), "most=49");
    CHECK(!out49.busy_floor_applied && out49.want_khz == 710400u, "most=49 stays idle (no unnecessary power burn)");

    // 4. Busy floor MUST NEVER slow down a cluster that already wants a FASTER clock!
    vayu_f43_gov_sample_in fastIn{};
    fastIn.now_step = 0u;  // already at 2419.2 MHz
    fastIn.prev_share_x10 = 950u;
    fastIn.most_pct = 95u;
    fastIn.now_ns = 12000000000ULL;
    fastIn.display_frames = 0u;
    vayu_f43_gov_sample_out outFast{};
    CHECK(vayu_f43_prop_sample_want(&gold, &cfgOn, &fastIn, &outFast), "fast cluster check");
    CHECK(!outFast.busy_floor_applied && outFast.want_step == 0u && outFast.want_khz == 2419200u,
          "busy_floor never drags 2419 MHz down to 1555 MHz");

    // 5. Thermal / SDP / screen-off safety cap ALWAYS wins in wanted_row()!
    uint32_t effKhz = 0;
    const uint32_t rowNorm = vayu_f43_wanted_row(&gold, true, outGold.want_step, 0u, false, false, &effKhz);
    CHECK(rowNorm == 5u && effKhz == 1555200u, "normal thermal level 0 allows 1555.2 MHz busy_floor");

    const uint32_t rowHot2 = vayu_f43_wanted_row(&gold, true, outGold.want_step, 2u, false, false, &effKhz);
    CHECK(rowHot2 == gold.row[2] && effKhz == 710400u, "thermal level 2 (85 C) strictly overrides busy_floor");

    const uint32_t rowSdp = vayu_f43_wanted_row(&gold, true, outGold.want_step, 0u, true, false, &effKhz);
    CHECK(rowSdp == gold.row[2] && effKhz == 710400u, "SDP hold strictly overrides busy_floor");

    const uint32_t rowScr = vayu_f43_wanted_row(&gold, true, outGold.want_step, 0u, false, true, &effKhz);
    CHECK(rowScr == gold.row[2] && effKhz == 710400u, "screen_hold strictly overrides busy_floor");

    // 6. cpufreq_touch_boost_fix=1 timing check (1200 ms == 23,040,000 ticks at 19.2 MHz, not 1.2e9 ticks = 62.5 s)
    const uint64_t fixedTicks = vayu_f43_touch_boost_hold_ticks(1200u, true);
    const uint64_t buggyTicks = vayu_f43_touch_boost_hold_ticks(1200u, false);
    CHECK(fixedTicks == 23040000ULL, "touch_boost_fix=1: 1200 ms == 23.04M 19.2MHz ticks (1.2 s)");
    CHECK(buggyTicks == 1200000000ULL && buggyTicks / fixedTicks == 52ULL,
          "legacy boost_fix=0 was ~52x too long (62.5 s)");
}

// --- Mirror of F43-09 compiler.cpp non-blocking L1 (256) + L2 stat() + atomic unique-tmp cache ---

struct MockStage {
    struct KernelView {
        const uint32_t* words = nullptr;
        uint32_t numWords = 0;
        const uint32_t* immediates = nullptr;
        uint32_t numImmediates = 0;
        const char* name = "";
    } k;
    std::vector<uint32_t> words;
    std::vector<uint32_t> immediates;
    std::string name;
};

std::unique_ptr<MockStage> cloneMockStage(const MockStage& src) {
    auto out = std::make_unique<MockStage>(src);
    out->k.words = out->words.empty() ? nullptr : out->words.data();
    out->k.numWords = uint32_t(out->words.size());
    out->k.immediates = out->immediates.empty() ? nullptr : out->immediates.data();
    out->k.numImmediates = uint32_t(out->immediates.size());
    out->k.name = out->name.c_str();
    return out;
}

template <typename T>
class ShaderL1CacheF43 {
public:
    explicit ShaderL1CacheF43(size_t capacity = 256u) : capacity_(capacity == 0 ? 1 : capacity) {}

    std::shared_ptr<const T> get(const std::string& key) {
        std::lock_guard<std::mutex> g(lock_);
        auto it = map_.find(key);
        if (it == map_.end()) return nullptr;
        lru_.splice(lru_.begin(), lru_, it->second.lruIt);
        return it->second.value;
    }

    void put(const std::string& key, std::shared_ptr<const T> value) {
        if (key.empty() || value == nullptr) return;
        std::lock_guard<std::mutex> g(lock_);
        auto it = map_.find(key);
        if (it != map_.end()) {
            it->second.value = std::move(value);
            lru_.splice(lru_.begin(), lru_, it->second.lruIt);
            return;
        }
        while (map_.size() >= capacity_) {
            const std::string& victim = lru_.back();
            map_.erase(victim);
            lru_.pop_back();
        }
        lru_.push_front(key);
        map_.emplace(key, Node{std::move(value), lru_.begin()});
    }

    size_t size() const {
        std::lock_guard<std::mutex> g(lock_);
        return map_.size();
    }

    void clear() {
        std::lock_guard<std::mutex> g(lock_);
        map_.clear();
        lru_.clear();
    }

private:
    struct Node {
        std::shared_ptr<const T> value;
        std::list<std::string>::iterator lruIt;
    };
    mutable std::mutex lock_;
    size_t capacity_;
    std::list<std::string> lru_;
    std::unordered_map<std::string, Node> map_;
};

struct MemCacheStamp {
    dev_t dev = 0;
    ino_t ino = 0;
    off_t size = 0;
    time_t mtimeSec = 0;
    long mtimeNsec = 0;
    bool operator==(const MemCacheStamp& o) const {
        return dev == o.dev && ino == o.ino && size == o.size &&
               mtimeSec == o.mtimeSec && mtimeNsec == o.mtimeNsec;
    }
};

struct MemCacheEntry {
    MemCacheStamp stamp;
    std::shared_ptr<const std::string> bytes;
};

static std::atomic<uint64_t> gTmpSeq{0};

bool cacheStatStamp(const std::string& path, MemCacheStamp* out) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    out->dev = st.st_dev;
    out->ino = st.st_ino;
    out->size = st.st_size;
    out->mtimeSec = st.st_mtim.tv_sec;
    out->mtimeNsec = st.st_mtim.tv_nsec;
    return true;
}

bool cacheWriteAtomic(const std::string& path, const std::string& bytes) {
    const uint64_t seq = gTmpSeq.fetch_add(1, std::memory_order_relaxed);
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    const size_t tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
    char suffix[96];
    std::snprintf(suffix, sizeof(suffix), ".tmp.%lu.%zx.%llu", pid, tid, static_cast<unsigned long long>(seq));
    const std::string tmp = path + suffix;
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, 0644);
    if (fd < 0) return false;
    const char* p = bytes.data();
    size_t left = bytes.size();
    bool ok = true;
    while (left > 0) {
        const ssize_t n = ::write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        p += size_t(n);
        left -= size_t(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (ok && ::fchmod(fd, 0644) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::string serializeMock(const MockStage& s) {
    std::string out;
    const uint32_t magic = 0x53434D48u;
    const uint32_t nw = uint32_t(s.words.size());
    const uint32_t nl = uint32_t(s.name.size());
    out.append(reinterpret_cast<const char*>(&magic), 4);
    out.append(reinterpret_cast<const char*>(&nw), 4);
    out.append(reinterpret_cast<const char*>(s.words.data()), nw * 4);
    out.append(reinterpret_cast<const char*>(&nl), 4);
    out.append(s.name.data(), nl);
    return out;
}

std::unique_ptr<MockStage> deserializeMock(const std::string& bytes) {
    if (bytes.size() < 12) return nullptr;
    size_t off = 0;
    auto rdU32 = [&](uint32_t& v) -> bool {
        if (off + 4 > bytes.size()) return false;
        std::memcpy(&v, bytes.data() + off, 4);
        off += 4;
        return true;
    };
    uint32_t magic = 0, nw = 0, nl = 0;
    if (!rdU32(magic) || magic != 0x53434D48u) return nullptr;
    if (!rdU32(nw) || (bytes.size() - off) / 4 < nw) return nullptr;
    auto s = std::make_unique<MockStage>();
    s->words.resize(nw);
    std::memcpy(s->words.data(), bytes.data() + off, nw * 4);
    off += nw * 4;
    if (!rdU32(nl) || bytes.size() - off != nl) return nullptr;
    s->name.assign(bytes.data() + off, nl);
    s->k.words = s->words.empty() ? nullptr : s->words.data();
    s->k.numWords = nw;
    s->k.name = s->name.c_str();
    return s;
}

class MockMetalCompiler {
public:
    explicit MockMetalCompiler(std::string cacheDir) : cacheDir_(std::move(cacheDir)) {}

    std::unique_ptr<MockStage> compileStage(const std::string& key, int compileDelayMs = 0) {
        // 1. Lock-free L1 RAM lookup BEFORE gCompilerLock
        if (auto hit = l1_.get(key)) {
            l1Hits_++;
            return cloneMockStage(*hit);
        }
        const std::string path = cacheDir_ + "/" + key + ".stage";
        // 2. Lock-free L2 stat()-validated RAM/disk lookup BEFORE gCompilerLock
        if (auto s = l2Load(path)) {
            l1_.put(key, std::shared_ptr<const MockStage>(cloneMockStage(*s)));
            l2Hits_++;
            return s;
        }
        // 3. Acquire gCompilerLock only for genuine misses
        std::lock_guard<std::mutex> g(compilerLock_);
        // 4. Double-check L1 + L2 after acquiring gCompilerLock
        if (auto hit = l1_.get(key)) {
            l1Hits_++;
            return cloneMockStage(*hit);
        }
        if (auto s = l2Load(path)) {
            l1_.put(key, std::shared_ptr<const MockStage>(cloneMockStage(*s)));
            l2Hits_++;
            return s;
        }
        misses_++;
        if (compileDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(compileDelayMs));
        }
        auto s = std::make_unique<MockStage>();
        s->name = key;
        s->words = {0x11110001u, 0x22220002u, uint32_t(key.size()), 0x44440004u};
        s->immediates = {0xABCD1234u};
        s->k.words = s->words.data();
        s->k.numWords = uint32_t(s->words.size());
        s->k.immediates = s->immediates.data();
        s->k.numImmediates = uint32_t(s->immediates.size());
        s->k.name = s->name.c_str();

        l1_.put(key, std::shared_ptr<const MockStage>(cloneMockStage(*s)));
        l2Save(path, *s);
        return s;
    }

    void clearL1Only() { l1_.clear(); }
    size_t l1Size() const { return l1_.size(); }
    uint64_t l1Hits() const { return l1Hits_.load(); }
    uint64_t l2Hits() const { return l2Hits_.load(); }
    uint64_t misses() const { return misses_.load(); }
    uint64_t diskReads() const { return diskReads_.load(); }

private:
    std::unique_ptr<MockStage> l2Load(const std::string& path) {
        MemCacheStamp stamp{};
        if (!cacheStatStamp(path, &stamp)) return nullptr;
        std::shared_ptr<const std::string> cachedBytes;
        {
            std::lock_guard<std::mutex> g(memLock_);
            auto it = mem_.find(path);
            if (it != mem_.end() && it->second.stamp == stamp) cachedBytes = it->second.bytes;
        }
        if (cachedBytes != nullptr) {
            if (auto s = deserializeMock(*cachedBytes)) return s;
        }
        diskReads_++;
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) return nullptr;
        auto diskBytes = std::make_shared<std::string>((std::istreambuf_iterator<char>(ifs)),
                                                       std::istreambuf_iterator<char>());
        auto s = deserializeMock(*diskBytes);
        {
            std::lock_guard<std::mutex> g(memLock_);
            if (s != nullptr) {
                mem_[path] = MemCacheEntry{stamp, std::move(diskBytes)};
            } else {
                mem_.erase(path);
            }
        }
        return s;
    }

    void l2Save(const std::string& path, const MockStage& s) {
        const std::string blob = serializeMock(s);
        if (!cacheWriteAtomic(path, blob)) return;
        MemCacheStamp stamp{};
        if (cacheStatStamp(path, &stamp)) {
            std::lock_guard<std::mutex> g(memLock_);
            mem_[path] = MemCacheEntry{stamp, std::make_shared<std::string>(blob)};
        }
    }

    std::string cacheDir_;
    ShaderL1CacheF43<MockStage> l1_{256u};
    std::mutex compilerLock_;
    std::mutex memLock_;
    std::unordered_map<std::string, MemCacheEntry> mem_;
    std::atomic<uint64_t> l1Hits_{0}, l2Hits_{0}, misses_{0}, diskReads_{0};
};

void removeDirRecursive(const std::string& dir) {
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) return;
    while (struct dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        ::unlink((dir + "/" + e->d_name).c_str());
    }
    ::closedir(d);
    ::rmdir(dir.c_str());
}

void testConcurrentLockFreeMetalCache() {
    char tmpl[] = "/tmp/f43_09_cache_XXXXXX";
    char* dirPtr = ::mkdtemp(tmpl);
    CHECK(dirPtr != nullptr, "mkdtemp cache test dir");
    if (dirPtr == nullptr) return;
    const std::string cacheDir(dirPtr);

    {
        MockMetalCompiler comp(cacheDir);

        // 1. Pre-populate two shaders: warm_l1 (kept in L1) and warm_l2 (evicted from L1, stays on disk/L2)
        auto s1 = comp.compileStage("warm_l1");
        auto s2 = comp.compileStage("warm_l2");
        CHECK(s1 != nullptr && s2 != nullptr, "initial compile warm_l1 & warm_l2");
        CHECK(s1->k.words == s1->words.data() && std::strcmp(s1->k.name, "warm_l1") == 0,
              "clone pointers own their own storage");

        // Evict L1 by loading warm_l2 only on disk, then re-warm warm_l1
        comp.clearL1Only();
        auto s1b = comp.compileStage("warm_l1");
        CHECK(s1b != nullptr && s1b->k.words == s1b->words.data(), "re-warmed warm_l1 via L2");
        CHECK(comp.l2Hits() == 1u, "warm_l1 hit L2 after L1 clear");

        // 2. Non-blocking proof: Thread 1 holds gCompilerLock for 120 ms compiling "slow_cold_shader";
        //    8 reader threads hit BOTH L1 ("warm_l1") and L2 ("warm_l2") concurrently and MUST finish << 120 ms!
        std::atomic<bool> slowStarted{false};
        std::thread slowThread([&]() {
            slowStarted.store(true);
            auto cold = comp.compileStage("slow_cold_shader", 120);
            CHECK(cold != nullptr && cold->name == "slow_cold_shader", "slow cold compile succeeded");
        });
        while (!slowStarted.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        const auto t0 = std::chrono::steady_clock::now();
        std::vector<std::thread> readers;
        std::atomic<int> readerOk{0};
        for (int i = 0; i < 8; i++) {
            readers.emplace_back([&, i]() {
                const std::string key = (i % 2 == 0) ? "warm_l1" : "warm_l2";
                for (int r = 0; r < 20; r++) {
                    auto hit = comp.compileStage(key);
                    if (hit != nullptr && hit->name == key && hit->k.words == hit->words.data() &&
                        hit->words.size() == 4u) {
                        readerOk++;
                    }
                }
            });
        }
        for (auto& t : readers) t.join();
        const auto elapsedMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        slowThread.join();

        CHECK(readerOk.load() == 160, "all 160 concurrent lock-free L1+L2 reads returned intact shaders");
        CHECK(elapsedMs < 80, "160 L1+L2 cache hits completed while gCompilerLock was held 120 ms (non-blocking!)");

        // 3. Double-checked compile deduplication: 8 threads race on the exact same uncached shader
        const uint64_t missesBefore = comp.misses();
        std::vector<std::thread> racers;
        std::atomic<int> raceOk{0};
        for (int i = 0; i < 8; i++) {
            racers.emplace_back([&]() {
                auto st = comp.compileStage("raced_shader_windowserver", 25);
                if (st != nullptr && st->name == "raced_shader_windowserver") raceOk++;
            });
        }
        for (auto& t : racers) t.join();
        CHECK(raceOk.load() == 8, "all 8 racing threads got valid shader");
        CHECK(comp.misses() - missesBefore == 1u, "double-check after gCompilerLock prevented duplicate compiles (1 miss)");

        // 4. 256-entry L1 LRU capacity enforcement
        for (int i = 0; i < 320; i++) {
            auto st = comp.compileStage("lru_stage_" + std::to_string(i));
            CHECK(st != nullptr && st->k.words == st->words.data(), "LRU stage valid");
        }
        CHECK(comp.l1Size() == 256u, "ShaderL1Cache strictly capped at 256 entries");
    }

    // 5. Concurrent atomic unique-tmp rename stress test (12 writers + readers on the SAME file)
    {
        const std::string hotPath = cacheDir + "/concurrent_shared.stage";
        MockStage seed;
        seed.name = "fixed_frag_lpf_cpf_0";
        seed.words = {1u, 2u, 3u, 4u};
        CHECK(cacheWriteAtomic(hotPath, serializeMock(seed)), "initial atomic write");

        std::atomic<int> writeFails{0}, readCorrupt{0};
        std::vector<std::thread> workers;
        for (int t = 0; t < 12; t++) {
            workers.emplace_back([&, t]() {
                for (int iter = 0; iter < 25; iter++) {
                    MockStage s;
                    s.name = "fixed_frag_lpf_cpf_" + std::to_string(t) + "_" + std::to_string(iter);
                    s.words.assign(64u + size_t(iter), uint32_t(0xA0000000u + t * 100 + iter));
                    if (!cacheWriteAtomic(hotPath, serializeMock(s))) {
                        writeFails++;
                    }
                    std::ifstream ifs(hotPath, std::ios::binary);
                    std::string buf((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                    if (deserializeMock(buf) == nullptr) {
                        readCorrupt++;
                    }
                }
            });
        }
        for (auto& w : workers) w.join();

        CHECK(writeFails.load() == 0, "300 concurrent atomic unique-tmp renames had 0 failures");
        CHECK(readCorrupt.load() == 0, "300 concurrent readers observed 0 torn/corrupted .stage files");

        struct stat st{};
        CHECK(::stat(hotPath.c_str(), &st) == 0 && (st.st_mode & 0777) == 0644,
              "atomic cache file permissions strictly 0644 (world-readable across UIDs)");

        // Verify zero leftover .tmp.* files
        int tmpLeft = 0;
        DIR* d = ::opendir(cacheDir.c_str());
        if (d != nullptr) {
            while (struct dirent* e = ::readdir(d)) {
                if (std::strstr(e->d_name, ".tmp") != nullptr) tmpLeft++;
            }
            ::closedir(d);
        }
        CHECK(tmpLeft == 0, "zero leftover .tmp.* files after concurrent stress test");
    }

    removeDirRecursive(cacheDir);
}

void testMac13F43Cmdline(const std::string& cmdlinePath) {
    std::ifstream ifs(cmdlinePath);
    CHECK(ifs.good(), "open mac13_f43_cmdline.txt");
    if (!ifs.good()) return;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string line = oss.str();

    vayu_f43_cmdline_report rep{};
    const bool ok = vayu_f43_validate_cmdline(line.c_str(), &rep);
    CHECK(ok, "mac13_f43_cmdline.txt passes full F43-09 validation");
    CHECK(rep.payload_len > 2500u && rep.payload_len < 3500u, "payload length reasonable");
    CHECK(rep.total_with_prefix <= VAYU_F43_CMDLINE_SAFE_CAP, "payload + 355 <= 3950 safe cap");
    CHECK(rep.total_with_prefix <= VAYU_F43_CMDLINE_HARD_CAP, "payload + 355 <= 4095 hard cap");
    CHECK(rep.duplicate_keys == 0u, "zero duplicate boot-arg keys");
    CHECK(rep.has_touch_boost_fix, "cpufreq_touch_boost_fix=1 present");
    CHECK(rep.has_busy_floor_1500, "cpufreq_busy_floor=1500 present");
    CHECK(rep.has_metal_cc_220, "metal_cc=220 present");
    CHECK(rep.has_union_eof_fix && rep.has_mac_f42, "F42-08/F42-10 MNT_UNION fix flags preserved");
    CHECK(!rep.has_forbidden_io_flag, "metal_trace / metal_log_file / metal_tex_stats removed");
    CHECK(!rep.has_secret_or_dualsense, "zero secrets and zero DualSense tokens");

    std::printf("[F43-09 CMDLINE] payload=%zu B, +355=%zu/%u B (free=%zu B), tokens=%u, dup=%u\n",
                rep.payload_len, rep.total_with_prefix, VAYU_F43_CMDLINE_HARD_CAP,
                size_t(VAYU_F43_CMDLINE_HARD_CAP) - rep.total_with_prefix,
                rep.token_count, rep.duplicate_keys);

    // Negative validator checks
    vayu_f43_cmdline_report badRep{};
    const std::string withTrace = line + " metal_trace=1";
    CHECK(!vayu_f43_validate_cmdline(withTrace.c_str(), &badRep) && badRep.has_forbidden_io_flag,
          "validator rejects metal_trace=1");
    const std::string withDup = line + " cpufreq_busy_floor=1500";
    CHECK(!vayu_f43_validate_cmdline(withDup.c_str(), &badRep) && badRep.duplicate_keys >= 1u,
          "validator rejects duplicate key");
    const std::string overCap = line + " " + std::string(900, 'x');
    CHECK(!vayu_f43_validate_cmdline(overCap.c_str(), &badRep) && !badRep.under_hard_cap,
          "validator rejects >4095 B cmdline");
}

}  // namespace

int main(int argc, char** argv) {
    std::string cmdlinePath = (argc > 1 && argv[1] != nullptr)
                                  ? std::string(argv[1])
                                  : std::string("mac13_f43_cmdline.txt");
    {
        std::ifstream probe(cmdlinePath);
        if (!probe.good()) {
            cmdlinePath = "/home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt";
        }
    }
    testOsmLadderDirection();
    testBusyFloorClampAndSafety();
    testConcurrentLockFreeMetalCache();
    testMac13F43Cmdline(cmdlinePath);
    std::printf("[F43-09 TEST SUMMARY] %d checks, %d FAIL\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}

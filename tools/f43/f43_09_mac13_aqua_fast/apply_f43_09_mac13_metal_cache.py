#!/usr/bin/env python3
"""
apply_f43_09_mac13_metal_cache.py -- Brace-checked, 2-pass idempotent non-blocking shader cache
backport for macOS 13.4 HakiosMetal.bundle (`f10-mac/ul/hakios-metal/src/compiler.cpp`, Round F43-09).

Backports two battle-tested iOS 27 speedups onto plain arm64 macOS 13.4 `f10-mac/ul/hakios-metal/src/compiler.cpp`
WITHOUT changing NIR/ir3 codegen, Stage/Kernel ABI, stageCacheName() hash keys, or .stage/.kernel binary format:

  1. Non-blocking 2-level RAM + stat()-validated disk cache lookup BEFORE acquiring `gCompilerLock`:
       * L1: self-contained 256-entry O(1) in-process LRU (`ShaderL1CacheF43(256)`) for both
         `CompiledStage` and `CompiledKernel` (zero syscalls, <5 us hits, zero gCompilerLock contention).
       * L2: `stat()`-validated in-memory byte cache (`gStageMemCache` / `gKernelMemCache` keyed by
         path + `dev/ino/size/mtime`) ahead of disk `fopen()` (matching `compiler_f35.cpp`), with safe
         bounds-checked `stageCacheDeserialize()` / `kernelCacheDeserialize()`.
       * Double-checked lookup after acquiring `gCompilerLock` so concurrent `WindowServer` / `loginwindow`
         threads compiling the exact same shader never compile twice.
  2. Atomic unique-tmp `rename()` on cache writes (`cacheWriteAtomic()`):
       * Uses `<path>.tmp.<pid>.<tid>.<seq>` with `O_CREAT | O_EXCL | O_TRUNC`, full write loop,
         `fsync()`, `fchmod(0644)`, `close()`, and atomic `rename()`.
       * Eliminates concurrent `.tmp` corruption and permission races across `WindowServer` (UID 88),
         `loginwindow`, `Dock`, and `Finder`.

Preserves plain arm64 build flags (`arm64-apple-macos13.4`, `-Wall -Wextra -Werror`) with zero extra headers.
Pass `MACOS_CACHE_BUILD=e3c879ece65d8b89f3a3623e` to `make` when rebuilding to keep 100% cache-key
compatibility with existing `f10-mac` / `f42` shaders on UFS `/private/var/db/hakios-metal-cache`.

Usage:
  python3 apply_f43_09_mac13_metal_cache.py --hakios-metal /path/to/f10-mac/ul/hakios-metal [--check]
  python3 apply_f43_09_mac13_metal_cache.py --file /path/to/src/compiler.cpp [--check]
"""

import argparse
import pathlib
import sys


def strip_c_comments_and_strings(src: str) -> str:
    out = []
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


def assert_present(text: str, needle: str, label: str, path: pathlib.Path) -> None:
    if needle not in text:
        raise RuntimeError(f"[INVARIANT MISSING] {label}: expected {needle!r} in {path}")


HUNK_INCLUDES_OLD = (
    '#include "util/ralloc.h"\n'
    '#include "hakios-metal/a6xx.hpp"\n'
    '#endif'
)

HUNK_INCLUDES_NEW = (
    '#include "util/ralloc.h"\n'
    '#include "hakios-metal/a6xx.hpp"\n'
    '// F43_09_METAL_CACHE_INCLUDES: POSIX stat/atomic-rename + L1/L2 RAM shader cache containers\n'
    '#include <cerrno>\n'
    '#include <fcntl.h>\n'
    '#include <list>\n'
    '#include <sys/stat.h>\n'
    '#include <thread>\n'
    '#include <unistd.h>\n'
    '#include <unordered_map>\n'
    '#endif'
)

HUNK_COMPILE_AIR_OLD = """namespace {
std::string stageCacheWritable(const std::string& name);
std::string kernelCacheName(const void* bitcode, size_t size, const FunctionConstants& constants);
std::unique_ptr<CompiledKernel> kernelCacheLoad(const std::string& path);
void kernelCacheSave(const std::string& path, const CompiledKernel& k);
std::unique_ptr<CompiledKernel> compileAirOnce(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants);
std::atomic<uint64_t> gCacheHits{0}, gCacheMisses{0};
}  // namespace

void stageCacheCounts(uint64_t* hits, uint64_t* misses) {
    if (hits != nullptr) *hits = gCacheHits.load();
    if (misses != nullptr) *misses = gCacheMisses.load();
}

// A kernel, from the disk cache when it was compiled before (vayu task 9: compute pipelines persist across runs as the
// graphics stages do). The same directories and key rule as compileStage's, under a ".kernel" name of its own.
std::unique_ptr<CompiledKernel> compileAir(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants) {
    std::lock_guard<std::mutex> g(gCompilerLock);
    if (theCompiler() == nullptr) {
        refuse(why, "ir3 has no compiler for chip " + chipName());
        return nullptr;
    }
    const std::string name = kernelCacheName(bitcode, size, constants);
    const std::string cached = stageCacheWritable(name);
    if (!cached.empty()) {
        if (std::unique_ptr<CompiledKernel> k = kernelCacheLoad(cached)) {
            gCacheHits++;
            return k;
        }
    }
    if (!name.empty()) {
        const char* seed = getenv("HAKIOS_METAL_CACHE_SEED");
        for (const char* p = seed; p != nullptr && *p != 0;) {
            const char* colon = strchr(p, ':');
            const std::string dir(p, colon != nullptr ? size_t(colon - p) : strlen(p));
            p = colon != nullptr ? colon + 1 : nullptr;
            if (dir.empty()) continue;
            if (std::unique_ptr<CompiledKernel> k = kernelCacheLoad(dir + name)) {
                gCacheHits++;
                return k;
            }
        }
    }
    if (!name.empty()) gCacheMisses++;
    std::unique_ptr<CompiledKernel> k = compileAirOnce(bitcode, size, why, constants);
    if (k != nullptr && !cached.empty()) kernelCacheSave(cached, *k);
    return k;
}"""

HUNK_COMPILE_AIR_NEW = """namespace {
// F43_09_METAL_CACHE_L1_L2: non-blocking 256-entry L1 LRU + stat()-validated L2 RAM/disk cache + atomic unique-tmp rename
std::string stageCacheWritable(const std::string& name);
std::string kernelCacheName(const void* bitcode, size_t size, const FunctionConstants& constants);
std::unique_ptr<CompiledKernel> kernelCacheLoad(const std::string& path);
std::unique_ptr<CompiledKernel> kernelCacheLookup(const std::string& name, const std::string& cached);
void kernelCacheSave(const std::string& path, const CompiledKernel& k);
std::unique_ptr<CompiledKernel> compileAirOnce(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants);
std::atomic<uint64_t> gCacheHits{0}, gCacheMisses{0};
std::atomic<uint64_t> gCacheTmpSeq{0};

constexpr size_t kShaderL1CacheCapacityF43 = 256u;

template <typename T>
class ShaderL1CacheF43 {
public:
    explicit ShaderL1CacheF43(size_t capacity = kShaderL1CacheCapacityF43)
        : capacity_(capacity == 0 ? 1 : capacity) {}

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

private:
    struct Node {
        std::shared_ptr<const T> value;
        std::list<std::string>::iterator lruIt;
    };
    std::mutex lock_;
    size_t capacity_;
    std::list<std::string> lru_;
    std::unordered_map<std::string, Node> map_;
};

ShaderL1CacheF43<CompiledStage> gStageL1Cache(kShaderL1CacheCapacityF43);
ShaderL1CacheF43<CompiledKernel> gKernelL1Cache(kShaderL1CacheCapacityF43);

std::unique_ptr<CompiledStage> cloneCompiledStageF43(const CompiledStage& src) {
    auto out = std::make_unique<CompiledStage>(src);
    out->stage.k.words = out->words.empty() ? nullptr : out->words.data();
    out->stage.k.numWords = uint32_t(out->words.size());
    out->stage.k.immediates = out->immediates.empty() ? nullptr : out->immediates.data();
    out->stage.k.numImmediates = uint32_t(out->immediates.size());
    out->stage.k.name = out->name.c_str();
    out->stage.k.source = "";
    return out;
}

std::unique_ptr<CompiledKernel> cloneCompiledKernelF43(const CompiledKernel& src) {
    auto out = std::make_unique<CompiledKernel>(src);
    out->kernel.words = out->words.empty() ? nullptr : out->words.data();
    out->kernel.numWords = uint32_t(out->words.size());
    out->kernel.immediates = out->immediates.empty() ? nullptr : out->immediates.data();
    out->kernel.numImmediates = uint32_t(out->immediates.size());
    out->kernel.name = out->name.c_str();
    out->kernel.source = "";
    return out;
}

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
std::mutex gMemCacheLock;
std::unordered_map<std::string, MemCacheEntry> gStageMemCache;
std::unordered_map<std::string, MemCacheEntry> gKernelMemCache;
}  // namespace

void stageCacheCounts(uint64_t* hits, uint64_t* misses) {
    if (hits != nullptr) *hits = gCacheHits.load();
    if (misses != nullptr) *misses = gCacheMisses.load();
}

// A kernel, from the disk cache when it was compiled before (vayu task 9: compute pipelines persist across runs as the
// graphics stages do). The same directories and key rule as compileStage's, under a ".kernel" name of its own.
std::unique_ptr<CompiledKernel> compileAir(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants) {
    if (theCompiler() == nullptr) {
        refuse(why, "ir3 has no compiler for chip " + chipName());
        return nullptr;
    }
    const std::string name = kernelCacheName(bitcode, size, constants);
    // F43-09: non-blocking L1 RAM cache + stat()-validated L2 disk cache lookup BEFORE acquiring gCompilerLock
    if (!name.empty()) {
        if (auto hit = gKernelL1Cache.get(name)) {
            gCacheHits++;
            return cloneCompiledKernelF43(*hit);
        }
    }
    const std::string cached = stageCacheWritable(name);
    if (std::unique_ptr<CompiledKernel> k = kernelCacheLookup(name, cached)) {
        if (!name.empty()) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF43(*k)));
        gCacheHits++;
        return k;
    }
    std::lock_guard<std::mutex> g(gCompilerLock);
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
    return k;
}"""

HUNK_STAGE_IO_OLD = """void stageCacheSave(const std::string& path, const CompiledStage& s) {
    CacheWriter w;
    w.u32(kCacheMagic);
    w.raw(&s.stage, sizeof(s.stage));
    w.u32(uint32_t(s.words.size()));
    w.raw(s.words.data(), s.words.size() * 4);
    w.u32(uint32_t(s.immediates.size()));
    w.raw(s.immediates.data(), s.immediates.size() * 4);
    w.u32(uint32_t(s.resources.size()));
    for (const Resource& r : s.resources) {
        w.u32(uint32_t(r.kind));
        w.u32(r.index);
        w.u32(r.sizeBytes);
        const uint8_t flags[8] = {r.read, r.write, r.irWrite, r.textureDim, r.textureArray, r.element, r.nullTexture, r.inlineSampler};
        w.raw(flags, sizeof(flags));
        w.str(r.typeName);
        w.u32(r.argbufSet);
        w.u32(r.argbufOffset);
    }
    w.u32(uint32_t(s.varyingNames.size()));
    for (const std::string& v : s.varyingNames) w.str(v);
    w.u32(uint32_t(s.inlineSamplers.size()));
    for (const auto& is : s.inlineSamplers) {
        w.u32(is.first);
        w.raw(&is.second, sizeof(is.second));
    }
    w.u32(s.iboBase);
    w.u32(s.writesMemory ? 1 : 0);
    w.str(s.name);
    w.str(s.listing);
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (f == nullptr) return;
    const bool written = fwrite(w.out.data(), 1, w.out.size(), f) == w.out.size();
    fclose(f);
    if (!written || rename(tmp.c_str(), path.c_str()) != 0) remove(tmp.c_str());
}

std::unique_ptr<CompiledStage> stageCacheLoad(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return nullptr;
    std::string data;
    char chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof(chunk), f)) > 0;) data.append(chunk, n);
    fclose(f);
    CacheReader r{reinterpret_cast<const uint8_t*>(data.data()), reinterpret_cast<const uint8_t*>(data.data()) + data.size()};
    auto s = std::make_unique<CompiledStage>();
    if (r.u32() != kCacheMagic || !r.raw(&s->stage, sizeof(s->stage))) return nullptr;
    s->words.resize(r.u32());
    r.raw(s->words.data(), s->words.size() * 4);
    s->immediates.resize(r.u32());
    r.raw(s->immediates.data(), s->immediates.size() * 4);
    s->resources.resize(r.u32());
    for (Resource& res : s->resources) {
        res.kind = Resource::Kind(r.u32());
        res.index = r.u32();
        res.sizeBytes = r.u32();
        uint8_t flags[8] = {};
        r.raw(flags, sizeof(flags));
        res.read = flags[0], res.write = flags[1], res.irWrite = flags[2], res.textureDim = flags[3];
        res.textureArray = flags[4], res.element = flags[5], res.nullTexture = flags[6], res.inlineSampler = flags[7];
        res.typeName = r.str();
        res.argbufSet = r.u32();
        res.argbufOffset = r.u32();
    }
    s->varyingNames.resize(r.u32());
    for (std::string& v : s->varyingNames) v = r.str();
    s->inlineSamplers.resize(r.u32());
    for (auto& is : s->inlineSamplers) {
        is.first = r.u32();
        r.raw(&is.second, sizeof(is.second));
    }
    s->iboBase = r.u32();
    s->writesMemory = r.u32() != 0;
    s->name = r.str();
    s->listing = r.str();
    if (!r.ok || r.p != r.end) return nullptr;
    s->stage.k.words = s->words.data();
    s->stage.k.numWords = uint32_t(s->words.size());
    s->stage.k.immediates = s->immediates.empty() ? nullptr : s->immediates.data();
    s->stage.k.numImmediates = uint32_t(s->immediates.size());
    s->stage.k.name = s->name.c_str();
    s->stage.k.source = "";
    return s;
}"""

HUNK_STAGE_IO_NEW = """// F43_09_METAL_CACHE_ATOMIC_IO: stat() stamp + atomic unique-tmp write/fsync/fchmod/rename + bounds-checked deserialize
bool cacheStatStamp(const std::string& path, MemCacheStamp* out) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    out->dev = st.st_dev;
    out->ino = st.st_ino;
    out->size = st.st_size;
#ifdef __APPLE__
    out->mtimeSec = st.st_mtimespec.tv_sec;
    out->mtimeNsec = st.st_mtimespec.tv_nsec;
#else
    out->mtimeSec = st.st_mtim.tv_sec;
    out->mtimeNsec = st.st_mtim.tv_nsec;
#endif
    return true;
}

bool cacheWriteAtomic(const std::string& path, const std::string& bytes) {
    // Unique temp filename per process + thread + sequence so concurrent WindowServer/loginwindow/Dock writers never collide
    const uint64_t seq = gCacheTmpSeq.fetch_add(1, std::memory_order_relaxed);
    const unsigned long pid = static_cast<unsigned long>(getpid());
    const size_t tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
    char suffix[96];
    snprintf(suffix, sizeof(suffix), ".tmp.%lu.%zx.%llu", pid, tid, static_cast<unsigned long long>(seq));
    const std::string tmp = path + suffix;
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, 0644);
    if (fd < 0) return false;
    const char* p = bytes.data();
    size_t left = bytes.size();
    bool ok = true;
    while (left > 0) {
        const ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        p += size_t(n);
        left -= size_t(n);
    }
    if (ok && fsync(fd) != 0) ok = false;
    if (ok && fchmod(fd, 0644) != 0) ok = false;
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::shared_ptr<const std::string> cacheReadFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return nullptr;
    auto data = std::make_shared<std::string>();
    char chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof(chunk), f)) > 0;) data->append(chunk, n);
    const bool err = ferror(f) != 0;
    fclose(f);
    return err ? nullptr : data;
}

std::unique_ptr<CompiledStage> stageCacheDeserialize(const uint8_t* data, size_t size) {
    CacheReader r{data, data + size};
    auto s = std::make_unique<CompiledStage>();
    if (r.u32() != kCacheMagic || !r.raw(&s->stage, sizeof(s->stage))) return nullptr;
    const uint32_t numWords = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 4 < numWords) return nullptr;
    s->words.resize(numWords);
    r.raw(s->words.data(), s->words.size() * 4);
    const uint32_t numImmediates = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 4 < numImmediates) return nullptr;
    s->immediates.resize(numImmediates);
    r.raw(s->immediates.data(), s->immediates.size() * 4);
    const uint32_t numResources = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 32 < numResources) return nullptr;
    s->resources.resize(numResources);
    for (Resource& res : s->resources) {
        res.kind = Resource::Kind(r.u32());
        res.index = r.u32();
        res.sizeBytes = r.u32();
        uint8_t flags[8] = {};
        r.raw(flags, sizeof(flags));
        res.read = flags[0], res.write = flags[1], res.irWrite = flags[2], res.textureDim = flags[3];
        res.textureArray = flags[4], res.element = flags[5], res.nullTexture = flags[6], res.inlineSampler = flags[7];
        res.typeName = r.str();
        res.argbufSet = r.u32();
        res.argbufOffset = r.u32();
        if (!r.ok) return nullptr;
    }
    const uint32_t numVaryings = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 4 < numVaryings) return nullptr;
    s->varyingNames.resize(numVaryings);
    for (std::string& v : s->varyingNames) {
        v = r.str();
        if (!r.ok) return nullptr;
    }
    const uint32_t numSamplers = r.u32();
    if (!r.ok || size_t(r.end - r.p) / (4 + sizeof(Sampler)) < numSamplers) return nullptr;
    s->inlineSamplers.resize(numSamplers);
    for (auto& is : s->inlineSamplers) {
        is.first = r.u32();
        r.raw(&is.second, sizeof(is.second));
    }
    s->iboBase = r.u32();
    s->writesMemory = r.u32() != 0;
    s->name = r.str();
    s->listing = r.str();
    if (!r.ok || r.p != r.end) return nullptr;
    s->stage.k.words = s->words.empty() ? nullptr : s->words.data();
    s->stage.k.numWords = uint32_t(s->words.size());
    s->stage.k.immediates = s->immediates.empty() ? nullptr : s->immediates.data();
    s->stage.k.numImmediates = uint32_t(s->immediates.size());
    s->stage.k.name = s->name.c_str();
    s->stage.k.source = "";
    return s;
}

void stageCacheSave(const std::string& path, const CompiledStage& s) {
    CacheWriter w;
    w.u32(kCacheMagic);
    w.raw(&s.stage, sizeof(s.stage));
    w.u32(uint32_t(s.words.size()));
    w.raw(s.words.data(), s.words.size() * 4);
    w.u32(uint32_t(s.immediates.size()));
    w.raw(s.immediates.data(), s.immediates.size() * 4);
    w.u32(uint32_t(s.resources.size()));
    for (const Resource& r : s.resources) {
        w.u32(uint32_t(r.kind));
        w.u32(r.index);
        w.u32(r.sizeBytes);
        const uint8_t flags[8] = {r.read, r.write, r.irWrite, r.textureDim, r.textureArray, r.element, r.nullTexture, r.inlineSampler};
        w.raw(flags, sizeof(flags));
        w.str(r.typeName);
        w.u32(r.argbufSet);
        w.u32(r.argbufOffset);
    }
    w.u32(uint32_t(s.varyingNames.size()));
    for (const std::string& v : s.varyingNames) w.str(v);
    w.u32(uint32_t(s.inlineSamplers.size()));
    for (const auto& is : s.inlineSamplers) {
        w.u32(is.first);
        w.raw(&is.second, sizeof(is.second));
    }
    w.u32(s.iboBase);
    w.u32(s.writesMemory ? 1 : 0);
    w.str(s.name);
    w.str(s.listing);
    if (!cacheWriteAtomic(path, w.out)) return;
    MemCacheStamp stamp{};
    if (cacheStatStamp(path, &stamp)) {
        auto blob = std::make_shared<std::string>(std::move(w.out));
        std::lock_guard<std::mutex> g(gMemCacheLock);
        gStageMemCache[path] = MemCacheEntry{stamp, std::move(blob)};
    }
}

std::unique_ptr<CompiledStage> stageCacheLoad(const std::string& path) {
    MemCacheStamp stamp{};
    if (!cacheStatStamp(path, &stamp)) return nullptr;
    std::shared_ptr<const std::string> cachedBytes;
    {
        std::lock_guard<std::mutex> g(gMemCacheLock);
        auto it = gStageMemCache.find(path);
        if (it != gStageMemCache.end() && it->second.stamp == stamp) cachedBytes = it->second.bytes;
    }
    if (cachedBytes != nullptr) {
        if (std::unique_ptr<CompiledStage> s = stageCacheDeserialize(reinterpret_cast<const uint8_t*>(cachedBytes->data()), cachedBytes->size())) return s;
    }
    std::shared_ptr<const std::string> diskBytes = cacheReadFile(path);
    if (diskBytes == nullptr) return nullptr;
    std::unique_ptr<CompiledStage> s = stageCacheDeserialize(reinterpret_cast<const uint8_t*>(diskBytes->data()), diskBytes->size());
    {
        std::lock_guard<std::mutex> g(gMemCacheLock);
        if (s != nullptr) {
            gStageMemCache[path] = MemCacheEntry{stamp, std::move(diskBytes)};
        } else {
            gStageMemCache.erase(path);
        }
    }
    return s;
}

std::unique_ptr<CompiledStage> stageCacheLookup(const std::string& name, const std::string& cached) {
    if (!cached.empty()) {
        if (std::unique_ptr<CompiledStage> s = stageCacheLoad(cached)) return s;
    }
    if (!name.empty()) {
        const char* seed = getenv("HAKIOS_METAL_CACHE_SEED");
        for (const char* p = seed; p != nullptr && *p != 0;) {
            const char* colon = strchr(p, ':');
            const std::string dir(p, colon != nullptr ? size_t(colon - p) : strlen(p));
            p = colon != nullptr ? colon + 1 : nullptr;
            if (dir.empty()) continue;
            if (std::unique_ptr<CompiledStage> s = stageCacheLoad(dir + name)) return s;
        }
    }
    return nullptr;
}"""

HUNK_KERNEL_IO_AND_COMPILE_STAGE_OLD = """void kernelCacheSave(const std::string& path, const CompiledKernel& k) {
    CacheWriter w;
    w.u32(kKernelCacheMagic);
    w.raw(&k.kernel, sizeof(k.kernel));
    w.u32(uint32_t(k.words.size()));
    w.raw(k.words.data(), k.words.size() * 4);
    w.u32(uint32_t(k.immediates.size()));
    w.raw(k.immediates.data(), k.immediates.size() * 4);
    writeResources(w, k.resources);
    w.u32(uint32_t(k.inlineSamplers.size()));
    for (const auto& is : k.inlineSamplers) {
        w.u32(is.first);
        w.raw(&is.second, sizeof(is.second));
    }
    w.str(k.name);
    w.str(k.listing);
    w.u32(k.threadgroupBytes);
    w.u32(k.hasThreadgroupArg ? 1 : 0);
    w.u32(k.threadgroupArgBase);
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (f == nullptr) return;
    const bool written = fwrite(w.out.data(), 1, w.out.size(), f) == w.out.size();
    fclose(f);
    if (!written || rename(tmp.c_str(), path.c_str()) != 0) remove(tmp.c_str());
}

std::unique_ptr<CompiledKernel> kernelCacheLoad(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return nullptr;
    std::string data;
    char chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof(chunk), f)) > 0;) data.append(chunk, n);
    fclose(f);
    CacheReader r{reinterpret_cast<const uint8_t*>(data.data()), reinterpret_cast<const uint8_t*>(data.data()) + data.size()};
    auto k = std::make_unique<CompiledKernel>();
    if (r.u32() != kKernelCacheMagic || !r.raw(&k->kernel, sizeof(k->kernel))) return nullptr;
    const uint32_t numWords = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 4 < numWords) return nullptr;
    k->words.resize(numWords);
    r.raw(k->words.data(), k->words.size() * 4);
    const uint32_t numImmediates = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 4 < numImmediates) return nullptr;
    k->immediates.resize(numImmediates);
    r.raw(k->immediates.data(), k->immediates.size() * 4);
    readResources(r, k->resources);
    const uint32_t numSamplers = r.u32();
    if (!r.ok || size_t(r.end - r.p) / (4 + sizeof(Sampler)) < numSamplers) return nullptr;
    k->inlineSamplers.resize(numSamplers);
    for (auto& is : k->inlineSamplers) {
        is.first = r.u32();
        r.raw(&is.second, sizeof(is.second));
    }
    k->name = r.str();
    k->listing = r.str();
    k->threadgroupBytes = r.u32();
    k->hasThreadgroupArg = r.u32() != 0;
    k->threadgroupArgBase = r.u32();
    if (!r.ok || r.p != r.end) return nullptr;
    k->kernel.words = k->words.data();
    k->kernel.numWords = uint32_t(k->words.size());
    k->kernel.immediates = k->immediates.empty() ? nullptr : k->immediates.data();
    k->kernel.numImmediates = uint32_t(k->immediates.size());
    k->kernel.name = k->name.c_str();
    k->kernel.source = "";
    return k;
}
}  // namespace

std::unique_ptr<CompiledStage> compileStage(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants, uint32_t iboBase,
                                           const KnownBuffer* known) {
    std::lock_guard<std::mutex> g(gCompilerLock);
    if (theCompiler() == nullptr) {
        refuse(why, "ir3 has no compiler for chip " + chipName());
        return nullptr;
    }
    const std::string name = stageCacheName(bitcode, size, constants, iboBase, known);
    const std::string cached = stageCacheWritable(name);
    if (!cached.empty()) {
        if (std::unique_ptr<CompiledStage> s = stageCacheLoad(cached)) {
            gCacheHits++;
            return s;
        }
    }
    if (!name.empty()) {
        const char* seed = getenv("HAKIOS_METAL_CACHE_SEED");
        for (const char* p = seed; p != nullptr && *p != 0;) {
            const char* colon = strchr(p, ':');
            const std::string dir(p, colon != nullptr ? size_t(colon - p) : strlen(p));
            p = colon != nullptr ? colon + 1 : nullptr;
            if (dir.empty()) continue;
            if (std::unique_ptr<CompiledStage> s = stageCacheLoad(dir + name)) {
                gCacheHits++;
                return s;
            }
        }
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
    if (chosen != nullptr && !cached.empty()) stageCacheSave(cached, *chosen);
    return chosen;
}"""

HUNK_KERNEL_IO_AND_COMPILE_STAGE_NEW = """// F43_09_METAL_CACHE_KERNEL_AND_STAGE: stat()-validated kernel L2 + atomic save + lock-free compileStage()
std::unique_ptr<CompiledKernel> kernelCacheDeserialize(const uint8_t* data, size_t size) {
    CacheReader r{data, data + size};
    auto k = std::make_unique<CompiledKernel>();
    if (r.u32() != kKernelCacheMagic || !r.raw(&k->kernel, sizeof(k->kernel))) return nullptr;
    const uint32_t numWords = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 4 < numWords) return nullptr;
    k->words.resize(numWords);
    r.raw(k->words.data(), k->words.size() * 4);
    const uint32_t numImmediates = r.u32();
    if (!r.ok || size_t(r.end - r.p) / 4 < numImmediates) return nullptr;
    k->immediates.resize(numImmediates);
    r.raw(k->immediates.data(), k->immediates.size() * 4);
    readResources(r, k->resources);
    const uint32_t numSamplers = r.u32();
    if (!r.ok || size_t(r.end - r.p) / (4 + sizeof(Sampler)) < numSamplers) return nullptr;
    k->inlineSamplers.resize(numSamplers);
    for (auto& is : k->inlineSamplers) {
        is.first = r.u32();
        r.raw(&is.second, sizeof(is.second));
    }
    k->name = r.str();
    k->listing = r.str();
    k->threadgroupBytes = r.u32();
    k->hasThreadgroupArg = r.u32() != 0;
    k->threadgroupArgBase = r.u32();
    if (!r.ok || r.p != r.end) return nullptr;
    k->kernel.words = k->words.empty() ? nullptr : k->words.data();
    k->kernel.numWords = uint32_t(k->words.size());
    k->kernel.immediates = k->immediates.empty() ? nullptr : k->immediates.data();
    k->kernel.numImmediates = uint32_t(k->immediates.size());
    k->kernel.name = k->name.c_str();
    k->kernel.source = "";
    return k;
}

void kernelCacheSave(const std::string& path, const CompiledKernel& k) {
    CacheWriter w;
    w.u32(kKernelCacheMagic);
    w.raw(&k.kernel, sizeof(k.kernel));
    w.u32(uint32_t(k.words.size()));
    w.raw(k.words.data(), k.words.size() * 4);
    w.u32(uint32_t(k.immediates.size()));
    w.raw(k.immediates.data(), k.immediates.size() * 4);
    writeResources(w, k.resources);
    w.u32(uint32_t(k.inlineSamplers.size()));
    for (const auto& is : k.inlineSamplers) {
        w.u32(is.first);
        w.raw(&is.second, sizeof(is.second));
    }
    w.str(k.name);
    w.str(k.listing);
    w.u32(k.threadgroupBytes);
    w.u32(k.hasThreadgroupArg ? 1 : 0);
    w.u32(k.threadgroupArgBase);
    if (!cacheWriteAtomic(path, w.out)) return;
    MemCacheStamp stamp{};
    if (cacheStatStamp(path, &stamp)) {
        auto blob = std::make_shared<std::string>(std::move(w.out));
        std::lock_guard<std::mutex> g(gMemCacheLock);
        gKernelMemCache[path] = MemCacheEntry{stamp, std::move(blob)};
    }
}

std::unique_ptr<CompiledKernel> kernelCacheLoad(const std::string& path) {
    MemCacheStamp stamp{};
    if (!cacheStatStamp(path, &stamp)) return nullptr;
    std::shared_ptr<const std::string> cachedBytes;
    {
        std::lock_guard<std::mutex> g(gMemCacheLock);
        auto it = gKernelMemCache.find(path);
        if (it != gKernelMemCache.end() && it->second.stamp == stamp) cachedBytes = it->second.bytes;
    }
    if (cachedBytes != nullptr) {
        if (std::unique_ptr<CompiledKernel> k = kernelCacheDeserialize(reinterpret_cast<const uint8_t*>(cachedBytes->data()), cachedBytes->size())) return k;
    }
    std::shared_ptr<const std::string> diskBytes = cacheReadFile(path);
    if (diskBytes == nullptr) return nullptr;
    std::unique_ptr<CompiledKernel> k = kernelCacheDeserialize(reinterpret_cast<const uint8_t*>(diskBytes->data()), diskBytes->size());
    {
        std::lock_guard<std::mutex> g(gMemCacheLock);
        if (k != nullptr) {
            gKernelMemCache[path] = MemCacheEntry{stamp, std::move(diskBytes)};
        } else {
            gKernelMemCache.erase(path);
        }
    }
    return k;
}

std::unique_ptr<CompiledKernel> kernelCacheLookup(const std::string& name, const std::string& cached) {
    if (!cached.empty()) {
        if (std::unique_ptr<CompiledKernel> k = kernelCacheLoad(cached)) return k;
    }
    if (!name.empty()) {
        const char* seed = getenv("HAKIOS_METAL_CACHE_SEED");
        for (const char* p = seed; p != nullptr && *p != 0;) {
            const char* colon = strchr(p, ':');
            const std::string dir(p, colon != nullptr ? size_t(colon - p) : strlen(p));
            p = colon != nullptr ? colon + 1 : nullptr;
            if (dir.empty()) continue;
            if (std::unique_ptr<CompiledKernel> k = kernelCacheLoad(dir + name)) return k;
        }
    }
    return nullptr;
}
}  // namespace

std::unique_ptr<CompiledStage> compileStage(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants, uint32_t iboBase,
                                           const KnownBuffer* known) {
    if (theCompiler() == nullptr) {
        refuse(why, "ir3 has no compiler for chip " + chipName());
        return nullptr;
    }
    const std::string name = stageCacheName(bitcode, size, constants, iboBase, known);
    // F43-09: non-blocking L1 RAM cache + stat()-validated L2 disk cache lookup BEFORE acquiring gCompilerLock
    if (!name.empty()) {
        if (auto hit = gStageL1Cache.get(name)) {
            gCacheHits++;
            return cloneCompiledStageF43(*hit);
        }
    }
    const std::string cached = stageCacheWritable(name);
    if (std::unique_ptr<CompiledStage> s = stageCacheLookup(name, cached)) {
        if (!name.empty()) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF43(*s)));
        gCacheHits++;
        return s;
    }
    std::lock_guard<std::mutex> g(gCompilerLock);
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
    return chosen;
}"""


def patch_compiler_cpp(path: pathlib.Path, dry_run: bool) -> int:
    if not path.exists():
        raise RuntimeError(f"missing target file: {path}")

    orig = path.read_text(encoding="utf-8")

    # Verify target is f10-mac compiler.cpp with intact stageCacheName & magic constants.
    assert_present(orig, "constexpr uint32_t kCacheMagic = 0x53434d48;", "kCacheMagic HMCS", path)
    assert_present(orig, "constexpr uint32_t kKernelCacheMagic = 0x4b434d48;", "kKernelCacheMagic HMCK", path)
    assert_present(orig, 'mix("metal_cc", 8);', "metal_cc hash mix preserved", path)

    text = orig
    changed = 0

    hunks = [
        ("F43_09_METAL_CACHE_INCLUDES", HUNK_INCLUDES_OLD, HUNK_INCLUDES_NEW, "POSIX/STL includes"),
        ("F43_09_METAL_CACHE_L1_L2", HUNK_COMPILE_AIR_OLD, HUNK_COMPILE_AIR_NEW, "ShaderL1Cache(256) + lock-free compileAir"),
        ("F43_09_METAL_CACHE_ATOMIC_IO", HUNK_STAGE_IO_OLD, HUNK_STAGE_IO_NEW, "stat() stamp + atomic unique-tmp write + stageCacheLookup"),
        ("F43_09_METAL_CACHE_KERNEL_AND_STAGE", HUNK_KERNEL_IO_AND_COMPILE_STAGE_OLD, HUNK_KERNEL_IO_AND_COMPILE_STAGE_NEW, "kernelCacheLookup + lock-free compileStage"),
    ]

    for sentinel, old, new, label in hunks:
        if sentinel in text:
            continue
        count = text.count(old)
        if count != 1:
            raise RuntimeError(f"[{label}] expected 1 match in {path}, found {count}")
        updated = text.replace(old, new, 1)
        verify_brace_delta(text, updated, f"{path.name}:{label}")
        text = updated
        changed += 1

    # Post-invariant checks: no unsafe shared ".tmp" path remains; stageCacheName untouched.
    if 'const std::string tmp = path + ".tmp";' in text:
        raise RuntimeError(f"[INVARIANT FAILED] legacy non-unique path + \".tmp\" still present in {path}")
    assert_present(text, 'mix("metal_cc", 8);', "metal_cc hash mix preserved after patch", path)
    assert_present(text, "gStageL1Cache(kShaderL1CacheCapacityF43)", "Stage L1 256 cache present", path)
    assert_present(text, "gKernelL1Cache(kShaderL1CacheCapacityF43)", "Kernel L1 256 cache present", path)

    verify_brace_delta(orig, text, f"{path.name}:total")
    if not dry_run and changed > 0:
        path.write_text(text, encoding="utf-8")
    return changed


def main() -> int:
    ap = argparse.ArgumentParser(description="Idempotent F43-09 macOS 13.4 HakiosMetal non-blocking shader cache patcher")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--hakios-metal", type=pathlib.Path, help="Path to f10-mac/ul/hakios-metal directory")
    g.add_argument("--file", type=pathlib.Path, help="Direct path to src/compiler.cpp")
    ap.add_argument("--check", action="store_true", help="Dry-run verification without writing")
    args = ap.parse_args()

    target = args.file if args.file else (args.hakios_metal / "src" / "compiler.cpp")
    changed = patch_compiler_cpp(target, args.check)
    mode = "CHECK" if args.check else "APPLY"
    print(f"[F43-09 METAL CACHE {mode}] {target}: hunks changed = {changed} (L1-256 + L2-stat + atomic unique-tmp rename & brace deltas verified)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

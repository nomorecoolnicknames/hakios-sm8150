# F43-09 — macOS 13.4 (`mac13-f43`) Fast Boot to Live Aqua Desktop (`< 60–90 s`)

**Deliverables directory:** [`/home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/)  
**Target kernel tree (read-only audit):** `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/vayu_cpufreq.c`  
**Target Metal tree (read-only audit):** `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/src/compiler.cpp`  
**Strict compliance:** Zero Codex invocations, zero DualSense/gamepad code, zero secrets, zero edits to live trees, all kernel changes strictly opt-in (`default 0`).

---

## 1. Root-Cause Diagnosis (Why `mac13-f42b` Took >120 s Before First Aqua Frame)

With `F42-10` fixing `getattrlistbulk()` `MNT_UNION` traversal so `WindowServer` and `loginwindow` launch cleanly, three remaining bottlenecks slowed cold macOS 13.4 Aqua startup past 2 minutes:

1. **Cold `WindowServer` Shader Compilation Stuck at Idle Clocks (`vayu_cpufreq.c:1016, 1039`):**
   - Under `cpufreq_gov_prop=1`, `governor_prop_sample()` computes `target_khz = ladder_khz[now] * share / 100 * 125 / 100` whenever `share < 90%`. From an idle step (`300 MHz` Silver / `710 MHz` Gold / `825 MHz` Prime), a `65%` busy shader compile yields `300 * 0.65 * 1.25 = 243.75 MHz < 300 MHz` — keeping the cluster pinned at its slowest clock!
   - `cpufreq_ui_floor=1` (`vayu_cpufreq.c:1039-1050`) only activates when `hakios_display_frames() != 0`, which is `0` throughout cold `WindowServer` shader compilation (before the first frame is presented).
   - Additionally, `mac13_f42_cmdline.txt` omitted `cpufreq_touch_boost_fix=1`, leaving `cpufreq_touch_boost_ms=1200` compared in nanoseconds against 19.2 MHz `mach_absolute_time` ticks (~52× too long = `62.5 s`).
2. **Global `gCompilerLock` Serialization + Non-Atomic `.tmp` Shader Cache (`f10-mac/ul/hakios-metal/src/compiler.cpp:1256, 1441, 1561, 1613`):**
   - Both `compileAir()` (`:1256`) and `compileStage()` (`:1613`) acquired `std::lock_guard<std::mutex> g(gCompilerLock)` **before** checking the shader cache, stalling every cache hit behind any thread doing a slow cold compile (CoreAnimation compiles ~154 variants of `fixed_frag_lpf_cpf` on Aqua startup).
   - `stageCacheSave()` (`:1441`) and `kernelCacheSave()` (`:1561`) wrote to a shared `path + ".tmp"` without `fsync()` or `fchmod(0644)`, allowing concurrent `WindowServer` (UID 88), `loginwindow`, `Dock`, and `Finder` processes to race and corrupt `.stage` files.
3. **High-Overhead Diagnostic I/O Flags & Unverified Seed Cache Keys (`mac13_f42_cmdline.txt` + `b-aqua/hmcache`):**
   - `metal_trace=1`, `metal_log_file=1`, and `metal_tex_stats=32` wrote verbose per-variant/per-surface logs to `/private/var/tmp/HakiosMetal-*.log` on the UFS Data volume during boot.
   - Forensic inspection of `build:/mnt/ios27/b-aqua/hmcache/` (`179` `.stage` + `2` `.kernel`, `7,573,030 B`) proved all 181 files have valid `HMCS`/`HMCK` binary structure (`Stage=1448 B`, `Kernel=848 B`, `Sampler=24 B`), **but** were compiled on `2026-11-20..21` before `metal_cc` (`compilerSwitches()`) was added (`2026-11-25`) and under an older `kCacheBuild` — so their FNV filenames will **never** match `f10-mac` (`kCacheBuild = e3c879ece65d8b89f3a3623e` + `metal_cc=220`). Fresh shaders must be harvested from a live `mac13-f42`/`f43` boot running `e3c879ece65d8b89f3a3623e` + `metal_cc=220`.

---

## 2. Deliverables & Exact Changes

| File | Purpose |
|---|---|
| [`vayu_mac13_f43_cpufreq_logic.h`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/vayu_mac13_f43_cpufreq_logic.h) | Pure C11/C++17 host-testable SM8150 OSM ladder, `cpufreq_busy_floor` clamp, thermal/SDP safety cap, `cpufreq_touch_boost_fix=1` tick math, and cmdline validator |
| [`apply_f43_09_mac13_cpufreq.py`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/apply_f43_09_mac13_cpufreq.py) | Brace-checked, 2-pass idempotent patcher for `mac-f12/tree/bsd/dev/vayu_cpufreq.c` |
| [`apply_f43_09_mac13_metal_cache.py`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/apply_f43_09_mac13_metal_cache.py) | Brace-checked, 2-pass idempotent backport of `ShaderL1Cache(256)` + `stat()`-validated L2 cache + unique-tmp atomic `rename()` onto `f10-mac/ul/hakios-metal/src/compiler.cpp` |
| [`mac13_f43_cmdline.txt`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt) | Clean `mac13-f43` boot cmdline (`3243 B`, `+355 = 3598 / 4095 B`, `177` tokens, `0` duplicates) |
| [`harvest_mac13_shaders.py`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/harvest_mac13_shaders.py) | Live USB/SSH shader harvester, strict byte-exact `HMCS`/`HMCK` validator, `kCacheBuild`+`metal_cc=220` compatibility auditor, and `/redwood/share/hakios-metal-cache` stager |
| [`test_f43_09.cpp`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/test_f43_09.cpp) | C++17 ASan+UBSan unit + concurrency test suite (`419 checks, 0 FAIL`) |

### 2.1 Kernel `vayu_cpufreq.c` — Verified SM8150 OSM Ladder Direction & `cpufreq_busy_floor`

- **Verified OSM Ladder Direction (`vayu_cpufreq.c:243-269, 982-991`):**
  - Hardware SM8150 OSM LUT rows are ascending (`row 0 = 300 MHz`, max row = fastest), while `build_ladder()` sorts `d->ladder_khz[0..d->steps-1]` **strictly descending** (`step 0 = top->khz`, `step (d->steps-1) = slowest`), storing each hardware row index in `d->ladder_row[step]`.
  - Therefore, **smaller step index == higher frequency**. All existing floor clamps in `governor_prop_sample()` (`:1028`, `:1035`, `:1046`) use `if (fl < want) { want = fl; }`.
- **Patch (`apply_f43_09_mac13_cpufreq.py`, strictly opt-in `default 0`):**
  - Parses `cpufreq_busy_floor` (MHz, default `0`; non-zero clamped to `[300..3000]` MHz -> `governor.busy_floor_khz`) in `governor_power_init()`.
  - In `governor_prop_sample()` right after the `ui_floor` block:
    ```c
    if (governor.busy_floor_khz != 0 && most >= GOVERNOR_BUSY_TOP) {
        uint32_t bf = ladder_step_for(d, governor.busy_floor_khz);
        if (bf < want) {
            want = bf;
        }
    }
    ```
  - Runs **even when `hakios_display_frames() == 0`**, lifting Silver to `1516.8 MHz` (row 6), Gold to `1555.2 MHz` (row 5), and Prime to `1555.2 MHz` (row 3) on the first busy sample (`now - want >= 2` bypasses `up` hysteresis).
  - Thermal throttle (`level 1/2`), SDP hold, and `screen_hold` remain strictly enforced by `wanted_row()` (`d->ladder_khz[step] < d->khz[effective_level(domain)]`).

### 2.2 macOS `HakiosMetal.bundle` Non-Blocking Shader Cache Backport

- **Patch (`apply_f43_09_mac13_metal_cache.py` on `f10-mac/ul/hakios-metal/src/compiler.cpp`):**
  - Self-contained 256-entry O(1) LRU `ShaderL1CacheF43<CompiledStage/CompiledKernel>` (zero new header files required).
  - `stat()`-validated L2 byte cache (`gStageMemCache`/`gKernelMemCache` keyed by `dev/ino/size/mtime`) + bounds-checked `stageCacheDeserialize()` / `kernelCacheDeserialize()`.
  - Lock-free L1 -> L2 lookup **before** acquiring `gCompilerLock` in both `compileStage()` and `compileAir()`, plus double-checked L1 -> L2 lookup **after** acquiring `gCompilerLock` to deduplicate racing cold compiles.
  - `cacheWriteAtomic()` using `<path>.tmp.<pid>.<tid>.<seq>` with `O_CREAT | O_EXCL | O_TRUNC`, full `write()` loop, `fsync()`, `fchmod(0644)`, `close()`, and atomic `rename()`.
  - Preserves `stageCacheName()` / `kernelCacheName()` and `HMCS`/`HMCK` binary layout 100% unchanged!

#### Exact Plain `arm64` Build Command for `HakiosMetal.bundle` (on `build`)

`f10-mac` cross-compiles natively on `build` for plain `arm64-apple-macos13.4` using `/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk` and the prebuilt Mesa 25.0.7 macOS archives in `/mnt/forge/vlad/hakios/w0/t1-spc-ssa/xnu-deps/build/mesa-metal-macos/build-softpipe-freedreno`:

```bash
# 1. Patch a working copy of f10-mac/ul/hakios-metal (do NOT mutate the archive symlink directly):
python3 apply_f43_09_mac13_metal_cache.py --hakios-metal /path/to/work/hakios-metal

# 2. Rebuild out/macos/libhakios-metal.a + hakios-metal-probe (plain arm64, pinning MACOS_CACHE_BUILD
#    so existing e3c879ece65d8b89f3a3623e + metal_cc=220 UFS shader cache files stay 100% valid!):
cd /path/to/work/userland
source ../xnu-env.sh
export MACOS_SDK=/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk
make -C ../hakios-metal -j8 MESA=1 MACOS_SDK="$MACOS_SDK" \
     MACOS_CACHE_BUILD=e3c879ece65d8b89f3a3623e \
     out/macos/libhakios-metal.a out/macos/hakios-metal-probe

# 3. Link plain arm64 HakiosMetal.bundle (same flags as userland/build-macos.sh lines 20, 42-50):
./build-macos.sh
# Note: build-macos.sh invokes `make -C $HM ...` on line 27; pass MACOS_CACHE_BUILD=e3c879ece65d8b89f3a3623e
# in the environment or command line if you want the exact e3c879ece65d8b89f3a3623e key preserved.
```

### 2.3 Clean `mac13_f43_cmdline.txt`

Derived from `mac13_f42_cmdline.txt`:
- **Added:** `cpufreq_touch_boost_fix=1 cpufreq_busy_floor=1500`
- **Removed I/O slowdown flags:** `metal_trace=1`, `metal_log_file=1`, `metal_tex_stats=32`
- **Preserved:** `metal_cc=220`, `vayu_union_eof_fix=1 vayu_mac_f42=1`, `macos_display_fix=1 fb_rf=1 fb_surface_fence_only=1`, `bcb_reboot=1`, `vayu_usb_mux=1 vayu_usb_apple_vid=1`, `vayu_mac_trackpad=1`, `macos_profile=aqua-final`, `macos_panel_native=1 macos_hid_rot=270`.
- **Verified length:** `3243 B` payload; `3243 + 355 = 3598 / 4095 B` (`352 B` below the `3950` safety cap, `497 B` free), `177` tokens, `0` duplicates, `0` secrets.

### 2.4 Shader Cache Harvester Workflow (`harvest_mac13_shaders.py`)

```bash
# Audit legacy b-aqua/hmcache (confirms 179 stages + 2 kernels valid HMCS/HMCK, but incompatible pre-metal_cc=220 keys):
python3 harvest_mac13_shaders.py inspect --ssh-host build --remote-dir /mnt/ios27/b-aqua/hmcache

# Pull live shaders from booted macOS 13.4 over USB-ECM (10.11.0.2 via gunwest) and stage into /redwood/share/hakios-metal-cache:
python3 harvest_mac13_shaders.py pull \
    --ssh-host 10.11.0.2 --user root --proxy-jump gunwest \
    --remote-dir /private/var/db/hakios-metal-cache \
    --out-dir /tmp/mac13_f43_harvest \
    --stage-root /path/to/mac13_f43_stage_root \
    --observed-build e3c879ece65d8b89f3a3623e --observed-cc 220
```

---

## 3. Verification Summary (All Passed, `0` FAIL)

1. **C++17 ASan+UBSan Host Tests (`test_f43_09.cpp`):**
   - `g++ 11.4 -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g -pthread`: **`419 checks, 0 FAIL`**
   - `clang++ 14 -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g -pthread` (`setarch -R` for Ubuntu 22.04 clang-14/kernel-6.8 ASLR): **`419 checks, 0 FAIL`**
   - Proves: SM8150 OSM descending ladder direction (Silver/Gold/Prime + scrambled/duplicate/turbo), cold `WindowServer` stall reproduction at `busy_floor=0` (`display_frames==0`), immediate `>= 1500 MHz` jump at `cpufreq_busy_floor=1500` (`display_frames==0`, `most >= 50`), `most == 49` idle preservation, thermal/SDP/screen-off safety override, `cpufreq_touch_boost_fix=1` 1.2 s tick math, 160 concurrent lock-free L1+L2 hits completing while `gCompilerLock` is held 120 ms, 8-thread double-checked compile deduplication (`1` miss), 256-entry L1 LRU cap + clone pointer ownership, 300 concurrent atomic unique-tmp renames (`0` failures, `0` torn reads, `0644` mode, `0` `.tmp.*` leftovers), and live `mac13_f43_cmdline.txt` validation.
2. **C11 ASan+UBSan Strict Header Check (`vayu_mac13_f43_cpufreq_logic.h`):**
   - `gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined`: **`ok=1 payload=3243 +355=3598/4095 tokens=177 dup=0 busy_floor_khz=1500000`**.
3. **2-Pass Patcher Idempotency & Brace Checks (on temp copies of live files from `build`):**
   - `apply_f43_09_mac13_cpufreq.py`: `--check` `6` -> Pass 1 `6` -> Pass 2 `0` -> `--check` `0`, `0` brace errors.
   - `apply_f43_09_mac13_metal_cache.py`: `--check` `4` -> Pass 1 `4` -> Pass 2 `0` -> `--check` `0`, `0` brace errors.
4. **Real `arm64-apple-macos13.4` + Mesa 25.0.7 Cross-Compilation of Patched `compiler.cpp` (on `build` in scratch `/tmp`):**
   - `xnu-clang++ -arch arm64 -target arm64-apple-macos13.4 -isysroot MacOSX13.3.sdk -stdlib=libc++ -std=c++17 -O2 -Wall -Wextra -Werror -DHAKIOS_METAL_IOKIT -DHAKIOS_METAL_MESA -DHAKIOS_METAL_CACHE_BUILD='"e3c879ece65d8b89f3a3623e"' -c`:
   - **PASS** (`Mach-O 64-bit arm64 object`, `168,584 B`, **`0` warnings, `0` errors**).
5. **Shader Cache Harvester & `b-aqua/hmcache` Audit (`harvest_mac13_shaders.py`):**
   - `selftest`: **PASS**.
   - `inspect --dir /mnt/ios27/b-aqua/hmcache`: parsed **`179/179` `.stage` + `2/2` `.kernel` (`7,573,030 B`, `0` rejected)** to the exact last byte and accurately flagged `INCOMPATIBLE_LEGACY_BAQUA_KEYS` (`exit=2`).

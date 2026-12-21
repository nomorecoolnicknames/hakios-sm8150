# F44-03 — macOS 13.4 P0 Black Desktop Killer (`HakiosMetal` `[[color(1)]]` Framebuffer-Fetch Fallback + Non-Blocking `specialise:` + Cache Key Pin)

**Deliverables directory:** [`/home/vlad/brawl2/f44-work/f44_03_mac13_metal_aqua/`](file:///home/vlad/brawl2/f44-work/f44_03_mac13_metal_aqua/)  
**Audited live targets (read-only on `build`, verified on temp copies):**
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/src/render.cpp`
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/src/compiler.cpp`
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/HakiosMetalCA.m`
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/Makefile`

**Compliance:** Zero edits to `build` live trees; zero Codex; zero DualSense; zero secrets; all behavioral overrides strictly opt-in (`default 0`).

---

## 1. Root Causes Solved

1. **P0 Blocker — `377/377` Refused CoreAnimation `fixed_frag_lpf_cpf` Draws (`99.8%` Black Desktop):**
   - `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` (`305` draws) and `fixed_vert_lpf_gen+fixed_frag_lpf_cpf` (`72` draws) retained a framebuffer-fetch slot reading `[[color(1)]]` (`kt.fbTarget == 2`).
   - On single-attachment render passes (`colorAttachments[1] == nullptr`), `render.cpp:649-656` (`stageTextures`) hard-failed, and `HakiosMetalCA.m:9599-9604` called `hakios_metal_cb_refuse()` — aborting the **entire `MTLCommandBuffer`**.
2. **P0/P1 Performance — `32.7 s` `gCompilerLock` Stall in `specialise:` + `MACOS_CACHE_BUILD` Overwrite:**
   - `HakiosMetalCA.m:8552-8602` kept `_specialised` strictly per-pipeline-instance (zero cross-pipeline sharing), spawned `hakios.metal.specialise` at default QoS with no foreground yield, and repeatedly compiled `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` (`11.7–32.7 s`) only to shrink `24,160 -> 23,872` words (`1.2%`).
   - `compiler.cpp:1891-1921` held `gCompilerLock` across both preamble retry passes AND disk `stageCacheSave()` / `kernelCacheSave()` (`fsync()`), starving foreground pipelines (`SimpleColorVertex+SimpleColorFragment` stalled `30,218.25 ms`).
   - `HakiosMetalCA.m:8519` used `strstr(args, "metal_nospec") != NULL`, falsely treating `metal_nospec=0` as disabled.
   - `hakios-metal/Makefile:168` used `MACOS_CACHE_BUILD := $(shell ...)`, unconditionally overwriting environment-exported `MACOS_CACHE_BUILD` during `./build-macos.sh` (producing `1f6f31ed14d979eb6889ce44` instead of pinned `e3c879ece65d8b89f3a3623e`).

---

## 2. Deliverables & Exact Changes

| File | Purpose |
|---|---|
| [`vayu_mac_metal_f44_logic.hpp`](file:///home/vlad/brawl2/f44-work/f44_03_mac13_metal_aqua/vayu_mac_metal_f44_logic.hpp) | Pure C++17 host-testable policy header: boot-arg/env parser (`macos_fb_fetch_null`, `metal_fb_null`, `metal_nospec`, `MACOS_CACHE_BUILD` pin), `fbTarget` null-fallback state machine, GMEM `open_->read` mask guard, once-per-pipeline logger deduplicator, 128-bit `SpecCacheKey` + thread-safe bounded LRU `SpecProgramCache`, `SpecEfficiencyTracker`, and foreground-first `CompilerPriorityGate`. |
| [`apply_f44_03_mac_metal_aqua.py`](file:///home/vlad/brawl2/f44-work/f44_03_mac13_metal_aqua/apply_f44_03_mac_metal_aqua.py) | 2-pass idempotent, C/C++/ObjC brace-checked patcher (17 marker-guarded hunks across `render.cpp`, `compiler.cpp`, `HakiosMetalCA.m`, and `Makefile`). |
| [`test_f44_03.cpp`](file:///home/vlad/brawl2/f44-work/f44_03_mac13_metal_aqua/test_f44_03.cpp) | C++17 ASan+UBSan host test suite (`490` assertions covering all policies, thread safety, lock priority inversion, LRU eviction, and the 377-draw CoreAnimation scenario). |
| [`REPORT.md`](file:///home/vlad/brawl2/f44-work/f44_03_mac13_metal_aqua/REPORT.md) | This summary, build/pin instructions, and full verification results. |

### 2.1 `hakios-metal/src/render.cpp` (4 Hunks)
- **Opt-in `fbFetchNullModeF44()` (`HAKIOS_METAL_FB_FETCH_NULL` / `MACOS_FB_FETCH_NULL` / `METAL_FB_NULL`, default `0`):**
  - Mode `0` (default): exact upstream refusal for any missing `[[color(N)]]` attachment.
  - Mode `1` (`macos_fb_fetch_null=1` or `metal_fb_null=1`): allows fallback to the existing 1×1 zero-RGBA `CommandQueue::nullTexture` when `kt.fbTarget >= 2` (`[[color(1+)]]`) and `colorAttachments[idx] == nullptr`. Keeps `[[color(0)]]` strictly exact on color passes, while safely handling depth-only passes (`!passHasAnyColorF44(pass) && pass.depth != nullptr`).
  - Mode `2` (`macos_fb_fetch_null=2`): diagnostic override allowing `[[color(0)]]` fallback too.
- **`CommandBuffer::draw()` (`F44_03_DRAW_BIND_FB_NULL`):** binds `queue_.nullTexture(&why)` into `with->textures[i]` + sets `with->nullMask |= 1u << i` for eligible missing `fbTarget` slots so `draw()`'s `use(*t->buffer(), false)` + `keep(t->buffer())` keeps the null BO alive for the GPU submission.
- **`stageTextures()` (`F44_03_STAGE_TEXTURES_FB_NULL`):** emits `ntex->sampledDescriptor()` (1×1 zero sysmem descriptor — **never** patched with GMEM `kGmemBase` even during GMEM tiled passes!), pushes `ntex` into `out->used`, and logs once per `(stageName, colorIdx)` via bounded thread-safe `logFbFetchNullOnceF44()`.
- **GMEM `open_->read` guard (`F44_03_GMEM_READ_MASK_GUARD`):** only sets `open_->read |= 1u << (ft - 1u)` when `passColorTextureF44(pass, ft - 1u) != nullptr`.

### 2.2 `hakios-metal/src/compiler.cpp` (6 Hunks — Preserves Full `F43-09` L1-256 + L2-Stat Cache!)
- **Dead `[[color(1+)]]` pruning in `lowerFbRead()` (`F44_03_LOWER_FB_READ_DCE`, `F44_03_SKIP_UNUSED_TXF_MS_FB`):** runs `nir_opt_constant_folding(nir); nir_opt_dead_cf(nir); nir_opt_dce(nir);` after `nir_lower_fb_read(nir)` and removes any unused `nir_texop_txf_ms_fb` (`nir_def_is_unused(&fb->def)`) before claiming `fbTargets[slot]`. All live multi-RT shaders remain completely intact.
- **Foreground-first `CompilerGateF44` (`F44_03_COMPILER_PRIORITY_GATE`, `F44_03_COMPILE_AIR_GATE`, `F44_03_COMPILE_STAGE_GATE`):**
  - Preserves all 4 `F43_09_*` hunks (lock-free L1-256 + `stat()`-validated L2 cache lookup BEFORE acquiring `gCompilerLock`, plus double-checked lookup after acquiring).
  - Foreground compiles (`compileAir` and `compileStage` with `known == nullptr`) increment `gForegroundCompilesWaitingF44` and take priority ahead of background `specialise:` (`known != nullptr`).
  - Background `specialise:` calls `gate.yieldAndRelock()` between the with-preamble and without-preamble compile passes so waiting foreground pipelines (`SimpleColor*`) cut in immediately.
  - Releases `gCompilerLock` (`gate.unlock()`) BEFORE `stageCacheSave()` / `kernelCacheSave()` disk `write()+fsync()+rename()`.

### 2.3 `userland/src/HakiosMetalCA.m` (6 Hunks)
- **Boot-arg forwarding (`F44_03_BOOTARG_FB_FETCH_NULL`):** whole-token parses `macos_fb_fetch_null=` / `metal_fb_null=` and forwards to `setenv("HAKIOS_METAL_FB_FETCH_NULL", ..., 0)`.
- **Exact `metal_nospec` parsing (`hm_spec_off`):** whole-token match so `metal_nospec=0` keeps specialization active while `metal_nospec` / `metal_nospec=1` disables it.
- **Process-wide specialization program cache (`F44_03_SPEC_GLOBAL_CACHE`, `F44_03_PIPELINE_SIG_HASH`, `F44_03_SPEC_PROGRAM_FOR`):**
  - Wraps specialized `hakios_metal_program *` in refcounted `HakiosMetalSpecEntryF44` (safe shared ownership under `-fno-objc-arc`).
  - Keys the bounded 256-entry LRU `gHmF44SpecCache` by 128-bit FNV-1a over `(pipelineSig [VS bitcode, VS constants, format, samples, blend, vertexDescriptor], fsAirHash, fsAirLen, fsConstants, specBinding, specBytes)` -> **`<1 ms` synchronous hits across pipelines** without touching `gCompilerLock` or spawning GCD work.
  - Moves `hakios.metal.specialise` to `QOS_CLASS_UTILITY` and yields via `hm_f44_wait_foreground_idle()` while `newRenderPipelineStateWithDescriptor:` is compiling (`F44_03_FG_COMPILE_TRACKER`).
  - Adds per-pipeline ineffective-specialization backoff (`>= 2000 ms` and `< 10%` word reduction twice consecutively pauses further no-op compiles on that pipeline while leaving genuine shrinks like `fixed_vert_lpf_gen` `32,000 -> 288` untouched).

### 2.4 `hakios-metal/Makefile` (1 Hunk — Deterministic `MACOS_CACHE_BUILD` Pin)
- Wraps `MACOS_CACHE_BUILD := $(shell ...)` in `ifeq ($(strip $(MACOS_CACHE_BUILD)),)` ... `endif` (`F44_03_MACOS_CACHE_BUILD_PIN`).
- **When unset:** computes the exact deterministic 24-hex SHA-256 of `src/compiler.cpp`, `include/hakios-metal/*.hpp`, and the linked Mesa/AIR `.a` archives.
- **When pinned (env or CLI):** honors `MACOS_CACHE_BUILD` cleanly in both `make` and `./build-macos.sh`:
  ```bash
  # Example rebuild with pinned cache-build key (preserves existing shader caches):
  export MACOS_SDK=/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk
  export MACOS_CACHE_BUILD=e3c879ece65d8b89f3a3623e
  ./build-macos.sh
  ```
- Recommended opt-in boot-arg for `mac13-f44` Aqua Desktop bring-up: `macos_fb_fetch_null=1` (or `metal_fb_null=1`).

---

## 3. Verification Results (All Passed, `0` FAIL)

1. **C++17 ASan+UBSan Host Test Suite (`test_f44_03.cpp`):**
   - `g++ 11.4 -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g -pthread`: **`490 PASS, 0 FAIL`**
   - `clang++ 14 -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g -pthread` (`setarch -R`): **`490 PASS, 0 FAIL`**
2. **2-Pass Idempotency & Brace Balance Verification (against temp copies of live `build` files):**
   - `--check` before: `17/17` hunks pending (`render.cpp` 4/4, `compiler.cpp` 6/6, `HakiosMetalCA.m` 6/6, `Makefile` 1/1), all brace checks `OK`.
   - Pass 1: `17/17` hunks applied, all brace checks `OK`.
   - Pass 2: `0/17` hunks applied (100% idempotent), all brace checks `OK`.
   - `--check` after: `0/17` hunks pending; all `4` `F43_09_*` markers confirmed preserved in `compiler.cpp`.
3. **Real `arm64-apple-macos13.4` Cross-Compilation (on `build` in scratch `/tmp`, against `MacOSX13.3.sdk` + Mesa 25.0.7, `-Wall -Wextra -Werror`):**
   - Patched `render.cpp`: **PASS** (`Mach-O 64-bit arm64 object`, `0` warnings, `0` errors).
   - Patched `compiler.cpp`: **PASS** (`Mach-O 64-bit arm64 object`, `0` warnings, `0` errors).
   - Patched `HakiosMetalCA.m`: **PASS** (`Mach-O 64-bit arm64 object`, `0` warnings, `0` errors).

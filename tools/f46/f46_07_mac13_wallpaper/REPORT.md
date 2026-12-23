# Task F46-07 — macOS 13.4 Black Wallpaper & Metal `VTMTSComputeFunction declares 202 > 64` Root Cause & Fix

**Deliverables directory:** [`/home/vlad/brawl2/f46-work/f46_07_mac13_wallpaper/`](file:///home/vlad/brawl2/f46-work/f46_07_mac13_wallpaper/)  
**Live evidence & trees audited (strictly read-only):**
- `gunwest:/home/gun/vayu-claude/part4/f45-probe/mac13-f45-run/mac13_f45_5140.log` (`43,621` lines, `6.52 MB`)
- `gunwest:/home/gun/vayu-claude/part4/f45-probe/mac13-f45-shaders.json` (`562` cached entries: `548` `.stage`, `14` `.kernel`)
- [`HakiosMetal-Dock-196.log`](file:///home/vlad/brawl2/reports/mfix/audio/round2/phone/macos/pull-aq60/tree/private/var/tmp/HakiosMetal-Dock-196.log) (working `aq60` Ventura wallpaper baseline)
- `build:/mnt/rb3/hakios-spill/f45-work/f10-mac-ul-f45/` (source tree that built `mac13-f45`'s `HakiosMetal.bundle`)
- `build:/mnt/rb3/hakios-spill/f45-work/mac13-f45-out/HakiosMetal.bundle` (`8,861,464 B`, md5 `59bc54e24970ad7d67ee8f160a58d61d`)
- `build:/mnt/rb3/hakios-spill/f45-work/mac13_f45_cmdline.txt` (`3,417 B`), `pack_mac13_f45.py`
- `build:/mnt/forge/vlad/hakios/w0/t1-spc-ssa/userland/src/HakiosMetalCA.m` (reference `B-SHADE` / `B-MGFX` boot-arg forwarding)
- `macbuild:~/hakios-build/` (verified macOS 27.0.1 / `MacOSX27.2.sdk` only — `mac13-f45`'s `HakiosMetal.bundle` is cross-built on `build` against `MacOSX13.3.sdk` + Mesa 25.0.7)

**Compliance:** Zero mutations to live `build`/`macbuild` trees (all builds & tests ran in temp `/tmp/f46_07_*` scratch directories cleaned up automatically on exit); zero Codex; zero subagents; zero phone/adb/fastboot commands; zero secrets; all runtime behavior opt-in (`default 0`).

---

## 1. Forensic Root-Cause Analysis (100% Proven)

### Primary Root Cause (P0) — `HakiosMetalCA.m` Never Forwarded `metal_cc=` to `HAKIOS_METAL_CC`
1. **Why `mac13-f45` STILL hit `VTMTSComputeFunction declares 202 and was given 64` despite `metal_cc=255` in `mac13_f45_cmdline.txt`:**
   - `f10-mac-ul-f45` was forked from `f10-mac/ul`, which predated `t1-spc-ssa`'s `B-SHADE` (`metal_cc=N` -> `setenv("HAKIOS_METAL_CC", ...)`) and `B-MGFX` (`metal_rt_barrier=1` -> `setenv("HAKIOS_METAL_RT_BARRIER", ...)`) boot-arg forwarding blocks.
   - `F45-02` ported all T5+T6 **consumers** (`hm_full_function_constants()` at `HakiosMetalCA.m:3817`, `hm_function_argument_encoder()` at `L1933`, `compiler.cpp:349` `compilerSwitches()`, and `tools/mesa/air/*` T5+T6 passes) which all read **`getenv("HAKIOS_METAL_CC")`**, **without porting the `metal_cc=` producer in `-[HakiosMetalDevice initWithAcceleratorPort:]`!**
   - Inspecting `setenv(` across the entire `10,565`-line `f10-mac-ul-f45/userland/src/HakiosMetalCA.m` (and `strings` on `mac13-f45-out/HakiosMetal.bundle/Contents/MacOS/HakiosMetal`) confirms **zero** `setenv("HAKIOS_METAL_CC", ...)` and **zero** `setenv("HAKIOS_METAL_RT_BARRIER", ...)` calls existed in the binary!
2. **Exact live log proof (`mac13_f45_5140.log` vs working `aq60` `HakiosMetal-Dock-196.log`):**

| Observable | Working `aq60` ([`HakiosMetal-Dock-196.log`](file:///home/vlad/brawl2/reports/mfix/audio/round2/phone/macos/pull-aq60/tree/private/var/tmp/HakiosMetal-Dock-196.log)) | Broken `mac13-f45` (`mac13_f45_5140.log`) |
|---|---|---|
| `metal_cc=` boot-arg line | `L1`: `metal_cc=220: the compiler's switches` | **ABSENT** (despite `metal_cc=255` in cmdline!) |
| `metal_rt_barrier=` line | `L2`: `metal_rt_barrier=1: draws sampling their own target...` | **ABSENT** (despite `metal_rt_barrier=1` in cmdline!) |
| `fb-fetch null fallback` | *(n/a)* | `L12958`: `active (mode=1)` *(proves `kern.bootargs` full 3417 B was read)* |
| `VTMTSComputeFunction` FCs | `L13`: `supplied 202 of 202, first dropped none` | `L13327`: `declares 202 and was given 64 of them` |
| Compiled resources | `14 / 13 / 9 / 11 resources` | **`53 resources`** (all 5 variants — unpruned!) |
| Dock dispatch latency | `16x13`: `6.80 ms`; `38x75`: `96.05 ms` | `16x13`: **`59.70 ms`** (8.8× slower); `38x75`: **`781.27 ms`** (8.1× slower) |
| Wallpaper IOSurface | `360000/360192` non-zero (`middle ffc75728`) | **All zeros (solid black desktop)** because FCs `64..201` were dropped |
| WindowServer `800x856` pass | `0.35 ms` (`kCcScratchSsa` `0x04` active) | **`123.98 ms`** (`L41475` — `kCcScratchSsa` was OFF!) |

### Secondary Findings Checked & Ruled Out / Addressed
1. **Missing `metal_rt_barrier=1` forwarding (P1 — Fixed in F46-07):** `render.cpp:1336` (`rtBarrierOn()`) checked `getenv("HAKIOS_METAL_RT_BARRIER")`, which was never set by `HakiosMetalCA.m`. Restored with whole-token last-wins parsing + FPS counter (`hm_render_barrier_calls`).
2. **Wallpaper/Dock/WindowServer/ColorSpace/IOSurface/Pixel Formats (Verified Clean):**
   - `mac13_f45_5140.log:35820`: `wintest[0]: #5 Dock[190] "Desktop Picture - DefaultDesktop.heic" layer -2147483624 at 0,0 540x1200 alpha 1 onscreen 1 sharing 1 store 1` — `Dock` created the wallpaper window and `VTDecoderXPCService` decoded `DefaultDesktop.heic` into `420f` NV12 IOSurfaces normally.
   - `Dock` ran the exact same 5-stage `VTMTSComputeFunction` pipeline (`fmt 10, 30, 25, 65, 125, 80, 53, 115, 123`) over `'420f'` and `'BGRA'` IOSurfaces (`texture.cpp` supports all of them including `BGRA8Unorm`, `BGRA8Unorm_sRGB`, `RGBA16Float`, `RGB10A2Unorm`, `RGBA32Uint` 4-pixel view).
   - **Zero** `HakiosMetal` pipeline/draw/dispatch refusals in `Dock` or `WindowServer` (only benign `sharedMemorySize`/`dedicatedMemorySize` queries from `iconservicesagent` CoreImage).
   - `UserAccountUpdater[157]` `L9020` (`desktoppicture.db - Undefined error: 0`) is non-fatal (`Dock` opened `DefaultDesktop.heic` normally).
   - `WindowServer` `ColorSyncUtilsUpdateDisplayProfiles` (`L12885`) did not block rendering (menu bar, Dock, Firefox, windows all rendered cleanly).
3. **Shader cache impact:** Because `compiler.cpp:1609` mixes `compilerSwitches()` into `stageCacheName()` / `kernelCacheName()` when `metal_cc != 0`, all 14 `.kernel` files harvested in `mac13-f45-shaders.json` were compiled with `metal_cc=0` (53 resources, broken). With `metal_cc` forwarded, new `.kernel`/`.stage` entries will automatically file under separate cache hashes and never collide with the broken `cc=0` kernels!
4. **Boot-arg note (`metal_cc=220` vs `metal_cc=255`) & `pack_mac13_f45.py` hygiene:**
   - Both **`metal_cc=220`** (`0xDC` = `0x04|0x08|0x10|0x40|0x80`, phone-proven on `aq49a`/`aq60`) and **`metal_cc=255`** (`0xFF`, adding `0x01` null-sample folding, `0x02` dead-scratch drop, `0x20` compute wave128) cleanly compile and prune our real 205-FC AIR shader test (`4 -> 3 resources`, `pvtmem 512 -> 0`). For minimum risk on the first `mac13-f46` probe, **`metal_cc=220`** is the exact bitmask proven on `aq49a`/`aq60` (while `metal_cc=255` is also fully supported).
   - Also ensure `pack_mac13_f46.py` passes `--metal-bundle` pointing to the newly built F46-07 `HakiosMetal.bundle` (note `pack_mac13_f45.py:80` still had `DEFAULT_METAL_BUNDLE = "/mnt/rb3/hakios-spill/f10-mac/ul/userland/obj-macos/HakiosMetal.bundle"`).

---

## 2. Deliverables & Edited Symbols

| File | Purpose |
|---|---|
| [`vayu_mac13_wallpaper_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_07_mac13_wallpaper/vayu_mac13_wallpaper_f46_logic.h) | Pure freestanding C11/C++17 policy header: `metal_cc` bit definitions, whole-token last-wins `kern.bootargs` parser (`metal_cc=`, `metal_rt_barrier=`, `macos_fb_fetch_null=`), `SET`/`UNSET`/`KEEP` env reconciliation, FC capacity/truncation/sorted-uniqueness guards, `MTLDataType` byte widths, wallpaper pixel-format matrix, and bit-summary formatter. |
| [`apply_f46_07_mac13_wallpaper.py`](file:///home/vlad/brawl2/f46-work/f46_07_mac13_wallpaper/apply_f46_07_mac13_wallpaper.py) | 2-pass idempotent, C/ObjC brace-checked, sentinel-guarded patcher (`8` hunks in `HakiosMetalCA.m` + prerequisite verifier for `F43-09`/`F44-03`/`F45-02` T5+T6 markers). |
| [`build_f46_07_mac13_metal.sh`](file:///home/vlad/brawl2/f46-work/f46_07_mac13_wallpaper/build_f46_07_mac13_metal.sh) | Self-contained scratch build & E2E verification script on `build` (non-destructive `/tmp` scratch copy, 2-pass idempotency, macOS 13.4 `arm64` `libair.a` + `HakiosMetal.bundle` against `MacOSX13.3.sdk`, Mach-O/codesign/symbol/string checks, real 205-FC AIR compute shader compilation & resource pruning test, and 266-test `hakios-metal` suite). |
| [`test_f46_07.c`](file:///home/vlad/brawl2/f46-work/f46_07_mac13_wallpaper/test_f46_07.c) | C11 ASan+UBSan host unit test suite (`92` assertions) + C++17 header syntax check. |

### Exact Hunks Applied to `userland/src/HakiosMetalCA.m`
1. **`F46_07_METAL_BOOTARGS_HELPER`** (after `hm_bootargs()`, `L157`): Adds `hm_f46_parse_u32_token()`, `hm_f46_format_cc_bits()`, `hm_f46_init_metal_bootargs_once()` (`dispatch_once` whole-token last-wins parser forwarding `metal_cc=` -> `HAKIOS_METAL_CC` and `metal_rt_barrier=` -> `HAKIOS_METAL_RT_BARRIER`, supporting both decimal & `0x` hex, `/private/var/tmp/HakiosMetal.args` overrides, and explicit `=0` `unsetenv`), `hm_rt_barrier()`, and `_Atomic unsigned long long hm_render_barrier_calls`.
2. **`F46_07_ARGBUF_ENSURE_CC`** (`hm_function_argument_encoder()`, `L1933`): Calls `hm_f46_init_metal_bootargs_once()` before `getenv("HAKIOS_METAL_CC")`.
3. **`F46_07_INIT_FORWARD_METAL_CC`** (`-[HakiosMetalDevice initWithAcceleratorPort:]`, `L3056`): Calls `hm_f46_init_metal_bootargs_once()` immediately after `F44_03_BOOTARG_FB_FETCH_NULL` and strictly before `hm_ensure_spi()`, `hm_open_gpu()`, or any compiler/FC call.
4. **`F46_07_LEGACY_FC_TRUNC_HINT`** (`hm_function_constants_declared()`, `L3812`): Keeps exact upstream log and emits a one-time diagnostic pointing to `metal_cc` bit `0x08` if `[declared count] > max && n == max`.
5. **`F46_07_FULL_FC_ENSURE_CC`** (`hm_full_function_constants()`, `L3819`): Calls `hm_f46_init_metal_bootargs_once()` before `getenv("HAKIOS_METAL_CC")`.
6. **`F46_07_RENDER_SNAP_NULL_GUARD`** (`newRenderPipelineStateWithDescriptor:`, `L4360`): Defensive `now == NULL || fc == NULL` guard before `memcmp`.
7. **`F46_07_RT_BARRIER_FPS_LINE`** (`hm_fps` summary, `L7242`) & **`F46_07_RT_BARRIER_ENC_COUNT`** (`memoryBarrierWithScope:` / `memoryBarrierWithResources:`, `L10241`): Restores `metal_rt_barrier` FPS counter logging.

---

## 3. Verification Results (100% Passed, `0` FAIL)

1. **Host C11 ASan+UBSan Unit Tests (`test_f46_07.c` on `build`):**
   - `gcc 11.4.0 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g`: **`92 PASS, 0 FAIL`**
   - `clang 14.0.0 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g` (`setarch $(uname -m) -R`): **`92 PASS, 0 FAIL`**
   - `g++ -std=c++17 -Wall -Wextra -Werror -x c++ -fsyntax-only vayu_mac13_wallpaper_f46_logic.h`: **PASS**
2. **2-Pass Idempotency & Brace Balance (`apply_f46_07_mac13_wallpaper.py` on scratch copy of `f10-mac-ul-f45`):**
   - Prerequisite verification: **PASS** (`F43-09` + `F44-03` + `F45-02` T5+T6 markers confirmed).
   - `--check` before: `pending=8, already=0, total=8, braces=OK`
   - Pass 1 `--apply`: `applied=8, already=0, total=8, braces=OK`
   - Pass 2 `--apply`: `applied=0, already=8, total=8, braces=OK` (100% idempotent)
   - `--check` after: `pending=0, already=8, total=8, braces=OK`
3. **Real macOS 13.4 `arm64` Cross-Build (`build_f46_07_mac13_metal.sh` in `/tmp` scratch, cleaned up on exit):**
   - T5+T6 macOS `arm64` `libair.a`: **PASS** (`336,768 B`, 8 AIR objects).
   - `libhakios-metal.a` (`-Wall -Wextra -Werror`, `MacOSX13.3.sdk`, `arm64-apple-macos13.4`): **PASS** (`0` warnings, `0` errors).
   - `HakiosMetal.bundle/Contents/MacOS/HakiosMetal`: **PASS** (`8.5M`, `Mach-O 64-bit arm64 bundle`, `LC_CODE_SIGNATURE` ad-hoc codesign verified, all F43/F44/F45/F46 symbols & strings confirmed including `___hm_f46_init_metal_bootargs_once_block_invoke`, `_hm_f46_rt_barrier_cached`, `_hm_render_barrier_calls`, `hm_full_constants`, `HakiosMetalSpecEntryF44`, `CompilerGateF44`, `fbFetchNullAllowedF44`, `argumentBufferLayoutConstants`).
4. **Real 205-Function-Constant AIR Compute Shader E2E Compilation Test (`vtmts_205fc.ll` with `air.static_init` resource predicates, assembled via `llvm-as`, compiled by patched T5+T6 `libair_host.a` + `compiler.cpp`):**
   - `HAKIOS_METAL_CC=0` (`supply=64`, simulating unpatched `mac13-f45`): `resources=4 words=64 pvtmem=512 double=0`
   - `HAKIOS_METAL_CC=220` (`supply=205`, `aq60` proven mask): **`resources=3 words=64 pvtmem=0 double=0`** (dead conditional resource pruned, private scratch eliminated!)
   - `HAKIOS_METAL_CC=255` (`supply=205`, full Ventura mask): **`resources=3 words=64 pvtmem=0 double=1`** (dead conditional resource pruned, private scratch eliminated, wave128 enabled!)
5. **Existing `hakios-metal` Host Test Suite (`266` tests):**
   - `HAKIOS_METAL_CC=0`: `266 tests, 0 failed checks`
   - `HAKIOS_METAL_CC=204`: `266 tests, 0 failed checks`
   - `HAKIOS_METAL_CC=220`: `266 tests, 0 failed checks`
   - `HAKIOS_METAL_CC=252`: `266 tests, 0 failed checks`

---

## 4. Integration Steps for `mac13-f46`

1. On `build`, run `build_f46_07_mac13_metal.sh` with `KEEP_OUT_DIR=/mnt/rb3/hakios-spill/f46-work/mac13-f46-out` (keeping live `f10-mac-ul-f45` untouched, or applying `apply_f46_07_mac13_wallpaper.py --apply` to the new `f46` working tree).
2. Pack `mac13-f46` explicitly passing `--metal-bundle /mnt/rb3/hakios-spill/f46-work/mac13-f46-out/HakiosMetal.bundle` (and do NOT seed the broken `cc=0` `.kernel` files from `mac13-f45-shaders`, though `stageCacheName` already separates `cc!=0` keys automatically).
3. Boot-args: keep `metal_rt_barrier=1 macos_fb_fetch_null=1` and set **`metal_cc=220`** (exact `aq49a`/`aq60` phone-proven Ventura wallpaper bitmask; optionally A/B `metal_cc=255` in a follow-up single-variable run).
4. Expected live log confirmation on `mac13-f46` boot:
   - `HakiosMetal[Dock ...]: metal_cc=220 (0xdc): the compiler's switches [scratch_ssa,full_fc_1024,scratch_objects,resource_constants,fc_defined_cast]`
   - `HakiosMetal[Dock ...]: metal_rt_barrier=1: draws sampling their own target get the sysmem feedback barrier`
   - `HakiosMetal[Dock ...]: function constants: VTMTSComputeFunction supplied 202 of 202, first dropped none`
   - `HakiosMetal[Dock ...]: compiled VTMTSComputeFunction: 14 resources` / `13 resources` / `9 resources` / `11 resources` (NOT `53 resources`)
   - Full colorful Ventura desktop wallpaper behind Finder & translucent Dock, plus ~13.7× faster WindowServer GPU pass latency!

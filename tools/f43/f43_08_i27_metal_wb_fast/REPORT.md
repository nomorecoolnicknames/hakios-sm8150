# F43-08 Report — Fast Zero-WC-Read Metal Shadow Writeback (`vayu_metal_wb_fast=1`)

**Target:** POCO X3 Pro (`vayu`, SM8150, Adreno 640), iOS 27 (`HakiosMetal.arm64e`, `pac_ret=0`)  
**Problem (R43-06):** `fps: ... surface copies on the processor: ... 9 written back in 5211 ms` (~579 ms/surface CPU stall in `HakiosMetal` shadow writeback).  
**Safety Policy:** Strictly opt-in behind `vayu_metal_wb_fast=1` (default `0`, implied by `vayu_i27_f43=1`, explicitly overrideable via `vayu_metal_wb_fast=0` or `HAKIOS_METAL_WB_FAST=0/1`). RT-UBWC remains strictly OFF (`F41_06_CA_NO_RT_UBWC`, `F41_06_TEX_NO_RT_UBWC`), `pac_ret=0` preserved, zero live tree edits, zero secrets.

---

## Root-Cause Breakdown & Fixes (Verified on Live `macbuild` Anchors)

1. **Uncached WC-RAM CPU Reads in `hm_shadow_merge_diff()` (`HakiosMetalCA_f40.m:5361-5374, 5450-5458`):**
   - **Root Cause:** For every partially-changed 16B vector, `hm_shadow_merge_diff()` executed `vld1q_u8(surface + i)` directly on `surface` (`kIOMapWriteCombineCache` uncached IOSurface memory), draining the ARM64 write-combine buffer and triggering catastrophic ~500 ms uncached bus stalls. Additionally, when `!fullRT && !haveBase`, `memcpy(now, surface, bytes)` read the entire uncached IOSurface before `hakios_metal_texture_read()`.
   - **Fix (`hm_shadow_merge_diff_zero_wc_read` / `vayu::metal_wb::mergeDiffZeroWcRead`):**
     - Compares **only** cached `now` against cached `_shadowBase` in a 64B → 16B → 4B → 1B hierarchy.
     - Unchanged 64B cachelines: **0 WC reads, 0 WC writes**.
     - All-64B / all-16B changed chunks: sequential `vst1q_u8` write-combine bursts (**0 WC reads**).
     - Partial 16B chunks: writes changed 4B pixels (when all 4 bytes differ) or changed individual bytes (`if (now[p] != base[p]) surface[p] = now[p]`) — **ZERO loads from `surface`**, while preserving adjacent untouched bytes bit-exact for concurrent external writers.
     - Active-bytes-only row iteration eliminates the pre-read `memcpy(now, surface/_shadowBase, bytes)` copy and never touches unaligned row padding.

2. **Duplicate Shadow Writebacks per CommandBuffer (`HakiosMetalCA_f40.m:6719-6736, 7484-7490, 7621-7628, 8508-8510`):**
   - **Root Cause:** `[_writeBacks containsObject:texture]` compared `HakiosMetalTexture *` ObjC object identity, failing to deduplicate texture views (`_parent`), aliases sharing the same underlying `hakios_metal_texture *`, or multiple wrappers referencing the same `(IOSurfaceRef, plane)` across multi-pass CBs — causing the same shadow surface to be written back multiple times per CB.
   - **Fix (`F43_08_CA_WB_DEDUP` / `vayu::metal_wb::WriteBackDedupRing<64>`):**
     - Canonicalizes texture views via `-hakiosRootShadowTexture` (walks `_parent` to root).
     - Deduplicates `_writeBacks` in `-hakiosWriteBackAtCompletion:` by pointer equality on canonical root object, underlying `_texture` (`hakios_metal_texture *`), and `(IOSurfaceRef, plane)` (latest writer updates slot + max `expectedGen`), guaranteeing **at most 1 writeback per surface+plane per CommandBuffer**.

3. **Redundant Writebacks on Clean or Unchanged Surfaces (`HakiosMetalCA_f40.m:5413-5469`):**
   - **Root Cause:** Writebacks ran unconditionally even if the surface was clean or if the GPU re-rendered identical pixel contents, always acquiring an exclusive `IOSurfaceLock` and rewriting the entire buffer.
   - **Fix (`ShadowDirtyTracker` / `_shadowDirty`, `_shadowWriteGen`, `_shadowFlushedGen`, `_shadowHash`):**
     - Monotonic atomic generation counter `_shadowWriteGen` incremented on render (`hm_shadow_targets`), compute (`dispatchThreadgroups:` with `raccess & 2`), blit (`copyFromTexture:`), and CPU (`replaceRegion:`), recorded per CB slot in inline `_writeBackGens[64]` (safe for pipelined in-flight CommandBuffers without losing CB2's flush when CB1 completes!).
     - Clean textures skip in O(1) before `Texture::read()` or `IOSurfaceLock`.
     - For dirty textures, rows are checked against `_shadowBase` with rolling 64-bit content hashing (`hm_shadow_hash64_update/final`); `IOSurfaceLock` is acquired **lazily** on the first dirty row, so unchanged frames incur **0 `IOSurfaceLock`, 0 WC reads, 0 WC writes, and 0 IOSurface seed bumps**.

4. **WC-RAM Read Stall & Double-Copy Avoidance in `Texture::read()` (`texture.cpp:743` ios27 / `:715` scion-kernel) & `hakiosWriteBackShadow()`:**
   - **Root Cause:** `Texture::read()` copied GPU Write-Combined BO memory row-by-row with generic `memcpy`, and `hakiosWriteBackShadow()` read the full 10 MB frame into a 10 MB `_shadowScratch` (`now`) before re-reading it from DRAM into `surface`.
   - **Fix:**
     - `Texture::read()` (`F43_08_TEX_READ_WC_STREAM`): when `HAKIOS_METAL_WB_FAST=1`, uses `vayu::metal_wb::readWcRectStreaming()` — 16B-aligned ARMv8.0-A non-temporal 64B burst loads (`ldnp q0, q1` + `ldnp q2, q3`, zero PAC instructions) with a contiguous fast path when `dstRowBytes == srcPitch == row`.
     - `hakiosWriteBackShadowIfNeeded:` streams GPU readback in **L1-cache-resident ≤32 KB strips** (`_shadowScratch` shrinks from ~10 MB to ≤32 KB!), fuses hashing + cached diff + zero-WC-read surface update + in-place `_shadowBase` update while each strip is still hot in L1 D-cache, eliminating the full-frame double copy (`now` + `surface`).

---

## Deliverables in `/home/vlad/brawl2/f43-work/f43_08_i27_metal_wb_fast/`

| File | Description |
|---|---|
| [vayu_metal_wb_f43_logic.hpp](file:///home/vlad/brawl2/f43-work/f43_08_i27_metal_wb_fast/vayu_metal_wb_f43_logic.hpp) | Pure C++17 header: `parseWbFastBootArgs`, `metalWbFastEnabled`, zero-WC-read `mergeDiffZeroWcRead` / `mergeDiffZeroWcReadSink`, `readWcRowStreaming` / `readWcRectStreaming` (AArch64 `ldnp` 64B burst), 64-bit streaming hash, `WriteBackDedupRing<64>`, `ShadowDirtyTracker`, and end-to-end `executeFastWriteBack` L1-strip pipeline. |
| [apply_f43_08_metal_wb.py](file:///home/vlad/brawl2/f43-work/f43_08_i27_metal_wb_fast/apply_f43_08_metal_wb.py) | Brace-checked, 2-pass idempotent patcher for `hakios-metal/src/texture.cpp`, `hakios-metal/include/hakios-metal/vayu_metal_wb_f43_logic.hpp`, and `HakiosMetalCA_f40.m`. Preserves `F41_06_CA_NO_RT_UBWC` & `F41_06_TEX_NO_RT_UBWC`. |
| [test_f43_08.cpp](file:///home/vlad/brawl2/f43-work/f43_08_i27_metal_wb_fast/test_f43_08.cpp) | Host C++17 ASan+UBSan test suite with strict write-only `WriteOnlyWcSurface` read-counting wrapper verifying 0 WC reads, bit-exact partial/full/concurrent-write merges (including 200-iter fuzz & 1080×2400 full-res), 10→1 CB pointer dedup, pipelined dirty generation tracking, unaligned `rowBytes` padding canaries, streaming `Texture::read`, and full L1-strip pipeline. |
| [REPORT.md](file:///home/vlad/brawl2/f43-work/f43_08_i27_metal_wb_fast/REPORT.md) | This report. |

---

## Verification Results

1. **Host C++17 ASan + UBSan Tests (`-std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` on native `aarch64`):**
   - **AArch64 NEON + `ldnp` build:** `163 PASS, 0 FAIL` (0 warnings, 0 ASan/UBSan findings).
   - **Portable SWAR build (`-DVAYU_METAL_WB_FORCE_PORTABLE=1`):** `163 PASS, 0 FAIL` (0 warnings, 0 ASan/UBSan findings).
2. **Live `macbuild` `--dry-run` Anchor & 2-Pass Idempotency Verification (read-only, zero live edits):**
   - `ios27-arm64e-metal-20261122/hakios-metal/src/texture.cpp`: `2` hunks matched, brace delta `0`, pass-2 idempotency `0` diffs, `F41_06_TEX_NO_RT_UBWC` & `F41_06_TEX_CAND_RT` verified.
   - `scion-kernel/hakios-metal/src/texture.cpp`: `2` hunks matched, brace delta `0`, pass-2 idempotency `0` diffs.
   - `ios27-arm64e-metal-20261122/HakiosMetalCA_f40.m`: `13` hunks matched, brace delta `0`, pass-2 idempotency `0` diffs, `F41_06_CA_NO_RT_UBWC` & `F42_07_CA_GMEM_24` verified, 0 `vld1q_u8(surface` inside `hm_shadow_merge_diff_zero_wc_read`.
3. **Zero-Write Real Apple iPhoneOS SDK `arm64e` Compile & Assembly Check on `macbuild` (`-arch arm64e -fno-ptrauth-returns -O2`):**
   - Patched `HakiosMetalCA_f40.m`: `rc = 0`, 0 warnings, **`pac_ret = 0`** (`0` `pacibsp`/`retab`/`autibsp` in 69,975 asm lines).
   - Patched `texture.cpp` + `vayu_metal_wb_f43_logic.hpp`: `rc = 0`, 0 warnings, **`pac_ret = 0`** (`0` `pacibsp`/`retab`/`autibsp` in 28,149 asm lines), **`4` `ldnp` non-temporal burst instructions** emitted in `Texture::read()`.

---

## Expected Impact & Next Step

- Eliminates the ~500 ms/surface uncached WC-RAM read stall in `hm_shadow_merge_diff()`, collapses duplicate multi-pass shadow writebacks to `<= 1` per CB, skips clean/unchanged surfaces without `IOSurfaceLock`, and streams GPU BO reads via ARM64 `ldnp` 64B bursts into L1-resident strips — reducing the `9 written back in 5211 ms` stall by an expected **20×–100×** (from ~579 ms/surface down to single-digit milliseconds for dirty surfaces and ~0 ms for unchanged/deduped passes).
- Apply via `apply_f43_08_metal_wb.py` on `macbuild`, rebuild with `build-native-metal-arm64e-f40.sh` (verify `pac_ret == 0`), and test via single-variable RAM probe with `vayu_metal_wb_fast=1` (or `vayu_i27_f43=1`).

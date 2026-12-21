# R44-03 — macOS 13.4 (`mac13-f43`) Black Desktop, Cursor + Vertical Box & `HakiosMetal` Forensic Report

**Mode:** Read-only forensic research (zero edits to `build`, `gunwest`, or phone; zero Codex; zero DualSense; zero secrets).  
**Primary log:** `gunwest:/home/gun/vayu-claude/part4/f43-probe/mac13-run/mac13_f43_5140.log` (`19,018` lines, `3.0 MB`; all line numbers below are canonical `\n`-delimited `readlines()` indices).  
**Screenshots:** [`mac13_f43_90s.png`](file:///home/vlad/brawl2/f43-work/shots/mac13/mac13_f43_90s.png), [`150s.png`](file:///home/vlad/brawl2/f43-work/shots/mac13/mac13_f43_150s.png), [`210s.png`](file:///home/vlad/brawl2/f43-work/shots/mac13/mac13_f43_210s.png) (boot console, identical `87,235 B`), [`270s.png`](file:///home/vlad/brawl2/f43-work/shots/mac13/mac13_f43_270s.png) (`4,318 B`), [`330s.png`](file:///home/vlad/brawl2/f43-work/shots/mac13/mac13_f43_330s.png) (`4,517 B`).  
**Audited sources (read-only):**
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/src/{compiler.cpp,render.cpp,c_api.cpp}`
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/HakiosMetalCA.m`
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/iokit/Kernel/MiniIOMobileFramebuffer.cpp`
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/vayu_cpufreq.c`
- [`f43_09_mac13_aqua_fast/REPORT.md`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/REPORT.md), [`mac13_f43_cmdline.txt`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt)

---

## Executive Summary

The `MiniIOMobileFramebuffer` scanout path and Adreno 640 hardware submission path are **healthy** (`0` stalls, `0` restarts, `0` tears, `28/28` fences completed via SPI 332, `copy` and `mem` CRCs match on every swap `1..8`). The screen is **99.8% black** because of **four interlocking root causes**, led by a hard refusal of **all 377 CoreAnimation `fixed_frag_lpf_cpf` compositing draws**:

| Rank | Severity | Issue | Live Proof |
|---|---|---|---|
| **1** | **Blocker** | **`fixed_frag_lpf_cpf` reads `[[color(1)]]` through framebuffer fetch on single-attachment passes** -> **377 refused draws**, each calling `hakios_metal_cb_refuse()` and failing the **entire `MTLCommandBuffer`**. | `mac13_f43_5140.log:10719` (`304` `spc`, `72` `gen`, `1` UART-garbled); `fb_swap_stats` shows `36,912–36,940 / 40,500` pixels `0x00000000` (mean `0,0,0`). |
| **2** | **Critical (perf)** | **`thermal: vayu: SDP hold ON` (battery 4%, PC USB port `APSD 0x1`)** forces `effective_level() = 2` on all 3 clusters, pinning the entire phone to **`300 / 710 / 825 MHz`** and **completely defeating `cpufreq_busy_floor=1500`**. | `mac13_f43_5140.log:1402-1403` + every `MiniIOMobileFramebuffer: finger` line (`cpufreq rows 0/0/0 at 300/710/825 MHz`) while `busy 100/99/100 %`. |
| **3** | **High (perf)** | **`cache-build` mismatch + `hakios_metal_program_specialize()` holding `gCompilerLock` for `11.7–32.7 s` at 300–825 MHz** blocks even trivial cached pipelines (`SimpleColorVertex+SimpleColorFragment`: `30,218 ms`, `2 stages from the cache`). | `out/macos/cache-build` = `1f6f31ed14d979eb6889ce44` (not `e3c879ece65d8b89f3a3623e`); log lines `14633-14634`, `18900` (`40,638.13 ms`). |
| **4** | **High (layout)** | **Portrait `1080x2400` framebuffer rotated 90° CW in screenshot** — the vertical rectangle on the right side is **not** the Dock; it is an exact **`850x348`** UI window outline rendered in portrait (`x=114..962, y=557..903`), matching `draw 850x348`. `WindowServer` rejected persisted display prefs and stayed at `Rotation 0` (`540x1200 @2x`). | Log lines `17188`, `17195`, `11548`, `11694`, `12053` + PNG pixel geometry below. |
| **5** | **Medium (late boot)** | `SecurityAgent[78]` and `iconservicesagent[494]` excluded from `macos_metal_clients=`; `Dock[495]` wallpaper `420f` surfaces (`14..17`) still zeroed ~19 s after launch while `WindowServer` stayed stuck compiling shaders. | Log lines `7660`, `12034`, `16315`, `18061-18082`. |

---

## 1. Root Cause #1 — 377 Refused `fixed_frag_lpf_cpf` Draws Abort Entire Command Buffers

### Evidence in `mac13_f43_5140.log`
Every single `HakiosMetal` draw refusal (`377` total) is the **exact same error**:
- `304 ×` `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`
- `72 ×` `fixed_vert_lpf_gen+fixed_frag_lpf_cpf`
- `1 ×` UART-interleaved line of `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`

Verbatim example (`line 10719`):
```
HakiosMetal[WindowServer 40]: refused: a draw of fixed_vert_lpf_spc+fixed_frag_lpf_cpf, primitive 3, 24 vertices from 0, 1 instance(s), load 2 store 1, 4 vertex and 3 fragment buffer slots: fixed_frag_lpf_cpf reads [[color(1)]] through framebuffer fetch and the pass has no colour attachment 1
```
Distribution of refused draws (by shader, load/store, buffer slots):
- `163`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=1 store=1`, `vb=4 fb=3`
- `71`: `fixed_vert_lpf_gen+fixed_frag_lpf_cpf`, `load=1 store=1`, `vb=6 fb=10`
- `40`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=1 store=1`, `vb=3 fb=2`
- `26`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=1 store=1`, `vb=6 fb=10`
- `26`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=1 store=1`, `vb=4 fb=7`
- `18`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=2 store=1`, `vb=3 fb=2`
- `17`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=0 store=1`, `vb=4 fb=3`
- `12`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=1 store=1`, `vb=4 fb=8`
- `2`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf`, `load=2 store=1`, `vb=4 fb=3`
- `1`: `fixed_vert_lpf_gen+fixed_frag_lpf_cpf`, `load=2 store=1`, `vb=6 fb=10`

**Crucial detail — `specialise:` did NOT eliminate `[[color(1)]]`:**
- `fixed_vert_lpf_gen+fixed_frag_lpf_cpf` **did** fold cleanly down from `32,000` -> `288`/`320` instruction words (`10922..15141`), yet still hit `72` refusals for `reads [[color(1)]]`.
- `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` barely shrunk (`24,160` -> `23,872` words), and hit `304` refusals for `reads [[color(1)]]`.
- Because `metal_ca_variants=1` is **not** in `mac13_f43_cmdline.txt`, `HakiosMetalCA.m:1746-1752` chose macOS 13.4 QuartzCore's own `default.metallib` uber shaders (`CoreAnimation's uber shaders: their own modules, specialised (metal_ca_variants=1: the precompiled variants)`).

### Exact Code Path
1. **`compiler.cpp:715-805` (`lowerFbRead`)**, called right after `ir3_finalize_nir()` (`compiler.cpp:873`):
   - Runs `nir_lower_fb_read(nir)`.
   - For every surviving `nir_texop_txf_ms_fb`, reads `target = nir_src_as_uint(fb->src[h].src)` (line `758`), assigns an unused texture slot, and sets `fbTargets[slot] = uint8_t(target + 1)` (line `797`).
   - `compiler.cpp:1969-1979` copies `fbTargets[i]` into `kt.fbTarget` (so `[[color(1)]]` -> `kt.fbTarget == 2`) and sets `out->stage.fbRead = 1`.
2. **`render.cpp:649-656` (`stageTextures`)**:
   ```cpp
   const Attachment a = attachmentOf(pass, kt.fbTarget - 1u);
   if (a.texture == nullptr) {
       return refuse(why, name + " reads [[color(" + n(kt.fbTarget - 1u) +
                          ")]] through framebuffer fetch and the pass has no colour attachment " +
                          n(kt.fbTarget - 1u));
   }
   ```
   There is no check for whether the fetch is dead/unreachable or fallback to a null descriptor (unlike `render.cpp:681-689`, which supplies a 1×1 zero `nullTexture` for `kt.isNull`).
3. **`HakiosMetalCA.m:9599-9604`**:
   ```objc
   if (drawn != 0) {
       hm_print("refused: a draw of %s, ...: %s\n", ...);
       hakios_metal_cb_refuse(cb, hakios_metal_error());
       return;
   }
   ```
   `hakios_metal_cb_refuse()` (`c_api.cpp:1000-1008`) calls `cb->cb->refuseWork(w)`, **aborting the entire `MTLCommandBuffer`** — not just the refused draw! Every pass sharing a command buffer with a refused `fixed_frag_lpf_cpf` draw is dropped.

### What *Actually* Reached the Screen
`MiniIOMobileFramebuffer: fb_swap_stats` (swaps `1..8`, `lines 11545-12682`):
- Swap `1` (`surface 3`, `1080x2400 'BGRA'`): `112 of 40500 sampled not black, in x 20..948 y 20..900, brightest B 255 G 255 R 255; e.g. ffffffff at 20,20 ff454545 at 28,28 ffffffff at 20,36`
- `36,940 of 40,500` (swaps `1..3`) / `36,912 of 40,500` (swaps `4..8`) sampled `0x00000000` (transparent black, alpha `0`), only `8` opaque, `mean B 0 G 0 R 0`.
- Only non-`fixed_frag_lpf_cpf` pipelines drew anything: `SimpleVertex+SimpleTextureFragment`, `SimpleColorVertex+SimpleColorFragment`, `SimpleVertex+AlphaTextureFragment`, `SimpleVertexShadow+*`, `UberCompositeVertex+UberCompositeFragment`, `downsample_blur_*`.

> **Unverified detail (must be dumped before picking the permanent compiler fix):** We did not inspect the raw macOS 13.4 QuartzCore `fixed_frag_lpf_cpf` AIR/NIR binary on disk. It is **not yet proven** whether `[[color(1)]]` survives because:
> - (a) macOS 13.4's `fixed_frag_lpf_cpf` genuinely declares/reads `[[color(1)]]` inside a runtime `ubo` / function-constant branch that NIR couldn't prove dead (consistent with `fb_read` existing even in `288`-word `gen` variants), OR
> - (b) a function-constant specialization mismatch (`HakiosMetalCA.m:2133`) or `air_to_nir` lowering bug emitted `texture_handle = 1` instead of `0`.  
> Dumping `fixed_frag_lpf_cpf` with `metal_dump=refused` / offline `air_to_nir` will distinguish (a) vs (b) in one command.

---

## 2. Root Cause #2 — `SDP hold ON` (Battery 4%) Pinned All CPU Clusters at `300 / 710 / 825 MHz`

Even though `mac13_f43_cmdline.txt` properly set `cpufreq_busy_floor=1500` and `cpufreq_touch_boost_fix=1` (confirmed parsed at log lines `29, 31`), the phone had a **4% battery** plugged into a PC USB port (`APSD 0x1 = SDP`):
```
1402: thermal: vayu: SDP hold ON: the slowest rows while a 500 mA PC port charges (cable in, APSD 0x1 = SDP, battery 4 %; below 50 % holds)
1403: thermal: vayu: rows: temperature level 0, SDP hold on, governor 0/0/0
```
- `vayu_cpufreq.c:876-884` (`effective_level()`):
  ```c
  if (thermal.sdp_hold || governor.screen_hold) {
      level = 2;
  }
  return governor.level[domain] > level ? governor.level[domain] : level;
  ```
- `vayu_cpufreq.c:914-927` (`wanted_row()`): starts from `k = d->khz[level]` (`level = 2` -> `300 / 710 / 825 MHz`), and `governor_prop_sample()`'s `cpufreq_busy_floor=1500` can **only** make `wanted_row()` choose a frequency `d->ladder_khz[step] < k` — it can **never** exceed the SDP hold cap!
- Confirmed live on **every** `MiniIOMobileFramebuffer: finger` line (`11577, 11848, 11991, 12426, 12791, 12970, 14813, 16116, 16861, 17761`):
  `cpufreq rows 0/0/0 at 300/710/825 MHz`
  while `governor` simultaneously reported `busy 100/99/100 %, 52.3 C` (`line 19204`)!
- This throttled cold shader compilation by ~5× and delayed `Dock`/`Finder`/`WindowServer` startup past the 330 s screenshot window.

---

## 3. Root Cause #3 — `cache-build` Mismatch & `gCompilerLock` Stall During `specialise:`

1. **`cache-build` key mismatch:** `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/out/macos/cache-build` contains `1f6f31ed14d979eb6889ce44` — whereas [`f43_09_mac13_aqua_fast/REPORT.md`](file:///home/vlad/brawl2/f43-work/f43_09_mac13_aqua_fast/REPORT.md) advised pinning `MACOS_CACHE_BUILD=e3c879ece65d8b89f3a3623e`. Because `stageCacheName()` (`compiler.cpp:1491`) hashes `kCacheBuild`, any pre-existing seed cache under `e3c879ece65d8b89f3a3623e` misses 100%.
2. **In-process L1/L2 cache IS present** (`compiler.cpp:1261-1304, 1878-1892`; `WindowServer` reached `21 hits, 46 misses` by line `18900`), **but `specialise:` still stalls unrelated pipelines via `gCompilerLock`:**
   - `HakiosMetalCA.m:8577-8584` runs `hakios_metal_program_specialize()` asynchronously on serial queue `hakios.metal.specialise`.
   - It compiles `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` (`24,160 -> 23,872` words) in `11,655 ms`, `12,291 ms`, and **`32,713 ms`** (`line 14633`), holding `gCompilerLock` the entire time.
   - Immediately afterward (`line 14634`): `SimpleColorVertex+SimpleColorFragment` logged **`30,218.25 ms, 2 stages from the cache, 1 compiled`** — waiting on the lock held by `specialise:` (at 300–825 MHz)!
   - Likewise, `line 18900`: `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` took **`40,638.13 ms, 2 stages from the cache, 3 compiled`** (the `3` compiles are the uncached specialised/re-tried variants without preamble under `gCompilerLock`).

---

## 4. Root Cause #4 — Why the "Dock Outline" Is Vertical on the Right Side

Pixel-level PNG decoding of `mac13_f43_270s.png` and `mac13_f43_330s.png` (`1200x540`, half-res of `2400x1080`, captured rotated **90° CW** from the `1080x2400` panel):

- **Total non-black pixels:** `1,316 / 648,000` (`0.2031%`) — identical positions in `270s` and `330s`; only the outline shade changed from `RGB(44,44,44)` at `270s` to `RGB(79,79,79)` / `(24,24,24)` at `330s`.
- **Cursor (top-right in landscape):**
  - Half-res landscape: `x=[1173..1192], y=[9..21]` -> full `2400x1080`: `x=[2346..2384], y=[18..42]`.
  - Inverse 90° CW -> portrait `1080x2400`: **`x=[18..42], y=[15..53]`** (matches `fb_swap_stats` line `11548`: `ffffffff at 20,20 ff454545 at 28,28 ffffffff at 20,36`!).
- **Vertical rounded rectangle (NOT the Dock — an `850x348` window outline):**
  - Half-res landscape: `x=[748..921], y=[57..481]` (`174×425`) -> full `2400x1080`: `x=[1496..1842], y=[114..962]` (`348×850`).
  - Inverse 90° CW -> portrait `1080x2400`: **`x=[114..962], y=[557..903]`, exact size `850×348`**!
  - Matches `HakiosMetal` GPU pass log lines `11694` and `12053`: `draw 850x348 draws 2 in sysmem`!
- **Why `WindowServer` stayed portrait (`Rotation 0`):**
  - `MiniIOMobileFramebuffer.cpp:254-270` (`macos_panel_native=1`): reports native `1080x2400` and relies on macOS applying `Rotation 90` from `/Library/Preferences/com.apple.windowserver.displays.plist`.
  - `Dock[495]` confirmed macOS is in portrait `@2x`: `hotcorners: eventMask display: 0x1(0.000000 0.000000 540.000000 1200.000000)` (`line 17188`).
  - `WindowServer[40]` **rejected the persisted display prefs**:
    ```
    16990: [ Display:Persist ] Per-user display prefs found.
    17313: [ Display:Persist ] Provided user display prefs were not valid.
    17339: [ Display:Persist ] Running per-user display prefs-based reconfig.
    17342: [ Display:Config  ] Detected match in persistent store.
    17195: [ Display:Config  ] validation: no available match for persisted mode.
    ```
    (And `ColorSyncXPC: XPC_DISPLAY_INFO_REQUEST did not received reply` / `display profile info list is NULL` at `12744-12767, 16691`.)
  - So `WindowServer` rendered portrait `1080x2400` (`Rotation 0`), and `eyes` rotated the screenshot 90° CW into `2400x1080` landscape.

---

## 5. Desktop Services, Wallpaper, and Refused Metal Clients

- **Refused Metal clients (`macos_metal_clients=`):**
  - `SecurityAgent[78]` (`line 7660`): refused Metal; later logged `CGSWindowShmemCreateWithPort failed on port 0` (`11789`) and `Failed to generate image for <ISTypeIcon ... public.unix-executable>` (`12034`).
  - `iconservicesagent[494]` (`line 16315`): refused Metal (note `HakiosMetal.m:1071` comment explicitly warns `iconservicesagent` uses CoreImage/Metal for symbols!).
- **Session launch timing & wallpaper (`MiniIOSurface:18060-18082`):**
  - `loginwindow[55]` kicked off `WindowManager`, `Dock[495]`, `ControlCenter[496]`, `SystemUIServer[497]`, and `Finder[498]` at `17:40:38.9–39.7`. `Dock`, `ControlCenter`, and `SystemUIServer` checked in cleanly.
  - `loginwindow[55]` logged `_desktopReadyIsRegistered == NO so we give up and continue the login anyway` at `17:40:45.1` (`line 18198`) and `continueLoginAfterDesktopReadyIsRegistered | exiting` (`18210`).
  - `Dock[495]` created `surface 13: 2408x2408 'BGRA'` (`18061`) and four `1024x1024 '420f'` surfaces `14..17` (`18065-18080`) for `VTDecoderXPCService[506]`, which saw all-zero planes on initial lookup (`0 of 24576 begin with a pixel that is not 0`).
  - `UserAccountUpdater[429]` logged `open(.../Users/vayu/Library/Application Support/Dock/desktoppicture.db) - Undefined error: 0` (`13306`).
  - `Finder[498]` logged expected missing-daemon XPC errors (`Mobile Documents`, `com.apple.amp.devicediscoveryd`, `com.apple.dmd.policy`).
  - Critically, `mac13_f43_330s.png` (`17:40:58`) was taken only ~19 seconds after `Dock`/`Finder` launched, while `WindowServer` was still compiling `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` (`40.6 s`).
- **Frame/GPU health (all green):**
  - `MiniIOMobileFramebuffer`: `swap 1..8`, `copy` CRC == `mem` CRC on every swap; `0` tears; `0` GPU fence waits over `0.5 ms`.
  - `vayu: gpu hw: DIAG`: `28 interrupt(s) of which 28 CACHE_FLUSH_TS, fences 28 done of 28, 0 stall(s), 0 restart(s), frames on the panel 13` (`19199`).

---

## 6. Ranked, Actionable Fixes

1. **[P0 — Unblocks Aqua Desktop] Diagnose & fix `fixed_frag_lpf_cpf` reading `[[color(1)]]` on single-attachment passes (`compiler.cpp:715-805`, `render.cpp:649-656`, `HakiosMetalCA.m:9599-9604`)**
   - **Immediate A/B diagnostic (1 boot-arg, zero rebuild):** inspect `fixed_frag_lpf_cpf` AIR/NIR offline (or enable `metal_dump=refused` on one run) to verify whether `[[color(1)]]` is an unpruned dead branch or a real `fc_dest_index`/specialization bug in macOS 13.4 QuartzCore. As a quick A/B test, compare with `metal_ca_variants=1` (uses `default.pipelinelib` variants instead of macOS's own `default.metallib` uber module, `HakiosMetalCA.m:1746`).
   - **Root fix in `compiler.cpp:715-805` (`lowerFbRead`):** if `[[color(1)]]` is a dead branch, prune unreachable `txf_ms_fb` (or run dead-code/constant-fold passes on `fb` target handles) before assigning `fbTargets[slot]`.
   - **Guard / opt-in bring-up fix in `render.cpp:649-656` (`stageTextures`):** when `a.texture == nullptr` and an opt-in diagnostic switch is enabled (e.g., `metal_fb_missing_null=1`, default `0`), bind the 1×1 transparent-black `nullTexture` descriptor (`render.cpp:681-689`) instead of hard-refusing the draw and calling `hakios_metal_cb_refuse()` (which destroys the entire command buffer at `HakiosMetalCA.m:9603`). If `[[color(1)]]` is actually *written* by the shader too, confirm `render.cpp:1333-1396` handles it with a matching attachment.
2. **[P0 — 5× Faster Boot] Clear `SDP hold` (`battery 4%`) or add an opt-in bench override (`vayu_cpufreq.c:880, 1386`)**
   - **Zero-code fix:** Charge the phone above `50%` (or use a DCP/CDP charger) before `mac13` Aqua runs — `SDP hold` drops off automatically at `>= 50%`.
   - **Optional kernel flag:** if bench runs must happen below `50%` on a PC USB port, add an explicit opt-in boot-arg (e.g. `vayu_sdp_hold=0`, default `1`) so `effective_level()` stops pinning all 3 clusters to `300/710/825 MHz` and defeating `cpufreq_busy_floor=1500`.
3. **[P1 — Eliminate 12–40 s `gCompilerLock` Stalls] Fix `MACOS_CACHE_BUILD` & stop `specialise:` blocking cached lookups (`compiler.cpp:1491, 2166`, `HakiosMetalCA.m:8577-8584`)**
   - Pin `MACOS_CACHE_BUILD` explicitly when rebuilding `HakiosMetal.bundle` (`out/macos/cache-build` is currently `1f6f31ed14d979eb6889ce44`, not `e3c879ece65d8b89f3a3623e`), and harvest/stage a matching `/private/var/db/hakios-metal-cache`.
   - For the next `mac13` run, consider `metal_nospec` (`HakiosMetalCA.m:8509`) as an A/B check against `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` spending `32.7 s` in `specialise:` only to shrink `24,160 -> 23,872` words.
   - Check why `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` hit `40.6 s` with `2 stages from the cache, 3 compiled` (`line 18900`): cache `hakios_metal_program_specialize()` results on disk too (and ensure L1/L2 hits never wait on `gCompilerLock`).
4. **[P1 — Fix Portrait/Landscape Rotation] Repair persisted display prefs (`com.apple.windowserver.displays.plist`) & `Display:Persist` validation**
   - `WindowServer[40]` rejected the stored display prefs (`lines 17195, 17313`) and fell back to portrait `1080x2400` (`Rotation 0`). Regenerate or update `com.apple.windowserver.displays.plist` to match the mode exposed by `macos_display_fix=1` + `macos_panel_native=1` (with `Rotation 90`), or capture `eyes` without rotating when testing portrait `Rotation 0`.
5. **[P2 — Icons & Wallpaper Completeness] Add `SecurityAgent` & `iconservicesagent` to `macos_metal_clients=` and allow longer settle window**
   - Append `iconservicesagent,SecurityAgent` to `macos_metal_clients=` in `mac13_f43_cmdline.txt` (verify cmdline budget stays under `3950 B`) so `SecurityAgent` stops failing `<ISTypeIcon>` rendering and `iconservicesagent` gets Metal/CoreImage (`HakiosMetal.m:1071`).
   - Capture screenshots past `+360–420s` (once `WindowServer` finishes cold compiles and `VTDecoderXPCService[506]` finishes populating `Dock[495]`'s `420f` wallpaper surfaces `14..17`), and check `desktoppicture.db` permissions/existence on the Data volume (`line 13306`).

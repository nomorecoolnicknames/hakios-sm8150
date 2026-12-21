# M11 — ARM Mali-T880 (`MX6 MT6797` / `PRO 7 MT6757CD`) + Open-Source Mesa Panfrost (`Midgard`) for `HakiosMetal`

> **Status:** Read-only research complete. Every claim below is anchored to inspected files on `vlad-work`, `build:/mnt/rb3/hakios-spill/f10-mac/ul/`, `mesa-25.0.7`, and `torvalds/linux/master` — unverified SoC details (vendor DTB bases/IRQs, unmeasured boot times) are explicitly flagged.

---

## Executive Verdict

**ARM Mali-T880 (Midgard v5, `GPU_ID` product `0x0880`) is the single friendliest mobile GPU target in the Meizu lineup for HakiOS.**
Unlike PowerVR (closed firmware/ISA) or newer Mali CSF/Valhall (closed MCU firmware), **Mali-T880 requires ZERO proprietary GPU firmware blobs and ZERO TrustZone SCM calls**, and is fully supported by open-source **Mesa Panfrost Midgard** (`src/panfrost/midgard/`, **15,436 LOC**) and Linux **`drivers/gpu/drm/panfrost/`**.

- **Fastest path to real hardware UI:** Do **NOT** jump straight to rewriting `hakios-metal/src/render.cpp` for Midgard. Bring up:
  1. **Phase 1 (Day 1, zero GPU driver):** Existing HakiOS `GL=1` (`libOSMesa.8.dylib` with **`softpipe`** + `eagl.c`). Boots SpringBoard on CPU only. **MX6 (2×A72)** will be markedly faster than **PRO 7 Standard (8×A53)**.
  2. **Phase 2 (Real GPU CoreAnimation, minimal effort):** Minimal XNU kernel driver `mtk_mali_panfrost.c` (**~1,300–2,100 LOC total**, vs **~5,600–6,500 LOC** for `vayu_adreno.c` + `hakios.gpu.cpp`) + a Panfrost `hakios-drm` shim driving Mesa 25.0.7's **existing Gallium `panfrost` driver** inside `libOSMesa.8.dylib` (`eagl.c`).
  3. **Phase 3 (Native Metal):** Port `HakiosMetal`'s backend compiler hook from `ir3` → **`midgard_compile_shader_nir()`**, keeping `tools/mesa/air/` (AIR → NIR) untouched, and replace Adreno PM4 emission (`a6xx.hpp`/`render.cpp`/`compute.cpp`) with Midgard job descriptors (`panfrost/lib/genxml/midgard.xml`).

---

## 1. `HakiosMetal` Integration & Mesa Panfrost Midgard Compiler Hooks

### 1.1 Existing `HakiosMetal` architecture (`build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/`)

Total C++ source in `src/`: **13,529 LOC**

| File | LOC | Reusable on Mali-T880? | Role |
|---|---:|---|---|
| `src/compiler.cpp` | 2,271 | Partial (swap backend) | AIR → NIR (`tools/mesa/air`) → `ir3` compiler adapter |
| `src/render.cpp` | 3,404 | No (rewrite) | Adreno A6xx PM4 render pass / GMEM / state emission |
| `src/compute.cpp` | 680 | No (rewrite) | Adreno A6xx `CP_EXEC_CS` dispatch emission |
| `src/texture.cpp` | 1,335 | Partial (swap layout/desc) | `fdl6_layout` + A6xx texture/sampler descriptors |
| `src/pm4.cpp` | 86 | No (replace) | Adreno PM4 packet encoder → Midgard job chain emitter |
| `src/gpu.cpp` | 232 | Partial (swap ioctls) | GEM BO alloc/mmap/submit/fence over `msm` DRM structs |
| `src/iokit_transport.cpp` | 171 | Yes (rename service/ABI) | `IOServiceOpen("HakiosGPU")` + `IOConnectMapMemory64` |
| `src/c_api.cpp` | 1,681 | Yes | C API surface backing `HakiosMetalCA.m` |
| `src/command.cpp` | 688 | Yes | `CommandQueue` / `CommandBuffer` state & completion handlers |
| `src/link.cpp`, `src/metallib.cpp` | 177 + 147 | Yes | Metal library parsing & stage linking |
| `src/fake_gpu.cpp` | 2,657 | Test harness | Fake Adreno validator (swap for Midgard validator) |

**Clean NIR seam (already verified in `src/compiler.cpp`):**
1. Frontend: `tools/mesa/air/air_to_nir.c` (with `nir_air.h`) converts Metal AIR bitcode → **Mesa `nir_shader*`** (`air_to_nir(t.mem, bitcode, size, nullptr, &options, compiler_nir_options, &t.info, &error)` at line 389).
2. Backend today (`src/compiler.cpp:850–924`):
   - `ir3_compiler_create()` (`line 82`)
   - `nir_lower_system_values()`, `nir_lower_compute_system_values()`
   - `ir3_nir_lower_io_to_temporaries()`, `ir3_finalize_nir()`, `ir3_nir_post_finalize()`
   - `ir3_compile_shader_nir()` (`line 920`) → `ir3_shader_assemble()` (`line 924`)
3. Compiler archives (`tools/kernels.mk:52–64`): links only `libnir.a`, `libmesa_util.a`, `libfreedreno_ir3.a`, `libir3encode.a`, `libir3decode.a`, `libisaspec.a`, `libfreedreno_common.a`, `libblake3.a`, `libmesa_util_c11.a` — **no Gallium, no DRM**.
4. Kernel transport (`src/iokit_transport.cpp`, `src/gpu.cpp`): sends `msm` DRM-shaped ioctls (`kGetParam`, `kGemNew`, `kGemInfo`, `kGemClose`, `kHakiosSurface`) over IOKit user client `HakiosGPU` (or `RedwoodGPU`). Note `kPage = 0x4000` (Darwin 16 KB pages, rounded to 4 KB HW pages inside kernel).

### 1.2 Mesa 25.0.7 Panfrost Midgard drop-in backend

Already present inside `build:/mnt/rb3/hakios-spill/f10-mac/ul/xnu-deps/build/mesa-metal/mesa-25.0.7/src/panfrost/midgard/`:

- **Size:** `src/panfrost/midgard/` = **15,436 LOC** (nearly **3× smaller** than `src/freedreno/ir3/` at **44,507 LOC**).
- **Standalone Meson target (`src/panfrost/midgard/meson.build`):** `libpanfrost_midgard` depends only on `idep_nir`, `idep_mesautil`, `libpanfrost_util`, and `libpanfrost_midgard_disasm` — **no Gallium, no DRM**, matching `HakiosMetal`'s exact link model!
- **Exact entry points (`midgard_compile.h:32–37`):**
  ```c
  void midgard_preprocess_nir(nir_shader *nir, unsigned gpu_id);

  void midgard_compile_shader_nir(nir_shader *nir,
                                  const struct panfrost_compile_inputs *inputs,
                                  struct util_dynarray *binary,
                                  struct pan_shader_info *info);
  ```
- **Model table (`src/panfrost/lib/pan_props.c:59`):**
  `MODEL(0x880, 0, "T880", "T88x", NO_ANISO, 8192, {})` — Midgard **v5** (`pan_arch(0x880) == 5`), hierarchical tiling supported (`no_hierarchical_tiling` is `false`, unlike T720/T820/T830), max texture size 8192, 4/8/16 aligned work registers per shader (`pan_props.c:153–155`).

### 1.3 Key architectural delta: Adreno PM4 vs Midgard Job Chains

Unlike Adreno (ringbuffer of PM4 packets parsed by a programmable SQE microcontroller), **Midgard hardware parses typed in-memory job descriptors directly via the Job Manager (`JM`)**:
- `JS0` — **Fragment** jobs (`PANFROST_JD_REQ_FS`)
- `JS1` — **Vertex / Tiler** jobs
- `JS2` — **Compute** jobs (note: verified in `torvalds/linux/drivers/gpu/drm/panfrost/panfrost_job.c:113–120` — `JS2` handles compute, separate from `JS1` vertex/tiler!)
- Each job chain lives in GPU-mapped memory (pointers linked via `next_job`), so `HakiosMetal` for Midgard replaces PM4 packet generation with emitting `pan_pack` descriptors (`genxml/midgard.xml`): `SHADER_PROGRAM_HEADER`, `RENDERER_STATE`, `DRAW_CALL`, `TILER_JOB`, `FRAGMENT_JOB`, `COMPUTE_JOB`, `FRAMEBUFFER_PARAMETERS` (`MFBD` on Midgard v5).
- Because Panfrost's `DRM_PANFROST_SUBMIT` ioctl simply takes `{ jc, in_syncs, out_sync, bo_handles, requirements }` (no PM4 relocations), the kernel↔userspace ABI is **simpler than `msm`**.

---

## 2. Minimal XNU Kernel Driver (`mtk_mali_panfrost.c`) vs `vayu_adreno.c`

### 2.1 Code size & complexity comparison

| Component | Adreno 640 (`vayu_adreno.c` + `hakios.gpu.cpp`) | Mali-T880 (`mtk_mali_panfrost.c` + IOKit wrapper) |
|---|---|---|
| Kernel HW bringup | **4,092–4,772 LOC** (`vayu_adreno.c`, 22 steps) | **~700–1,200 LOC** (MFG power/clk + reset + LPAE MMU + JS0/1/2 + IRQs) |
| IOKit / GEM / Submit | **1,478–1,700 LOC** (`hakios.gpu.cpp`) | **~600–900 LOC** (IOKit wrapper + BO/IOSurface mapping + wait fences) |
| **Total kernel driver** | **~5,600–6,500 LOC** | **~1,300–2,100 LOC (~3–4× smaller)** |
| Proprietary firmware | `a640_gmu.bin`, `a630_sqe.fw`, `a640_zap.mdt/.bNN` | **NONE (0 bytes)** |
| TrustZone SCM calls | Required (zap shader authentication) | **NONE** |
| Auxiliary microcontroller | GMU + HFI command/message queues | **NONE** |
| Power domains | CX/GX GDSCs + RPMh votes via GMU | MediaTek `SCPSYS` `MFG` domain + `mfgsys` clock gate |
| MMU format | ARM SMMU v2 (context bank 0, streams 0/1) | Built-in Mali MMU (**`ARM_MALI_LPAE`**, **not** `AARCH64_4K`!) |

Reference upstream Linux `drivers/gpu/drm/panfrost/` line counts (`torvalds/linux/master`):
- `panfrost_gpu.c`: **574 LOC** | `panfrost_mmu.c`: **997 LOC** | `panfrost_job.c`: **1,240 LOC**
- `panfrost_regs.h`: **382 LOC** | `panfrost_device.c`: **681 LOC** | `panfrost_drv.c`: **1,023 LOC**
*(Much of `mmu`/`job`/`drv` is Linux DRM scheduler, devfreq, shrinker, and sysfs boilerplate that a minimal XNU driver does not need.)*

### 2.2 Critical Hardware Gotcha #1: MMU Page Table Format

> [!WARNING]
> **Midgard (`Mali-T880`, v5) does NOT support `ARM_64_LPAE_S1` (`AS_TRANSCFG_ADRMODE_AARCH64_4K = 6`)!**
> Verified directly in `torvalds/linux/master/drivers/gpu/drm/panfrost/panfrost_mmu.c:214–217` and `791–800`:
> `HW_FEATURE_AARCH64_MMU` is **Bifrost+ only**. On Mali-T880, `panfrost_mmu_ctx_create()` **must** use **`ARM_MALI_LPAE`** (`AS_TRANSCFG_ADRMODE_LEGACY = 0`).

- Both formats use a 4 KB granule 4-level translation table tree, **but** Midgard configures:
  - `AS_TRANSTAB_LO/HI(as)`: L1 table PA `| AS_TRANSTAB_LPAE_ADRMODE_TABLE (0x3) | AS_TRANSTAB_LPAE_READ_INNER (BIT(2)) | AS_TRANSTAB_LPAE_SHARE_OUTER (BIT(4))`
  - `AS_MEMATTR_LO/HI(as)`: Mali-specific attribute table (`AS_MEMATTR_AARCH64_*` encodings from `panfrost_regs.h`)
  - `AS_TRANSCFG`: not present / stays `0` (`LEGACY`) on Midgard.
  - Commit via `AS_COMMAND(as) = AS_COMMAND_UPDATE (0x01)` (and `AS_COMMAND_FLUSH_MEM (0x05)` on disable/unmap).

### 2.3 Verified Register Offsets (`torvalds/linux/master/drivers/gpu/drm/panfrost/panfrost_regs.h`)

| Block | Register | Offset | Notes |
|---|---|---|---|
| **GPU Control** | `GPU_ID` | `0x000` | `(id >> 16) == 0x0880` for Mali-T880; low 16 bits = revision (`0x1000` r1p0, `0x2000` r2p0) |
| | `GPU_INT_RAWSTAT` / `CLEAR` / `MASK` / `STAT` | `0x020` / `0x024` / `0x028` / `0x02C` | `GPU_IRQ_RESET_COMPLETED = BIT(8)`, `GPU_IRQ_FAULT = BIT(0)` |
| | `GPU_CMD` | `0x030` | `SOFT_RESET = 0x01`, `HARD_RESET = 0x02`, `CLEAN_INV_CACHES = 0x08` |
| | `GPU_SHADER_PRESENT_LO/HI` | `0x100` / `0x104` | MP4 = `0xF` (or core mask), MP2 = `0x3` |
| | `GPU_TILER_PRESENT_LO/HI` | `0x110` / `0x114` | Usually `0x1` |
| | `GPU_L2_PRESENT_LO/HI` | `0x120` / `0x124` | `0x1` (single core group) |
| | `SHADER_READY_LO` / `TILER_READY_LO` / `L2_READY_LO` | `0x140` / `0x150` / `0x160` | Poll until `val == mask` |
| | `SHADER_PWRON_LO` / `TILER_PWRON_LO` / `L2_PWRON_LO` | `0x180` / `0x190` / `0x1A0` | Power up order: **L2 → Shader → Tiler** (`panfrost_gpu.c:463–480`) |
| | `GPU_JM_CONFIG` | `0xF00` | **T880 r2p0+ (`rev >= 0x2000`) quirk:** set `JM_MAX_JOB_THROTTLE_LIMIT (0x3F) << 3` (`panfrost_gpu.c:157–159`) |
| | `GPU_COHERENCY_FEATURES` / `ENABLE` | `0x300` / `0x304` | Non-coherent SoC: write `COHERENCY_NONE (31)` |
| **Job Manager** | `JOB_INT_RAWSTAT` / `CLEAR` / `MASK` / `STAT` | `0x1000` / `0x1004` / `0x1008` / `0x100C` | Done = `BIT(j)`, Err = `BIT(j + 16)` (`MK_JS_MASK(j) = 0x10001 << j`) |
| | `JOB_INT_JS_STATE` | `0x1010` | Sampled when `JOB_INT_CLEAR` is written |
| | `JS_HEAD_LO/HI(n)` | `0x1800 + n*0x80 + 0x00/0x04` | Active job chain head |
| | `JS_CONFIG(n)` / `JS_COMMAND(n)` / `JS_STATUS(n)` | `+0x18` / `+0x20` / `+0x24` | `JS_COMMAND_START = 0x01`, `SOFT_STOP = 0x02`, `HARD_STOP = 0x03` |
| | `JS_HEAD_NEXT_LO/HI(n)` | `+0x40` / `+0x44` | Queued next job chain (standard submit path) |
| | `JS_AFFINITY_NEXT_LO/HI(n)` | `+0x50` / `+0x54` | Shader core affinity mask |
| | `JS_CONFIG_NEXT(n)` | `+0x58` | `AS_NR \| THREAD_PRI(8) \| START_FLUSH_CLEAN_INVALIDATE \| END_FLUSH_CLEAN_INVALIDATE \| JOB_CHAIN_FLAG` |
| | `JS_COMMAND_NEXT(n)` | `+0x60` | Write `JS_COMMAND_START (0x01)` to launch |
| **MMU** | `MMU_INT_RAWSTAT` / `CLEAR` / `MASK` / `STAT` | `0x2000` / `0x2004` / `0x2008` / `0x200C` | Per-AS fault IRQ |
| | `AS_TRANSTAB_LO/HI(as)` | `0x2400 + as*0x40 + 0x00/0x04` | L1 page table base + mode (`ARM_MALI_LPAE`) |
| | `AS_MEMATTR_LO/HI(as)` | `+0x08` / `+0x0C` | Memory attribute indices |
| | `AS_LOCKADDR_LO/HI(as)` | `+0x10` / `+0x14` | Region lock for TLB/cache ops |
| | `AS_COMMAND(as)` | `+0x18` | `UPDATE=0x01`, `LOCK=0x02`, `UNLOCK=0x03`, `FLUSH_PT=0x04`, `FLUSH_MEM=0x05` |
| | `AS_FAULTSTATUS(as)` / `AS_FAULTADDRESS_LO/HI(as)` | `+0x1C` / `+0x20/0x24` | Fault diagnostics |

### 2.4 Critical Hardware Gotcha #2: MediaTek `MFG` Power Domains & Clocks

- **MT6797 (`Meizu MX6`, Helio X20):**
  - Upstream Linux `include/dt-bindings/power/mt6797-power.h` defines hierarchical GPU domains:
    `MT6797_POWER_DOMAIN_MFG_ASYNC` (5, `scpsys` `ctl_offs = 0x334`, `clk = CLK_MFG`), `MT6797_POWER_DOMAIN_MFG` (6), `MT6797_POWER_DOMAIN_MFG_CORE0..CORE3` (7..10).
  - Upstream `drivers/clk/mediatek/clk-mt6797.c` defines `CLK_TOP_MFGPLL_CK`, `mfg_parents` (`clk26m`, `mfgpll_ck`, `syspll_d3`, `univpll_d3`), and `CLK_TOP_MUX_MFG` (`0x0050` bits 24–25, gate bit 31).
  - `mt6797.dtsi` upstream does **not** include the `gpu@` node (`scpsys@10006000` is present, `mfg`/`mali` node is absent) — **must confirm exact GPU MMIO base (typically `0x13040000`), `mfgsys` base (typically `0x13000000`), and JOB/MMU/GPU GIC SPI numbers from the stock MX6 DTB / vendor kernel.**
- **MT6757CD (`Meizu PRO 7 Standard`, Helio P25):**
  - **No upstream `mt6757.dtsi` / `scpsys` support.** All `scpsys` offsets, `MFG`/`MFG_CORE0..1` bits, `mfgsys` clock gates, GPU MMIO base, and GIC SPIs must be extracted from the stock PRO 7 vendor kernel / DTB before coding `mtk_mali_panfrost.c`.

---

## 3. Mali-T880 MP2 vs MP4 Capabilities for iOS 16.5 SpringBoard / CoreAnimation

| Feature | Mali-T880 Hardware | Mesa 25.0.7 Panfrost (`arch == 5`) | Needed by iOS 16.5 SpringBoard/CA? |
|---|---|---|---|
| **OpenGL ES 3.2** | Yes (vendor driver) | **No — GLES 3.1 max** (no geometry/tessellation, **not** Khronos-certified) | **No** (ES 3.0/3.1 suffices) |
| **Vulkan (`PanVK`)** | N/A | **Not supported** (Bifrost+ only) | **No** (`eagl.c` + `HakiosMetal`) |
| **FP16** | Yes | **Yes** (`PIPE_SHADER_CAP_FP16=1`, `GLSL_16BIT_CONSTS=1`; **no FP16 derivatives** — `arch >= 6` only) | Yes (32-bit fallback for derivatives works) |
| **ASTC** | Yes (2D/3D LDR+HDR) | **Yes** (`pan_format.c:226–271`) | Yes (icons/assets) |
| **ETC2 / EAC** | Yes | **Yes** (`pan_format.c:195–205`) | Yes |
| **`BGRA8`** | Yes | **Yes** (`B8G8R8A8` UNORM/SRGB, `pan_format.c:88`) | **Critical** (iOS `IOSurface` native format) |
| **`NV12` planar** | Yes | **Yes** (`R8_G8B8_420_UNORM` → `Y8_UV8_420`, `pan_format.c:183`) | Yes (video/camera) |
| **MSAA** | 4x / 8x / 16x | **Yes** (4x default; 8x/16x behind `PAN_DBG_MSAA16`) | Optional (4x max typical) |
| **RTT & MRT** | Yes | **Yes** (`max_render_targets = 8`, `arch >= 5`) | **Critical** |
| **Framebuffer fetch** | Yes | **Yes** (`fbfetch = 8`, `fbfetch_coherent = true`, `pan_screen.c:593–594`) | **Critical** (CoreAnimation blending/blur) |
| **Tile-based / AFBC** | Yes | **Yes** (`panfrost_query_afbc`: `arch >= 5 && reg == 0`, `pan_props.c:178`) | Nice bandwidth win |
| **Max threads/WG** | 128 | 128 (`pan_screen.c:487–501`, register-capped on Midgard) | OK for CA shaders |

### MP4 (MX6) vs MP2 (PRO 7 Standard) Throughput

| Spec | Meizu MX6 (`MT6797`) | Meizu PRO 7 Standard (`MT6757CD`) |
|---|---|---|
| GPU | Mali-T880 **MP4** (4 shader cores) | Mali-T880 **MP2** (2 shader cores) |
| Peak GPU clock | **~780 MHz** | **~1000 MHz** |
| Aggregate core-MHz | **~3,120 core-MHz (~1.56×)** | **~2,000 core-MHz (1.0×)** |
| Process node | 20nm (higher throttling risk) | 16nm (better sustained clocks) |
| CoreAnimation 60 FPS headroom | Good on 1080p with HW Panfrost | Tighter on heavy Gaussian blurs, likely fine for UI |

---

## 4. Phase-1 Day-1 UI Bringup: `GL=1` `OSMesa` (`softpipe`)

Verified directly from `wt-vayu-dev/userland/src/gl_osmesa.c`, `wt-vayu-dev/userland/src/eagl.c`, and `build:/mnt/rb3/hakios-spill/f10-mac/ul/tools/mk-mesa.sh`:

- **`GL=1`** builds `libOSMesa.8.dylib` with **`DRIVERS="softpipe,freedreno"`** (for MediaTek: swap to `softpipe` only on Day 1, then `softpipe,panfrost` in Phase 2!).
- **`softpipe`** is a **plain-C, single-threaded, LLVM-free software rasterizer** — zero external JIT dependencies, compiles cleanly for arm64 iOS, and exposes OpenGL ES 3.x via `OSMESA_ES_PROFILE` (`tools/mesa/osmesa-es-profile.patch`).
- `libhakios.gl.dylib` (`eagl.c`) replaces 6 methods on `EAGLContext` so CoreAnimation's `CA::WindowServer::EAGLServer::renderer()` renders directly into offscreen textures with zero GPU driver.
- **No measured SpringBoard boot-time numbers exist yet for MT6797 or MT6757** in this repository (`wt-vayu-dev/docs` / `reports/`). However, because `softpipe` is **single-threaded pure-C** (unlike multi-threaded SIMD `llvmpipe`):
  - **Single-core CPU IPC & clock dominate boot time and frame time.**
  - **MX6 (`2× Cortex-A72` + `8× A53`)** will boot and render `softpipe` SpringBoard **substantially faster (~2.5–3× estimate)** than **PRO 7 Standard (`8× Cortex-A53`, no big cores)**.
  - **Practical implication:** Use MX6 as the primary Day-1 bringup device; PRO 7 Standard will feel much more sluggish under `softpipe` until Phase-2 Panfrost lands.
- **Zero-copy handoff ready:** `gl_osmesa.c:96–116` already implements `hakios_gl_surface_texture()` using `OES_EGL_image` with the `IOSurface` ID (skipping software renderers). Once Phase-2 `panfrost` is enabled in `libOSMesa.8.dylib` with a Panfrost equivalent of `tools/mesa/hakios-drm`, `backboardd` switches from CPU `softpipe` to hardware Mali-T880 **without changing `eagl.c` or CoreAnimation**.

---

## 5. Recommended Next Concrete Steps (When Hardware Port Starts)

1. Extract stock DTB / vendor kernel `gpu@`, `mfgsys@`, `scpsys`, clock gates, and GIC SPIs for **MX6 (`MT6797`)** (and later **PRO 7 Standard `MT6757CD`**).
2. Boot **Phase 1**: HakiOS XNU + `GL=1` (`softpipe` `libOSMesa.8.dylib`) → measure real SpringBoard boot time & confirm framebuffer presentation.
3. Write **Phase 2**: `mtk_mali_panfrost.c` (~1k LOC, `ARM_MALI_LPAE` MMU, `L2→Shader→Tiler` power-on, `JS0/JS1/JS2`, T880 r2p0 `GPU_JM_CONFIG` quirk) + `HakiosPanfrostGPU` IOKit service + Panfrost `hakios-drm` shim → link `panfrost` Gallium into `libOSMesa.8.dylib`.
4. Only after Phase 2 runs smooth CoreAnimation: start **Phase 3** (`HakiosMetal` Midgard backend via `midgard_compile_shader_nir()` + `genxml/midgard.xml` descriptors, reusing `tools/mesa/air/` unchanged).

---

## Sources & Verified Paths

- `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/` (`VAYU.md`, `README.md`, `Makefile`, `tools/compiler.mk`, `tools/kernels.mk`, `src/compiler.cpp`, `src/gpu.cpp`, `src/iokit_transport.cpp`)
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/tools/mk-mesa.sh`
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/xnu-deps/build/mesa-metal/mesa-25.0.7/` (`src/panfrost/midgard/midgard_compile.{c,h}`, `meson.build`, `src/panfrost/lib/pan_props.c`, `pan_format.c`, `src/gallium/drivers/panfrost/pan_screen.c`)
- `/home/vlad/brawl2/f38-work/ctx/i16_k/vayu_adreno.c` (4,092 LOC), `i27_k/vayu_adreno.c` (4,772 LOC), `mac13_k/hakios.gpu.cpp` (1,700 LOC)
- `/home/vlad/brawl2/wt-vayu-dev/drivers/gpu/hakios.gpu.cpp` (1,478 LOC), `userland/src/gl_osmesa.c` (115 LOC), `userland/src/eagl.c` (4,634 LOC)
- Upstream `torvalds/linux/master`: `drivers/gpu/drm/panfrost/{panfrost_regs.h,panfrost_gpu.c,panfrost_mmu.c,panfrost_job.c}`, `include/dt-bindings/power/mt6797-power.h`, `drivers/pmdomain/mediatek/mtk-scpsys.c`, `drivers/clk/mediatek/clk-mt6797.c`, `arch/arm64/boot/dts/mediatek/mt6797.dtsi`

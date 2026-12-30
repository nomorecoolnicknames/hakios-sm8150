# MZ09 — Mesa 25.0.7 Panfrost Midgard v5 (`Mali-T880`) Metal & Darwin Patch Audit

> **Scope:** Exact hunk-by-hunk audit adapting upstream HakiOS (`remotes/upstream/mtk:tools/mesa/`) from Infinix Hot 20's **Mali-G52 (Bifrost v7, `0x7212`)** to Meizu PRO 7 Standard (`MT6757CD`, **Mali-T880 MP2**) and Meizu MX6 (`MT6797`, **Mali-T880 MP4**), both **Midgard v5 (`GPU_PROD_ID = 0x0880`)**.

---

## 1. Critical Hardware Identification Correction (`0x0880` vs `0x0820`)

Verified directly against **both** real MediaTek vendor kernels on `lab-host` AND Mesa 25.0.7 on `build`:

- `pro7s-kernel-lts44/.../mali_kbase_gpu_id.h:35-38` & `meizu_mx6_m95/.../mali_kbase_gpu_id.h:35-38`:
  ```c
  #define GPU_ID_PI_TFRX  0x0880   /* ARM Mali-T880 (Midgard v5, hierarchical tiling) */
  #define GPU_ID_PI_T86X  0x0860   /* ARM Mali-T860 (Midgard v5, hierarchical tiling) */
  #define GPU_ID_PI_T82X  0x0820   /* ARM Mali-T820 (Midgard v5, NO hierarchical tiling) */
  #define GPU_ID_PI_T83X  0x0830   /* ARM Mali-T830 (Midgard v5, NO hierarchical tiling) */
  ```
- Mesa 25.0.7 `src/panfrost/lib/pan_props.c:52-60`:
  ```c
  MODEL(0x820, 0, "T820", "T82x", NO_ANISO, 8192, { .no_hierarchical_tiling = true }),
  MODEL(0x830, 0, "T830", "T83x", NO_ANISO, 8192, { .no_hierarchical_tiling = true }),
  MODEL(0x860, 0, "T860", "T86x", NO_ANISO, 8192, {}),
  MODEL(0x880, 0, "T880", "T88x", NO_ANISO, 8192, {}),
  ```
- **Takeaway:** Real Mali-T880 silicon reports `GPU_ID[31:16] == 0x0880`, which maps in Mesa to `pan_arch(0x880) == 5` (Midgard v5) with full hierarchical tiling enabled (8192 px max texture, 8 KB tilebuffer, AFBC enabled via `arch >= 5 && afbc_features == 0`). Reporting `0x0820` on T880 silicon would wrongly activate `no_hierarchical_tiling = true` and disable T880's hierarchical tiler. Our kernel driver reads the true hardware `GPU_ID` register directly, accepts the Midgard v5 family (`0x0880`, `0x0860`, `0x0830`, `0x0820`, `0x0750`), and explicitly rejects Bifrost/Valhall (`>= 0x1000`).

---

## 2. Upstream Patch-by-Patch Audit (`remotes/upstream/mtk:tools/mesa/`)

### 2.1 `tools/mesa/panfrost-darwin.patch` (316 lines) — **4 REQUIRED Midgard v5 Changes**

| Upstream File & Hunk | Upstream (Bifrost v7 ONLY) | Required Change for Midgard v5 (`Mali-T880`) |
|---|---|---|
| `meson.build:1719` | `if host_machine.system() == 'darwin' and (with_gallium_freedreno or with_gallium_panfrost)` | **Keep unchanged.** Already enables `redwood-drm` for Panfrost. |
| `src/panfrost/lib/kmod/meson.build` | Adds `../../../redwood-drm/redwood_drm.c` on Darwin | **Keep unchanged.** |
| `src/panfrost/lib/kmod/pan_kmod.{h,c}`, `pan_bo.c` | Maps BOs via `redwood_drm_map/unmap` and imports IOSurfaces via `redwood_drm_surface` | **Keep unchanged.** Architecture-agnostic kmod layer. |
| `src/gallium/targets/osmesa/{osmesa_target.c,meson.build}` | Opens `drmOpenWithType("panfrost", NULL, DRM_NODE_RENDER)` -> `panfrost_drm_screen_create()` | **Keep unchanged.** `redwood_drm.c` matches `"panfrost"` -> `"RedwoodMali"`. |
| **`src/panfrost/lib/meson.build:27`** | `foreach ver : host_machine.system() == 'darwin' ? ['7'] : ['4', '5', '6', '7', '9', '10']` | **MUST CHANGE** to `['5', '7']` (or `['5']` for Meizu-only boot image)! Without `'5'`, `libpan-arch-v5` (`genxml/midgard.xml`, `pan_blend`, `pan_shader`, `pan_fb`) is never compiled! |
| **`src/gallium/drivers/panfrost/meson.build:45`** | `panfrost_versions = host_machine.system() == 'darwin' ? ['7'] : ['4', '5', '6', '7', '9', '10']` | **MUST CHANGE** to `['5', '7']` (or `['5']`) so `panfrost_cmdstream_screen_init_v5` is compiled and linked into `libpanfrost`! |
| **`src/panfrost/lib/pan_shader.c:88`** | `#if PAN_ARCH == 5 \|\| (defined(__APPLE__) && PAN_ARCH == 7)` | **MUST REVERT** to `#if PAN_ARCH == 5` when building `['5', '7']`! Otherwise BOTH `v5` AND `v7` define `pan_raw_format_mask_midgard()`, causing a **duplicate symbol link error**! |
| **`src/gallium/drivers/panfrost/pan_screen.c:981-988`** | `#ifdef __APPLE__` checks ONLY `if (dev->arch == 7)` and destroys screen otherwise! | **MUST CHANGE** to dispatch `dev->arch == 5` -> `panfrost_cmdstream_screen_init_v5(screen)` (and `dev->arch == 7` -> `_v7` when dual-arch)! Without this, `panfrost_drm_screen_create()` returns `NULL` on Mali-T880 and falls back to `softpipe`! |
| `src/gallium/drivers/panfrost/pan_mempool.c:167` | Adds 256 bytes of slack after pool allocations (worked around `jm_preload_fb_v7` overrun) | **Keep unchanged.** Harmless safety margin on v5 as well (4 KB slab alignment). |
| `src/gallium/drivers/panfrost/{pan_job.c,pan_blend.c}` | Timing/compile counters (`redwood_pan_submit_ns`, `redwood_pan_blend_compiles`) | **Keep unchanged.** Arch-independent. |

### 2.2 `tools/mesa/air-panfrost.patch` (30 lines) — **Verified Compatible (Link Check)**

- `src/gallium/drivers/panfrost/meson.build` line 85 already links `libpanfrost_midgard` alongside `libpanfrost_bifrost` in `driver_panfrost`, and `air_run` depends on `driver_panfrost`, `idep_air`, `driver_softpipe`, `dep_libdrm`.
- **Audit result:** `air_run` automatically gains Midgard v5 support once `panfrost-darwin.patch` adds `'5'` to `panfrost_versions` and `libpanfrost_per_arch`. No change needed to `air-panfrost.patch` link list itself, only updating the header comment (`Midgard v5 + Bifrost v7`).

### 2.3 `tools/mesa/panfrost-redwood-perf.patch` (350 lines) — **16-Bit Lowering & Compiler Target Audit**

| Upstream Hunk | Arch Applicability | Midgard v5 (`Mali-T880`) Audit Verdict |
|---|---|---|
| `pan_shader.c:206` (`inputs.pushable_ubos = ~0u` behind `pushubo=0`) | **Arch-independent** | **Works on Midgard v5!** `midgard_compile.c` consumes `inputs->pushable_ubos` via `pan_nir_collect_ubo_push()` (`src/panfrost/util/pan_ir.c`), pushing Metal user-buffer UBOs into Midgard's 16×128-bit uniform register bank (`r0..r15` / `u0..u15`). |
| `pan_cmdstream.c:1504` (allow `cb->buffer` CPU mapping for pushed UBOs) | **Compiled per-arch (`v5` & `v7`)** | **Works on Midgard v5!** Same `panfrost_emit_const_buf` path compiles cleanly under `PAN_ARCH == 5`. |
| `pan_resource.c` (disable tile transaction-elimination CRC for IOSurface) | **Arch-independent** | **CRITICAL — KEEP ON MIDGARD v5!** Midgard v5 also supports tile CRC (`panfrost_can_crc`), and `IOSurface` pixel memory mutates outside Panfrost's tracker; keeping CRC disabled prevents stale-tile rectangles on CoreAnimation surfaces. |
| `src/panfrost/compiler/bifrost_compile.c` (`redwood_widen_ubo16` + `redwood_scratch_to_regs`) | **Bifrost-only file (`bifrost_compile.c`)** | **Does NOT run on Midgard!** See Section 3 below for exact Midgard 16-bit & scratch analysis. |

### 2.4 `tools/mesa/panfrost-osmesa-air.patch` & `tools/mesa/air/air_metal.c` & `redwood_drm.c`

1. **`air_metal.c:395` (`screen_lowers_io`):**
   - Checks `strstr(screen->get_name(screen), "Panfrost") != NULL`.
   - On Mali-T880, Mesa returns `"Mali-T880 (Panfrost)"` -> `screen_lowers_io()` returns **`true`**!
   - Then `midgard_preprocess_nir()` (`src/panfrost/midgard/midgard_compile.c:372-397`) runs `nir_lower_viewport_transform` + `nir_lower_io(..., nir_lower_io_use_interpolated_input_intrinsics)` — **identical contract to `bifrost_preprocess_nir()`!**
2. **`air_metal.c:578` (`drmOpenWithType("panfrost", NULL, DRM_NODE_RENDER)`):**
   - Connects via `tools/mesa/redwood-drm/redwood_drm.c:66` to IOKit service **`"RedwoodMali"`**.
   - `mtk_mali_t880.c` registers the exact same `RedwoodMaliStart()` service and `redwood_mali_*` kernel symbols, so `redwood_drm.c` opens Mali-T880 with **zero userspace shim changes**!
3. **Synchronous Fence Invariant (`docs/metal-x6826b-plan.md`):**
   - Upstream proved that runs 234 & 242 eliminated all CoreAnimation "breakcore" / doubled-icon corruption when running fully synchronous (`rwm_async=0 rwm_finish=1`).
   - Our kernel driver enforces `meizu_mali_sync=1` by default: `DRM_IOCTL_PANFROST_SUBMIT` completes synchronously on JS0/JS1/JS2 before returning `seq`, so `drmSyncobjWait` / `DRM_IOCTL_PANFROST_WAIT_BO` never observe racing GPU/CPU buffer reuse.

---

## 3. Midgard v5 16-Bit Lowering & `midgard_compile_shader_nir()` Analysis

1. **Native 16-bit SIMD & UBO loads on Midgard:**
   - Unlike Bifrost (scalar 32-bit uniform push path that caused 9 memory loads/pixel in CoreAnimation's `harmony_lph` until `redwood_widen_ubo16` was added to `bifrost_compile.c`), **Midgard is a 128-bit vector ISA with native `fp16` / `int16` ALU lanes and native `ld_ubo_u16` (`midgard_compile.c:133`)**.
   - `pan_screen.c` exposes `PIPE_SHADER_CAP_FP16 = 1` and `GLSL_16BIT_CONSTS = 1` on Midgard v5 (`arch == 5`).
   - **Important Midgard v5 limitation:** `PIPE_SHADER_CAP_FP16_DERIVATIVES` is **`false`** on Midgard (`arch < 6`). In `air_to_nir.c`, any `dfdx`/`dfdy` on 16-bit half-float inputs must either be promoted to 32-bit float (`f2f32` -> `fddx`/`fddy` -> `f2f16`) or lowered via `nir_lower_mediump_io` / `nir_lower_alu_to_scalar` — Mesa's `midgard_preprocess_nir()` handles standard GLSL/NIR 16-bit derivatives cleanly when `fp16_derivatives` cap is false, and CoreAnimation's `default.metallib` shaders use 32-bit derivatives.
2. **Compute memory-access bit-size lowering:**
   - Verified in `src/panfrost/midgard/midgard_compile.c:410-417`: for compute shaders, `midgard_preprocess_nir()` invokes `nir_lower_mem_access_bit_sizes` on UBO/SSBO/global/shared/scratch.
3. **Optional future Midgard optimization:**
   - Porting `redwood_scratch_to_regs()` from `bifrost_compile.c` into `midgard_compile.c` (guarded by `scratchregs=0` boot-arg) is recommended only **after** Phase-2 pixel-exact bringup, because Midgard's register file is 16×128-bit vector registers (so over-promoting scratch arrays to registers can increase register pressure and reduce thread occupancy on MP2).

---

## 4. Automated Patcher (`apply_mz09_panfrost_midgard.py`)

`apply_mz09_panfrost_midgard.py` adapts the upstream `tools/mesa/` patch set cleanly for Midgard v5 (`Mali-T880`):
- Supports `--check`, `--dry-run`, `--apply`, and `--arches 5,7` (default `5,7` for unified Meizu+Infinix builds, or `--arches 5` for minimal Meizu-only boot images).
- Validates every expected upstream hunk before mutating anything and is 100% idempotent.

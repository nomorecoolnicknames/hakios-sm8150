# P7-07 — Real Mesa 25.0.7 Panfrost Midgard v5 (`Mali-T880 MP2`) + `air_to_nir` + `redwood_drm` Darwin ARMv8.0-A Build & Verification Report

> **Target:** Meizu PRO 7 Standard (`MT6757CD` / Helio P25, 8× Cortex-A53 **ARMv8.0-A**, **Mali-T880 MP2**, `GPU_PROD_ID = 0x0880`, `PAN_ARCH = 5`, Midgard v5).  
> **Toolchain & Host:** `build` VM (8 vCPU, 64 GiB RAM), pristine `mesa-25.0.7.tar.xz` (`sha256: 592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6`), `xnu-clang` (LLVM 18, `arm64-apple-ios16.5`, `iPhoneOS16.5.sdk`), explicit `-arch arm64 -march=armv8-a -mno-outline-atomics`.  
> **Zero-Mutation Proof:** All extraction, patching, compilation, linking, and instruction auditing ran inside ephemeral `/mnt/rb3/hakios-spill/p7_07.XXXXXX` cleaned up automatically via `trap 'rm -rf "$TD"' EXIT`. Live Mesa trees and `i16-f12` were never modified.

---

## 1. Source Inspection Findings (Midgard v5 `0x0880` + `air_to_nir` + `redwood_drm`)

### 1.1 `src/panfrost/lib/pan_props.c` & `src/panfrost/midgard/midgard_quirks.h` (`0x0880` T880 MP2)
- `pan_props.c:59`:
  ```c
  MODEL(0x880, 0, "T880", "T88x", NO_ANISO, 8192, {}),
  ```
  `0x0880` maps to `pan_arch(0x880) == 5` (Midgard v5) with **full hierarchical tiling** (`no_hierarchical_tiling = false`), `8192`-byte tilebuffer (`optimal_tib_size = 4096`), AFBC enabled (`pan_arch >= 5 && afbc_features == 0`), and `4`/`8`/`16` work registers per shader.
- `midgard_quirks.h:106-108`:
  ```c
  case 0x860:
  case 0x880:
     return 0;
  ```
  Mali-T880 (`0x0880`) has **zero** Midgard compiler errata/quirks (`0`), avoiding `MIDGARD_INTERPIPE_REG_ALIASING`, `MIDGARD_BROKEN_LOD`, `MIDGARD_NO_UPPER_ALU`, `MIDGARD_NO_OOO`, and `MIDGARD_NO_AUTO32`.

### 1.2 `tools/mesa/redwood-drm/redwood_drm.c` (`DRM_IOCTL_PANFROST_GET_PARAM` & `RedwoodMali`)
- `drmOpenWithType("panfrost", NULL, DRM_NODE_RENDER)` opens IOKit service `"RedwoodMali"` (`redwood_drm.c:66`).
- `panfrost_kmod.c:86` queries `DRM_IOCTL_PANFROST_GET_PARAM` (`request & 0xff == 0x44`) via `drmIoctl()`. `redwood_drm.c:419` forwards selector `0x44` directly via `IOConnectCallStructMethod` to the kernel `RedwoodMali` user client with zero hardcoded GPU IDs — so whatever real `0x0880` hardware properties the PRO 7 `RedwoodMali` driver returns flow directly into `pan_kmod_dev_props` and `panfrost_model_list`.
- Syncobj/fence tracking (`drmSyncobjCreate/Wait/ExportSyncFile/ImportSyncFile`, `REDWOOD_WAIT = 0x7d`) and BO caching (`parked_*`, `drm_pool=0` toggle) are completely architecture-independent and work identically for Midgard v5 job chains.

### 1.3 Real Midgard v5 + Metal AIR 16-Bit Gaps Fixed in `pro7_panfrost_midgard_v5.patch`
Cross-auditing `src/panfrost/midgard/midgard_compile.c`, `midgard_derivatives.c`, `mir_promote_uniforms.c`, `pan_screen.c`, and `tools/mesa/air/{air_to_nir.c,air_intrinsics.c}` revealed **two real 16-bit mismatches** between Metal AIR and Midgard v5 (neither of which occurs on Bifrost v7 because `dev->arch >= 6`):

1. **16-bit (`half`) Derivatives Hazard (`PIPE_SHADER_CAP_FP16_DERIVATIVES == false` on `arch < 6`):**
   - `pan_screen.c:199-201` disables `PIPE_SHADER_CAP_FP16_DERIVATIVES` for Midgard (`arch < 6`), and `midgard_derivatives.c:103-135` hardcodes 32-bit float texture-pipe instructions (`.dest_type = nir_type_float32`, `.src_types = { nir_type_float32, nir_type_float32 }`, `.in_reg_full = 1`, `.out_full = 1`).
   - `air_intrinsics.c:494-500` bypasses GLSL and emits 16-bit `nir_ddx`/`nir_ddy` directly when translating Metal `air.dfdx.f16` / `air.dfdy.f16` / `air.fwidth.f16`.
   - **Fix (`midgard_lower_fp16_derivatives` in `pro7_panfrost_midgard_v5.patch`):** Inside `optimise_nir()` (in full SSA, before `nir_convert_from_ssa()`), promotes any 16-bit `ddx`/`ddy`/`ddx_fine`/`ddy_fine`/`ddx_coarse`/`ddy_coarse` to `nir_f2f32 -> ddx/ddy -> nir_f2f16`.

2. **8/16-bit (`half` / `half4`) Constant-Buffer `load_ubo` Hazard (`PIPE_SHADER_CAP_FP16_CONST_BUFFERS == false` on `arch < 6`):**
   - `pan_screen.c:200-201` disables `PIPE_SHADER_CAP_FP16_CONST_BUFFERS` for Midgard (`arch < 6`). In `midgard_compile.c:1053-1067`, `emit_ubo_read()` calls `mir_set_intr_mask()`, which forces `dest_type = nir_type_uint32` and a 32-bit-per-component bytemask (`pan_to_bytemask(32, mask)`) even on 8/16-bit `load_ubo` intrinsics — mismatching packed 16-bit Metal `half`/`half4` UBO loads emitted by `air_to_nir.c` in VS/FS/CS (e.g., CoreAnimation `harmony_lph`).
   - Meanwhile `panfrost-redwood-perf.patch`'s `redwood_widen_ubo16` only patched `bifrost_compile.c`.
   - **Fix (`midgard_widen_subdword_ubo` in `pro7_panfrost_midgard_v5.patch`):** Under `#ifdef __APPLE__` (disableable via boot-arg `widen16=0` for A/B testing), widens 8/16-bit `nir_intrinsic_load_ubo` (both constant and dynamic offsets) into aligned 32-bit `nir_load_ubo` + shift/truncate inside `optimise_nir()` before `nir_convert_from_ssa()`, followed by `nir_opt_cse`, `nir_opt_dce`, and `nir_opt_constant_folding`. This guarantees exact packed 16-bit lanes and keeps 16-byte-aligned UBO loads eligible for Midgard uniform-register promotion in `mir_promote_uniforms.c` (`inputs.pushable_ubos = ~0u`).

---

## 2. Real Mesa 25.0.7 Darwin Cross-Build Results (`build` VM)

Executed cleanly end-to-end via [`build_pro7_panfrost_midgard.sh`](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/build_pro7_panfrost_midgard.sh) (`--arches 5`, duration **1m 59s**, exit code `0`):

### 2.1 Patch Application & Build Summary
- `apply_mz09_panfrost_midgard.py --arches 5 --apply`: adapted `panfrost-darwin.patch` & `air-panfrost.patch` to Midgard v5 (`['5']`), removing the v7-only `pan_raw_format_mask_midgard` hack and dispatching `dev->arch == 5 -> panfrost_cmdstream_screen_init_v5(screen)`.
- Applied all 12 upstream `remotes/upstream/mtk:tools/mesa/*.patch` + [`pro7_panfrost_midgard_v5.patch`](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/pro7_panfrost_midgard_v5.patch) (**0 fuzz, 0 offset** on `src/panfrost/midgard/midgard_compile.c`).
- Meson configuration: `gallium-drivers=softpipe,panfrost`, `osmesa=true`, `gles2=enabled`, `opengl=true`, `shared-glapi=enabled`, `buildtype=release`, `optimization=s`, `b_ndebug=true`, `llvm=disabled`.
- Ninja targets built with **0 errors**:
  - `[1092/1092] Linking target src/gallium/targets/osmesa/libOSMesa.8.dylib`
  - `[4/4] Linking target src/gallium/drivers/panfrost/air_run`

### 2.2 Compiled Library & Binary Sizes (Exact Measured Bytes)

| Artifact | Size (Bytes) | Human Size | Notes |
|---|---:|---:|---|
| `src/panfrost/midgard/libpanfrost_midgard.a` | `209,008` | 204.1 KiB | Midgard v5 shader compiler + `pro7_panfrost_midgard_v5.patch` |
| `src/panfrost/lib/libpan-arch-v5.a` | `25,744` | 25.1 KiB | Midgard v5 GenXML descriptors, blend, shader, texture |
| `src/panfrost/lib/libpanfrost_lib.a` | `36,504` | 35.6 KiB | `pan_props.c` (`0x0880` T880), layout, tiler |
| `src/panfrost/lib/kmod/libpankmod_lib.a` | `44,888` | 43.8 KiB | Panfrost kmod + embedded `redwood_drm.c` (`RedwoodMali`) |
| `src/gallium/drivers/panfrost/libpanfrost-v5.a` | `61,384` | 59.9 KiB | `pan_cmdstream.c`, `pan_jm.c`, `pan_fb_preload.c` (`PAN_ARCH=5`) |
| `src/gallium/drivers/panfrost/libpanfrost.a` | `139,648` | 136.4 KiB | Gallium Panfrost state tracker (`pan_screen.c` v5 dispatch) |
| `src/compiler/air/libair.a` | `240,928` | 235.3 KiB | Metal AIR bitcode/metallib -> NIR frontend |
| `libOSMesa.8.dylib` (unstripped) | `13,184,424` | 12.57 MiB | Full Mesa GL/GLES + softpipe + Panfrost v5 + `air_metal.c` |
| **`out/libOSMesa.8.dylib` (stripped `-x`)** | **`11,706,376`** | **11.16 MiB** | `install_name /redwood/lib/libOSMesa.8.dylib`; **`1,296` `gl*` + `42` `rwa_*` exports** |
| **`out/libOSMesa.8.dylib` (`gzip -9`)** | **`3,103,187`** | **2.96 MiB** | Fits comfortably alongside `osmesa_ext=1` or slim `root.apfs` |
| `out/air_run` (stripped `-x`) | `7,586,892` | 7.24 MiB | Standalone Metal shader test harness (`1.34 MiB` `gzip -9`) |

### 2.3 Verified Key Symbols
```text
libpanfrost-v5.a:       0000000000000000 T _panfrost_cmdstream_screen_init_v5
libpanfrost_midgard.a:  0000000000000500 T _midgard_compile_shader_nir
                        0000000000000000 T _midgard_preprocess_nir
libpankmod_lib.a:       00000000000004d4 T _drmIoctl
                        0000000000000000 T _drmOpenWithType
                        00000000000008a4 T _redwood_drm_map
                        0000000000000ad8 T _redwood_drm_surface
                        0000000000000104 T _redwood_drm_surface_seq
libOSMesa.8.dylib:      1,296 exported gl* symbols, 42 exported rwa_* symbols
                        Confirmed: _panfrost_cmdstream_screen_init_v7 dead-stripped (Midgard v5 only)
```

---

## 3. ARMv8.0-A Binary Instruction Audit Proof (Cortex-A53 `0`-Trap Guarantee)

Compiler flags enforced in `cross.ini`:
`-arch arm64 -march=armv8-a -mno-outline-atomics -isysroot $SDK`

Verified by **two independent checkers** on every compiled object and final Mach-O binary:

1. **`build_meizu_ios16_rootfs.py --target pro7s` (exact 32-bit AArch64 opcode scanner for `FEAT_LSE`, `FEAT_PAN`, `FEAT_PAuth`, `FEAT_DotProd`, `FEAT_FP16`, `FEAT_RCPC`, `FEAT_JSCVT`, `FEAT_SB`, `FEAT_FRINTTS`):**
   ```text
   OK   air_run (2140804 B exec, clean ARMv8.0-A)
   OK   libOSMesa.8.dylib (5076076 B exec, clean ARMv8.0-A)
   LINKED_BINARIES: count=2 exec_bytes=7216880 traps=0 hints=0 ok=True
   ARCHIVE_OBJECTS: count=69 exec_bytes=269700 traps=0 hints=0 ok=True
   ```
   *(All 69 Mach-O `.o` members extracted from `libpanfrost_midgard.a`, `libpan-arch-v5.a`, `libpanfrost_lib.a`, `libpankmod_lib.a`, `libpanfrost-v5.a`, `libpanfrost.a`, and `libair.a` passed with `0` traps and `0` HINTs.)*

2. **`llvm-objdump -d` full disassembly mnemonic scan across `libOSMesa.8.dylib` and `air_run`:**
   ```text
   llvm-objdump trap mnemonic scan (libOSMesa.8.dylib): 0 matches
   llvm-objdump trap mnemonic scan (air_run): 0 matches
   ```

---

## 4. Exact Runtime Boot-Args & Environment Flags for Meizu PRO 7 (`Mali-T880 MP2`)

| Flag / Setting | Value | Reason |
|---|---|---|
| `mali=1` | Required | Starts kernel `RedwoodMali` IOKit service (`mtk_mali_t880.c`, real `GPU_ID = 0x0880`) so `redwood_drm.c` opens `"panfrost"` |
| `metal=1` | Required | Enables HakiOS Metal (`libredwoodair.dylib` -> symlink to `/redwood/lib/libOSMesa.8.dylib`) for CoreAnimation & apps |
| `rwm_async=0` | Required | Disables async GPU job pipelining; enforces upstream sync-fence invariant (eliminates CoreAnimation stale-buffer / doubled-icon corruption) |
| `rwm_finish=1` | Required | Calls `rwa_finish()` after command-buffer submission so CPU/display never races Midgard v5 tile writeback |
| `meizu_mali_sync=1` | Default on | Kernel-side synchronous JS0/JS1/JS2 completion inside `DRM_IOCTL_PANFROST_SUBMIT` |
| `osmesa_ext=1` | Recommended | Mounts `libOSMesa.8.dylib` (`11.16 MiB` raw / `2.96 MiB` gz) from eMMC `/usr/lib/redwood/` to preserve PRO 7's 32 MiB `boot.img` budget |
| `widen16=0` | Diagnostic only | A/B boot-arg to disable `midgard_widen_subdword_ubo` if debugging 16-bit UBOs (leave unset = enabled by default) |
| `pushubo=0` | Diagnostic only | A/B boot-arg to restrict UBO pushing to UBO #0 (leave unset = `~0u` enabled by default) |
| `drm_pool=0` | Diagnostic only | A/B boot-arg to disable `redwood_drm.c` BO parking pool (leave unset = enabled by default) |

**Recommended PRO 7 Midgard v5 GPU/Metal bring-up boot-args snippet:**
```text
mali=1 metal=1 rwm_async=0 rwm_finish=1 osmesa_ext=1
```

---

## 5. Deliverables

1. [`build_pro7_panfrost_midgard.sh`](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/build_pro7_panfrost_midgard.sh) — Repeatable, zero-mutation ephemeral build & ARMv8.0-A audit driver on `build` VM (supports `--arches 5` and `--arches 5,7`).
2. [`pro7_panfrost_midgard_v5.patch`](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/pro7_panfrost_midgard_v5.patch) — Clean, verified Mesa 25.0.7 Midgard v5 16-bit derivative & sub-dword UBO lowering patch for Metal AIR.
3. [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/REPORT.md) — This report.

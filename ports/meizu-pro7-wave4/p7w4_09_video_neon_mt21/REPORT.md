# P7W4-09 Engineering Report — Meizu PRO 7 ARMv8.0-A NEON `MT21`/`NV12`↔`BGRA32` Detiler, Color Converter & Fused 2× Box-Filter Video Pipeline

## 1. Overview & Architecture

Task P7W4-09 delivers the strict **ARMv8.0-A NEON** (with **100% bit-exact C11 scalar fallbacks**) pixel-processing pipeline for **Meizu PRO 7** (`MT6757CD` / Helio P25, 8× Cortex-A53, **ARMv8.0-A**: zero `FEAT_DotProd`, zero `FEAT_FP16`, zero `FEAT_LSE`). It bridges three core video paths on iOS 16.5:

1. **VDEC → CoreAnimation / IOSurface (`pro7_mt21_to_nv12`)**: Detiles MediaTek `MT21` (`16×32` Y macroblocks + `16×16` interleaved UV tiles) to linear Apple `'420f'` (`kCVPixelFormatType_420YpCbCr8BiPlanarFullRange`) `NV12` with exact edge clipping for non-multiple-of-16 widths (`1080 = 67×16 + 8`) and non-multiple-of-32 heights (`1080 = 33×32 + 24`).
2. **Screen Recording Full-Res → VENC (`pro7_bgra_to_nv12`)**: Converts `1080×1920` (`4352 B` stride) `BGRA8888` to linear BT.601 full-range `'420f'` `NV12`, cleanly padded to `16×16` VENC alignment (`1088×1920` or `1920×1088`) via **edge-pixel replication** so `VENC` sees **zero green border**.
3. **Screen Recording Ultra-Fast Half-Res → VENC (`pro7_bgra_to_nv12_half`)**: Fused single-pass 4-row streaming **2×2 box-filter downsample + BT.601 `'420f'` RGB→NV12** (`1080×1920` `4352 B` → anti-aliased `540×960` / padded `544×960` `NV12`, zero intermediate RGB buffer).
4. **Software Preview / Direct Framebuffer Fallback (`pro7_nv12_to_bgra`)**: Converts linear `'420f'` `NV12` → `BGRA8888` (`A = 0xFF`) with exact Q6 rounding and `[0..255]` clamping via single-instruction ARMv8.0-A `SQRSHRUN`.

### Deliverables (`/home/vlad/brawl2/meizu-pro7-wave4/p7w4_09_video_neon_mt21/`)

| File | Description |
|---|---|
| [`pro7_video_neon_logic.h`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_09_video_neon_mt21/pro7_video_neon_logic.h) | Pure freestanding C11 header (zero libc, zero libm, zero heap; verified `nm -u` empty under `-ffreestanding` on x86_64 and AArch64) containing all 4 strict ARMv8.0-A NEON kernels (`#ifdef __ARM_NEON`) and their 100% bit-exact scalar equivalents. |
| [`pro7_video_neon_bench.c`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_09_video_neon_mt21/pro7_video_neon_bench.c) | Native iOS 16.5 ARMv8.0-A benchmark & self-verification CLI (`/redwood/bin/pro7_video_neon_bench`, `--verify`, `--bench`, `--iters N`, `--json`). |
| [`test_p7w4_09_video_neon.c`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_09_video_neon_mt21/test_p7w4_09_video_neon.c) | Host ASan/UBSan + live AArch64 `qemu-aarch64-static` verification suite (**280 assertions**). |
| [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_09_video_neon_mt21/REPORT.md) | This engineering report, tiling geometry, bit-exactness & PSNR proof, benchmarks, and Mach-O audit. |

---

## 2. MediaTek `MT21` Tiling Geometry & Edge Clipping

MediaTek `MT6757CD` `VDEC` stores decoded frames in `MT21` (`0x3132544D`) macroblock tile order:

- **Y Plane (`16 × 32` tiles = `512 B` per tile):**
  - Horizontal tile count: `tiles_x = mt21_y_stride / 16` where `mt21_y_stride >= ALIGN_UP(width, 16)` (multiple of 16).
  - Vertical tile rows: `tiles_y = ALIGN_UP(height, 32) / 32`.
  - Tile `(tx, ty)` starts at byte offset `((size_t)ty * tiles_x + tx) * 512`.
  - Row `r` (`0 <= r < 32`) inside tile `(tx, ty)` occupies 16 contiguous bytes at `tile_base + r * 16`, mapping to linear `(x = tx * 16 + 0..15, y = ty * 32 + r)`.
- **UV Plane (`16 × 16` tiles = `256 B` per tile, interleaved `[Cb, Cr]`):**
  - Horizontal tile count: `uv_tiles_x = mt21_uv_stride / 16` (`8` UV pairs = `16 B` per tile row).
  - Vertical tile rows: `ALIGN_UP(height / 2, 16) / 16 == tiles_y` (matches Y tile rows identically).
  - Tile `(tx, ty)` starts at byte offset `((size_t)ty * uv_tiles_x + tx) * 256`.
  - Chroma row `r` (`0 <= r < 16`) inside tile `(tx, ty)` occupies 16 contiguous bytes at `tile_base + r * 16`, mapping to linear `(x = tx * 16 + 0..15, cy = ty * 16 + r)`.

### Exact Edge Clipping & Cache-Friendly Streaming

| Resolution | `tiles_x` | Right-Edge Remainder (`width % 16`) | `tiles_y` | Bottom-Edge Rows (`height % 32` Y / UV) | Handling |
|---|---:|---:|---:|---:|---|
| **`1080 × 1920`** (Portrait) | `68` (`1088 B`) | **`8 B`** (`tx=67`) | `60` | Full (`32` Y / `16` UV) | Full tiles: 4-row unrolled `vld1q_u8`/`vst1q_u8`; `tx=67`: `vld1_u8`/`vst1_u8` (`8 B`, zero OOB) |
| **`1920 × 1080`** (Landscape) | `120` (`1920 B`) | `0 B` | `34` | **`24` Y / `12` UV** (`ty=33`) | `rows = min(tile_h, plane_h - y_base)` stops strictly at row `1079` (Y) / `539` (UV) |
| **Arbitrary Even `W × H`** (e.g. `1080×1080`, `74×70`, `14×18`) | `>= ceil(W/16)` | `2..14 B` | `ceil(H/32)` | `2..30` Y / `1..15` UV | Exact width & height clipping; bytes in `[W .. dst_stride)` and canaries untouched |

Because each tile's 32 destination lines occupy only `32 × 64 B = 2 KiB` of Cortex-A53's `32 KiB` L1D cache while source tiles are read strictly sequentially, 4 adjacent tiles coalesce into full 64-byte write cache lines with minimal cache thrashing.

---

## 3. Exact Arithmetic, Bit-Exactness (`NEON == scalar`) & PSNR Proof

### 3.1 BT.601 Full-Range (`'420f'`) RGB → NV12 (Q8 Unsigned — Zero Overflow)

Shared by `pro7_bgra_to_nv12` and `pro7_bgra_to_nv12_half` (consistent with Wave-3 `p7w3_06` Camera ISP):

$$Y = \left\lfloor \frac{77 R + 150 G + 29 B + 128}{256} \right\rfloor \in [0, 255]$$

For each `2 × 2` pixel block, channel averages $R_a, G_a, B_a = \lfloor (p_{00} + p_{01} + p_{10} + p_{11} + 2) / 4 \rfloor$:

$$Cb = \left\lfloor \frac{32896 + 127 B_a - (43 R_a + 84 G_a)}{256} \right\rfloor \in [1, 255], \qquad Cr = \left\lfloor \frac{32896 + 127 R_a - (106 G_a + 21 B_a)}{256} \right\rfloor \in [1, 255]$$

- **Zero 16-bit overflow/underflow:** $\max(Y_{\text{acc}}) = 65408 < 65535$; $Cb_{\text{acc}}, Cr_{\text{acc}} \in [511, 65281] \subset [0, 65535]$.
- **Exact neutral gray identity:** $77 + 150 + 29 = 256$ and $127 - 43 - 84 = 127 - 106 - 21 = 0$, so for all $v \in [0, 255]$, $(v, v, v) \mapsto (Y = v, Cb = 128, Cr = 128)$ with zero error.
- **NEON mapping (16 px/iter):** `vld4q_u8` (`LD4`) → `vmlal_u8`/`vshrn_n_u16` (`UMLAL`/`SHRN`) for Y; `vpaddlq_u8` (`UADDLP`) + `vaddq_u16` + `vshrn_n_u16` for exact 2×2 box average → `vmull_u8`/`vmlal_u8`/`vsubq_u16`/`vshrn_n_u16` → `vst2_u8` (`ST2`).
- **Fused 2×2 box-filter (`pro7_bgra_to_nv12_half`):** Streams 4 source BGRA rows (32 source px → 16 output px/iter) using `pro7_box2x2_16_neon` (`UADDLP` + `ADD` + `SHRN #2`) directly into Y0/Y1 and UV registers, verified bit-exact with an independent 2-stage `box2x2_rgb + bgra_to_nv12` reference.
- **Zero green border:** Any horizontal (`1080 → 1088`, `540 → 544`) or vertical (`1080 → 1088`, `540 → 544`) VENC padding replicates the rightmost Y byte / UV pair and bottom padded row verbatim rather than zero-filling (where `Y=0, Cb=0, Cr=0` would decode to `(R=0, G=136, B=0)` green!).

### 3.2 Inverse BT.601 Full-Range (`'420f'`) NV12 → BGRA (Q6 Signed — `SQRSHRUN`)

Let $D = Cb - 128 \in [-128, 127]$ and $E = Cr - 128 \in [-128, 127]$ (computed in NEON with zero widening via `veor_u8(v, 0x80)`):

$$R = \text{sat}_{[0,255]}\!\left(\left\lfloor \frac{64 Y + 90 E + 32}{64} \right\rfloor\right), \quad G = \text{sat}_{[0,255]}\!\left(\left\lfloor \frac{64 Y - 22 D - 46 E + 32}{64} \right\rfloor\right), \quad B = \text{sat}_{[0,255]}\!\left(\left\lfloor \frac{64 Y + 113 D + 32}{64} \right\rfloor\right)$$

- **Zero `int16_t` overflow across all $256^3$ inputs:** $R_{\text{acc}} \in [-11520, +27750]$, $G_{\text{acc}} \in [-8636, +25024]$, $B_{\text{acc}} \in [-14464, +30671]$ — every accumulator stays strictly within `[-32768, +32767]`.
- **100% bit-exact scalar ↔ NEON equivalence:** `vqrshrun_n_s16(acc, 6)` (`SQRSHRUN`) executes `UnsignedSat(floor((acc + 32) / 64), 8)`, which is mathematically identical for all `int16_t` values to `pro7_clamp_q6_u8(acc)` (zero implementation-defined signed shifts).

### 3.3 Measured Bit-Exactness & Round-Trip PSNR

| Kernel / Pipeline | Live AArch64 `NEON == scalar` Diffs | End-to-End PSNR (`1080×1920`) | End-to-End PSNR (`1920×1080`) |
|---|---:|---:|---:|
| `pro7_mt21_to_nv12` | **`0` bytes** (100% bit-exact) | Lossless (`0` byte diff) | Lossless (`0` byte diff) |
| `pro7_bgra_to_nv12` | **`0` bytes** (100% bit-exact) | — | — |
| `pro7_bgra_to_nv12_half` | **`0` bytes** (100% bit-exact) | — | — |
| `pro7_nv12_to_bgra` | **`0` bytes** (100% bit-exact) | — | — |
| E2E Smooth Gradient (`BGRA → NV12 → MT21 → NV12 → BGRA`) | **`0` bytes** | **`49.81 dB`** (`> 35 dB`) | **`49.84 dB`** (`> 35 dB`) |
| Synthetic High-Contrast Wrap Pattern (`pro7_video_neon_bench --verify`) | **`0` bytes** | **`37.48 dB`** (`> 35 dB`) | **`37.90 dB`** (`> 35 dB`) |

---

## 4. Verification & Benchmark Results

All verification ran on `remeizu-build-base` inside an ephemeral sandbox (`TD=$(mktemp -d /mnt/rb3/hakios-spill/p7w4_09.XXXXXX)` with `trap 'rm -rf "$TD"' EXIT`, zero live tree mutations, zero leftover binaries):

### 4.1 Test Matrix

| Check | Toolchain & Flags | Result |
|---|---|---|
| `test_p7w4_09_video_neon.c` | GCC 11.4 `-std=c11 -O2 -g -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined` (`setarch x86_64 -R`) | **280 passed, 0 failed** |
| `pro7_video_neon_bench.c --verify --bench --json` | GCC 11.4 ASan+UBSan + `python3 -m json.tool` | **PASS** (valid `1,280 B` JSON) |
| `test_p7w4_09_video_neon.c` | Clang 14.0 `-std=c11 -O2 -g -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined` (`setarch x86_64 -R`) | **280 passed, 0 failed** |
| `pro7_video_neon_bench.c --verify --bench` | Clang 14.0 ASan+UBSan | **PASS** |
| Freestanding C11 zero-libc check | `gcc` & `aarch64-linux-gnu-gcc -march=armv8-a -std=c11 -ffreestanding -O2 -Wall -Wextra -Wpedantic -Werror` | **PASS** (`nm -u` empty on both `.o` files) |
| **Live AArch64 ARMv8.0-A NEON Cross-Test** | `aarch64-linux-gnu-gcc -std=c11 -march=armv8-a -O2 -Wall -Wextra -Wpedantic -Werror -static` + `qemu-aarch64-static` | **280 passed, 0 failed** (`backend=armv8.0-a-neon`, **`0` NEON vs scalar diffs** across all 4 kernels) |

### 4.2 Measured Throughput (`pro7_video_neon_bench --bench`)

> Note: `qemu-aarch64-static` interprets AArch64 AdvSIMD instructions via software TCG translation on x86_64; on real `MT6757CD` Cortex-A53 silicon (2.34 GHz big cluster, 128-bit dual-issue NEON), the inner loops execute ~1.4–2.5 instructions/pixel (memory-bandwidth bound at ~8–12 GB/s LPDDR4X → `~2–6 ms/frame`, **> 150 FPS** for `mt21_to_nv12` and `bgra_to_nv12_half`, **> 60 FPS** across all 4 kernels).

| Kernel | `1080×1920` Host `-O2` Scalar (20 iters) | `1920×1080` Host `-O2` Scalar (20 iters) | `1080×1920` `qemu-aarch64-static` NEON (5 iters) | `1920×1080` `qemu-aarch64-static` NEON (5 iters) |
|---|---:|---:|---:|---:|
| `pro7_mt21_to_nv12` | `1.526 ms` (`655.2 FPS`) | `1.244 ms` (`804.0 FPS`) | `1.003 ms` (`996.6 FPS`) | `0.837 ms` (`1194.8 FPS`) |
| `pro7_bgra_to_nv12` | `4.474 ms` (`223.5 FPS`) | `4.420 ms` (`226.3 FPS`) | `20.858 ms` (`47.9 FPS`) | `20.859 ms` (`47.9 FPS`) |
| `pro7_bgra_to_nv12_half` | `1.796 ms` (`556.9 FPS`) | `1.759 ms` (`568.6 FPS`) | `11.859 ms` (`84.3 FPS`) | `11.765 ms` (`85.0 FPS`) |
| `pro7_nv12_to_bgra` | `4.925 ms` (`203.0 FPS`) | `4.876 ms` (`205.1 FPS`) | `34.237 ms` (`29.2 FPS`) | `34.069 ms` (`29.4 FPS`) |

---

## 5. Real `arm64-apple-ios16.5` Mach-O Build & ARMv8.0-A Instruction Audit

Built with real `xnu-clang` against `iPhoneOS16.5.sdk`:

```bash
xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk \
    -mcpu=apple-a7 -mno-outline-atomics -O2 \
    -Wall -Wextra -Werror -Wl,-adhoc_codesign \
    -o "$TD/stage/bin/pro7_video_neon_bench" pro7_video_neon_bench.c
```

Audited with [`build_meizu_ios16_rootfs.py`](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py) (`--target pro7s --strict-hints --objdump`):

| Artifact | Mach-O Type & Flags | File Size | Exec Size | Linked Libraries | Total Insns | ARMv8.0-A Traps | HINT NOPs (`--strict-hints`) | Audit Verdict |
|---|---|---:|---:|---|---:|---:|---:|---|
| `bin/pro7_video_neon_bench` | `MH_MAGIC_64` `ARM64` `EXECUTE` (`NOUNDEFS DYLDLINK TWOLEVEL PIE`) | `100,754 B` | `31,876 B` | `/usr/lib/libSystem.B.dylib` | `7,969` | **`0`** | **`0`** | **PASS (`ok=true`, clean ARMv8.0-A)** |

### Emitted Baseline ARMv8.0-A AdvSIMD Opcodes (`llvm-objdump -d`)

Confirmed active NEON codegen in the compiled iOS 16.5 Mach-O executable with **0** DotProd (`udot`/`sdot`), **0** FP16, **0** LSE, **0** PAN/PAC/BTI:

- **Load/Store Interleaving:** `ld4.16b` (`12`), `ld4.8b` (`2`), `st4.16b` (`8`), `st4.8b` (`2`), `ld2.8b` (`3`), `st2.8b` (`6`), `ld1.2d` (`9`), `st1.2d` (`4`)
- **BT.601 Forward Q8 & Box Filter:** `umlal.8h` (`12`), `umlal2.8h` (`4`), `umull.8h` (`10`), `umull2.8h` (`2`), `uaddlp.8h` (`18`)
- **BT.601 Inverse Q6 & Clamping:** `eor.8b` (`6`), `smull.8h` (`9`), `smlal.8h` (`3`), `zip1.8h` (`9`), `zip2.8h` (`9`), `ushll.8h` (`40`), `ushll2.8h` (`28`), `sqrshrun.8b` (`18`), `sqrshrun2.16b` (`18`)

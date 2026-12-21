# P7W3-06 Engineering Report — Meizu PRO 7 ARMv8.0-A NEON Camera ISP, Dual-IMX386 RGB+Mono Fusion & Live Rear-AMOLED Selfie Viewfinder Pipeline

## 1. Architecture & Streaming ISP Pipeline

Task P7W3-06 implements the Cortex-A53 (`MT6757CD` / Helio P25, **ARMv8.0-A**) NEON-accelerated Camera ISP, Dual-IMX386 RGB + Monochrome Luminance Fusion engine, Rear-AMOLED live selfie viewfinder writer, RT5081 flash-sync watchdog, and native iOS 16.5 userland daemon (`/redwood/bin/pro7_camera_isp_daemon`). It bridges Wave-1 `mz10` (`/dev/hakios-camera`, `RWFRAME1` MIPI RAW10) directly to iOS `Camera.app` (`CMCapture` / `kCVPixelFormatType_420YpCbCr8BiPlanarFullRange` `'420f'`) and Wave-2 `P7-05` (`meizu_rear_iosd`, `/var/run/meizu-rear-selfie.shm`).

```
  /dev/hakios-camera (RWFRAME1 MIPI RAW10: IMX386 RGB [1], S5K3P8SP Front [2], IMX386 Mono [3])
         │
         ├──► [Mono Stream (sensor=3)] ──► ARMv8.0-A NEON RAW10->Y8 (black=64, sRGB LUT) ──┐
         │                                                                                  │
         └──► [RGB Stream (sensor=1/2)]                                                     │
                1. MIPI RAW10 Unpack (5 B -> 4x10b) + Black Subtraction (64)  [NEON TBL]    │
                2. Edge-Aware Bilinear + Green Demosaic (RGGB/GRBG/GBRG/BGGR) [NEON LD2]    │
                3. Fixed-Point Gray-World AWB + 3x3 sRGB CCM + 256-Entry LUT  [NEON SMLAL]  │
                4. BT.601 Full-Range RGB -> NV12 ('420f', 0x34323066)         [NEON UADDLP] │
                5. Dual-IMX386 RGB + Mono Luminance Fusion (pro7_dual_imx386_fuse_nv12) ◄───┘
                   • Adaptive ISO/shadow Wiener weight + stereo parallax rejection
                   • Chroma UV copied verbatim from RGB sensor (ZERO color washout)
                │
                ├──► Fast Rear-AMOLED Aspect-Crop/Downscaler (224x372 NV12, 0.32 ms)
                │      └──► /var/run/meizu-rear-selfie.shm (exact P7-05 MZSF ABI, 125,056 B)
                └──► Baseline JFIF 4:2:0 JPEG Still Capture (SIGUSR1 / --dump-jpeg)
                     + RT5081 Shutter Flash-Sync Helper (I2C5 0x34, <= 2400 ms hard ceiling)
```

### Cache-Friendly Streaming Design (Cortex-A53)

Instead of allocating a full-frame 16-bit RGB buffer (~73 MiB at 12 MP), `pro7_isp_raw10_to_nv12` streams a **3-line sliding unpacked RAW10 ring** (`pro7_isp_line_scratch_t`, ~74 KiB static, zero heap allocation in header) through demosaic, AWB+CCM+gamma, and paired-row 4:2:0 NV12 conversion so working sets stay resident in L1/L2 cache across both `2016×1508` preview and `4032×3016` / `4608×3456` full stills.

### Strict ARMv8.0-A NEON Instruction Discipline (`NEON == scalar`)

Every NEON kernel in `pro7_camera_isp_logic.h` uses **strictly baseline ARMv8.0-A AdvSIMD instructions** (`TBL`, `USHL`, `UXTL`, `UQSUB`, `LD2`/`ST2`, `URHADD`, `UABD`, `CMHI`, `BSL`, `UMULL`/`UQRSHRN`, `SMULL`/`SMLAL`, `UADDLP`, `MLA`, `ADDV`) — **zero `FEAT_DotProd`, zero `FEAT_FP16`, zero `FEAT_LSE`**. Each stage provides a bit-exact scalar fallback verified `memcmp(neon, scalar) == 0` under live AArch64 execution (`qemu-aarch64-static`):

| Stage | ARMv8.0-A NEON Kernel | Scalar Reference | Verified Bit-Exact |
|---|---|---|---|
| MIPI RAW10 Unpack + Black Sub | `pro7_raw10_unpack_line_neon` (16 px/iter) | `pro7_raw10_unpack_line_scalar` | **YES (`0` diffs)** |
| Edge-Aware Bayer Demosaic (4 patterns) | `pro7_demosaic_row_neon` (16 px/iter) | `pro7_demosaic_row_scalar` | **YES (`0` diffs)** |
| Fixed-Point AWB + 3×3 CCM + Gamma LUT | `pro7_color_gamma_row_neon` (8 px/iter) | `pro7_color_gamma_row_scalar` | **YES (`0` diffs)** |
| BT.601 Full-Range RGB → NV12 (`'420f'`) | `pro7_rgb_rows_to_nv12_neon` (16 px/iter) | `pro7_rgb_rows_to_nv12_scalar` | **YES (`0` diffs)** |
| Monochrome IMX386 RAW10 → Y8 | `pro7_mono_raw10_to_y8_neon` (8 px/iter) | `pro7_mono_raw10_to_y8_scalar` | **YES (`0` diffs)** |
| Dual-IMX386 RGB+Mono Fusion | `pro7_dual_imx386_fuse_nv12_neon` (16 px/iter) | `pro7_dual_imx386_fuse_nv12_scalar` | **YES (`0` diffs)** |

---

## 2. Dual-IMX386 RGB + Monochrome Luminance Fusion Math

Meizu PRO 7 pairs two identical 12 MP Sony IMX386 sensors: an RGGB Bayer sensor (where the color filter array absorbs ~67% of incident photons) and a filterless Monochrome sensor receiving ~3× the photon flux ($\sigma_{\text{mono}} \approx \sigma_{\text{rgb}} / \sqrt{3}$) with zero demosaic noise correlation.

1. **Adaptive Low-Light Weight ($w_{\text{eff}} \in [0, 255]$ Q8):**
   Ramps smoothly from `base_weight_q8 = 128` (50% at 1× bright) toward `max_weight_q8 = 212` (~82.8%, near the Wiener optimum $w^* = \frac{\sigma_{\text{rgb}}^2}{\sigma_{\text{rgb}}^2 + \sigma_{\text{mono}}^2} = 0.75\text{..}0.80$) as analog gain (`iso_gain_q6`: 1×→8×) increases or scene mean luma (`mean_rgb_y < 112`) darkens.
2. **Per-Pixel Stereo Parallax Rejection Guard:**
   For each pixel with luminance disparity $d = |Y_{\text{mono}} - Y_{\text{rgb}}|$ against threshold $\tau$ (default `48`):
   - $d \le \tau \implies w_{\text{px}} = w_{\text{eff}}$ (full noise-optimal fusion)
   - $\tau < d < 2\tau \implies w_{\text{px}} = \max\!\left(0,\, w_{\text{eff}} - \left\lfloor \frac{\min(d - \tau, \tau) \cdot \text{slope}_{Q8}}{256} \right\rfloor\right)$
   - $d \ge 2\tau \implies w_{\text{px}} = 0$ (trusts RGB strictly, eliminating foreground stereo double-edge ghosting)
3. **Luminance Blend & Zero-Washout Chroma:**
   $$Y_{\text{fused}} = \left\lfloor \frac{(256 - w_{\text{px}}) \cdot Y_{\text{rgb}} + w_{\text{px}} \cdot Y_{\text{mono}} + 128}{256} \right\rfloor, \qquad UV_{\text{fused}} \equiv UV_{\text{rgb}}$$
   - Keeps `UV` strictly verbatim from the RGB IMX386 sensor (**0-byte chroma diff, zero color washout**).
   - **Measured SNR Gain** on synthetic low-light chart (`256×192`, ISO800, $\sigma_{\text{rgb}} = 16.0$, $\sigma_{\text{mono}} = 9.24$):
     **RGB `14.40 dB` → Fused `20.30 dB` (`+5.91 dB` gain)**, exceeding the `> +3.0 dB` target.

---

## 3. Kernel & Userland ABI Contracts

- **`/dev/hakios-camera` (`RWFRAME1`)**: Exact 120-byte `pro7_hakios_camera_frame_t` matching Wave-1 `mz10/mtk_meizu_camera.c` (`sensor=1` IMX386 RGB, `sensor=2` S5K3P8SP Front, `sensor=3` / `reserved[1]!=0` IMX386 Mono).
- **iOS CoreVideo Format**: Outputs full-range BT.601 NV12 (`PRO7_CV_PIXEL_FORMAT_420F = 0x34323066` `'420f'`), with exact neutral gray (`R=G=B => Cb=128, Cr=128`) and verified calibrated IMX386 / S5K3P8SP 3×3 CCMs (all row sums strictly `== 256`).
- **`/var/run/meizu-rear-selfie.shm`**: Exact 40-byte `meizu_rear_selfie_shm_t` (`magic=0x4D5A5346` `"MZSF"`, `fmt=0` NV12, `224×372`, 16 B-aligned `stride0=stride1=224`, 64 B-aligned `plane0_off=64`, `plane1_off=83392`, `total_size=125056`) verified byte-for-byte against Wave-2 `P7-05/meizu_rear_iosd.c`.
- **RT5081 Shutter Flash-Sync (`I2C5 0x34`)**: Strictly opt-in (`boot_arg_meizu_torch`), clamps `CH1 <= 1200 mA`, `CH2 <= 1000 mA`, and enforces a non-bypassable **`<= 2400 ms` hard ceiling** (`FLEDSTRBCTRL <= 73` → `64 + 73×32 = 2400 ms`) with mandatory auto-OFF watchdog and `500 ms` thermal cooldown.

---

## 4. Deliverables (`/home/vlad/brawl2/meizu-pro7-wave3/p7w3_06_camera_isp_selfie/`)

1. `pro7_camera_isp_logic.h` — Freestanding C11 ARMv8.0-A NEON + bit-exact scalar Camera ISP, Dual-IMX386 RGB+Mono fusion, Rear-AMOLED selfie SHM crop/downscaler, and RT5081 `<= 2400 ms` flash-sync helper.
2. `pro7_camera_isp_daemon.c` — Native iOS 16.5 ARMv8.0-A daemon (`/redwood/bin/pro7_camera_isp_daemon`) with `--dry-run` benchmark mode, live `/dev/hakios-camera` → `/var/run/meizu-rear-selfie.shm` bridge, and self-contained baseline JFIF 4:2:0 JPEG capture encoder.
3. `test_p7w3_06_camera_isp.c` — Host ASan+UBSan and live AArch64 NEON cross-validation test suite (`195` assertions).
4. `REPORT.md` — Engineering report, fusion math, test counts, and Mach-O audit results.

---

## 5. Verification & Real iOS 16.5 `arm64` Mach-O Audit

All builds and tests ran on `remeizu-build-base` inside an ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7w3_06.XXXXXX` sandbox with `trap 'rm -rf "$TD"' EXIT` (zero live tree mutations, zero residual binaries).

### Real iOS 16.5 `arm64` Mach-O Build & Instruction Audit

Compiled with `xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 -mno-outline-atomics -O2 -Wall -Wextra -Werror -Wl,-adhoc_codesign` and audited with `/home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump`:

| Artifact | Mach-O Type & Flags | File Size | Exec Size | Linked Libraries | ARMv8.0-A Traps | HINT NOPs (`--strict-hints`) | Status |
|---|---|---:|---:|---|---:|---:|---|
| `bin/pro7_camera_isp_daemon` | `MH_MAGIC_64` `ARM64` `EXECUTE` (`NOUNDEFS DYLDLINK TWOLEVEL PIE`) | `85,443 B` | `29,020 B` | `/usr/lib/libSystem.B.dylib` | **0** | **0** | **PASS (clean ARMv8.0-A)** |

### Test Suite, NEON Bit-Exactness & Benchmark Summary

| Check | Toolchain / Environment | Result | Key Metrics |
|---|---|---|---|
| `test_p7w3_06_camera_isp.c` | GCC 11.4 `-std=c11 -Wall -Wextra -Werror -Wpedantic` ASan+UBSan (`setarch x86_64 -R`) | **195 passed, 0 failed** | Dual-IMX386 SNR: **`+5.91 dB`** (`14.40 -> 20.30 dB`) |
| `pro7_camera_isp_daemon.c --dry-run` | GCC 11.4 ASan+UBSan (`2016×1508 × 5`) | **PASS** | `selfie.shm` `125,056 B` (`MZSF`), valid JFIF 1.01 JPEG `180,642 B` |
| `test_p7w3_06_camera_isp.c` | Clang 14.0 `-std=c11 -Wall -Wextra -Werror -Wpedantic` ASan+UBSan (`setarch x86_64 -R`) | **195 passed, 0 failed** | Dual-IMX386 SNR: **`+5.91 dB`**, `0` ASan/UBSan findings |
| `pro7_camera_isp_daemon.c --dry-run` | Clang 14.0 ASan+UBSan + uninstrumented `-O2` (`2016×1508 × 10`) | **PASS** | `-O2` scalar: `68.11 ms/frame` total (`selfie=0.32 ms`, `fuse=5.65 ms`) |
| Live AArch64 NEON == Scalar | `aarch64-linux-gnu-gcc -march=armv8-a -O2 -static` + `qemu-aarch64-static` | **195 passed, 0 failed** | **100% bit-exact `NEON == scalar`** across all 6 kernels + daemon `--dry-run` |
| iOS 16.5 `arm64` Mach-O + Audit | `xnu-clang` + `build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump` | **PASS** | **`traps=0, hints=0`**, `85,443 B` (`29,020 B` exec) |

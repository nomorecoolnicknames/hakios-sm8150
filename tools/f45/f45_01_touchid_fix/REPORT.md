# Track F45-01 Report — Root-Cause & Hardware-Accurate Fix for Touch ID / Goodix GF3626 Bug on POCO X3 Pro (`vayu`) Across iOS 16.5 & iOS 27

- **Target:** POCO X3 Pro (`vayu`, Qualcomm SM8150, Goodix GF3626 side-mounted power-button sensor / `gfvayu` TA on TZ-owned QUPv3 wrap0 SE3 `0x88c000`, Reset GPIO 37 TLMM NORTH, IRQ GPIO 120 TLMM SOUTH active-HIGH rising-edge)
- **OS coverage:** iOS 16.5 (`20F66`, XNU-8796) AND iOS 27 (`24A446`, XNU-12377)
- **Deliverables:** `/home/vlad/brawl2/f45-work/f45_01_touchid_fix/`
- **Opt-in boot-arg:** `vayu_fp_f45=1` (or umbrella `vayu_f45=1`; default `0` preserves exact prior behavior; explicit `vayu_fp_f45=0` / `vayu_bio_sleep_fix=0` / `vayu_fp_fdt_recal=0` ALWAYS override)
- **Constraints honored:** ZERO DualSense/gamepad code, ZERO secrets, ZERO live phone/adb/fastboot access, ZERO subagents/Codex.

---

## 1. Live Hardware Symptoms Reported

> *"отпечаток я щас проверил нифига он не работает каждый лок думает что приложен неправильный палец даже если там воздух и на правильный не реагирует"*
> (Every lock screen immediately thinks a wrong finger is placed even when only air is touching the sensor, and the real enrolled finger gets zero reaction.)

Note: `vayu_qup_spi.c` (`spi@c80000`, QUPv3 wrap2 SE0) drives the Novatek NT36672C **touchscreen**, NOT the fingerprint sensor. The Goodix GF3626 fingerprint sensor sits on **QUPv3 wrap0 SE3 (`0x88c000`, TZ-owned)** with **Reset GPIO 37 (NORTH)** and **IRQ GPIO 120 (SOUTH, active-HIGH rising-edge, latched HIGH until `GF_CMD_IRQ` clears it)**, embedded physically inside the **side power button**.

---

## 2. Complete Root-Cause Chain (Exact `file:line`, iOS 16.5 + iOS 27)

While `F43-11` fixed the `f42` cmdline/TA-unarmed `-EINVAL -> -ENOENT` regression, **seven concrete hardware, TrustZone protocol, and daemon state-machine bugs** remained across iOS 16.5 and iOS 27:

### A. Why Every Lock Screen Spams "Wrong Finger" on Empty Air

| ID | OS | Exact `file:line` | Root Cause |
|---|---|---|---|
| **RC-1** | iOS 16.5 | [`i16_k/vayu_fp.c:2068-2092`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp.c#L2068-L2092), [`:2451-2492`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp.c#L2451-L2492) | **Perpetual `allow_high = true` + unverified pre-auth drain + no finger-lift gate:** When `fp_auth_settle >= 2` (set by `vayu_f37=1`/`vayu_f38=1`), `if (fp_auth_settle < 2) allow_high = false;` keeps `allow_high == true` **on every loop iteration forever**. Pressing the side power button (which IS the Goodix sensor) to lock the phone leaves GPIO 120 HIGH or triggers a residual/FDT IRQ. `fp_bio_auth()` drains once and ignores the return value of `fp_wait_irq_low(250)`. `fp_wait_irq_rising()` then immediately returns `true` on level-HIGH with zero rising edge, zero debounce, and zero stuck-HIGH protection — firing on empty air or lock-button release. |
| **RC-2** | iOS 16.5 | [`i16_k/vayu_fp_ta.c:1525-1565`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp_ta.c#L1525-L1565), [`:2140-2218`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp_ta.c#L2140-L2218), [`i16_k/vayu_fp.c:2508-2555`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp.c#L2508-L2555) | **Uncalibrated / drifted `gf_fdt_base.so` + unvalidated SFS blobs + no `irq_type` separation:** Goodix persists `gf_fdt_base.so` (80 B) in `/private/var/db/vayu-fp-sfs/`. If calibrated while warm/touched at boot or corrupted (all-`0x00`/`0xFF`), Goodix FDT triggers `GF_IRQ_IMAGE (0x80)` continuously on empty air -> `ta_rc = 1064 (GF_ERROR_NOT_MATCH)` -> `mismatch = true` -> `-ENOENT` on air. Furthermore, `vayu_fp.c:2495` checks `(irq_type & 0x80u) != 0` without rejecting all-`0xFF` (`0xffffffff`) DMA garbage or separating non-image IRQs (`RESET 0x01`, `FDT_UP 0x04`, `NAV 0x08`, `UPDATE_BASE 0x10`). |
| **RC-3** | iOS 16.5 & iOS 27 (F43-07 ObjC) | [`vayu_biod.c:2240-2275`](file:///home/vlad/brawl2/f38-work/ctx/i16_ul/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_biod.c#L2240-L2275), [`apply_f43_11_touchid_fix.py:795-808`](file:///home/vlad/brawl2/f43-work/f43_11_touchid_phantom_fix/apply_f43_11_touchid_fix.py#L795-L808) | **Exhausted transient errors STILL rewritten to `-ENOENT` (`NO_MATCH`):** Even after `F43-11`, after just `4 × 60 ms = 240 ms` of `-EIO`, `-EBUSY`, `-ETIMEDOUT`, or positive Goodix quality codes (`1094..1099`), `vayu_biod.c` STILL executes `answer.result = -ENOENT;` and emits `BK_STATUS_FINGER_ON` + `matchResult:nil` + `BK_STATUS_FINGER_OFF` in a 450 ms loop! Worse, `gBioSleepFix` was not armed by `vayu_f43=1`/`vayu_bio_unlock_f41=1`/`vayu_bio27=1`, causing instant 0 ms rewrite to `-ENOENT` whenever `vayu_f38=1` is absent. |
| **RC-4** | iOS 27 (legacy pure-C) | [`i27_metal/.../vayu_biod.c:1463-1472`](file:///home/vlad/brawl2/f38-work/ctx/i27_metal/mnt/rb3/hakios-spill/i27-f12/ul/userland/src/vayu_biod.c#L1463-L1472) | **Instant unconditional phantom `NO_MATCH` on every `match:` call:** iOS 27's pure-C `vayu_biod.c` immediately fires `notify_delegate_xpc(slot, "matchResult:details:client:", @(0), @(ENOENT))` with zero sensor wait whenever SpringBoard starts a lock-screen match. |

### B. Why the Real Enrolled Finger Never Matches

| ID | OS | Exact `file:line` | Root Cause |
|---|---|---|---|
| **RC-5** | iOS 16.5 | [`i16_k/vayu_fp_ta.c:2182-2216`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp_ta.c#L2182-L2216) | **`best_fid = 0` freeze & `ta_rc_err` poisoning in `vayu_fp_ta_gf_irq()`:** Pass 0 (`step = GET_IRQ`) returns `irq_type = 0x80` with `fid = 0` (image not processed yet). `if ((irq_type & 0x80u) != 0 && !have_best)` permanently freezes `best_fid = 0`! When a later `CLEAR_IRQ` pass clears `irq_type` to `0`, lines `2206-2209` **overwrite the real matched `fid` back to `0`**. Simultaneously, `if (ta_rc != 0 && ta_rc_err == 0) ta_rc_err = ta_rc;` lets any intermediate pass status poison a final `ta_rc == 0` match. |
| **RC-6** | iOS 16.5 | [`i16_k/vayu_fp_ta.c:1357`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp_ta.c#L1357), [`:1525-1565`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp_ta.c#L1525-L1565), [`:1951`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp_ta.c#L1951), [`:2513-2524`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp_ta.c#L2513-L2524) | **Late-mount GPFILE template desync + 16-slot GPFILE ceiling:** If `ta_gf_bringup_real()` runs before `/private/var/db/vayu-fp-sfs/manifest.txt` is mounted, TZ executes `GF_CMD_SET_ACTIVE_GROUP(0)` against an empty RAM store (0 templates). Later, `vayu_fp_ta_gf_cmd()` preloads the manifest into RAM **without re-issuing `GF_CMD_SET_ACTIVE_GROUP(0)`**, so `gfvayu` in TZ RAM still holds **0 templates** and rejects every real finger with `1064`. Meanwhile `TA_GPFILE_MAX_FILES = 16` can exhaust slots with 5 enrolled fingers + calibration/OTP/FDT/nav/group files. Compounded by `RC-1`/`RC-3`: SpringBoard exhausts its 3-strike budget or stops the non-continuous `BKMatchOperation` on the air spam, leaving nobody listening when the real finger touches. |
| **RC-7** | iOS 16.5 & iOS 27 | [`i16_k/vayu_fp.c:3375-3383`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_fp.c#L3375-L3383), [`i27_k/vayu_fp.c:1213-1340`](file:///home/vlad/brawl2/f38-work/ctx/i27_k/vayu_fp.c#L1213-L1340), [`:1976-2025`](file:///home/vlad/brawl2/f38-work/ctx/i27_k/vayu_fp.c#L1976-L2025), [`:2328-2350`](file:///home/vlad/brawl2/f38-work/ctx/i27_k/vayu_fp.c#L2328-L2350) | **SPI bus-garbage acceptance & iOS 27 `'P'`-group ABI mismatch + un-debounced dual-edge IRQ:** `i16_k/vayu_fp.c:fp_probe()` sets `VAYU_FP_CF_PROBED` without calling `fp_chip_answers(id)`, accepting `0x00000000`/`0xffffffff` dead-bus reads. On iOS 27, `i27_k/vayu_fp.c` lacks `vayu_fp_tz_only=1`, accepts all-`0x00`/`0xFF` captures in `fp_read_sensor()`, fires `VAYU_FP_EVENT_IRQ` on BOTH rising & falling edges with zero debounce in `fp_irq_thread()`, and returns `ENOTTY` for every `'P'`-group `VAYU_FP_IOC_BIO_*` ioctl used by `vayu_biod.f43.i27` (and `i27_k/vayu_fp_ta.c` has no `cmnlib`/`gfvayu` loader or GPFILE listener yet). |

---

## 3. Deliverables & Exact Fixes

| File | Description |
|---|---|
| [`vayu_fp_f45_logic.h`](file:///home/vlad/brawl2/f45-work/f45_01_touchid_fix/vayu_fp_f45_logic.h) | Pure freestanding C11/C++17 header implementing: (1) opt-in `vayu_fp_f45`/`vayu_f45` + explicit `=0` override resolver; (2) all-`0x00`/all-`0xFF` SPI/DMA/SFS bus-garbage validators; (3) GPIO 120 2-sample rising-edge debounce + bounded pre-auth drain + stuck-HIGH fault detector + mandatory `WAIT_LIFT` state machine; (4) `GF_CMD_IRQ` multi-step accumulator fixing `best_fid=0` freeze, `ta_rc_err` poison, non-image IRQs, and `0xffffffff` garbage; (5) clean-air FDT drift storm detector & recalibration trigger; (6) late-mount GPFILE active-group reload decision; (7) `vayu_biod` strict no-phantom classifier (portable Darwin/XNU + host errno map). |
| [`apply_f45_01_touchid_fix.py`](file:///home/vlad/brawl2/f45-work/f45_01_touchid_fix/apply_f45_01_touchid_fix.py) | 2-pass idempotent, lexical brace-checked patcher (`--dry-run` / `--check` / `--apply`) patching all 6 targets across iOS 16.5 and iOS 27 (`vayu_fp_ta.h`, `vayu_fp_ta.c`, `vayu_fp.c`, ObjC `vayu_biod.c`, i27 `vayu_fp.c`, i27 legacy `vayu_biod.c`) and auto-syncing `vayu_fp_f45_logic.h`. Verified compatible with both raw trees and chained `f41_03 -> f43_07 -> f43_11 -> f45_01`. |
| [`test_f45_01_touchid.c`](file:///home/vlad/brawl2/f45-work/f45_01_touchid_fix/test_f45_01_touchid.c) | Comprehensive host C11 test suite verifying default-OFF invariance, explicit `=0` overrides, SPI/DMA/SFS garbage rejection, 10,000 idle-air samples, 1,000 single-sample EMI spikes, power-button lock bounce, 500-sample stuck-HIGH IRQ, `best_fid=0` & `ta_rc_err` regressions, FDT air-drift recalibration, late-mount reload, Darwin/XNU + Linux `vayu_biod` classifier (0 phantom `NO_MATCH` across 600+ error cases), and a 50-cycle end-to-end lock/air/wrong-finger/enrolled-finger simulation. |
| [`REPORT.md`](file:///home/vlad/brawl2/f45-work/f45_01_touchid_fix/REPORT.md) | This report. |

---

## 4. Verification Summary

1. **Freestanding C11 & C++17 Header Checks (`vayu_fp_f45_logic.h`):**
   - GCC 16.2.0 `-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`: **PASS (`0` warnings, `0` errors)**
   - Clang 22.1.8 (`python-zig cc`) `-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`: **PASS (`0` warnings, `0` errors)**
   - Clang++ 22.1.8 (`python-zig c++`) `-std=c++17 -O2 -Wall -Wextra -Werror -Wpedantic`: **PASS (`0` warnings, `0` errors)**
2. **Host Unit Tests (`test_f45_01_touchid.c`):**
   - GCC 16.2.0 `-std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`: **`6151 PASS, 0 FAIL`** (`0` ASan/UBSan issues)
   - Clang 22.1.8 `-std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=undefined`: **`6151 PASS, 0 FAIL`** (`0` UBSan issues)
   - End-to-end 50-cycle Lock Screen simulation: **`0` false triggers on air/noise/power-button/stuck-IRQ**, **`50/50` truthful wrong-finger detections**, **`50/50` (100%) reliable enrolled-finger matches**.
3. **Patcher Dry-Run, Chaining & 2-Pass Idempotency (`apply_f45_01_touchid_fix.py`):**
   - `--dry-run` on all 6 live context files (`i16_k/{vayu_fp_ta.h,vayu_fp_ta.c,vayu_fp.c}`, `i16_ul/.../vayu_biod.c`, `i27_k/vayu_fp.c`, `i27_metal/.../vayu_biod.c`): **6/6 PASS** (`1/9/5/5/7/1` edits, Pass 2 = `0` edits, braces OK).
   - Chained `f41_03 -> f43_11 -> f45_01` (iOS 16.5) and `f43_07 -> f45_01` (iOS 27) on scratch copies: **ALL APPLIED**, **6/6 SHA-256 byte-identical on Pass 2**, `--check` **ALL APPLIED**.

---

## 5. Recommended Integration & Boot-Arg Rollout

```bash
# iOS 16.5 (on build VM):
python3 apply_f45_01_touchid_fix.py --apply \
  --i16-vayu-fp-ta-h /mnt/rb3/hakios-spill/i16-f12/tree/bsd/sys/vayu_fp_ta.h \
  --i16-vayu-fp-ta   /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp_ta.c \
  --i16-vayu-fp      /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp.c \
  --vayu-biod        /mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_biod.c

# iOS 27 (on macbuild):
python3 apply_f45_01_touchid_fix.py --apply \
  --i27-vayu-fp      ~/hakios-build/vayu-shared/bsd/dev/vayu_fp.c \
  --vayu-biod        ~/hakios-build/f43-work/bio_src/vayu_biod.c
```

- **1-variable RAM probe boot-arg:** add **`vayu_fp_f45=1`** (or `vayu_f45=1`; revert instantly with `vayu_fp_f45=0`).
- **iOS 27 note:** `vayu_fp_f45=1 vayu_fp_tz_only=1` stops all AP MMIO on TZ-owned SE3, eliminates phantom `NO_MATCH` on air, and returns honest `ENOTCONN` on `'P'`-group bio ioctls until full `gfvayu` QSEECOM TA + GPFILE listener support is ported into `vayu-shared/bsd/dev/vayu_fp_ta.c`.

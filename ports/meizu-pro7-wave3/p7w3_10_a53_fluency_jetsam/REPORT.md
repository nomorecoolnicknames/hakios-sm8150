# Task P7W3-10 Report — Meizu PRO 7 Cortex-A53 UI Fluency Booster, 4 GB LPDDR4X Jetsam/Cluster-L Scheduler Tuner & Strict RUCA/Outdoor Backport

- **Target:** Meizu PRO 7 Standard (`pro7s`, M1792L) — `MT6757CD` (Helio P25, 8× ARMv8.0-A Cortex-A53: 4× Cluster LL @ `1.638 GHz` + 4× Cluster L @ `2.340 GHz`), `4 GB` LPDDR4X (`16 KB` XNU pages), ARM Mali-T880 MP2 (Midgard v5), iOS 16.5 (`XNU-8796`)
- **Deliverables Directory:** `/home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/`
- **Safety & Hygiene:** Strictly opt-in (`meizu_a53_tune=0` default -> **0 overhead** on `vayu`/QEMU), zero `DYLD_INSERT_LIBRARIES` (uses `/redwood/etc/inject.conf` -> `kern.exec_inject`), `delay()` only (never `clock_delay_usec`), zero global TrustStore installs, zero phone touches, zero binaries left in workspace, zero secrets.

---

## 1. Deliverables Produced

| File | Role |
|---|---|
| [`mtk_pro7_a53_sched_jetsam_logic.h`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/mtk_pro7_a53_sched_jetsam_logic.h) | Pure freestanding C11 logic (`-DKERNEL` / ObjC ARC / host ASan+UBSan safe): asymmetric `MT6757CD` Cluster LL/L classifier & rate-limited cpufreq burst gate, 4 GB LPDDR4X Jetsam 16 KB page budget calculator & pressure eviction FSM, CoreAnimation Gaussian blur clamp + 1/4-res downsample fillrate math, fixed-bucket frame-time `p50`/`p95`/`p99` ms histogram tracker, and backported `F46-01` strict RUCA (mode=2) + `F45-10` outdoor Wi-Fi fail-CLOSED validators. |
| [`mtk_pro7_a53_sched_jetsam.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/mtk_pro7_a53_sched_jetsam.c) | XNU-8796 `bsd/dev/` kernel module behind `meizu_a53_tune=0\|1` (default `0`), attaching via `SYSCTL_DECL(_kern_meizu)` to expose `sysctl kern.meizu.a53_tune` + observability counters, weakly invoking `meizu_pro7_cpufreq_boost()` on `PRO7_TIER_CLUSTER_L_HIGH` bursts, using `delay()`. |
| [`libpro7_a53_boost.m`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/libpro7_a53_boost.m) | Real `arm64-apple-ios16.5` dylib (`/redwood/lib/libpro7_a53_boost.dylib`, injected via `/redwood/etc/inject.conf` `kern.exec_inject`) for `SpringBoard` & `backboardd`: `CAFilter` `gaussianBlur` radius clamp (`<= 8.0`) + `inputQuality=low`, `CABackdropLayer` scale clamp (`<= 0.5`, 1/4-res pixel area = 4× fillrate cut) under `pro7_a53_fast_blur=1`, strictly opt-in `pro7_a53_reduce_motion=1`, `QOS_CLASS_USER_INTERACTIVE` render-thread elevation, and async `CADisplayLink` frame-time `p50`/`p95`/`p99` ms telemetry to `/var/log/pro7_a53_fluency.log`. |
| [`pro7_ruca_outdoor_policy.json`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/pro7_ruca_outdoor_policy.json) | Unified PRO 7 manifest capturing `/redwood/etc/inject.conf` rules, A53 fluency/Jetsam knobs, exact `F46-01` strict Russian CA (`vayu_ruca_scoped=2`, 47 Russian services allowlist, 17 mandatory foreign/spoof reject samples, SHA-256 pinned Root + Sub CA 2024), and `F45-10` outdoor Wi-Fi fail-CLOSED / LTE failover parameters. |
| [`test_p7w3_10_a53_tune.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/test_p7w3_10_a53_tune.c) | Host C11 ASan+UBSan verification suite (**450 assertions**, GCC + Clang) validating every logic path plus live JSON manifest verification. |
| [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/REPORT.md) | This report. |

---

## 2. Cortex-A53 & Mali-T880 MP2 Fluency Analysis (`MT6757CD`)

Because `MT6757CD` has **8× in-order dual-issue Cortex-A53 cores** split asymmetrically across two clock domains (`Cluster LL`: `cpu 0..3 @ 1.638 GHz` vs `Cluster L`: `cpu 4..7 @ 2.340 GHz`, a **`+42.9%`** single-thread frequency advantage) paired with a 2-core **Mali-T880 MP2** GPU, stock iOS 16.5 faces three bottlenecks that this package eliminates:

1. **Asymmetric Cluster Placement + Instant `2.340 GHz` Burst (`mtk_pro7_a53_sched_jetsam.c`):**
   - `PRO7_TIER_CLUSTER_L_HIGH` (`cpu 4..7`, mask `0xF0`, `QOS_CLASS_USER_INTERACTIVE`): pins `SpringBoard`, `backboardd`, `mediaserverd`, `mediaremoted`, `meizu_rear_iosd`, `Camera`, `MobileSafari`, core UI apps, and any active foreground user app to the `2.340 GHz` cluster and triggers `meizu_pro7_cpufreq_boost()` (`250 ms` UI / `150 ms` media, rate-limited to `40 ms`, thermally gated `< Stage 2 / 80 °C` and suppressed when display is off).
   - `PRO7_TIER_CLUSTER_LL_ECO` (`cpu 0..3`, mask `0x0F`, `0 ms` burst): isolates indexing/ML/analytics/background cached workloads (`fileindexerd`, `corespotlightd`, `photoanalysisd`, `cloudd`, `duetexpertd`, `biomed`, `ReportCrash`, `assistantd`, cached background apps) onto the `1.638 GHz` cluster so they never preempt UI threads or trigger unnecessary `2.340 GHz` voltage ramps.
   - `PRO7_TIER_BYPASS` (`meizu_a53_tune=0`, default): single-branch return with **0 overhead** on `vayu`/QEMU.
2. **CoreAnimation Backdrop Blur Optimization (`libpro7_a53_boost.m`, `pro7_a53_fast_blur=1`):**
   - Stock iOS 16.5 Control Center, Notification Center, and Dock apply multi-pass Gaussian blurs (`inputRadius = 20..30 px`) at full or high backdrop scale, saturating Mali-T880 MP2's 2 shader cores and memory bandwidth.
   - Clamping `CABackdropLayer.scale <= 0.5` (`0.5 × 0.5 = 0.25` = **1/4-res pixel area**) immediately cuts fragment shader pixel count by **`4.00×`**.
   - Clamping `CAFilter` `gaussianBlur`/`variableBlur` `inputRadius <= 8.0` with `inputQuality = "low"` cuts separable tap work on a `30 px` Control Center blur by an additional **`3.75×`** (**`15.00×`** combined ALU/texture-fetch reduction) while keeping crisp frosted translucent iOS visuals!
   - `pro7_a53_reduce_motion=1` remains **strictly opt-in** (default `0`), preserving full iOS visual fidelity unless explicitly requested.
3. **Live Frame-Time Observability (`/var/log/pro7_a53_fluency.log`):**
   - `CADisplayLink` feeds a zero-allocation `128`-bucket (`0.5 ms` resolution, `0..63.5 ms`) histogram and flushes `p50`/`p95`/`p99` ms, average FPS, jank `%` (`> 16.67 ms`), severe jank (`> 33.33 ms`), and blur-clamp counts every 300 frames on a `QOS_CLASS_BACKGROUND` queue.

---

## 3. 4 GB LPDDR4X Jetsam Page Budget Table (`emmc_root=1`, `cow=64 MiB`, `16 KB` ARM64 Pages)

Total Physical RAM: **`4096 MiB`** = **`262,144`** × `16 KB` XNU pages (`64 pages / MiB`).

| Tier / Process Class | MiB Budget | 16 KB XNU Pages | Jetsam Band | Pinned Critical | Eviction Rule |
|---|---:|---:|---:|:---:|---|
| **Kernel Wired + `emmc_root` COW (`64 MiB`) + DSI0/1 VRAM (`24 MiB`)** | `256 MiB` | `16,384` | — | Yes | Fixed kernel/DMA reserve |
| **`SpringBoard`** | **`384 MiB`** | **`24,576`** | `190` (`PINNED_CRIT`) | **Yes** | **NEVER evicted** |
| **`backboardd`** | **`256 MiB`** | **`16,384`** | `190` (`PINNED_CRIT`) | **Yes** | **NEVER evicted** |
| **Core System Daemons Reserve** (`mediaserverd`, `mediaremoted`, `CommCenter`, `wifid`, `bluetoothd`, `meizu_rear_iosd`, etc.) | `384 MiB` | `24,576` | `150` (`CRITICAL_SYS`) | No | Protected until Emergency |
| **Active Foreground App** | **`768 MiB`** | **`49,152`** | `100` (`FOREGROUND`) | No | Protected through Critical |
| **Emergency Free-Page Watermark** | **`192 MiB`** | **`12,288`** | — | — | Hard floor preventing OOM panic |
| **Subtotal (Fixed + Pinned + FG + Emergency)** | **`2,240 MiB`** | **`143,360`** | — | — | `54.7%` of `4096 MiB` |
| **Dynamic Pool for BG Cached Apps + Idle Daemons** | **`1,856 MiB`** | **`118,784`** | `30` / `0` | No | `14 × 128 MiB` max slots (e.g. `11` cached apps @ `128 MiB` + `10` idle daemons @ `32–48 MiB`) |
| **Per-Background Cached App Cap** | **`128 MiB`** | **`8,192`** | `30` (`BACKGROUND`) | No | Evicted at Critical (`<= 240 MiB` free) |
| **Per-Idle Daemon Cap** (`eco` / `essential`) | **`32–48 MiB`** | **`2,048–3,072`** | `0` (`IDLE`) | No | Trimmed first at Warn (`<= 384 MiB` free) |

**Sum Invariant Verified:** `256 + 384 + 256 + 384 + 768 + 192 + 1856 = 4096 MiB` (`262,144` pages exact).

---

## 4. Strict RUCA (`F46-01`) & Outdoor Wi-Fi Fail-CLOSED (`F45-10`) Backport

- **Strict Russian CA (`vayu_ruca_scoped=2`, `pro7_ruca_outdoor_policy.json`):**
  - Strictly scoped to **`47`** Russian gov/banking/NSPK/Mir domains (`qr.nspk.ru`, `nspk.ru`, `gosuslugi.ru`, `sberbank.ru`, `tbank.ru`, `vtb.ru`, `alfabank.ru`, `cbr.ru`, `nalog.ru`, etc.) with exact SHA-256 pins for `Russian Trusted Root CA` (`d26d2d02...cf31`) and `Russian Trusted Sub CA` (`21557850...a3f2`).
  - `global_truststore_install: false`, `apple_trust_evaluated_first: true`, `strict_russian_only: true`, fail-strict Mode 2 on `EPERM`, and **100% REJECT** on all foreign/global-brand/spoofed/IP/embedded-NUL hosts (`google.com`, `apple.com`, `telegram.org`, `github.com`, `evilnspk.ru`, `qr.nspk.ru.evil.com`, `google.ru`, `1.1.1.1`, etc.).
- **Outdoor Wi-Fi Fail-CLOSED & LTE Failover (`vayu_cell_failover=1`):**
  - `pro7_wifi_sta_linked_fail_closed()` returns `false` on any `sysctl` error/NULL/empty output and requires a delimiter-bounded `state=4` token.
  - `en0`-only stale `configd` scrubbing (never touches `pdp_ip0`, `kCellSvc`, or `en2`): `0`-tick link-drop edge scrub promoting `pdp_ip0` to `PrimaryRank="First"`, `2`-tick stale debounce, `5`-tick cooldown, and `wda_dl_agg = 0` enforced under failover.

---

## 5. Verification Results (Build VM Ephemeral `$TD`, Zero Live Tree Mutations)

All checks ran inside `TD=$(mktemp -d /mnt/rb3/hakios-spill/p7w3_10.XXXXXX)` with `trap "rm -rf $TD" EXIT` on `build`:

| Verification Check | Toolchain / Flags | Result |
|---|---|---|
| Policy Manifest Validation (`pro7_ruca_outdoor_policy.json`) | Python 3 `json.load()` + C validator cross-check | **PASS** (`allowlist=47`, `reject_samples=17`, `0` `DYLD_INSERT_LIBRARIES`) |
| Host C11 ASan+UBSan Suite — GCC | `gcc 11.4.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -O2 -g -fsanitize=address,undefined` (`setarch x86_64 -R`) | **`450 checks, 0 fails`** |
| Host C11 ASan+UBSan Suite — Clang | `clang 14.0.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -O2 -g -fsanitize=address,undefined` (`setarch x86_64 -R`) | **`450 checks, 0 fails`** |
| Freestanding C11 Header Check | `gcc` & `clang` (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Wpedantic -Werror`) | **PASS (0 warnings)** |
| XNU-8796 Kernel Object (`mtk_pro7_a53_sched_jetsam.c`) | `xnu-clang` (`i16-f12` `bsd/DEVELOPMENT/.CFLAGS`, `+pan` stripped, `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror`) | **PASS** — `Mach-O 64-bit arm64 object` (`78,528 B`, `8,924 B` exec, `2,243` disasm lines), **`PAN_INSNS=0`, `LSE_INSNS=0`**, `build_meizu_ios16_rootfs.py --strict-hints --objdump`: **`traps=0, hints=0`** |
| iOS 16.5 `arm64` Dylib (`libpro7_a53_boost.m`) | `xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 -mno-outline-atomics -O2 -Wall -Wextra -Werror -fobjc-arc -dynamiclib -install_name /redwood/lib/libpro7_a53_boost.dylib -framework Foundation -framework CoreFoundation -lobjc -Wl,-adhoc_codesign` | **PASS** — `Mach-O 64-bit arm64 dylib` (`70,964 B`, `6,768 B` exec, adhoc signed), `build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump`: **`traps=0, hints=0, ok=true`** |

# P7W3-08 Engineering Report — Meizu PRO 7 (`MT6757CD`) 60 Hz `TE`/`RDMA0` VSYNC Pacing, Double-Buffer Swap, Touch-to-2.34GHz Boost & AMOLED Sleep/Wake PM

## 1. Deliverables (`/home/vlad/brawl2/meizu-pro7-wave3/p7w3_08_display_vsync_pm/`)

1. [`mtk_pro7_display_vsync_pm_logic.h`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_08_display_vsync_pm/mtk_pro7_display_vsync_pm_logic.h) — Pure freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Werror -Wpedantic`) header implementing:
   - 60 Hz `TE` (GPIO44) / `RDMA0` (`FRAME_DONE` W0C IRQ) phase-locked VSYNC pacer (`frame_gen`, `missed_vsyncs`, `late_frames`, `1200 us` deadline lead, bounded `25 ms` fallback watchdog, zero screen-off busy-wait).
   - Ping-pong double-buffer PA allocator & tear-free 1-slot present queue (`4 KiB` PA + `32-px` stride verified) for both native `1080×1920` (`4352 B` stride) and fast `fbscale=2 fbfit=3` (`540×960` 1:1, `2176 B` stride, centered `270,480`) with mandatory `OVL_L0_CON.AEN=0` + `ALPHA=0xFF`, `MUTEX0` shadow commit, and `DSI0_START` `0→1` pulse.
   - Integer perceptual gamma-2.2 AMOLED brightness LUT (`0..1000` permille → `0..255` DCS `0x51`) with Samsung `d53g` HBM (`DCS 0x53` `0xE0`/`0x20`) hysteresis (`950`/`920`) and thermal brightness capping (`210` warm / `160` hot).
   - Samsung `d53g_fhd_dsi_cmd_sec` DCS sleep/wake FSM (`0x28 → 20 ms → 0x10 → 120 ms` sleep; `≥120 ms` post-SLPIN guard → `0x11 → 120 ms → 0x29` wake) with `meizu_pro7_cpufreq_set_display_off()` wiring and strict 0-write gate when `meizu_fb_pm=0`.
   - Touch-to-`2.34 GHz` CPUFreq boost coalescer (`350 ms` boost, `80 ms` continuous swipe coalescing window, `20 ms` fresh finger-down gate, screen-off suppression unless wake touch).
   - Flip-to-Rear-AMOLED coordination FSM (`meizu_flip_wake=0|1`) with `300 ms` sustained face-down debounce, proximity/pocket suppression, and strict mutual-exclusion ordering (**Front OFF → Rear ON** / **Rear OFF → Front ON**).
2. [`mtk_pro7_display_vsync_pm.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_08_display_vsync_pm/mtk_pro7_display_vsync_pm.c) — XNU-8796 `bsd/dev/` kernel module with all opt-in boot-args defaulting to `0`, `SYSCTL_DECL(_kern_meizu);`, `sysctl kern.meizu.fb_stats`, weak cross-module hooks (`meizu_pro7_cpufreq_boost`, `meizu_pro7_cpufreq_set_display_off`, `mtk_meizu_fb_present`, `mtk_pro7_rear_set_power`, and `MiniIOMobileFramebuffer` function pointers), and `delay()` / `delay_for_interval()` (zero `clock_delay_usec`).
3. [`test_p7w3_08_display_pm.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_08_display_vsync_pm/test_p7w3_08_display_pm.c) — Host C11 ASan/UBSan test suite (`1,281` assertions).
4. [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_08_display_vsync_pm/REPORT.md) — This report.

---

## 2. 60 Hz VSYNC Timing Budget (Meizu PRO 7 `d53g` Command-Mode AMOLED + 8× Cortex-A53)

| Timing Parameter | Value | Engineering Rationale |
|---|---:|---|
| Nominal Panel Frame Period (`60.00 Hz`) | **`16,666.7 us`** (`16,666,667 ns`) | Samsung `d53g_fhd_dsi_cmd_sec` hardware TE rate on `GPIO44` / `EINT44` (`0x2C`) |
| Phase-Lock EWMA Window | `[15,000 us, 18,500 us]` (`α = 1/8`) | Smoothly absorbs `±0.6–1.5 ms` IRQ jitter while rejecting sleep/resume gaps |
| Present Commit Deadline Lead | **`1,200 us`** (`1.20 ms`) | Ensures `OVL0_L0_ADDR` flip + `MUTEX0` commit + `DSI0 CMDQ RAMWR` arming completes before the rising `TE` edge launches glass scanout |
| Available CPU/GPU Render + Copy Window | **`15,467 us`** (`15.47 ms`) | Plenty of budget at `2.34 GHz` Cluster L boost (`~2.0 ms` copy in `540×960`, `~5–7 ms` in `1080×1920`) |
| Late-Frame Threshold | **`20,833 us`** (`1.25×` period) | Flags stutter events in `kern.meizu.fb_stats` (`late=`) and accounts skipped slots in `missed=` |
| Bounded Fallback Watchdog | **`25,000 us`** (`1.50×` period) | Keeps SpringBoard compositor progressing if `RDMA0` IRQ is quiet without bursting; blocks via `msleep()` (**0% CPU / 0 wakeups**) while display is asleep |
| Double-Buffer VRAM Footprint (`1080×1920`) | `2 × 0x7F8000 B` = **`16.71 MB`** | Fits comfortably inside stock LK carveout `0x17BB000` (`24.88 MB`), `4 KiB` PA-aligned, `4352 B` (`32-px`) stride |
| Double-Buffer VRAM Footprint (`540×960` 1:1) | `2 × 0x1FE000 B` = **`4.18 MB`** | `fbscale=2 fbfit=3` fast path (`2176 B` stride, centered `OVL0_L0_OFFSET=(270, 480)`) — `4×` less memory bandwidth per frame |
| Touch-to-`2.34 GHz` Boost | **`350 ms`** (`80 ms` swipe coalesce) | Immediate jump to Cluster L `2.34 GHz` on touch-down/scroll without spamming `cpufreq` at `125 Hz` |

---

## 3. Exact `MiniIOMobileFramebuffer.cpp` Hook Points

Verified read-only against `/mnt/rb3/hakios-spill/i16-f12/tree/iokit/Kernel/MiniIOMobileFramebuffer.cpp`:

| `MiniIOMobileFramebuffer.cpp` Hook | Verified Line(s) | Wired Symbol in `mtk_pro7_display_vsync_pm.c` | Opt-In Gate |
|---|---|---|---|
| `hakios_vsync_next(uint64_t now)` | `L130`, `L539`, `L1916`, `L2579` | `meizu_pro7_display_vsync_next_abs()` | `meizu_fb_vsync=1` |
| `hakios_vsync_frame(void)` | `L130`, `L540`, `L1918`, `L2580` | `meizu_pro7_display_vsync_frame_abs()` | `meizu_fb_vsync=1` |
| `hakios_vsync_line(void)` | `L130`, `L1957` | `meizu_pro7_display_vsync_line_now()` | `meizu_fb_vsync=1` |
| `hakios_display_power(bool on)` (`RequestPowerChange` + `AppleARMBacklight`) | `L78`, `L2480`, `L2817`, `L3112` | `meizu_pro7_display_set_power()` | `meizu_fb_pm=1` |
| `hakios_display_brightness(uint32_t permille)` (`AppleARMBacklight`) | `L134`, `L3113` | `meizu_pro7_display_set_brightness_permille()` | `meizu_fb_pm=1` |
| `swap` completion / scanout flip path (parallels `vayu_mdp_scanout`) | `L294`, `L2064–2085` | `meizu_pro7_display_present(phys, seq)` (falls back to weak `mtk_meizu_fb_present()`) | `meizu_fb_vsync=1` |
| `RequestPowerChange` CPUFreq screen-off hint (parallels `vayu_cpufreq_display`) | `L2820` | Weak `meizu_pro7_cpufreq_set_display_off(bool)` called inside PM sleep/wake | Always logical; DCS gated by `meizu_fb_pm=1` |
| Touch input driver (`mtk_meizu_touch.c`) | Finger down / move | `meizu_pro7_display_on_touch(is_down, is_wake)` → weak `meizu_pro7_cpufreq_boost(350)` | `meizu_touch_boost=1` |
| Sensors / Flip handoff | Accel + Prox sample | `meizu_pro7_display_on_flip_sensor(face_down, in_pocket)` → weak `mtk_pro7_rear_set_power()` / registered callback | `meizu_flip_wake=1` |

### Boot-Arg Safety Defaults

| Boot-Arg | Default | Behavior at Default (`0`) |
|---|---:|---|
| `meizu_fb_vsync` | **`0`** | Zero `RDMA0`/`OVL0`/`DSI0` MMIO writes, watchdog thread not started, `hakios_vsync_*` untouched |
| `meizu_fb_pm` | **`0`** | Strictly **0** MIPI DCS sleep/wake/brightness writes and **0** panel delays |
| `meizu_touch_boost` | **`0`** | Zero `meizu_pro7_cpufreq_boost()` calls |
| `meizu_flip_wake` | **`0`** | Zero Rear AMOLED handoff callbacks |
| `meizu_fb_hbm` | **`0`** | Samsung `d53g` HBM (`0x53 = 0xE0`) disallowed |

---

## 4. Verification Results

All builds and tests executed on `remeizu-build-base` inside an ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7w3_08.XXXXXX` sandbox (`trap "rm -rf $TD" EXIT`); zero live trees modified and zero binaries left in workspace.

| Check | Toolchain / Flags | Result |
|---|---|---|
| Host C11 Unit & Safety Suite (GCC) | `gcc 11.4.0 -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` (`setarch x86_64 -R`) | **`1,281 passed, 0 failed`** |
| Host C11 Unit & Safety Suite (Clang) | `clang 14.0.0 -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` (`setarch x86_64 -R`) | **`1,281 passed, 0 failed`** |
| XNU-8796 Mach-O Kernel Object Compile | `xnu-clang` (`i16-f12` `bsd/DEVELOPMENT/.CFLAGS`, `+pan` stripped, `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror`) | **PASS** — `Mach-O 64-bit arm64 object` (`103,616 B`, `2,377` instructions) |
| ARMv8.0 Cortex-A53 ISA Audit | `llvm-objdump -d` scan for PAN (`pan` / `s0_0_c4_c[01]_4`) and LSE (`cas*`/`swp*`/`ldadd*`/`stadd*`...) | **`PAN_INSNS=0`, `LSE_INSNS=0`** |
| XNU Delay & Sysctl Audit | `llvm-nm` symbol verification | Uses `_delay` + `_delay_for_interval` (**0** `clock_delay_usec`); exports `_sysctl__kern_meizu_fb_stats` (`SYSCTL_DECL(_kern_meizu)`) and all weak hooks |

### Test Coverage Breakdown (`1,281` Assertions)
- **60 Hz VSYNC Pacer & Jitter Absorption**: 10-frame jittered (`±600 us`) `RDMA0 FRAME_DONE` W0C (`~sta`) lock, `GPIO44` TE guard tracking, `1200 us` deadline lead (outside & inside lead window), underflow/abnormal-EOF non-VSYNC IRQ handling, 3-frame stall (`late_frames` + `missed_vsyncs`), bounded `25 ms` fallback timer without burst, and zero-wakeup screen-off silence + clean wake re-anchor.
- **Double-Buffer Swapper & Present Queue**: `1080×1920` (`4352 B` stride, `0x7F8000` 4 KiB-aligned ping-pong) and `540×960` (`fbscale=2 fbfit=3`, `2176 B` stride, `(270, 480)` centered offset), stale-frame drop (3 queued → 2 dropped, latest wins), mandatory `OVL_L0_CON.AEN=0` + `ALPHA=0xFF`, `MUTEX0` + `DSI0_START 0→1` pulse (`0x002C3929` TE & `0x002C3909` non-TE), double-flush race guard (`flush_in_flight` cleared by `RDMA0 FRAME_DONE`), asleep present rejection (0 MMIO writes), DSI busy timeout, and invalid PA/stride/VRAM rejection.
- **AMOLED Brightness LUT & HBM**: Strict monotonicity across all `1,001` permille points (`0..1000`), gamma-2.2 perceptual curve check, HBM enter/exit hysteresis (`950`/`920`), and warm/hot thermal capping (`210`/`160`).
- **Samsung `d53g` DCS Sleep/Wake & 0-Write Safety**: Verified `0` MMIO writes / `0` DCS writes / `0` delays when `meizu_fb_pm=0`; verified exact ordered trace (`RDMA IRQ off → 0x28 → 20 ms → 0x10 → 120 ms → cpufreq_set_display_off(true)` and `cpufreq_set_display_off(false) → post-SLPIN remainder guard → 0x11 → 120 ms → 0x29 → 0x51 restore → RDMA IRQ on`) when `meizu_fb_pm=1`, plus idempotent double-sleep/double-wake safety.
- **Touch Boost Coalescer**: Disabled 0-call gate, `350 ms` finger-down trigger, 9-event `125 Hz` swipe coalescing inside `80 ms` window, `20 ms` fresh tap bypass, and screen-off suppression vs wake-touch allowance.
- **Flip-to-Rear-AMOLED FSM**: Disabled 0-call gate, `300 ms` sustained face-down debounce, strict mutual-exclusion trace checks (**`DCS 0x10 SLPIN` before `rear_set_power(true)`**; **`rear_set_power(false)` before `DCS 0x11 SLPOUT`**), and pocket/proximity suppression.

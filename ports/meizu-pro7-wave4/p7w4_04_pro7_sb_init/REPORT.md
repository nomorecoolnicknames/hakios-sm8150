# P7W4-04 — Meizu PRO 7 `/redwood/sbin/pro7_sb_init` Stage-3+ SpringBoard Bootstrapper & Watchdog

## 1. Deliverables

All deliverables live exclusively inside `/home/vlad/brawl2/meizu-pro7-wave4/p7w4_04_pro7_sb_init/`:

| File | Description |
| --- | --- |
| [pro7_sb_init_logic.h](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_04_pro7_sb_init/pro7_sb_init_logic.h) | Pure freestanding C11 logic (zero heap, zero libc dependencies): `kern.bootargs` parser, 5-stage inference, conditional `/redwood/etc/inject.conf` filter (`sysctl kern.exec_inject`), `pro7_launchd_calm` `disabled.plist` auditor & safe fallback generator, `osmesa_ext=1` symlink planner, core PRO 7 daemon planner, and ordered pre-`launchd` bootstrap/fallback planner. |
| [pro7_sb_init.c](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_04_pro7_sb_init/pro7_sb_init.c) | Native iOS 16.5 ARMv8.0-A PID-1 executable (`/redwood/sbin/pro7_sb_init`) executing the ordered bootstrap sequence, spawning PRO 7 daemons, running bounded `pro7_panfrost_sb_prewarm`, handing off via `execve("/sbin/launchd")`, and hosting the PID-1 rescue watchdog + `--dry-run` simulation mode (zero host root mutations). |
| [test_p7w4_04_sb_init.c](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_04_pro7_sb_init/test_p7w4_04_sb_init.c) | Host C11 ASan/UBSan test suite (`253` assertions across all 5 boot stages, strict `vayu_ruca_scoped=2` guard, conditional `inject.conf` rules, `osmesa_ext=1` symlink plans, `mediaremoted` calm audit, daemon gating, and rescue fallbacks). |
| [REPORT.md](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_04_pro7_sb_init/REPORT.md) | This report: boot sequence diagram, gating matrix, fallback guarantees, and verification numbers. |

---

## 2. Pre-`launchd` PID-1 Boot Sequence

```mermaid
flowchart TD
    A["PID 1: /redwood/sbin/pro7_sb_init"] --> B["Read kern.bootargs & infer stage (1..5)"]
    B --> C["Mount ramfs on /private/var + create launchd/log/run dirs"]
    C --> D{"pro7_rescue=1 OR Stage 1?"}
    D -- Yes --> R["Safe Rescue Watchdog: optional sweetd + /redwood/bin/sh + waitpid reaper"]
    D -- No --> E{"emmc_root=1 & xnusys unmounted?"}
    E -- Yes --> F["Mount eMMC xnusys RO + 64 MiB COW / kern.redwood_switch_root"]
    E -- No --> G["Check xnusys mounted"]
    F --> G
    G --> H{"Stage 2 OR xnusys unavailable?"}
    H -- Yes --> R
    H -- No (Stage 3..5 + xnusys ready) --> I["Verify/create osmesa_ext=1 symlinks (libOSMesa.8.dylib, HakiosMetal, libredwoodair.dylib)"]
    I --> J["Audit & install pro7_launchd_calm disabled.plist & disabled.501.plist (mediaremoted ALIVE)"]
    J --> K["Filter /redwood/etc/inject.conf -> sysctl kern.exec_inject + tune kern.maxvnodes (32768)"]
    K --> L{"Verify /sbin/launchd, SpringBoard, backboardd, mediaremoted"}
    L -- Missing --> R
    L -- Present --> M["Spawn core PRO 7 daemons (sweetd + device/bootarg-gated rear/cam/modem)"]
    M --> N{"meizu_mali>=1 & pro7_prewarm=1?"}
    N -- Yes --> O["Bounded pro7_panfrost_sb_prewarm (5000 ms timeout)"]
    N -- No --> P["execve(\"/sbin/launchd\") -> backboardd -> SpringBoard"]
    O --> P
    P -- "execve fails" --> R
```

---

## 3. Conditional `/redwood/etc/inject.conf` & Daemon Gating Matrix

### 3.1 `kern.exec_inject` Dylib Rules

| Dylib | Required Condition | Stage Scope | Extra Safety Guard |
| --- | --- | --- | --- |
| `/redwood/lib/libhakios.ruca.dylib` | **`vayu_ruca_scoped == 2` (strict!)** | Stage 3..5 | Blocked for `0`, `1`, `3`, `-1`, or missing; wildcard targets (`*`, `@all`) unconditionally rejected |
| `/redwood/lib/libmeizu_rear_inject.dylib` | `meizu_rear_amoled == 1` | Stage 3..5 | Dropped whenever rear AMOLED opt-in is not `1` |
| `/redwood/lib/libpro7_a53_boost.dylib` | `pro7_a53_fast_blur == 1` | Stage 3..5 | Dropped whenever fast blur opt-in is not `1` |
| `/redwood/lib/libpro7_sb_bridge.dylib` | Always active in SpringBoard stages | Stage 3..5 | Auto-synthesized (`SpringBoard backboardd`) if omitted from `inject.conf`; dropped in Stage 1/2 |
| `/redwood/lib/libpro7_vcodec_vt.dylib` | `meizu_vdec == 1 \|\| meizu_venc == 1` | Stage 3..5 | Auto-synthesized (`mediaserverd SpringBoard Camera`) if omitted and VDEC/VENC enabled |
| `/redwood/lib/libhakios.gl.dylib` | Stage 3..5 + OSMesa resolvable | Stage 3..5 | Dropped when `osmesa_ext=1` target is missing so `backboardd` does not abort on missing dylib |

### 3.2 Core PRO 7 Daemons

| Daemon | Binary | Required Device Node | Required Boot-Arg |
| --- | --- | --- | --- |
| `sweetd` | `/redwood/bin/sweetd` | *(none)* | Stage 2+ or `sweetd=1` (also spawned in rescue mode) |
| `meizu_rear_iosd` | `/redwood/bin/meizu_rear_iosd --device /dev/meizu-rear-fb --standby` | `/dev/meizu-rear-fb` | `meizu_rear_amoled=1` |
| `pro7_camera_isp_daemon` | `/redwood/bin/pro7_camera_isp_daemon` | `/dev/hakios-camera` | `meizu_cam>=1` |
| `mtk_at_ctshim_adapter` | `/redwood/bin/mtk_at_ctshim_adapter` | `/dev/mtk-at` | `meizu_ccci>=1` |

---

## 4. Fallback & Anti-Panic Safety Guarantees

1. **Stage-1 (`stage1_hello`) and Stage-2 (`stage2_usb_emmc`) NEVER kernel-panic**:
   - Stage 1 performs zero eMMC mount, zero `osmesa_ext` symlinks, zero `kern.exec_inject`, and zero `launchd` handoff — staying alive in the PID-1 rescue shell & zombie-reaping watchdog loop.
   - Stage 2 mounts eMMC `xnusys` RO+COW (falling back cleanly if absent), tunes `kern.maxvnodes`, spawns `sweetd`, and remains in the PID-1 rescue watchdog loop without forcing SpringBoard.
2. **Unmounted `xnusys` in Stage 3..5**:
   - If `xnusys` is neither mounted nor mountable (or `mount("apfs", ...)` / `kern.redwood_switch_root` fails at runtime), `pro7_sb_init` refuses `execve("/sbin/launchd")` and transitions directly to `sweetd` + interactive rescue shell (`/redwood/bin/sh` or `/bin/sh`) with `waitpid(-1, ..., WNOHANG)` reaping.
3. **Missing Core Binaries & `mediaremoted` 220% CPU Spin Guard**:
   - Before `execve("/sbin/launchd")`, `pro7_sb_init` verifies executable presence of `/sbin/launchd`, `SpringBoard`, `backboardd`, and `mediaremoted`; any missing binary triggers safe rescue fallback.
   - `/redwood/etc/disabled.plist` is audited before copying into `/private/var/db/com.apple.xpc.launchd/disabled.plist` and `disabled.501.plist`. If missing, corrupt, or attempting to disable `com.apple.mediaremoted` (or any of the 16 protected services from `pro7_launchd_calm.json`), `pro7_sb_init` emits its built-in safe XML plist (`49` background hogs `<true/>`, `16` protected services `<false/>`).
4. **Bounded Prewarm & Failed `execve` Recovery**:
   - `pro7_panfrost_sb_prewarm` is capped at `5000 ms` (`SIGKILL` + reap on timeout) so GPU issues cannot deadlock boot.
   - If `execve("/sbin/launchd")` ever returns an error, PID 1 never exits (avoiding XNU `panic("init died")`) and instead enters `run_rescue_watchdog()`.

---

## 5. Verification Results (`build` VM Ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7w4_04.XXXXXX`)

All build/test artifacts ran inside an ephemeral temporary directory with `trap "rm -rf $TD" EXIT`. Zero binaries remain in the workspace and zero live trees were mutated.

| Verification Check | Toolchain & Flags | Result |
| --- | --- | --- |
| **Host Unit Tests (GCC)** | `gcc 11.4.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 -g` (`setarch x86_64 -R`) | **`253 passed, 0 failed`** (0 ASan/UBSan findings) |
| **`pro7_sb_init --dry-run` (GCC)** | `gcc 11.4.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 -g` (`setarch x86_64 -R`) | **`6 scenarios, 0 failed`** (exit `0`, zero host root mutations) |
| **Host Unit Tests (Clang)** | `clang 14.0.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 -g` (`setarch x86_64 -R`) | **`253 passed, 0 failed`** (0 ASan/UBSan findings) |
| **`pro7_sb_init --dry-run` (Clang)** | `clang 14.0.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 -g` (`setarch x86_64 -R`) | **`6 scenarios, 0 failed`** (exit `0`, zero host root mutations) |
| **iOS 16.5 `arm64` Mach-O Build** | `xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 -mno-outline-atomics -O2 -Wall -Wextra -Wpedantic -Werror -Wl,-adhoc_codesign` | **PASS** — `pro7_sb_init` (`102,297 B` total, `24,076 B` exec, `Mach-O 64-bit arm64 executable`, `NOUNDEFS DYLDLINK TWOLEVEL PIE`, linked only against `/usr/lib/libSystem.B.dylib`) |
| **MZ12 ARMv8.0-A Strict Audit** | `build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump --scan-dir` | **PASS** — **`traps=0, hints=0`** (`clean ARMv8.0-A`, `ok: true`) |

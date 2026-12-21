# Track F43-05 Report — iOS 27 Strict RUCA v2 (`10/10`), `sapd=2` Spawner & Fresh `arm64e` `MiRemote.f41`

- **Target:** POCO X3 Pro (`vayu`, SM8150 / Snapdragon 860) — iOS 27 (`24A446`, XNU-12377)
- **Deliverables directory:** `/home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/`
- **Constraints honored:** Zero Codex calls, zero DualSense/gamepad code, zero secrets, zero live-tree edits, zero `.mobileconfig` / `TrustStore.sqlite3` / `/trustd/` / `/Keychains/` writes; MinCifry RUCA strictly scoped to Russian services only (`vayu_ruca_scoped=2`, fail-strict Mode 2 on `EPERM`).

---

## 1. Summary of Changes & Root Causes Closed

| Component | Exact Issue Closed | F43-05 Implementation |
|---|---|---|
| [`vayu_exec_inject_merge.f43.h`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/vayu_exec_inject_merge.f43.h) | iOS 27 `vayu_exec_inject_merge.h` lacked `VEIM_LIB_RUCA`, `Sileo` target, `veim_merge_ruca_only()`, and a hard forbidden-daemon guard. | Added `VEIM_LIB_RUCA` (`/private/bootstrap/lib/libhakios.ruca.dylib`) with `VEIM_RUCA_TARGETS[6]` strictly limited to `MobileSafari`, `SafariViewService`, `com.apple.WebKit.Networking`, `nsurlsessiond`, `Sileo`, `ruca_selftest`; added `veim_merge_ruca_only()` and `veim_ruca_config_is_safe()` refusing `trustd`, `securityd`, `securityd_system`, `launchd`, `SpringBoard`, `backboardd`, `keybagd`, `installd`, `*`. |
| [`vayu_preboot_f43_logic.h`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/vayu_preboot_f43_logic.h) | `vayu_preboot.f42.c` used `strstr()` without token boundaries or last-wins precedence, used `char ba[4096]` in `preboot_f38_dirs_and_sapd()`, ignored `sapd=2`, and only logged RUCA without merging `kern.exec_inject`. | Pure C11 freestanding header implementing exact whitespace token-boundary last-wins parsers (`vp43_ruca_mode`, `vp43_sapd_should_spawn`, `vp43_replay_dirs_enabled`), `vp43_plan_ruca_exec_inject()` (4095 B cap, opt-in `1|2` only, dylib-presence check, safety audit), `vp43_ruca_eperm_fallback_mode()`, and global-TrustStore prohibition audit. |
| [`vayu_preboot.f43.c`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/vayu_preboot.f43.c) | (1) RUCA block only logged and never called `veim_merge_ruca_only()`; (2) `preboot_f38_dirs_and_sapd()` missed `sapd=2`, had no log redirection, didn't unlink stale marker on `fork()<0`, and logged neither PID nor `errno`. | (1) Wired `preboot_f43_ruca_exec_inject(bootargs)` calling `vp43_plan_ruca_exec_inject()` + `sysctlbyname("kern.exec_inject", ...)` (fail-safe: aborts if reading current `kern.exec_inject` fails, preserving `libprefs27`/`libwall27`/`libhakios-replay`); (2) Updated `preboot_f38_dirs_and_sapd(bootargs)` to accept `sapd=2` / `vayu_sapd27=1` / `vayu_i27_f38=1` (last-wins, `sapd=0` wins if later), `setsid()`, redirect stdout/stderr to `/private/var/tmp/sapd.log`, and log spawned PID or exact `errno` via `preboot_log()`; (3) Preserved `F42_09_PREBOOT_MIREMOTE_CLEAN_CS` (`_CodeSignature` purge before `MiRemote.vmc.gz` unpack). |
| [`apply_f43_05_ruca_i27_compat.py`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/apply_f43_05_ruca_i27_compat.py) | `inject_ruca.c` checked `/redwood/...` first without `O_CLOEXEC`, didn't log which cert source/mode loaded, and left legacy unused functions emitting `-Wunused-function` on Xcode 27.2. | 2-pass idempotent, brace-checked patcher ensuring `inject_ruca.c` probes BOTH `/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der` AND `/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der` (`O_RDONLY | O_CLOEXEC`) before SHA-256-pinned embedded `kRucaEmbeddedRootDer`, enforces `F42_09_RUCA_EPERM_STRICT` (`EPERM -> VAYU_RUCA_MODE_STRICT_RU`), silences unused legacy helpers, and optionally probes root DER source in `ruca_selftest.c`. |
| [`build_f43_05_arm64e.sh`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/build_f43_05_arm64e.sh) | `f41-work/out/MiRemote.f41` was `arm64` (not `arm64e`), and older `MiRemote.i27.app/MiRemote` had `327` PAC return instructions (`pacibsp/autibsp/retab`); no self-contained `macbuild` builder existed for i27 RUCA + preboot + `MiRemote.f43.i27.vmc.gz`. | Self-contained `macbuild` script building all 4 artifacts in an isolated `mktemp` scratch dir (zero live-tree edits) with `-arch arm64e -fno-ptrauth-returns`, ad-hoc `codesign`, automated `arm64e` + `pac_ret=0` + `codesign --verify` + `__DATA,__interpose` + VMC1 round-trip verification. |

---

## 2. Verification Results

### 2.1 Freestanding C11 & Host ASan + UBSan Suite ([`test_f43_05.c`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/test_f43_05.c))
Verified on `build` (`Ubuntu 22.04`, GCC 11.4.0 + Clang):
- **Freestanding C11 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror`):** `vayu_exec_inject_merge.f43.h` + `vayu_preboot_f43_logic.h` — **PASS (GCC & Clang, 0 warnings)**.
- **GCC ASan + UBSan (`-std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined`):** **`1746 PASS, 0 FAIL`**.
- **Clang ASan + UBSan (`-std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined`):** **`1746 PASS, 0 FAIL`**.
- Coverage includes:
  - RUCA Mode 0 / 1 / 2 allow/reject matrix (`qr.nspk.ru`, `sberbank.ru`, `gosuslugi.ru`, `nalog.ru`, `vtb.ru`, etc. vs `google.com`, `apple.com`, `telegram.org`, `google.ru`, `apple.ru`, `random-blog.ru`, `qr.nspk.ru.evil.com`, IPv4/IPv6, wildcards, embedded NUL, 64-byte labels, >253-byte hosts, custom caller anchors, BasicX509/client-auth/multi-policy gates).
  - Seatbelt `EPERM -> Mode 2` fail-strict invariant (verifying Mode 2 never downgrades to Mode 1) and global TrustStore path prohibition (`.mobileconfig`, `TrustStore.sqlite3`, `/trustd/`, `/Keychains/`).
  - `veim_merge_ruca_only()` + `vp43_plan_ruca_exec_inject()`: preserves `libvayu-preboot`, `libprefs27`, `libwall27`, `libhakios-replay`; injects ONLY the 6 allowed targets; refuses poisoned `trustd`/`securityd`/`launchd`/`SpringBoard`/`backboardd`/`*` configs; 2-pass idempotency; partial RUCA group completion; exact `4095 B` fit vs `4096 B` clean `VP43_RUCA_ERR_OVERFLOW` (`out[0] == '\0'`).
  - Token-boundary last-wins boot-arg tests + 500-iteration deterministic fuzzing (`sapd=2` vs `sapd=0` vs `vayu_sapd27=1/0` vs `vayu_i27_f38=1/0`, `vayu_ruca_scoped=2/1/0`, 3.9 KB long cmdline).

### 2.2 Patcher Idempotency Self-Test ([`apply_f43_05_ruca_i27_compat.py`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/apply_f43_05_ruca_i27_compat.py))
- Ran `--self-test` on scratch copies of `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/{inject_ruca.c,ruca_selftest.c}`:
  - `inject_ruca.c`: Pass 1 = `3 edit(s)`, Pass 2 = `0 edit(s)` (byte-identical, balanced braces).
  - `ruca_selftest.c`: Pass 1 = `1 edit(s)`, Pass 2 = `0 edit(s)` (byte-identical, balanced braces).

### 2.3 End-to-End Scratch `macbuild` Xcode 27.2 `arm64e` Verification ([`build_f43_05_arm64e.sh`](file:///home/vlad/brawl2/f43-work/f43_05_i27_ruca_sapd_miremote/build_f43_05_arm64e.sh))
Executed in a disposable `/tmp` directory on `macbuild` (`Apple clang 21.0.0`, `iPhoneOS27.2.sdk`, zero edits to live trees):

| Artifact | Arch | `pac_ret` | Codesign | Size | Extra Verification |
|---|---:|---:|---|---:|---|
| `libvayu-preboot.f43.dylib` | `arm64e` | `0` | ad-hoc OK | `121,248 B` | 0 warnings (`-Wall -Wextra`) |
| `libhakios.ruca.f43.i27.dylib` | `arm64e` | `0` | ad-hoc OK | `70,720 B` | `__DATA,__interpose` present; `EPERM->Mode 2` + dual disk + embedded DER |
| `ruca_selftest.f43.i27` | `arm64e` | `0` | ad-hoc OK | `52,912 B` | probes `/private/bootstrap` + `/redwood` certs |
| `MiRemote.f43.i27` | `arm64e` | `0` | ad-hoc + entitlements OK | `252,400 B` | all 6 `F41_09` markers verified (`codesign --verify --deep --strict`) |
| `MiRemote.f43.i27.vmc.gz` | VMC1+gz | — | `_CodeResources` (`2,325 B`) | `117,608 B` | 6 entries (`raw=291,235 B`), Python VMC1 round-trip PASS |

---

## 3. Staging & Runtime Notes for iOS 27 Ramdisk Integration

1. Build on `macbuild`:
   ```bash
   bash build_f43_05_arm64e.sh \
     --ruca-src ~/hakios-build/f43-work/ruca-src \
     --out ~/hakios-build/f43-work/out
   ```
2. Stage into iOS 27 HFSX bootstrap ramdisk:
   - `/lib/libvayu-preboot.dylib` ← `libvayu-preboot.f43.dylib`
   - `/lib/libhakios.ruca.dylib` ← `libhakios.ruca.f43.i27.dylib`
   - `/bin/ruca_selftest` ← `ruca_selftest.f43.i27`
   - `/share/MiRemote.vmc.gz` ← `MiRemote.f43.i27.vmc.gz`
   - `/etc/certs/ru-scoped/russian_trusted_root_ca.der` (optional on-disk copy; embedded SHA-256-pinned DER also compiled in)
   - `/etc/certs/ru-selftest/nspk_{1,2}.der` (for live `ruca_selftest` 10/10 verification)
3. Opt-in boot-args (1 variable per RAM probe):
   - Strict RUCA v2: `+ vayu_ruca_scoped=2` (strictly Russian services only; verify `/private/bootstrap/bin/ruca_selftest` prints `RUCA_SELFTEST: 10/10 PASS`)
   - App Store daemon: `+ sapd=2` (check `/private/var/tmp/sapd.log` and `vayu-preboot: Action sapd: spawned ... pid=...`)
   - `MiRemote.f43.i27`: automatic via `/share/MiRemote.vmc.gz` (`0 B` boot-arg cost).

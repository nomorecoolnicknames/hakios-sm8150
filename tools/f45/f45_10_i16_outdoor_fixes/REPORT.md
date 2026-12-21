# Track F45-10 Report — iOS 16.5 (`i16-f12`) Remaining 4 Outdoor Daily-Driver Fixes

- **Date:** 2026-12-21
- **Target:** POCO X3 Pro (`vayu`, SM8150) — HakiOS iOS 16.5 (`i16-f12`, post-`f43b`/`f44`)
- **Audit Input:** [`f45_06_outdoor_audit/REPORT.md`](file:///home/vlad/brawl2/f45-work/f45_06_outdoor_audit/REPORT.md)
- **Constraints Respected:** Zero DualSense/gamepad code, zero secrets, zero phone/adb/fastboot access, zero subagents/Codex, zero live tree modifications, zero leftover temp files on `build`.

---

## Deliverables (`/home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/`)

- [`vayu_i16_outdoor_f45_logic.h`](file:///home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/vayu_i16_outdoor_f45_logic.h) — Pure C11 header (freestanding / XNU kernel / Objective-C userland / host-test safe; zero heap allocations, zero external I/O, zero secrets) implementing all 4 state machines and validators.
- [`apply_f45_10_i16_outdoor.py`](file:///home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/apply_f45_10_i16_outdoor.py) — Brace-checked (`{}`/`()`/`[]`), 2-pass idempotent patcher for `i16-f12/tree` (`bsd/dev/vayu_cell_data.c`), `i16-f12/ul/userland/src` (`net_test.m`, `apphangd.m`), and cmdline budget auditing/updating (`--cmdline-file [--apply-cmdline]`).
- [`i16_f45_cmdline_delta.txt`](file:///home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/i16_f45_cmdline_delta.txt) — Exact byte-counted `vayu_en2_isolate=1` cmdline audit & ready-to-pack payload for both the live flashed `f43b`/`f44` image and the `f43_11` full-restore delta.
- [`test_f45_10.c`](file:///home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/test_f45_10.c) — Host C11 unit test suite (**135/135 assertions PASS** under both GCC 11.4 and Clang 14.0 with `-Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined`).
- [`REPORT.md`](file:///home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/REPORT.md) — This report.

---

## Summary of All 4 Fixes

### 1. `net_test.m`: Fail-CLOSED `cell_net_wifi_sta_linked()` + Active Stale Wi-Fi `configd` Key Scrubbing
- **Target:** `i16-f12/ul/userland/src/net_test.m` (`L1273-1283`, `L1315-1468`)
- **Root Cause (`F45-06`):**
  1. `cell_net_wifi_sta_linked()` returned **`true` (fail-OPEN)** when `sysctlbyname("kern.vayu_wifi_sta", ...)` failed (e.g., `EPERM`, `ENOENT`, or Wi-Fi module unloaded), causing `vayu_f41_cell_failover_eval()` to keep treating Wi-Fi as healthy and block failover to `pdp_ip0`.
  2. When `en0` lost its AP link outdoors (`kern.vayu_wifi_sta` dropped out of `state=4`), `vayu_wifi_net.c` only cleared BSD kernel route/address state; stale `SCDynamicStore` keys (`State:/Network/Interface/en0/Link Active=YES`, `State:/Network/Interface/en0/IPv4`, `State:/Network/Service/<wifi>/{IPv4,DNS}`) lingered in `configd`, keeping the fake Wi-Fi icon in iOS 16.5 and delaying/blocking `pdp_ip0` election.
  3. On retry when `prim == nil && use_rank_last`, `f41_rank` stayed `VAYU_F41_RANK_LAST` and the publish log printed `rank=default` even when `PrimaryRank="First"` was published.
- **Fix (strictly opt-in under `vayu_cell_failover=1`):**
  - Replaced `cell_net_wifi_sta_linked()` with `vayu_f45_wifi_sta_linked_from_sysctl()`: returns **`false` (fail-CLOSED)** on any `sysctlbyname` error, `NULL`, or empty output, and requires a delimiter-bounded `state=4` token (rejects `state=40`, `xstate=4`).
  - Added `cell_net_find_en0_wifi_services()` (guarded by `vayu_f45_service_is_en0_wifi()` so `kCellSvc`, `pdp_ip0`, and `en2` are never touched) and `cell_net_scrub_stale_wifi_configd()` driven by `vayu_f45_wifi_configd_scrub_step()`:
    - On the `sta_linked: true -> false` drop edge, immediately (`0` ticks latency) sets `State:/Network/Interface/en0/Link = @{ @"Active": @NO }`, removes `State:/Network/Interface/en0/IPv4` and `State:/Network/Service/<wifi>/{IPv4,DNS}`, and invalidates `lastSig` so `pdp_ip0` promotes to `PrimaryRank="First"` in the same tick.
    - If `SCDynamicStoreSetMultiple` removal is rejected by an `IPConfiguration` session lock, falls back to demoting `State:/Network/Service/<wifi>/IPv4` `PrimaryRank = @"Never"` + `en0/Link Active = @NO`.
    - If stale keys persist while already unlinked, applies a 2-tick debounce and 5-tick cooldown to avoid `configd` churn.
  - Synchronized `f41_rank = VAYU_F41_RANK_FIRST` on `prim == nil && use_rank_last` retry and fixed the published rank log string (`First` / `Last` / `default`).

### 2. `vayu_cell_data.c`: Enforce `data.wda_dl_agg = 0` under `vayu_cell_failover=1`
- **Target:** `i16-f12/tree/bsd/dev/vayu_cell_data.c` (`L1974-1996`, originally introduced by `apply_f41_04_i16_kernel.py:842-846`)
- **Root Cause (`F45-06`):**
  - Line `1978` only cleared `data.wda_dl_agg = 0` when `vayu_f37 != 0`, relying on `cell_lte_fix != 0` at `L1982` for `vayu_cell_failover=1`. If `vayu_f37=0` and `vayu_lte_fix=0` were passed with `vayu_cell_failover=1`, `data.wda_dl_agg` silently stayed at `VAYU_CELL_QMAP (5)` (reintroducing the 63-byte `16 x 0x3f` WDA DL aggregation bug).
- **Fix:**
  - Routed WDA DL configuration through `vayu_f45_resolve_wda_dl_cfg()`: guarantees `data.wda_dl_agg = 0` whenever **`vayu_f37 != 0 || vayu_cell_failover != 0`** (even if `vayu_lte_fix=0`), while preserving `1 x VAYU_BBQ_WDA_DL_SIZE_FIX` under `cell_lte_fix != 0`, explicit `vayu_cell_wda_dl_agg=N` (`<= 0x11`) override precedence, and strict default-OFF behavior when all flags are `0`.

### 3. `apphangd.m`: Native XPC Class/Selector Scan for `callstatecontroller`
- **Target:** `i16-f12/ul/userland/src/apphangd.m` (`L430-458`, `L552-754`, `L2504-2558`, `L2727`)
- **Root Cause (`F45-06`):**
  1. `apple_tu_xpc_interface()` probed only 8 hardcoded classes (missing `TUCallCenter`, `CSDCallStateController`, `CSDCallCenter`, `TUCallServicesXPCClient`, `TUCallCenterXPCClient`).
  2. `apple_tu_discover_interfaces()` scanned only `TU*` + `NSXPCInterface` + `TelephonyUtilities` images with a 64-entry table (missing `CSD*` / `CX*` / `CallServices` / `CallKit`, allowing unrelated `NSXPCInterface` categories to consume slots), and used case-sensitive selector matching that missed lowercase `serverInterface`/`clientInterface`/`callState*`/`callCenter*`.
  3. `apple_tu_xpc_interface_for_protocol()` lacked side disambiguation (`SERVER` vs `CLIENT`) and candidate ranking, and failed when `TUCallServicesXPCServer` adopted a discovered sub-protocol or when `callstatecontroller` lived under `TUCallCenter` / `CSDCallStateController` / `callServicesDaemonDelegateXPCInterface` / `callServicesDaemonObserverXPCInterface`.
  4. Manual fallback `telephony_classes()` only whitelisted `TU*`/`CX*`/`CN*` (missing `CSD*`, `CS*`, `TP*`, `IM*`, `NW*`, `PK*`, `NSMutableOrderedSet`, `NSMutableAttributedString`, `NSCharacterSet`).
- **Fix (gated behind `apphang_calls_fix_enabled()`, MRC-safe `-fno-objc-arc`):**
  - Expanded `TU_DISCOVERED_MAX` (`64 -> 256`), added optional non-fatal `dlopen(".../CallKit.framework/CallKit", RTLD_LAZY)` before discovery, and split scanning into Pass 1 (`TU*`/`CSD*`/`CX*` + `TelephonyUtilities`/`CallServices`/`CallKit` images via `vayu_f45_xpc_class_candidate()`) and Pass 2 (`NSXPCInterface` scoped via `vayu_f45_xpc_selector_is_telephony_nsxpc()`).
  - Replaced `apple_tu_xpc_interface_for_protocol()` with deterministic ranked resolution (`vayu_f45_xpc_rank_candidate()`): strict server/client side non-confusion (explicitly checking `"observer"` before `"server"` since `"observer"` contains `"server"`!), tier ranking `exact (1000) > conforms-to-wanted (850) > exact fallback TUCallCenterXPC* (750) > conforms-to-fallback (700) > callstatecontroller/CSDCallStateController/TUCallCenter family (650) > wanted-conforms-to-cand (500)`, with deterministic class/selector tie-breakers.
  - Added `TUCallCenter`, `CSDCallStateController`, `CSDCallCenter`, `TUCallServicesXPCClient`, `TUCallCenterXPCClient` to `kOwners[]`, plus alternate `callstatecontroller` selector probes (`callServicesDaemonDelegateXPCInterface` / `callServicesDaemonObserverXPCInterface` / `callCenter*XPCInterface` / `callStateController*XPCInterface` / `serverXPCInterface` / `clientXPCInterface`) before ever falling back to `manual`.
  - Hardened `telephony_classes()` fallback via `vayu_f45_xpc_secure_class_allowed()` (`TU`/`CSD`/`CX`/`CN`/`CS`/`TP`/`IM`/`NW`/`PK` + full Foundation `NSSecureCoding` containers).

### 4. `i16` Cmdline Verification (`vayu_en2_isolate=1` & `+355 <= 3950 B` Budget)
Inspected the live flashed boot images directly on `build` (`pack_ios_userland.open_boot_image()`) and `f43_11_touchid_phantom_fix/i16_f43_cmdline_delta.txt`:

| Baseline | Current Raw | `+355` Total | `vayu_en2_isolate=1` | Action | New Raw | New `+355` Total | Pack Cap (`3950`) Margin | XNU Cap (`4095`) Margin |
|---|---|---|---|---|---|---|---|---|
| **Live flashed `triboot-f43b` / `triboot-f44`** | `3539 B` | `3894 B` | ❌ MISSING | Add `vayu_en2_isolate=1` (`+19 B`, 0 drops) | **`3558 B`** | **`3913 B`** | **`+37 B` PASS** | **`+182 B`** |
| **`f43_11` `i16_f43_cmdline_delta.txt:87`** | `3589 B` | `3944 B` | ❌ MISSING | Add `vayu_en2_isolate=1` (`+19 B`), drop redundant `vayu_modem_listen=3600` (`-23 B`, `vayu_modem_keep=1` disables 24h timer) | **`3585 B`** | **`3940 B`** | **`+10 B` PASS** | **`+155 B`** |

---

## Verification Evidence

### 1. Host Unit Tests (`test_f45_10.c` — GCC & Clang via stdin pipe to `build`, zero temp files left)
- **GCC 11.4.0** (`-std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g`):
  - **`[test_f45_10] checks=135 fails=0`** (`0` warnings, `0` ASan/UBSan findings)
- **Clang 14.0.0** (`-std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g`):
  - **`[test_f45_10] checks=135 fails=0`** (`0` warnings, `0` ASan/UBSan findings)
- Test suites covered:
  1. `test_wifi_sta_fail_closed` (fail-closed on `sysctlbyname` errors/NULL/empty + token boundaries `state=4` vs `state=40`/`xstate=4`)
  2. `test_wifi_configd_scrub_fsm` (opt-in gate, `en0`-only UUID guard excluding `kCellSvc`/`pdp_ip0`/`en2`, 0-tick link-drop edge scrub, 2-tick debounce, 5-tick cooldown, clean home-reconnect reset)
  3. `test_wda_dl_agg_cell_failover` (default-OFF QMAP=5, `vayu_cell_failover=1` with `vayu_f37=0`, `vayu_cell_failover=1 + vayu_lte_fix=0` still enforcing `wda_dl_agg=0`, explicit `vayu_cell_wda_dl_agg` override precedence)
  4. `test_apphang_xpc_class_scan_and_ranking` (`TU*`/`CSD*`/`CX*`/`NSXPCInterface` filtering, `"observer"`-before-`"server"` side classification, `TUCallCenter`/`CSDCallStateController`/`TUCallServicesInterface` ranking & side non-confusion, expanded `NSSecureCoding` whitelist)
  5. `test_i16_cmdline_en2_and_budget` (exact 3558 B / 3913 B live `f45` cmdline audit, missing token rejection, over-cap rejection)

### 2. Patcher 2-Pass Idempotency & Brace-Balance Check (against read-only copies of live `build:/mnt/rb3/hakios-spill/i16-f12/`)
- **Pass 1 (`--tree` + `--ul-src`):** `applied=16 skipped=0` (`vayu_cell_data.c`, `net_test.m`, `apphangd.m` + both header installs; `{}`/`()`/`[]` balanced before & after).
- **Pass 2 (`--tree` + `--ul-src`):** `applied=0 skipped=16` (100% strict idempotency).
- **Cmdline checker:**
  - `i16_f45_cmdline_delta.txt`: `raw=3558 B  +355=3913 B / 3950 B (pack_margin=37 B, xnu_margin=182 B)  vayu_en2_isolate=1:YES`
  - `i16_f43_cmdline_delta.txt --apply-cmdline --dry-run`: `raw=3585 B  +355=3940 B / 3950 B (pack_margin=10 B, xnu_margin=155 B)  vayu_en2_isolate=1:YES`

### 3. Hygiene Check
- Verified zero matches for forbidden DualSense/gamepad terms or secrets across `/home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/`.

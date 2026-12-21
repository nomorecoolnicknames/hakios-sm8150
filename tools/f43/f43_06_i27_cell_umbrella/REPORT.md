# Track F43-06 Report — iOS 27 Cmdline Umbrella (`vayu_i27_f43=1` / `vayu_cell27_data=1`) + Cellular LTE (`pdp_ip0` + IPA `flt_lift`) / SMS / Voice / Hotspot Parity

All deliverables live strictly inside `/home/vlad/brawl2/f43-work/f43_06_i27_cell_umbrella/`. Zero live kernel/userland trees or physical devices were modified; zero Codex usage; zero DualSense/gamepad code; zero secrets. Every new behavior stays strictly opt-in (default `0`) with explicit `=0` override precedence on every individual boot-arg and umbrella.

---

## Deliverables

1. [`vayu_i27_f43_umbrella.h`](file:///home/vlad/brawl2/f43-work/f43_06_i27_cell_umbrella/vayu_i27_f43_umbrella.h) — Freestanding pure C11 header (zero libc stdio/stdlib/string deps, zero heap allocations, zero mutable globals) providing:
   - Strict token-bounded boot-arg parser (`vayu_f43_find_u32_arg`) + explicit-override resolvers (`vayu_f43_resolve_bool`, `vayu_f43_resolve_eq1`, `vayu_f43_resolve_u32`).
   - Full `vayu_i27_f43=1` & `vayu_cell27_data=1` umbrella resolver (`vayu_i27_f43_resolve_cmdline`).
   - IPA `flt_lift` resolution & fail-closed vs lifted `vayu_f43_ipa_filter_error_step()`.
   - Opt-in RX MRU `1500` floor (`vayu_f43_cell_rx_limit`) & `en0`-safe default-route failover (`vayu_f43_plan_default_route`).
   - Cmdline byte-savings & `3950 B` iOS 27 live boot-args budget verifier (`vayu_f43_compute_cmdline_savings`).
2. [`apply_f43_06_i27_cell_umbrella.py`](file:///home/vlad/brawl2/f43-work/f43_06_i27_cell_umbrella/apply_f43_06_i27_cell_umbrella.py) — Brace/paren/bracket-delta-checked, 2-pass idempotent patcher verified against live `macbuild:~/hakios-build/vayu-shared/` (22 files, 62 edits; plus optional `--prefs-logic`, `--wallpaper-logic`, `--preboot-c` for userland `vayu_prefs27_f41` / `vayu_wallpaper27_f41`).
3. [`build_f43_06_cell_daemons.sh`](file:///home/vlad/brawl2/f43-work/f43_06_i27_cell_umbrella/build_f43_06_cell_daemons.sh) — End-to-end `macbuild` build script compiling `ctshimd.f43.i27` and `apphangd.f43.i27` as `-arch arm64e -fno-ptrauth-returns` against `iPhoneOS27.2.sdk` and iOS 27 XNU 12377 ABI headers (`vayu_voice.h` v1, `vayu_sms.h` v2).
4. [`test_f43_06.c`](file:///home/vlad/brawl2/f43-work/f43_06_i27_cell_umbrella/test_f43_06.c) + compiled binary `test_f43_06` — C11 `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined` host test suite (**129 PASS, 0 FAIL**).
5. [`REPORT.md`](file:///home/vlad/brawl2/f43-work/f43_06_i27_cell_umbrella/REPORT.md) — This report.

---

## Summary of Changes

### 1. Cmdline Umbrella (`bsd/sys/vayu_12377_abi.h`, `bsd/dev/vayu_board.c`, & Boot-Arg Consumers)
- Added cached `vayu_i27_f43_on()` and `vayu_cell27_data_on()` (evaluated once like `vayu27_enabled()`, both gated on `vayu27_enabled()`, and `vayu_cell27_data_on()` strictly gated on `vayu_cell27=1`).
- Added `vayu_arg_or(name, umbrella_implied)` and `vayu_arg_eq1_or(name, umbrella_implied)` so **explicit `=0` ALWAYS overrides** any umbrella implication regardless of token order.
- **`vayu_i27_f43=1`** implies (explicit `=0` overrides each):
  - `vayu_bt_ble_fix=1`, `vayu_bt_ssp_fix=1`, `vayu_bt_airpods=1`, `vayu_bt_adv_bridge=1` (`bsd/dev/vayu_bt.c`)
  - `vayu_venus_vt=1`, `vayu_venus_regs=1` (`bsd/dev/vayu_venus.c`)
  - `vayu_sleep_f41=1` (`vayu_display_power.c`, `vayu_cpufreq.c`, `vayu_input.c`, `SweetPlatformExpert.cpp`, `SweetFramebuffer.cpp`)
  - `vayu_prefs27_f41=1`, `vayu_wallpaper27_f41=1` (pure C11 header + optional userland patch hooks for `vayu_f42_05_logic.h`, `vayu_f41_05_logic.h`, `vayu_preboot.f42.c`)
  - `vayu_voice_f41=1` (`bsd/dev/vayu_voice.c` + `ctshimd.m` / `apphangd.m`)
- **`vayu_cell27_data=1`** (ONLY when `vayu_cell27=1`; explicit `=0` overrides each) implies:
  - `vayu_ipa=1` (`vayu_ipa.c`, `vayu_ipa_qmi.c`, `vayu_modem.c`, `vayu_pas.c`)
  - `vayu_ipa_data=1` (`vayu_ipa_data.c`)
  - `vayu_wds=1` (`vayu_cell.c`, `vayu_cell_data.c`, `vayu_cell_net.c`, `hakios.mpss.c`)
  - `vayu_wds_default=1` (`vayu_cell_net.c`)
  - `vayu_ipa_filter_accept=1`, `vayu_ipa_qmi_vendor_acks=1` (`vayu_ipa_qmi.c`, `vayu_ipa_data.c` banner)
  - `vayu_ipa_flt_lift=1` (`vayu_ipa_data.c`)
  - `vayu_cell_failover=1` (`vayu_ipa_data.c`, `vayu_wifi_sta.c`)

#### Exact Cmdline Byte Savings
- **Core 17 explicitly listed tokens** (`9` under `vayu_i27_f43=1` + `8` under `vayu_cell27_data=1`):
  - Expanded: **`317 B`** (`318 B` with separator)
  - Umbrella (`vayu_i27_f43=1 vayu_cell27_data=1`): **`33 B`** (`34 B` with separator)
  - Net savings: **`284 B`**
- **Full parity 20-token set** (adding `vayu_voice_f41=1` `17 B`, `vayu_cell_wda_dl_agg=0` `23 B`, `vayu_hotspot_fix=1` `19 B`, all implied by the same umbrella pair):
  - Expanded: **`376 B`** → Umbrella: **`33 B`** → Net savings: **`343 B`** (keeping a `3480 B` base image + `355 B` bootloader prefix at **`3869 / 3950 B`**, `81 B` spare headroom vs overflowing by `262 B` without the umbrella!).

### 2. CRITICAL IPA `flt_lift` Fix (`bsd/dev/vayu_ipa_data.c`)
- Ported `flt_lift` + `flt_lifted` statics and `vayu_f43_ipa_resolve_flt_lift()` (default-on under `vayu_cell_failover=1` or `vayu_cell27_data=1`; explicit `vayu_ipa_flt_lift=0` ALWAYS restores fail-closed `0`).
- Fixed `:2252` hardcoded `false` in `vayu_f42_ipa_format_banner(qmi_fa, qmi_va, flt_lift == 1, filter_failed, ...)` so the READY banner reports live `filter_accept`, `vendor_acks`, and `flt_lift`.
- Fixed `:2300-2306` `vayu_ipa_data_filter_error()` via `vayu_f43_ipa_filter_error_step()` so when `flt_lift == 1`, unimplemented optional modem filter requests are counted and rate-limit logged (`#1`, `#32`, `#64`, ...) without poisoning `filter_failed = true; ready = false`.

### 3. `vayu_i27_cell_wda_f39.h` & `F42-03` `vayu_voice.c` Integration
- **`bsd/dev/vayu_cell_data.c`**: wired `wda_dl_agg=0` + 1-shot `data_wda_normalize()` (benign `0x3f` TLV `0x16` handling, no retry loop) behind `vayu_cell27_data=1` / `vayu_i27_f43=1` / `vayu_i27_f38=1` / `vayu_i27_f39_hw=1` (explicit `vayu_cell_wda_dl_agg=` / `vayu_cell_wda_norm=0` overrides).
- **`bsd/sys/vayu_cell_net.h` + `bsd/dev/vayu_cell_net.c` + `bsd/dev/vayu_wifi_sta.c`**:
  - Wired opt-in RX MRU floor `1500` (`vayu_f43_cell_rx_limit()`) behind `vayu_cell27_data=1` / `vayu_i27_f43=1`.
  - Wired `vayu_i27_route_reassert_plan()` on **both** initial `cell_net_apply()` bringup and `cell_net_thread()` reassert (`vayu_cell_net_reassert_default()`), inspecting the owning interface of the current default route via `rtalloc1()`/`rt->rt_ifp` so cellular (`pdp_ip0`) **never hijacks an active Wi-Fi (`en0`) default route**, and cleanly restores `pdp_ip0` default route when `vayu_wifi_sta.c` leaves or loses AP (`vayu_cell_failover=1` / `vayu_cell27_data=1`).
- **`bsd/dev/vayu_sms.c`**: wired `struct vayu_i27_sms_refresh_state`, `vayu_i27_sms_on_list_reply()` (QMI error `47` `DEVICE_NOT_READY` bounded 5 s retry up to 6 attempts, skipping the 20-slot `sms_raw_read()` sweep), and `vayu_i27_sms_should_log_count()` (quiet 0-message log deduplication).
- **`bsd/dev/vayu_voice.c`**: ported F42-03 `vayu_f42_voice_select_audio_path()` (genuine active VoLTE on LTE stays path `2`, MegaFon CSFB uses CS path `3`), `voice.record_generation++` + `voice.record_ms = now_ms()` on `VOICE_JOB_DIAL` refusal (eliminates 12 s stuck-dial wait in `apphangd`), and `vayu_voice_f41=1` / `vayu_i27_f43=1` flag resolution (`nolist_arg`, `bind_fix_arg`, `route_fix_arg`, all explicit-`=0` overridable).

### 4. `arm64e` iOS 27 `ctshimd` & `apphangd` Build Script (`build_f43_06_cell_daemons.sh`)
Inspecting `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/{ctshimd.m,apphangd.m}` against `macbuild` `iPhoneOS27.2.sdk` and `vayu-shared/bsd/sys/` uncovered **3 real iOS 27 build/ABI blockers** that `build_f43_06_cell_daemons.sh` fixes cleanly in its temp staging copy:
1. **Kernel ioctl ABI mismatch (`vayu_voice.h` v2 vs v1, `vayu_sms.h` v4 vs v2):** `i16` headers have extra struct fields (`route`, `dest_port`, `src_port`, `wap_push`), changing `sizeof(...)` and breaking `VAYU_VOICE_IOC_RECORD` / `VAYU_SMS_IOC_GET` on iOS 27 XNU 12377. The build script stages `vayu-shared/bsd/sys/{vayu_voice.h,vayu_sms.h}` directly and guards `ctshimd.m`'s WAP-push log lines with `#ifdef VAYU_SMS_F_PORT_ADDRESSING` / `#ifdef VAYU_SMS_F_WAP_PUSH`.
2. **`iPhoneOS27.2.sdk` `<xpc/xpc.h>` conflict + `API_UNAVAILABLE(ios)`:** `Foundation.h` pulls in `<xpc/xpc.h>` (conflicting with `ctshimd.m:78-104`'s i16 forward decls) and marks `xpc_connection_create_mach_service` / `xpc_connection_get_pid` unavailable on iOS even though `iPhoneOS27.2.sdk/usr/lib/libSystem.B.tbd` re-exports all 19 `/usr/lib/system/libxpc.dylib` symbols for `arm64e`. The script wraps the manual decls in `#if __has_include(<xpc/xpc.h>)` and binds those two calls via `__asm("_xpc_connection_create_mach_service")` / `__asm("_xpc_connection_get_pid")` — zero custom `libxpc.tbd` required.
3. **`vayu_i27_f43=1` & `vayu_cell27_data=1` umbrella awareness:** wired into `ctshimd.m` (`g_hotspot_fix`, `vayu_voice_f41`) and `apphangd.m` (`apphang_voice_f41_enabled`, `apphang_calls_fix_enabled`) with explicit `=0` override precedence.

---

## Verification Results

1. **Freestanding C11 check** (`python3 -m ziglang cc -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror`):
   - `vayu_i27_f43_umbrella.h`: **`FREESTANDING_C11_OK`** (0 warnings, 0 errors).
2. **Host C11 ASan + UBSan test suite** (`python3 -m ziglang cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined`):
   - `./test_f43_06`: **`test_f43_06: 129 PASS, 0 FAIL`** (0 warnings, 0 ASan/UBSan findings).
3. **2-Pass Idempotency & Balance-Delta Verification** (on temporary snapshot copies of live `macbuild:~/hakios-build/vayu-shared/` + `f42-work` / `f41-work` userland files):
   - Pass 1 (`--dry-run`): **`applied=62 skipped=0`**
   - Pass 1 (apply to temp copy): **`applied=62 skipped=0`**
   - Pass 2 (idempotency): **`applied=0 skipped=62`**
4. **End-to-End `arm64e` Daemon Build Verification on `macbuild` (`iPhoneOS27.2.sdk`, `-arch arm64e -fno-ptrauth-returns`, temp `/tmp` staging):**
   - `ctshimd.f43.i27`: `154K`, `Mach-O 64-bit executable arm64e` (linked cleanly against `Foundation`, `CoreFoundation`, `libobjc.A.dylib`, `libSystem.B.dylib`, signed with `-Wl,-adhoc_codesign` + `ldid -S`).
   - `apphangd.f43.i27`: `116K`, `Mach-O 64-bit executable arm64e` (same clean linkage & signing).

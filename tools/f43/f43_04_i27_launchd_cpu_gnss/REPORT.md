# Round F43-04 Report — iOS 27 `launchd` PID 1 CPU Killer (`< 15%`), Unified Protected Daemons & `vayu_gnss_qmi.h` ABI Audit

**Target:** POCO X3 Pro (`vayu`, SM8150), XNU-12377 / iOS 27  
**Safety Policy:** Strictly opt-in (`vayu_calm27=2`, `nbdroot_launchd_merge=1`, default `0`), zero `macbuild` mutations, zero phone touches, zero Codex runs, zero secrets, zero `ENOEXEC` in `VAYU_CALM27_EXIT_PACE`.

---

## 1. Summary of Changes

| # | Area | F43-04 Fix |
|---|---|---|
| **1** | **Jetsam `SIGKILL` Pacing (`vayu_i27_perf_sleep_logic.h` + `vayu_proclog.c`)** | Verified XNU-12377 `struct proc` field `p->p_exit_reason` (`bsd/sys/proc_internal.h:508`, `OS_REASON_JETSAM == 1` in `bsd/sys/reason.h:145`). Passed `bool is_jetsam = (er != OS_REASON_NULL && er->osr_namespace == OS_REASON_JETSAM)` into `vayu_calm27_record_exit_status()`. Paces `OS_REASON_JETSAM` (`SIGKILL`) respawn loops (`>= 4` in `30 s` -> `5 / 10 / 15 s` `IOSleep()` in the dying child thread, zero locks held, zero `ENOEXEC`). Non-Jetsam `SIGKILL`/`SIGTERM` and all protected daemons are untouched. |
| **2** | **Rapid `exit(0)` Spin-Loop Pacing** | Added an isolated `VAYU_CALM27_EXIT_RAPID_ZERO` bucket (`>= 8` `exit(0)`s within `5 s` -> `3 / 6 / 12 s` sleep in dying child thread; resets burst window cleanly after each sleep). One-shot helpers (`1..7` exits or spaced `> 5 s`) and protected daemons (`fairplayd.H2`, `sapd`, `akd`, `sh`, etc.) are never paced, and `exit(0)` never bleeds into the crash/nonzero/Jetsam counter. |
| **3** | **Rate-Limited Every-30s Top-6 Exit Summary** | Added `vayu_calm27_summary_record()` + `vayu_calm27_summary_maybe_collect()` in `vayu_i27_perf_sleep_logic.h` and formatted output outside `vayu_calm_mtx` in `vayu_proclog.c`: `vayu-calm27: top exits comm=N(sig/st/js) ... sleepers=X/32 capped=Y`. Tracks ALL exiting non-PID-1 processes (including protected daemons so any remaining PID-1 spinner is immediately named in `5140`), resists one-shot table saturation, and emits silently (0 lines) when idle. |
| **4** | **Deduplicated Unified Protected List (`vayu_proclog.c` + `vayu_i27_perf_sleep_logic.h`)** | Removed duplicate `vayu_calm_whitelist[]` and `vayu_calm27_protected()` (`vayu_proclog.c:295,328`). BOTH `vayu_calm27_on_exit()` AND `vayu_calm27_check_spawn()` now call the single unified `vayu_calm27_is_protected()` list covering App Store, Camera, Touch ID, Hotspot, AirDrop, Cellular, Media, UI, and HakiOS bridge daemons (`sapd`, `sapd.real`, `akd`, `fairplayd.H2`, `mobileactivationd`, `appstored`, `itunesstored`, `amsaccountsd`, `storekitd`, `cameracaptured`, `biometrickitd`, `vayu_biod`, `ctshimd`, `apphangd`, `bootpd`, `MobileInternetSharing`, `sharingd`, `rapportd`, `replayd`, `ReplayKitAngel`, `vayu_lockdown_br`, `VTEncoderXPCServ`, `VTDecoderXPCServ`, `bluetoothd`, `SpringBoard`, `backboardd`, `mediaserverd`, `mDNSResponder`, `configd`, `CommCenter`, `Preferences`, etc.). |
| **5** | **`vayu_launchd_merge.f43.c` + `vayu_launchd_merge_rules.f43.h`** | Synced with `macbuild` `F42_09` changes; fixed the `VLM_UNDISABLE_LABELS` count bug (`2u -> VLM_UNDISABLE_COUNT = 7u` across all validation checks and `disabled*.plist` loops for `bluetoothd`, `replayd`, `sharingd`, `rapportd`, `mDNSResponder.reloaded`, `bootpd`, `MobileInternetSharing`); fixed multi-dot label protection (`com.apple.fairplayd.H2`, `com.apple.sapd.real`, `com.apple.mDNSResponder.reloaded`); expanded `VLM_DISABLE_RULES` from `16 -> 35` verified non-essential iOS 27 loopers (100% disjoint from protected & un-disabled lists, stripping all 5 trigger keys); emits ONE clean boot summary line (`vayu_launchd_merge.f43: disabled=X/Y absent=Z undisabled=U`) to stderr (`5140`) while keeping per-step details in `/private/var/tmp/vayu-launchd-merge.log`. |

---

## 2. Critical Catch — `bsd/sys/vayu_gnss_qmi.h:1283` ABI Audit (Prevented Regression!)

During verification against live `macbuild:~/hakios-build/vayu-shared/`, we audited `bsd/sys/vayu_gnss_qmi.h:1279-1302` together with the QMI encoder/decoder in `bsd/dev/hakios.qmi.c` and `bsd/sys/hakios.qmi.h`:

- **`bsd/sys/hakios.qmi.h:41-42`:**
  > `QMI_DATA_LEN, /* the number of entries in the array after it: a uint32_t in C; elem_size 1 or 2 is its size in the message */`
- **`bsd/dev/hakios.qmi.c:209-212`:**
  > `[QMI_DATA_LEN] the count of the array that follows. In C it is always a 32-bit number, whatever the element's elem_size says ... elem_size is its size in the message: 1 byte if it is 1, else 2`
- **`bsd/dev/hakios.qmi.c:363` (`encode_counted`) & `:506` (`decode_counted`):**
  ```c
  count = (uint32_t)load(structure + length->offset, sizeof(uint32_t));
  if ((*e)->array_type != VAR_LEN_ARRAY || count > (*e)->elem_len || ...) return -EINVAL;
  if (!put_number(w, count, count_size(length))) return -EMSGSIZE; /* 2 bytes on wire */
  ```
- **`bsd/dev/vayu_gnss.c:1115`:** `request.size = (uint32_t)size;`

**Conclusion:** `struct vayu_gnss_xtra_part_req::size` at `bsd/sys/vayu_gnss_qmi.h:1283` **MUST remain `uint32_t`** (matching Linux QMI and every other `QMI_DATA_LEN` struct in `vayu_cell_qmi.h` / `vayu_sms_qmi.h`), while `.elem_size = sizeof(uint16_t)` at `:1295` correctly tells `count_size()` to emit a **2-byte LE wire prefix**! Changing `uint32_t size;` to `uint16_t size;` would shift `data[0..1]` to offset `+10`, causing `hakios.qmi.c:363` `load(structure + 8, 4)` to read `data[0..1]` into the upper 16 bits of `count` and fail EVERY GNSS XTRA injection packet with `-EINVAL`.

- `apply_f43_04_i27_kernel.py` audits `bsd/sys/vayu_gnss_qmi.h` to guarantee this invariant stays intact (no destructive mutation).
- `test_f43_04.c` encodes both `_Static_assert` checks and an executable `hakios.qmi.c:363` encoder model proving `uint32_t size` + `.elem_size = sizeof(uint16_t)` produces the exact 2-byte wire prefix, whereas `uint16_t size` fails with `-EINVAL`.

---

## 3. Deliverables (`/home/vlad/brawl2/f43-work/f43_04_i27_launchd_cpu_gnss/`)

| File | Description |
|---|---|
| [vayu_i27_perf_sleep_logic.h](file:///home/vlad/brawl2/f43-work/f43_04_i27_launchd_cpu_gnss/vayu_i27_perf_sleep_logic.h) | F43-04 shared C11/C++17 kernel logic header (`is_jetsam` pacing, rapid `exit(0)` pacing, every-30s top-6 summary collector, unified `vayu_calm27_is_protected()`, 35-entry preboot disable table). |
| [vayu_launchd_merge_rules.f43.h](file:///home/vlad/brawl2/f43-work/f43_04_i27_launchd_cpu_gnss/vayu_launchd_merge_rules.f43.h) | Pure C11 declarative rules (`VLM_UNDISABLE_COUNT = 7u`, `VLM_DISABLE_RULES[35]`, expanded protected list with multi-dot label support, `vlm_validate_rules()`). |
| [vayu_launchd_merge.f43.c](file:///home/vlad/brawl2/f43-work/f43_04_i27_launchd_cpu_gnss/vayu_launchd_merge.f43.c) | Arm64e CoreFoundation pre-PID-1 merger with atomic writes, 7 un-disabled labels, 35 disabled loopers, and ONE clean boot summary line (`vayu_launchd_merge.f43: disabled=X/Y absent=Z undisabled=U`). |
| [apply_f43_04_i27_kernel.py](file:///home/vlad/brawl2/f43-work/f43_04_i27_launchd_cpu_gnss/apply_f43_04_i27_kernel.py) | Brace-checked, 2-pass idempotent XNU-12377 kernel patcher on top of `F42-04/F42-09` (`bsd/sys/vayu_i27_perf_sleep_logic.h`, `bsd/dev/vayu_proclog.c`, plus `bsd/sys/vayu_gnss_qmi.h` ABI audit). |
| [test_f43_04.c](file:///home/vlad/brawl2/f43-work/f43_04_i27_launchd_cpu_gnss/test_f43_04.c) | Host C11 ASan + UBSan test suite (`1713 PASS, 0 FAIL`). |
| [REPORT.md](file:///home/vlad/brawl2/f43-work/f43_04_i27_launchd_cpu_gnss/REPORT.md) | This report. |

---

## 4. Build & Apply Commands (`macbuild`)

```sh
# 1. Build /private/bootstrap/bin/vayu_launchd_merge (arm64e PAC-safe)
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
clang -arch arm64e -fno-ptrauth-returns -O2 -Wall -Wextra -Werror \
      -miphoneos-version-min=16.0 -isysroot "$SDK" \
      -framework CoreFoundation \
      -I . vayu_launchd_merge.f43.c -o vayu_launchd_merge
codesign -f -s - vayu_launchd_merge

# 2. Apply F43-04 kernel patcher to vayu-shared XNU-12377 (post-F42-04/F42-09)
python3 apply_f43_04_i27_kernel.py --xnu ~/hakios-build/vayu-shared
```

---

## 5. Verification Results

1. **Host C11 ASan + UBSan Unit Tests** (`python-zig cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -I . test_f43_04.c -o test_f43_04 && ./test_f43_04`):
   - **`[F43-04 TEST] 1713 PASS, 0 FAIL`** (0 compiler warnings, 0 ASan/UBSan leaks or errors).
   - Output verified: `vayu_launchd_merge.f43: disabled=33/35 absent=2 undisabled=7`.
   - Covered: `VLM_UNDISABLE_COUNT == 7u` across `disabled.plist` / `disabled.501.plist` / `disabled.0.plist`; all 35 disabled loopers + 5 stripped keys + 2-pass idempotency; protected list disjointness across kernel + userspace (including 16-char `MAXCOMLEN` truncations & multi-dot labels); `OS_REASON_JETSAM` (`SIGKILL`) pacing (`5/10/15 s`, non-Jetsam `SIGKILL` ignored, protected untouched); rapid `exit(0)` pacing (`>= 8` in `5 s` -> `3/6/12 s`, one-shot helpers untouched, isolated from crash bucket); every-30s top-6 accounting & saturation resistance; 32 concurrent sleepers + 33rd capped + zero `ENOEXEC`; `vayu_gnss_qmi` ABI `_Static_assert` + encoder model.
2. **Host C++17 Header Compile Check** (`python-zig c++ -std=c++17 -O2 -Wall -Wextra -Werror`): **`PASS`**.
3. **Kernel Patcher 2-Pass Self-Test** (`python3 apply_f43_04_i27_kernel.py --self-test`):
   - Pass 1: `2/2 files updated` + `vayu_gnss_qmi.h` ABI audited; Pass 2: `0/2 files changed` (byte-for-byte identical), `py_compile PASS`.
4. **Live `macbuild:~/hakios-build/vayu-shared/` Snapshot Verification (read-only `/tmp` copy):**
   - `--check`: `2`; Pass 1 apply: `2`; Pass 2 apply: `0` (**`PASS`**, exact anchors confirmed on live tree).
5. **Brace Balance & Safety Scan:** All 4 C/H files balanced (`delta == 0`), zero forbidden code, zero secrets.

# Track F46-12 Report — Unified `f46` 3-OS Release Integrator, Cmdline Budgeter & Pre-Flight Verifier

- **Target:** POCO X3 Pro (`vayu`, SM8150, test unit `11cc4e72`) — Tri-Boot (`i16-f46`, `i27-f46`, `mac13-f46`)
- **Deliverables directory:** `/home/vlad/brawl2/f46-work/f46_12_release_integrator/`
- **Constraints Honored:** Zero Codex calls, zero subagents, zero phone/adb/fastboot commands, zero live-tree mutations, zero DualSense/gamepad code, zero secrets.

---

## 1. Deliverables

| File | Purpose |
|---|---|
| [`F46_INTEGRATION_MAP.md`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/F46_INTEGRATION_MAP.md) | Master 3-OS build, patch, pack, cmdline budget, boot-arg matrix, RAM-probe, and `flash_f46_verified.py` integration guide referencing exact real scripts on `build`, `macbuild`, and `gunwest`. |
| [`verify_f46_artifacts.py`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/verify_f46_artifacts.py) | Zero-dependency Python 3 pre-flight validator for `ANDROID!` boot images & `HKBOOT01` slots: verifies magic/CRC-32/SHA-1/SHA-256/`XNUP`, partition/slot LBA bounds (strictly preventing `sda35@3686399` overwrite), exact `loader.c` dynamic cmdline budget, required safety flags (`vayu_usb_stable=1`, `vayu_ruca_scoped=2` on both iOSes, zero gamepad/secrets), and SHA-256 manifest generation/cross-check. |
| [`vayu_f46_cmdline_budget.h`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/vayu_f46_cmdline_budget.h) | Pure freestanding C11 (`-ffreestanding -Wall -Wextra -Werror -Wpedantic`, zero libc/heap, C++17 clean) cmdline, `ANDROID!`, `HKBOOT01`, LBA geometry, and safety verifier. |
| [`test_f46_12.c`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/test_f46_12.c) | Host C11 ASan+UBSan test suite (`58` assertions) exercising exact `loader.c` prefix math, `f45` vs `f46` cmdlines, slot/layout collision boundaries, header corruption, and hygiene gates. |
| [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/REPORT.md) | This summary report. |

---

## 2. Critical Forensic Findings from `f45` Images & `loader.c`

1. **`i27-f45` already exceeded the `3,950 B` safe cmdline budget:**
   - Live `hkboot-ios27-f45-daily.slot` payload cmdline = **`3,636 B`**; exact `loader.c:5955-6140` prefix = `231 B` typical / **`336 B` worst-case** (`var+stage`) → **`3,972 / 4,095 B`** (`+22 B` over `3,950`).
   - Reclaiming **6 verified redundant/dead tokens (`-124 B`)** (`vayu_wifi_{bdf,wlan,recover,ce_stock}=1` defaulted to `1` in `vayu_wifi.c`, plus dead `vayu_replay_local_mux=2` & `vayu_replay_dcim_mirror=1`) and adding `F46-03` Touch ID (`vayu_fp_bio_ta=1 vayu_fp_f45=1`, `+31 B`) brings **`i27-f46`** to **`3,543 B` payload → `3,774 B` typical / `3,879 B` worst-case (`<= 3,950 B`, `216 B` headroom to `4,095`)**!
2. **`mac13` actual `loader.c` prefix is `460 B` typical / `565 B` worst-case (not `355 B`):**
   - `macos_ufs=1` causes `loader.c:6069-6095` to prepend **`192 B`** of `ufs_macos_*` bounds on top of `ufs_darwin_*` + `ufs_var_*` + `ufs_stage_*` + `battery_shared_pa`.
   - Live `hkboot-macos-f45.slot` payload = **`3,416 B`** → **`3,981 / 4,095 B`** worst-case (`+31 B` over `3,950`).
   - Reclaiming **5 verified redundant tokens (`-84 B`)** (`debug=0x8` duplicate + `vayu_wifi_{bdf,wlan,recover,ce_stock}=1`) and adding `F46-04` Wi-Fi persistence (`vayu_modem_fw_wait=30 vayu_wifi_persist=1`, `+42 B`) brings **`mac13-f46`** to **`3,374 B` payload → `3,834 B` typical / `3,939 B` worst-case (`<= 3,950 B`, `156 B` headroom to `4,095`)**!
3. **`i16-f46` daily stays cleanly within budget:**
   - Payload = **`3,549 B`**; exact `loader.c` prefix = `275 B` typical / **`380 B` worst-case** → **`3,824 B` typical / `3,929 B` worst-case (`<= 3,950 B`, `166 B` headroom to `4,095`)** with `vayu_venus=0` default daily and `vayu_venus=1 vayu_venus_pwr=4` (`+30 B`) ready for opt-in Venus probe.

---

## 3. Verification Results (100% PASS, 0 FAIL, 0 Warnings)

Executed cleanly on `vlad-work` and in a temporary `/tmp` directory on `build` (cleaned on exit; zero live-tree writes):

| Check | Command / Toolchain | Result |
|---|---|---|
| Freestanding C11 (`vayu_f46_cmdline_budget.h`) | GCC 11.4.0 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`) | **PASS (0 warnings)** |
| Freestanding C11 (`vayu_f46_cmdline_budget.h`) | Clang 14.0.0 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`) | **PASS (0 warnings)** |
| C++17 Header Compatibility | G++ 11.4.0 (`-std=c++17 -O2 -Wall -Wextra -Werror -Wpedantic`) | **PASS (0 warnings)** |
| Host Unit Suite (`test_f46_12.c`) | GCC 11.4.0 (`-fsanitize=address,undefined -Wall -Wextra -Werror -Wshadow -Wconversion -Wpedantic`) | **`checks=58 fails=0`** |
| Host Unit Suite (`test_f46_12.c`) | Clang 14.0.0 (`-fsanitize=address,undefined` + `setarch x86_64 -R`) | **`checks=58 fails=0`** |
| Synthetic Validator Self-Test (`vlad-work`) | `python3 verify_f46_artifacts.py --self-test` | **`checks=15 fails=0`** |
| Read-Only Real `f45-probe` Self-Test (`build`) | `python3 verify_f46_artifacts.py --self-test --probe-dir /mnt/rb3/hakios-spill/f45-probe` | **`checks=20 fails=0`** (verified all 5 real `f45` images + caught both `f45` `>3950` budget warnings + reported `124 B` / `84 B` reclaimable) |
| Manifest Write + Verify Round-Trip (`build`) | `--write-manifest` + `--verify-manifest` on real `f45` 3-OS flash images | **`[MANIFEST PASS]`** |

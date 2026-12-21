# F46-06 — Release Hygiene Audit, Secret/Gamepad Scanner & Master GitHub Commit Plan (`f44` + `f45` + Meizu iOS Research)

- **Date:** 2026-12-21
- **Scope Audited (Read-Only):**
  - `/home/vlad/brawl2/f44-work/` (`67` files, `5.9 MiB` raw / `61` clean files, `1.70 MiB` after exclusions)
  - `/home/vlad/brawl2/f45-work/` (`50` files incl. live `f45-work/shots/`, `8.7 MiB` raw / `46` clean files, `1.26 MiB` after exclusions)
  - `/home/vlad/brawl2/meizu-ios-research/` (`25` files, `506 KiB`)
  - `/home/vlad/brawl2/reports/` (`2,820` files total; focus on `meizu-ios-feasibility.md`, `HARDWARE-OS-MATRIX.md`, `f43-results.md`, plus legacy tree check)
  - `/home/vlad/brawl2/rb-k33/repo/` (plus local mirrors `hackios-xnu-kernel-vayu/` and `hakios-sm8150/`)
- **Actions Performed:** Read-only scanning and report generation ONLY.
  - **ZERO** pushes to git / GitHub.
  - **ZERO** phone / `adb` / `fastboot` contacts.
  - **ZERO** DualSense/gamepad code added or shipped.
  - **ZERO** secrets printed or copied into this report.
  - **ZERO** subagents / Codex invoked.

---

## 1. Executive Summary

- **Release Hygiene Verdict:** **CONDITIONAL PASS (CLEAN SOURCE, EXCLUDE 10 BUILD/CACHE ARTIFACTS)**
  - **Secrets:** **0 real secrets** found in `f44-work/`, `f45-work/`, `meizu-ios-research/`, `reports/meizu-ios-feasibility.md`, or `reports/HARDWARE-OS-MATRIX.md`.
  - **DualSense / Gamepad Code:** **0 driver/code/boot-arg hits** in `f44-work/`, `f45-work/`, or `meizu-ios-research/`. Every regex hit is either a compliance banner (`zero DualSense`) or an explicit denylist/validator test in `pack_mac13_f44.py`, `test_f44_08_pack.py`, and `test_f45_02.py`.
  - **AppleDouble (`._*`):** **0 files** across all scanned directories.
  - **Binary Blobs / `__pycache__` to Exclude Before Commit:** **4 compiled host ELF test binaries** (`10.97 MiB` combined) and **6 `.pyc` files** inside `f44-work/` + `f45-work/` (plus 1 `.pyc` inside `rb-k33/repo/`).
  - **Existing `reports/` Archive Warning:** Do **NOT** bulk-add `/home/vlad/brawl2/reports/` to any code repo — it contains `151` large/binary files (logs, `.zst` batches, `.tar`, `.metallib`, `.png`, `.mp4`), `70` legacy `.pyc` files, and historical `f6-f7`/`mfix` logs mentioning stock Apple HID plugins (`DualShock4HIDServicePlugin.plugin` / `DualSenseHIDServicePlugin.plugin`). Only selectively sync `reports/HARDWARE-OS-MATRIX.md`, `reports/meizu-ios-feasibility.md`, and curated round summaries/shots.

---

## 2. Pass / Fail Hygiene Checklist by Directory

| Directory | Files (Total / Clean) | DualSense / Gamepad Code | Secrets (Real) | AppleDouble (`._*`) | Large Binaries (`>200 KB`) / ELF / Mach-O / `.o` / `.a` | `__pycache__` / `.pyc` | Status |
|---|---:|---|---|---|---|---|---|
| `f44-work/` | `67 / 61` | **PASS** (`0` code/boot-args; `12` hits are compliance notes or explicit denylist tests) | **PASS** (`0` real; `6` synthetic/enum hits in `f44_07` — verified safe) | **PASS** (`0`) | **FAIL (exclude)** `1` ELF: `f44_09_i27_vt_and_calm/test_f44_09` (`3,969,608 B`) | **FAIL (exclude)** `5` `.pyc` files (`245.1 KiB`) | **CLEAN AFTER EXCLUDE** |
| `f45-work/` | `50 / 46` | **PASS** (`0` code/boot-args; `13` hits are compliance notes or explicit denylist tests) | **PASS** (`0` hits) | **PASS** (`0`) | **FAIL (exclude)** `3` ELFs: `test_f45_05_cpp` (`3,672,312 B`), `test_f45_05_clang` (`3,671,224 B`), `test_f45_05_gcc` (`185,600 B`) | **FAIL (exclude)** `1` `.pyc` file (`56.3 KiB`) | **CLEAN AFTER EXCLUDE** |
| `f44-work/shots/` | `9 / 9` | **PASS** | **PASS** | **PASS** (`0`) | **PASS** (all `< 200 KB`; largest `157,063 B`, total `540 KiB`) | **PASS** (`0`) | **PASS** *(docs/media only)* |
| `f45-work/shots/` | `2 / 2` | **PASS** | **PASS** | **PASS** (`0`) | **PASS** (`mac13_f45_240s_upright.png` `23,152 B`, `mac13_f45_rear_flash.jpg` `91,663 B`) | **PASS** (`0`) | **PASS** *(docs/media only)* |
| `meizu-ios-research/` | `25 / 25` | **PASS** (`0` code; `5` compliance banners) | **PASS** (`0` real; `2` upstream DTS author emails in `_mt6797*.dts*`) | **PASS** (`0`) | **PASS** (`0` binaries; largest file `37,671 B`) | **PASS** (`0`) | **PASS** |
| `reports/meizu-ios-feasibility.md` | `1 / 1` | **PASS** (`0`) | **PASS** (`0`) | **PASS** (`0`) | **PASS** (`24,042 B`) | **PASS** (`0`) | **PASS** |
| `reports/HARDWARE-OS-MATRIX.md` | `1 / 1` | **PASS** (`0`) | **PASS** (`0`) | **PASS** (`0`) | **PASS** (`18,513 B`) | **PASS** (`0`) | **PASS** |
| `reports/` (entire legacy tree) | `2,820` | **WARN (legacy logs)** `171` hits (stock macOS HID plugin class-dup logs, SHA-256 substrings containing `054c`, tombstone regs, `f39-results.md:79` mention) | **PASS** (`1` false positive: `LSAuditToken` 64-hex struct in `mfix/sett2/run.log:223`) | **PASS** (`0`) | **FAIL (do NOT bulk commit)** `151` files `> 200 KB` (`.tar`, `.log`, `.zst`, `.metallib`, `.png`, `.mp4`) | **FAIL** (`70` `.pyc` files in `i27w/`, `r165/`, `mfix/`) | **DO NOT BULK-SYNC** |
| `rb-k33/repo/` | dirty (`2M`, `14??`) | n/a (not modified by f44/f45) | n/a | **PASS** (`0`) | **PASS** (`0` `.img`/`.slot`/`.o`/`.a`) | **FAIL (exclude)** `1` `.pyc`: `tools/apfs/__pycache__/apfs.cpython-313.pyc` | **SEE §3** |

### 2.1 Detailed Verification of Every Scanner Hit (Zero Secrets Printed)

1. **Secret Scanner False Positives (All Verified Safe — Zero Real Credentials):**
   - `f44-work/f44_07_mac13_net_sweetd/test_f44_07.c:172, 189, 204, 206, 209` — synthetic unit-test fixtures explicitly labeled `/* Synthetic dummy test credentials only (NOT real secrets!) */` (`ssid = "Test Lab Net"`, `ssid = SyntheticAP`, sequential dummy hex, negative `<8 char` and non-hex PMK tests).
   - `f44-work/f44_07_mac13_net_sweetd/vayu_wifi_up_mac13.c:495` — C enum identifier `A80211_CIPHER_PASSPHRASE` (matched `passphrase` regex).
   - `f44-work/f44_02_venus_xnu8796/REPORT.md:8-11` and `f45-work/f45_03_venus_vpu5_8796/REPORT.md:8-11` — source-file SHA-256 checksums (`vayu_venus.c`, `vayu_venus_pwr.h`), not keys/tokens.
   - `reports/mfix/sett2/run.log:223` — macOS `launchservicesd` `LSAuditToken` (32-byte process audit token struct in legacy log, not a secret).
   - **Private/Lab IPs & Synthetic MACs (Non-Secret):** `10.11.0.0/24` (`10.11.0.1`/`.2`) is the HakiOS USB `CDC-ECM` link-local subnet; `192.168.1.1` / `10.11.1.1` are negative test cases in `test_f44_07.c`; `10.33.4.25` in `M12` is a doc citation; `02:48:4b:42:54:01` (`HKBT\x01`, locally-administered bit set) is a synthetic BT address in `mac13_f44_cmdline.txt`; `ff:ff:ff:ff:ff:ff`, `01:00:5e:00:00:fb`, `33:33:00:00:00:01` are broadcast/multicast MACs in `test_f45_09.c`.
   - **Upstream Author Emails:** `mars.cheng@mediatek.com` in imported Linux kernel reference DTS files `meizu-ios-research/_mt6797-evb.dts:4` and `_mt6797.dtsi:4` (public SPDX/copyright header).
   - **Device Serial Note (Informational):** `11cc4e72` (POCO X3 Pro test unit), `79BHADRMNYDS8` (PRO 7 Standard), and `882HADTQW3E3C` (Meizu 16th) appear in research/matrix markdowns — public device serials, **not** IMEI/ICCID/IMSI/phone numbers (`0` matches for `imei_15d`, `imei_kv`, `iccid_bare`, `imsi_bare`, `ru_phone`, `private_key`, `gitlab_token`, `github_token`, `openai_key`, `aws_key`, `google_api_key`, `ssh_pubkey`, `jwt`, `bearer_token`).
2. **Gamepad / DualSense Hits (Zero Forbidden Code or Boot-Args):**
   - **Explicit Validators / Negative Unit Tests (Allowed):**
     - `f44-work/f44_08_mac13_pack_and_harvest/pack_mac13_f44.py:140` — cmdline rejection regex
     - `f44-work/f44_08_mac13_pack_and_harvest/test_f44_08_pack.py:140, 146-147` — negative test rejecting forbidden boot-arg + hygiene scanner test
     - `f45-work/f45_02_mac13_aqua_polish/test_f45_02.py:7, 56-60` — hygiene scanner test
   - **Compliance Attestations (Comments / Markdown Banners Only):**
     - `f44-work`: `f44_03`, `f44_05`, `f44_06`, `f44_09`, `research/R44_03`, `R44_04`, `R44_05`, `R44_08`
     - `f45-work`: `f45_01`, `f45_02`, `f45_04`, `f45_05`, `f45_06`, `f45_07`, `f45_09`, `f45_10`
     - `meizu-ios-research`: `M07`, `M17`, `M19`, `M20`, `stage1_bringup/mtk_meizu_board_defs.h:25`
3. **Artifacts That MUST Be Excluded / Removed Before Any Commit:**
   - `f44-work/f44_09_i27_vt_and_calm/test_f44_09` (`3,969,608 B`, ELF executable)
   - `f45-work/f45_05_i27_fluency/test_f45_05_clang` (`3,671,224 B`, ELF executable)
   - `f45-work/f45_05_i27_fluency/test_f45_05_cpp` (`3,672,312 B`, ELF executable)
   - `f45-work/f45_05_i27_fluency/test_f45_05_gcc` (`185,600 B`, ELF executable)
   - `f44-work/f44_02_venus_xnu8796/__pycache__/apply_f44_02_venus_xnu8796.cpython-313.pyc` (`110,091 B`)
   - `f44-work/f44_08_mac13_pack_and_harvest/__pycache__/harvest_mac13_f44_cache.cpython-313.pyc` (`17,611 B`)
   - `f44-work/f44_08_mac13_pack_and_harvest/__pycache__/pack_mac13_f44.cpython-313.pyc` (`40,285 B`)
   - `f44-work/f44_08_mac13_pack_and_harvest/__pycache__/test_f44_08_pack.cpython-313.pyc` (`36,306 B`)
   - `f44-work/f44_09_i27_vt_and_calm/__pycache__/apply_f44_09_i27_vt_and_calm.cpython-313.pyc` (`40,814 B`)
   - `f45-work/f45_05_i27_fluency/__pycache__/apply_f45_05_i27_fluency.cpython-313.pyc` (`57,627 B`)
   - `rb-k33/repo/tools/apfs/__pycache__/apfs.cpython-313.pyc`

> **Minor Pre-Push Cleanup Note:** Confirm `reports/f44-results.md` / `f45-results.md` are generated cleanly if desired, and optionally remove the 4 ELF test binaries + 6 `__pycache__` dirs above (or enforce `.gitignore` rules for `__pycache__/`, `*.pyc`, and compiled host test binaries).

---

## 3. Git Repository & Remote Audit (Read-Only)

### 3.1 `/home/vlad/brawl2/rb-k33/repo` (Worktree on `rb/k33`, `HEAD = d3b909cc`)
- **Remotes:**
  - `origin`: `https://github.com/nomorecoolnicknames/hackios-xnu-kernel-vayu.git`
  - `upstream`: `https://github.com/oosexgang/hakios-xnu-kernel.git`
  - `vm`: `build:/mnt/forge/vlad/hakios/hackios-xnu-kernel-vayu`
- **Status (unrelated legacy QMI/IPA host tests, NOT touched by `f44`/`f45`):**
  - Modified (`2` files, `+10 / -2`): `tools/qmi-test/run.sh`, `tools/qmi-test/test_qmi.c`
  - Untracked (`7` dirs, `14` files): `tools/cell-policy-test/`, `tools/cell-probe-test/`, `tools/cell-session-test/`, `tools/ipa-dl-rules-test/`, `tools/ipa-flt-test/`, `tools/ipa-status-test/`, `tools/ipa-tx-diag-test/`
  - Note: Do NOT mix these legacy `rb/k33` QMI/IPA diffs into `f44`/`f45` commits.

### 3.2 Target GitHub Repositories Pushed via `n8n` (Per `STATE.md` & Local Mirrors)

| GitHub Repository | Branch | Last Recorded Remote Tip (`STATE.md` after `f42`) | Local Mirror (`HEAD`) | Role / Push Policy |
|---|---|---|---|---|
| `nomorecoolnicknames/hackios-xnu-kernel-vayu` | `vayu` | `ada0609c9eb7be36d753eb42bbd31102efdf3f6d` (`f42`; `f43` pushed after) | `/home/vlad/brawl2/hackios-xnu-kernel-vayu` (`ad224d52`, behind remote) | XNU kernel patches, headers, patchers, tests, Venus/TouchID/macOS/outdoor code |
| `nomorecoolnicknames/hakios-sm8150` | `main` | `7cf2ba402a497b5aa6e4fb48dd61bd6ae61d3adb` (`f42`; `f43` pushed after) | `/home/vlad/brawl2/hakios-sm8150` (`c082a37`, behind remote) | Device/SoC docs, `HARDWARE-OS-MATRIX.md`, `device.conf`, userland shims/tools, curated shots |
| `nomorecoolnicknames/hackios-xnu-userland-vayu` | `main` | `906425b` | `/home/vlad/brawl2/hackios-xnu-userland-vayu` (`906425b`) | **ARCHIVED (read-only) — DO NOT PUSH** |
| *(Proposed new repo or dedicated branch)* e.g. `nomorecoolnicknames/meizu-ios-research` | `main` | *(not yet created)* | `/home/vlad/brawl2/meizu-ios-research/` | Keep MediaTek/Meizu research & Stage-1 `mtkloader` blueprint separate from `vayu` SM8150 |

> **Important:** Because pushes go through `n8n` (where `gh` has write access) and local mirrors (`hackios-xnu-kernel-vayu`, `hakios-sm8150`) are behind `f42`/`f43`, stage from the current remote tips on `n8n` (never `--force`). Verify `origin` HEAD on `n8n` first before creating commits.

---

## 4. Exact Clean File Lists & Atomic Git Commit Plan

### Repo A: `nomorecoolnicknames/hackios-xnu-kernel-vayu` (branch `vayu`)

#### Commit 1 — `vayu venus: SM8150 VPU5 bring-up (XNU-12377 + XNU-8796 backport + VT E2E)`
From `f44-work/f44_01_venus_i27_kernel/`, `f44-work/f44_02_venus_xnu8796/`, `f44-work/f44_09_i27_vt_and_calm/`, `f45-work/f45_03_venus_vpu5_8796/`, `f45-work/f45_07_venus_vt_e2e/` (`25` clean files, excl. `test_f44_09` & `__pycache__`):
- `f44-work/f44_01_venus_i27_kernel/REPORT.md`
- `f44-work/f44_01_venus_i27_kernel/apply_f44_01_venus_i27.py`
- `f44-work/f44_01_venus_i27_kernel/test_f44_01.c`
- `f44-work/f44_01_venus_i27_kernel/vayu_venus_f44_logic.h`
- `f44-work/f44_02_venus_xnu8796/REPORT.md`
- `f44-work/f44_02_venus_xnu8796/apply_f44_02_venus_xnu8796.py`
- `f44-work/f44_02_venus_xnu8796/test_f44_02.c`
- `f44-work/f44_02_venus_xnu8796/vayu_venus_xnu8796_f44_logic.h`
- `f44-work/f44_09_i27_vt_and_calm/REPORT.md`
- `f44-work/f44_09_i27_vt_and_calm/apply_f44_09_i27_vt_and_calm.py`
- `f44-work/f44_09_i27_vt_and_calm/build_f44_09_i27.sh`
- `f44-work/f44_09_i27_vt_and_calm/test_f44_09.c`
- `f44-work/f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.c`
- `f44-work/f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.h`
- `f44-work/f44_09_i27_vt_and_calm/vayu_venus_vt_f44_logic.h`
- `f45-work/f45_03_venus_vpu5_8796/REPORT.md`
- `f45-work/f45_03_venus_vpu5_8796/apply_f45_03_venus_vpu5_8796.py`
- `f45-work/f45_03_venus_vpu5_8796/test_f45_03.c`
- `f45-work/f45_03_venus_vpu5_8796/vayu_venus_vpu5_f45_logic.h`
- `f45-work/f45_07_venus_vt_e2e/REPORT.md`
- `f45-work/f45_07_venus_vt_e2e/apply_f45_07_venus_vt_e2e.py`
- `f45-work/f45_07_venus_vt_e2e/build_f45_07_i27.sh`
- `f45-work/f45_07_venus_vt_e2e/run_on_device_f45_07_verify.sh`
- `f45-work/f45_07_venus_vt_e2e/test_f45_07_vt_e2e.c`
- `f45-work/f45_07_venus_vt_e2e/vayu_venus_vt_e2e.h`

*(Verified exact filenames via `ls`; exclude `test_f44_09` ELF and `__pycache__/`.)*

#### Commit 2 — `macos 13.4 (f44): Metal Aqua fetch fallback, core kernel, display/HiDPI, audio, net/sweetd & packer`
From `f44-work/f44_03..f44_08` (`29` clean files, excl. `__pycache__/`):
- `f44-work/f44_03_mac13_metal_aqua/{REPORT.md,apply_f44_03_mac_metal_aqua.py,test_f44_03.cpp,vayu_mac_metal_f44_logic.hpp}` (`4`)
- `f44-work/f44_04_mac13_core_kernel/{REPORT.md,apply_f44_04_mac_core_kernel.py,test_f44_04.c,vayu_mac13_core_f44_logic.h}` (`4`)
- `f44-work/f44_05_mac13_input_display/{REPORT.md,apply_f44_05_mac_input_disp.py,test_f44_05.c,vayu_mac13_input_disp_f44_logic.h}` (`4`)
- `f44-work/f44_06_mac13_audio/{REPORT.md,apply_f44_06_mac_audio.py,test_f44_06.c,vayu_mac13_audio_f44_logic.h}` (`4`)
- `f44-work/f44_07_mac13_net_sweetd/{REPORT.md,apply_f44_07_mac_net_sweetd.py,build_f44_07_mac_tools.sh,com.hakios.sweetd.macos.plist,com.hakios.wifi-native.macos.plist,test_f44_07.c,vayu_mac13_net_sweetd_f44_logic.h,vayu_wifi_up_mac13.c}` (`8`)
- `f44-work/f44_08_mac13_pack_and_harvest/{REPORT.md,harvest_mac13_f44_cache.py,mac13_f44_cmdline.txt,pack_mac13_f44.py,test_f44_08_pack.py}` (`5`)

#### Commit 3 — `macos 13.4 (f45): T5+T6 wallpaper, Keychain/BT polish & CMIO DAL camera/JPEG CLI`
From `f45-work/f45_02_mac13_aqua_polish/` and `f45-work/f45_04_mac13_camera/` (`16` clean files):
- `f45-work/f45_02_mac13_aqua_polish/{REPORT.md,apply_f45_02_mac13_polish.py,build_f45_02_mac13_artifacts.sh,inject_bt_mac_kc_f45.m,test_f45_02.c,test_f45_02.py,vayu_mac13_polish_f45_logic.h}` (`7`)
- `f45-work/f45_04_mac13_camera/{REPORT.md,apply_f45_04_mac13_camera.py,build_f45_04_mac13_camera.sh,com.apple.cmio.registerassistantservice.plist,mac13_cam_photo.c,mac13_jpeg_enc.h,test_f45_04.c,vayu_mac13_cmio_init_f45_logic.h,vayu_mac_cmio_bridge.c}` (`9`)

#### Commit 4 — `vayu touchid, i27 fluency & outdoor fixes (f45)`
From `f45-work/f45_01_touchid_fix/`, `f45-work/f45_05_i27_fluency/`, `f45-work/f45_06_outdoor_audit/`, `f45-work/f45_09_i27_outdoor_fixes/`, `f45-work/f45_10_i16_outdoor_fixes/` (`18` clean files, excl. 3 ELF binaries & `__pycache__/`):
- `f45-work/f45_01_touchid_fix/{REPORT.md,apply_f45_01_touchid_fix.py,test_f45_01_touchid.c,vayu_fp_f45_logic.h}` (`4`)
- `f45-work/f45_05_i27_fluency/{REPORT.md,apply_f45_05_i27_fluency.py,test_f45_05.c,vayu_i27_fluency_f45_logic.h}` (`4`)
- `f45-work/f45_06_outdoor_audit/REPORT.md` (`1`)
- `f45-work/f45_09_i27_outdoor_fixes/{REPORT.md,apply_f45_09_i27_outdoor.py,test_f45_09.c,vayu_i27_outdoor_f45_logic.h}` (`4`)
- `f45-work/f45_10_i16_outdoor_fixes/{REPORT.md,apply_f45_10_i16_outdoor.py,i16_f45_cmdline_delta.txt,test_f45_10.c,vayu_i16_outdoor_f45_logic.h}` (`5`)

---

### Repo B: `nomorecoolnicknames/hakios-sm8150` (branch `main`)

#### Commit 5 — `docs: f44/f45 3-OS hardware matrix, research notes & verified macOS/camera shots`
- `docs/HARDWARE-OS-MATRIX.md` ← updated from `/home/vlad/brawl2/reports/HARDWARE-OS-MATRIX.md` (draft rows in §5 below)
- `docs/research/f44/R44_01_venus_vidc_init.md` .. `R44_08_mac13_hw_and_venus_multi_os.md` (`8` files from `f44-work/research/`)
- `docs/shots/f44/` (`9` files from `f44-work/shots/`, total `540 KiB`, all `< 160 KB`):
  - `mac13_f44_245s.png`, `mac13_f44_final_upright.png`, `mac13_f44b_155s.png`, `mac13_f44b_200s.png`, `mac13_f44b_6h_upright.png`, `mac13_f44b_final_upright.png`, `mac13_f44b_front.jpg`, `mac13_f44b_rear_flash.jpg`, `mac13_f44b_uw_flash.jpg`
- `docs/shots/f45/` (`2` files from `f45-work/shots/`, total `112 KiB`):
  - `mac13_f45_240s_upright.png`, `mac13_f45_rear_flash.jpg`

*(Optional: keep `f44-work/f44_08_mac13_pack_and_harvest/` and `f45-work/f45_04_mac13_camera/` synced only in Repo A OR in Repo B `tools/` — avoid duplicating identical scripts across both repos.)*

---

### Repo C (Recommended Separate Repo or Branch): `nomorecoolnicknames/meizu-ios-research` (`main`)

#### Commit 6 — `research: 20-report Meizu iOS feasibility audit + Stage-1 MT6757CD/MT6797 bring-up spec`
`26` clean files (`529.5 KiB`, `0` binaries, `0` secrets, `0` DualSense code):
- `meizu-ios-feasibility.md` ← from `/home/vlad/brawl2/reports/meizu-ios-feasibility.md` (`24,042 B`)
- `M01_meizu_fleet_audit.md` .. `M20_meizu_ios_master_roadmap.md` (`20` files from `meizu-ios-research/`)
- `_mt6797-evb.dts`, `_mt6797-x20-dev.dts`, `_mt6797.dtsi` (`3` upstream reference DT files)
- `stage1_bringup/STAGE1_BRINGUP_SPEC.md` (`23,924 B`)
- `stage1_bringup/mtk_meizu_board_defs.h` (`29,763 B`)

---

## 5. Draft Updated Rows for `/home/vlad/brawl2/reports/HARDWARE-OS-MATRIX.md`

> [!NOTE]
> The rows below combine locally verified artifacts (`f44-work/`, `f45-work/`, `meizu-ios-research/`, `reports/meizu-ios-feasibility.md`) with live telemetry tags cited in the F46-06 brief (`14:VIDEO.IR.1.2-00065-PROD-4`, `6h51m` uptime, `603` shaders, `i16-f45`). Before committing `HARDWARE-OS-MATRIX.md`, attach the corresponding live log/shot paths for those `f44`/`f45` phone runs into `reports/f44-results.md` / `f45-results.md`.

### Proposed Header Banner Update
```markdown
- **Актуально на:** 2026-12-21 (**раунды `f44` + `f45` + 20-отчётный аудит Meizu iOS + Stage-1 спецификация `mtkloader`**)
```

### Proposed Updated Table Rows (Drop-In Markdown)

| Чип / Подсистема | Драйвер / Компонент | iOS 16.5 (`i16-f45`) | macOS 13.4 (`mac13-f44b` / `f45`) | iOS 27 (`i27-f44` / `f45`) | Сверка по факту (`f44` / `f45`) |
|---|---|---|---|---|---|
| **Аппаратный видеокодек SM8150 Venus (`VPU5`, `0x5010002f`)** | `vayu_venus.c` (`F44-01`, `F44-02`, `F45-03` VPU5, `F44-09`, `F45-07` VT E2E) | `🔧 IN KERNEL` (**`F44-02` + `F45-03`** XNU-8796 backport: 19-step Mode 4, `SCM_CALL(0x0c,0x08)`, `WRAPPER_CPU_CLOCK_CONFIG`, `HFI_DSP_UC_*`; оптим. opt-in `vayu_venus=0`) | `🔧 IN KERNEL` (**`F44-02` + `F45-03`** XNU-8796 VPU5 backport; opt-in) | **`✅ LIVE`** (**Venus VPU5 LIVE на `i27` с прошивкой `14:VIDEO.IR.1.2-00065-PROD-4`** + `F44-01` Normal-NC HFI + `F45-07` VT E2E портретные `1080×2400`/`540×1200`, `hvc1`/`avc1` strip, `32BGRA→NV12`) | **Крупнейший прорыв `f44`/`f45`:** аппаратный Venus VPU5 запущен на `i27` (`14:VIDEO.IR.1.2-00065-PROD-4`); backport на XNU-8796 готов к RAM-пробе |
| **macOS Aqua / Adreno 640 / Обои / Keychain / Bluetooth / Аптайм** | `HakiosMetal` (`F44-03`, `F45-02` T5+T6), `vayu_mac13_core_f44` (`F44-04`), `vayu_mac13_input_disp_f44` (`F44-05`), `vayu_mac13_audio_f44` (`F44-06`), `sweetd` + `vayu-wifi-up` (`F44-07`), `pack_mac13_f44` (`F44-08`) | `✅ LIVE` | **`✅ LIVE`** (**`6h51m` непрерывного аптайма**, **`603` скомпилированных шейдера**, **обои T5+T6 (`metal_cc=0x08\|0x40\|0x80\|0x10\|0x20`)**, **Keychain `'System'` fix + `bluetoothd` 120s heartbeat fix (`F45-02`)**, `sweetd` `5143` + `vayu-wifi-up` + `SDP hold` lift + `IOBacklightDisplay` EDID/HiDPI; [`mac13_f44b_6h_upright.png`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_6h_upright.png), [`mac13_f45_240s_upright.png`](file:///home/vlad/brawl2/f45-work/shots/mac13_f45_240s_upright.png)) | `✅ LIVE` | macOS 13.4 вышел на стабильный многочасовой аптайм (`6h51m`) с обоями T5+T6, 603 шейдерами, Keychain и BT |
| **Камеры (Wide 1x IMX582 + Front S5K3T2 + UW 0.5x OV8856) + Вспышка PM8150L + CMIO DAL** | `vayu_camera.c`, `mac13_cam_photo` (`F45-04`, JPEG encoder + `--sensor 0` + `--flash`), `HakiosCamera.plugin` (CMIO DAL, macOS 13.3 SDK, `420v`) | `✅ LIVE` (все 3 камеры + `AVFlashlight`) | **`✅ LIVE`** (**3 живые камеры со вспышкой!** [`mac13_f44b_rear_flash.jpg`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_rear_flash.jpg), [`mac13_f44b_uw_flash.jpg`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_uw_flash.jpg), [`mac13_f44b_front.jpg`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_front.jpg), [`mac13_f45_rear_flash.jpg`](file:///home/vlad/brawl2/f45-work/shots/mac13_f45_rear_flash.jpg); **CMIO DAL `HakiosCamera.plugin` исправлен под macOS 13.3 SDK + реальный UUID + `CMIOObjectsPublishedAndDied()` + `420v` NV12**) | `✅ LIVE` (все 3 камеры + вспышка PM8150L) | **Впервые 3/3 ОС с живыми фото со вспышкой со всех 3 физических камер!** |
| **Touch ID Goodix GF3626 (`gfvayu` / `vayu_biod`)** | `vayu_fp.c`, `vayu_fp_ta.c`, `vayu_biod.c`, `vayu_fp_f45_logic.h` (`F45-01`, `vayu_fp_f45=1`) | **`✅ LIVE`** (**`i16-f45` zero-phantom fix (`F45-01`)**: закрыта 7-звенная цепочка ложного «неправильного пальца» на воздух и игнора настоящего пальца; opt-in `vayu_fp_f45=1`) · `⚠️ PARTIAL` контрольная регистрация пальца в руках | `🔧 IN KERNEL` | `⚠️ PARTIAL` (`F45-01` охватывает обе iOS в коде/патчере + `SweetKeyStore vayu_bio27=1 kHK*`) | Срочный баг Влада с фантомными срабатываниями Touch ID закрыт по коренным причинам на обеих iOS |
| **Уличный daily-driver (Wi-Fi link-loss / Cellular failover / Voice / Energy)** | `vayu_i16_outdoor_f45_logic.h` (`F45-10`), `vayu_i27_outdoor_f45_logic.h` (`F45-09`), `F45-06` audit | **`✅ LIVE`** / `🔧 READY` (**`i16-f45` outdoor fixes (`F45-10`, `135/135 PASS`)**: fail-CLOSED `cell_net_wifi_sta_linked()` + чистка stale `configd` ключей + `vayu_en2_isolate=1` cmdline delta; ждёт уличного теста) | `🔧 IN KERNEL` | `🔧 IN KERNEL` (**`F45-09` (`80/80` anchors, `126` assertions)**: `vayu_wifi_linkloss=1`, `vayu_cell27_outdoor=1`, `vayu_i27_power_save=1` — **0 записей в PMIC**) | Полный аудит `F45-06` + паритет уличных фиксов для обеих iOS |
| **iOS 27 плавность UI + `launchd` PID 1 CPU** | `vayu_launchd_merge.f44` (`41` rule, `F44-09`), `vayu_i27_fluency_f45_logic.h` (`F45-05`) | `✅ LIVE` | `✅ LIVE` | `🔧 IN KERNEL` (`vayu_launchd_merge.f44` 41 правило + `xpcproxy` cap `500 ms` + `vayu_fluency27=1` scroll latch / UI floor / SDP ICL lift / `gCompilerLock` / `vayu_venus_vt=2` в `vayu_replay_enc`) | Закрывает разрыв плавности iOS 27 vs iOS 16.5; раскатка по 1 флагу за прогон |

### Proposed New Section — Expansion Feasibility: Meizu Line (`M01..M20` + `F45-08` Stage-1)

| Платформа / Устройство | SoC / GPU / Память | Статус загрузчика / Железа | Оценка реализуемости | Артефакты и следующий шаг |
|---|---|---|---|---|
| **Meizu PRO 7 Standard (`M1792L` / `pro7s`)** | `MT6757CD` (Helio P25, 8×A53) / `Mali-T880 MP2` / eMMC + **задний 1.91" AMOLED** + `CS43130` Hi-Fi DAC | **Подключён к `gunwest` `1-9.4`, `unlocked: yes, secure: no` (Orange State)**, полный бэкап + 43-патчевый K6.18.54 на `n8n` | **`7.0 / 10`** (для MTK; **#1 по скорости первой живой RAM-пробы**) | 20 отчётов [`M01..M20`](file:///home/vlad/brawl2/meizu-ios-research/M20_meizu_ios_master_roadmap.md) + сводка [`meizu-ios-feasibility.md`](file:///home/vlad/brawl2/reports/meizu-ios-feasibility.md) + Stage-1 [`STAGE1_BRINGUP_SPEC.md`](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/STAGE1_BRINGUP_SPEC.md) + [`mtk_meizu_board_defs.h`](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/mtk_meizu_board_defs.h) (bare-metal `mtkloader` без UEFI/EDK2) |
| **Meizu MX6 (`m95` / `M685`)** | `MT6797` (Helio X20, 2×A72 + 8×A53) / `Mali-T880 MP4` (Panfrost) | `Kaeru`-patched LK, mainline `mt6797.dtsi` (`GICv3`), в парке | **#1 MTK GPU/mainline цель** | `M18_github_mx6_mt6797_mainline.md` + `_mt6797*.dts*` + Stage-1 blueprint (те же 0 PMIC/flash-записей) |
| **Meizu 16th (`m1882`)** | Qualcomm `SDM845` / `Adreno 630` | `882HADTQW3E3C` (заблокирован BL; **НЕ трогать**) | Изучен (`M19`) | `M19_github_meizu16th_sdm845_hakios.md` (`edk2-sdm845` / `Bergamota` референс) |
| **Meizu PRO 7 Plus (`MT6799`)** | `MT6799` (Helio X30) / `PowerVR 7XTP-MT4` | Нет в парке, 0 исходников, SLA/DA lock | **`2.0 / 10` (`❌ BLOCKED`)** | Тупик по GPU (`pvrsrvkm` без Panfrost/Mesa Vulkan) |

---

## 6. Pre-Push Checklist (Manual Gate for Next Step)

1. Remove or `.gitignore` the **10** build/cache files listed in §2.3 (`4` host ELF test binaries + `6` `.pyc` files) and `rb-k33/repo/tools/apfs/__pycache__/apfs.cpython-313.pyc`.
2. Re-run `python3` secret + DualSense scanner on the exact staged `git diff --cached` right on `n8n` before committing (confirm `0` matches outside explicit validator/denylist tests).
3. Verify exact clean counts on `n8n` before committing (`Commit 1 = 25`, `Commit 2 = 29`, `Commit 3 = 16`, `Commit 4 = 18`; note `f44-work/research/` `8` files + `shots/` `9` + `2` = `19` in Repo B).
4. Keep `rb-k33/repo`'s unrelated QMI/IPA modifications out of `f44`/`f45` commits.
5. Fetch current remote tips on `n8n` for `hackios-xnu-kernel-vayu` (`vayu`) and `hakios-sm8150` (`main`); commit atomically and push **without `--force`** (only after Vlad's approval).
6. Do **NOT** push to archived `nomorecoolnicknames/hackios-xnu-userland-vayu`.

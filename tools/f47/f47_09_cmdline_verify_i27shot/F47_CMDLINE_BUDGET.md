# HakiOS `f47` Cross-OS Cmdline Budget (`<= 3,950 B` Worst-Case)

Verified 100% read-only against the 3 live flashed `f46` images on `phone-host:/work/phone/vayu-claude/part4/f46-probe/` and the actual kernel/loader/userland parsers (`f12-xnuloader29/loader.c`, `i16-f12/tree`, `mac-host:vayu-shared`, `mac-f12/tree`).

## 1. Buffer Limits & Exact `loader.c:5955-6140` Prefix Math

- Hard limit (`FULL_CMD_LEN - 1`, NUL at `[4095]`): **`4,095 B`**
- Release safe ceiling: **`3,950 B`** (`>= 145 B` buffer to truncation)
- Target `f47` headroom below safe ceiling: **`>= 100 B`** (`<= 3,850 B` worst-case)
- XNU `boot_args.commandLine` (`1023 B` on `xnu-12377`, `607 B` on `xnu-8796`) is intentionally truncated; all 3 kernels prefer `/chosen/hakios-bootargs` (`4,095 B`).

| OS | Artifact (`f46` live) | `f46` Payload | Words | `loader.c` Typical Prefix | `loader.c` Worst Prefix (`+stage_blocks=105`) | `f46` Live Typical | `f46` Live Worst | Margin to `3,950` | Margin to `4,095` |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `i16` | `triboot-f46-i16-daily-flash.img` | `3,559 B` | 222 | `275 B` | `380 B` | `3,834 B` | `3,939 B` | `+11 B` | `+156 B` |
| `i27` | `hkboot-ios27-f46-daily.slot` | `3,614 B` | 185 | `231 B` | `336 B` | `3,845 B` | `3,950 B` | **`+0 B`** | `+145 B` |
| `mac13` | `hkboot-macos-f46.slot` | `3,367 B` | 184 | `460 B` | `565 B` | `3,827 B` | `3,932 B` | `+18 B` | `+163 B` |

Prefix component breakdown (`vayu`, UART=0, `rd=md0` present on `i27`/`mac13`, `cpus=` present on all 3, `battery=1` on `i16`/`mac13`, `macos_ufs=1` adds `192 B` on `mac13`):
- Always: `debug=0x8 ` (`10 B`) + `hv_wdt_pet=1 ` (`13 B`) + `ufs_shared_pa` (`33 B`) + `ufs_darwin_*` (`108 B`) + `ufs_var_*` (`67 B`) = **`231 B`** (exact `i27` typical prefix)
- `i16`: `231` + `rd=md0 ` (`7 B`) + `battery_shared_pa` (`37 B`) = **`275 B`** typical; `+105 B` `ufs_stage_*` = **`380 B`** worst
- `i27`: `231 B` typical; `+105 B` `ufs_stage_*` = **`336 B`** worst
- `mac13`: `231` + `battery_shared_pa` (`37 B`) + `ufs_macos_*` (`192 B`) = **`460 B`** typical; `+105 B` `ufs_stage_*` = **`565 B`** worst

---

## 2. `i16-f47` Byte-by-Byte Table (`boot` / `sde49`, Worst Prefix `380 B`)

### Source-Verified Zero-Behavior-Change Reclaims (`-111 B`)

| Token | Bytes (incl. space) | Reason / Exact C Parser Citation |
| --- | ---: | --- |
| `vayu_usb_recover=1` | `-19 B` | `i16-f12/tree/bsd/dev/vayu_usbnet_ecm.c:2441` — `!PE_parse_boot_argn("vayu_usb_recover", &recover, sizeof(recover)) \|\| recover != 0` (ON by default when absent) |
| `vayu_gpu_fair_ms=30` | `-20 B` | `i16-f12/tree/iokit/Kernel/hakios.gpu.cpp:538-539` — `vayu_f38=1` sets `fair_ms = 30;` before parsing override |
| `vayu_fp_ta_no_assign=1` | `-23 B` | `i16-f12/tree/bsd/dev/vayu_fp_ta.c:355-362` + `bsd/sys/vayu_fp_f43_logic.h:115-137` — implied by `vayu_f43=1`, `vayu_f20=1`, `vayu_bio_unlock_f41=1`, and `vayu_fp_gf_real=1 && vayu_bio=1` |
| `vayu_fp_f15=2` | `-14 B` | `i16-f12/tree/bsd/dev/vayu_fp.c:3632-3643` — only 2 callsites in tree; `vayu_f38=1` already sets `fp_auth_settle = 2; fp_auth_retry = 1;` |
| `vayu_f41_conn=1` | `-16 B` | Only 3 callsites in tree: `vayu_wifi_awdl.c:121,269` (also checks `vayu_airdrop_f38`/`f47`) and `vayu_wifi_ap.c:1808` (also checks `vayu_f38=1`) |
| `vayu_airdrop_f38=1` | `-19 B` | Superseded by `vayu_airdrop_f47=1` umbrella (which must also set `ab = 2` in `vayu_bt.c:7898` and arm `vayu_wifi.c:5170` + `vayu_wifi_awdl.c:119,267`) |
| **Total Reclaimed** | **`-111 B`** | 6 tokens removed |

> **Not dropped (checked & kept):** `vayu_nfc_f15=1` (`MiniAppleStockholm.cpp:3068` parses it separately from `vayu_f20=1`), `boot_menu_multi=1` (`f12-xnuloader29/boot_menu.c:670` actively parses it), `vayu_nvt_idle_hz=60` (`vayu_nvt.c:177` default is `0`), `vayu_fps_fix2=1` (`vayu_nvt.c:192` default is `0`).

### `i16-f47` Additions & Before/After Totals

| Plan | Added Tokens | Added B | Payload | Words | Live Typ | Live Worst | Margin to `3,950` | Margin to `4,095` | `verify_f47` |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Baseline (`f46` live) | — | `0 B` | `3,559 B` | 222 | `3,834 B` | `3,939 B` | `+11 B` | `+156 B` | legacy |
| **Tier 1 (recommended)** | `vayu_airdrop_f47=1` (`+19`), `vayu_cam_flash_settle=1` (`+24`) | `+43 B` | **`3,491 B`** | 218 | `3,766 B` | **`3,871 B`** | **`+79 B`** | `+224 B` | **PASS** |
| Tier 1 + explicit `vayu_bt_adv_bridge=2` | Tier 1 + `vayu_bt_adv_bridge=2` (`+21`) | `+64 B` | `3,512 B` | 219 | `3,787 B` | `3,892 B` | `+58 B` | `+203 B` | PASS |
| **Tier 2 (`vayu_f47=1` umbrella)** | `vayu_f47=1` (`+11`, implies `airdrop_f47` + `cam_flash_settle`) | `+11 B` | **`3,459 B`** | 217 | `3,734 B` | **`3,839 B`** | **`+111 B`** | `+256 B` | **PASS** |

- **`vayu_bt_adv_bridge=2` verdict:** Umbrella it under `vayu_airdrop_f47=1` (saves **21 B**; zero downside since explicit `vayu_bt_adv_bridge=0|1` still overrides in `vayu_bt.c:7905`).

---

## 3. `i27-f47` Byte-by-Byte Table (`sda34@6275072`, Worst Prefix `336 B`)

> **Important parser findings on `i27`:**
> 1. `vayu_venus=1` is **NOT** parsed by `i27` — `i27` uses `vayu_venus27=2` + `vayu_venus_vt=2`.
> 2. `vayu_ir_pins=1` was **MISSING** from live `hkboot-ios27-f46-daily.slot` — `f12-xnuloader29/loader.c:6521` only muxes IR pins 114–117 when `vayu_ir_pins=1` is set!
> 3. `vayu_cam27=1` (and 7 companion camera tokens = **`138 B`**) is **ALREADY** present in live `hkboot-ios27-f46-daily.slot`.
> 4. `vayu_usb_stable=1` is kept explicitly as a safety invariant even though `vayu_i27_f38=1` also sets it (`vayu_usbnet.c:1421`).

### Source-Verified Zero-Behavior-Change Reclaims (`-80 B` Core)

| Token | Bytes (incl. space) | Reason / Exact C Parser Citation |
| --- | ---: | --- |
| `vayu_venus27=2` | `-15 B` | `vayu-shared/bsd/dev/vayu_venus.c:4682-4683` — `vayu_venus_vt=2` forces `g_level = 2` |
| `vayu_venus_hfi=1` | `-17 B` | `vayu-shared/bsd/dev/vayu_venus.c:4682-4684` — `vayu_venus_vt=2` forces `g_hfi = 1` |
| `vayu_venus_pwr=4` | `-17 B` | `vayu-shared/bsd/dev/vayu_venus.c:4757-4760` + `vayu_venus_pwr.h:87` — `vayu_venus_vt!=0` defaults `g_pwr = VAYU_VENUS_POWER_GDSC_THEN_REST (4u)` |
| `vayu_ir27=1` | `-12 B` | `vayu-shared/bsd/dev/vayu_ir.c:804-806` — replaced by shorter alias `vayu_ir=1` (`+10 B`, net **`-2 B`**) |
| `vayu_airdrop_f38=1` | `-19 B` | Superseded by `vayu_airdrop_f47=1` umbrella (`+19 B`, net **`0 B`**, also umbrellas `vayu_bt_adv_bridge=2` avoiding `+21 B`) |
| **Total Reclaimed (Core)** | **`-80 B`** | 5 tokens removed/replaced |

*(Optional `cam27` stack if excluded — 8 tokens, **`-138 B`**: `vayu_cam27=1` [13], `vayu_camera=6` [14], `vayu_camera_xnu_tlmm=1` [23], `vayu_cam_pins=1` [16], `vayu_cam_uw=1` [14], `vayu_cam_uw_pin=1` [18], `vayu_cam27_smmu_free=1` [23], `vayu_cam27_f39=1` [17].)*

### `i27-f47` Additions & Before/After Totals

| Plan | Added Tokens | Added B | Payload | Words | Live Typ | Live Worst | Margin to `3,950` | Margin to `4,095` | `verify_f47` |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Baseline (`f46` live) | — | `0 B` | `3,614 B` | 185 | `3,845 B` | `3,950 B` | **`+0 B`** | `+145 B` | legacy |
| **Tier 1a (keep `cam27`, no `05x`)** | `vayu_airdrop_f47=1` (`+19`), `vayu_ir_pins=1` (`+15`), `vayu_ir=1` (`+10`) | `+44 B` | `3,578 B` | 183 | `3,809 B` | **`3,914 B`** | **`+36 B`** | `+181 B` | **PASS** |
| **Tier 1b (keep `cam27` + `05x`)** | Tier 1a + `vayu_cam27_05x=1` (`+17`) | `+61 B` | `3,595 B` | 184 | `3,826 B` | **`3,931 B`** | **`+19 B`** | `+164 B` | **PASS** |
| Tier 1c (Tier 1b + explicit `vayu_venus_pwr=4`) | Tier 1b + keep `vayu_venus_pwr=4` | `+61 B` (reclaim `-63`) | `3,612 B` | 185 | `3,843 B` | `3,948 B` | `+2 B` | `+147 B` | PASS |
| **Tier 1d (WITHOUT `cam27` stack)** | Tier 1a (drop 8 `cam27` tokens `-138`) | `+44 B` | `3,440 B` | 175 | `3,671 B` | **`3,776 B`** | **`+174 B`** | `+319 B` | **PASS** |
| Tier 1e (Tier 1b + explicit `vayu_bt_adv_bridge=2`) | Tier 1b + `vayu_bt_adv_bridge=2` (`+21`) | `+82 B` | `3,616 B` | 185 | `3,847 B` | **`3,952 B`** | **`-2 B`** | `+143 B` | **FAIL** |
| **Tier 2 (move `sweetinject=` to file)** | Tier 1b, drop `sweetinject=...` (`-556 B`) | `+61 B` | **`3,039 B`** | 183 | `3,270 B` | **`3,375 B`** | **`+575 B`** | `+720 B` | **PASS** |

- **Critical finding:** Explicit `vayu_bt_adv_bridge=2` on top of `i27` + `cam27_05x` **overflows `3,950 B` by `2 B` (`3,952 B`)**! Umbrella'ing `vayu_bt_adv_bridge=2` under `vayu_airdrop_f47=1` is **mandatory** for `i27-f47` Tier 1b.
- **Strategic recommendation (`f47`/`f48`):** Moving the 9-entry `sweetinject=` manifest (**`555 B`** token / **`556 B`** with space — **15.4%** of payload!) into `/private/bootstrap/etc/sweetinject.conf` immediately yields **`+575 B`** margin below `3,950 B` (`3,375 / 4,095`).

---

## 4. `mac13-f47` Byte-by-Byte Table (`sda35@3670016`, Worst Prefix `565 B`)

### Source-Verified Zero-Behavior-Change Reclaims (`-125 B`)

| Token | Bytes (incl. space) | Reason / Exact C Parser Citation |
| --- | ---: | --- |
| `macos_hid_rot=90` | `-17 B` | `mac-f12/tree/iokit/Kernel/VayuTouchPointer.cpp:1102,1122` — `uint32_t rot = 90;` default |
| `cpufreq_gov=1` | `-14 B` | `mac-f12/tree/bsd/dev/vayu_cpufreq.c:1717,1729` — `uint32_t gov = 1;` default |
| `vayu_gpu_idle=1` | `-16 B` | `mac-f12/tree/bsd/dev/vayu_adreno.c:4252,4254` — `vayu_mac_f39=1` sets `idle = 1;` |
| `vayu_bt_hb_ms=10000` | `-20 B` | `mac-f12/tree/iokit/Kernel/vayu.bt.dt.cpp:121,163,167` — `#define VAYU_BT_HB_PERIOD_DEFAULT_MS 10000u` |
| `vayu_audio_amp=1` | `-17 B` | `mac-f12/tree/bsd/sys/vayu_mac13_audio_f44_logic.h:11-12` + `vayu_audio.c:6929` — implied by `macos_audio_f44=1` |
| `vayu_audio_xnu_tlmm=1` | `-22 B` | `mac-f12/tree/bsd/sys/vayu_mac13_audio_f44_logic.h:11-12` + `vayu_audio.c:6929` — implied by `macos_audio_f44=1` |
| `vayu_mac_airdrop=1` | `-19 B` | Superseded by `vayu_airdrop_f47=1` umbrella |
| **Total Reclaimed** | **`-125 B`** | 7 tokens removed |

> **Not dropped (checked & kept):** `vayu_wifi_smp2p_abort=0` (`vayu_wifi.c:4060` default is `1`), `vayu_nvt_idle_hz=60` (`vayu_nvt.c:152` default is `0`), `vayu_fps_fix2=1` (`vayu_nvt.c:162` default is `0`), `vayu_usb_recover=1` (`vayu_usbnet_ecm.c:1466` default is `0` on `mac13`).

### `mac13-f47` Additions & Before/After Totals

| Plan | Added Tokens | Added B | Payload | Words | Live Typ | Live Worst | Margin to `3,950` | Margin to `4,095` | `verify_f47` |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Baseline (`f46` live) | — | `0 B` | `3,367 B` | 184 | `3,827 B` | `3,932 B` | `+18 B` | `+163 B` | legacy |
| **Tier 1 (recommended)** | `vayu_airdrop_f47=1` (`+19`), `macos_f47_polish=1` (`+19`) | `+38 B` | **`3,280 B`** | 179 | `3,740 B` | **`3,845 B`** | **`+105 B`** | `+250 B` | **PASS** |
| Tier 1 + explicit `vayu_bt_adv_bridge=2` | Tier 1 + `vayu_bt_adv_bridge=2` (`+21`) | `+59 B` | `3,301 B` | 180 | `3,761 B` | `3,866 B` | `+84 B` | `+229 B` | PASS |
| **Tier 2 (move `macos_metal_clients=` to file)** | Tier 1, drop `macos_metal_clients=...` (`-229 B`) | `+38 B` | **`3,051 B`** | 178 | `3,511 B` | **`3,616 B`** | **`+334 B`** | `+479 B` | **PASS** |

- **`mac13-f47` Tier 1 hits the full `>= 100 B` target (`+105 B` margin to `3,950 B`, `+250 B` to `4,095 B`)** with zero code changes beyond the `vayu_airdrop_f47=1` umbrella!

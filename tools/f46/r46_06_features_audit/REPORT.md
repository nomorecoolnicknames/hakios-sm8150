# R46-06 Cross-OS Feature, Strict RUCA Security & Daily-Driver Polish Audit (`f45` -> `f46`)

- **Device:** POCO X3 Pro (`vayu`, SM8150 / Snapdragon 860, `11cc4e72`)
- **Scope:** iOS 16.5 (`i16-f45`), iOS 27 (`i27-f45`), macOS 13.4 (`mac13-f45`), and staged `f46` packages (`f46_01_ruca_nspk_fix`, `f46_02_i27_net_call`, `f46_04_mac13_wifi_persist`)
- **Mode:** Strictly READ-ONLY audit across local workspace, `build:/mnt/rb3/hakios-spill/`, `macbuild:~/hakios-build/`, and `gunwest:/home/gun/vayu-claude/part4/f45-probe/` logs.
- **Compliance:** Zero Codex calls, zero subagents, zero phone/`adb`/`fastboot` commands, zero mutations to live trees, zero DualSense/gamepad ideas, zero secrets.

---

## Executive Summary

| Priority | Count | Highlights |
|---|---:|---|
| **P0** | **1** | **F46-01 RUCA Layer 3 revocation/deny bypass bug:** `VAYU_ERR_SEC_CERT_REVOKED` is defined as `-67653` (`errSecResourceSignBadExtKeyUsage`) instead of **`-67820`** (`errSecCertificateRevoked`), misses **`-67654`** (`errSecTrustSettingDeny`), and fails to pass Pass-1 `orig_err`/`orig_tr` into the Layer 3 gate. |
| **P1** | **9** | `i16-f45` `vayu_airdrop_f38=0` skips `sharingd` `nearby-idswake` overlay; `i27-f45` AWDL lacks `awdl_tx_enabled()`/`in6_domifattach` gating; `i16` AWDL locked to channel `6`; `i16-f45` flash-exposure race (0 ms pre-flash settle); `i27-f45` camera/pill & `MiRemote` `/dev/vayu-ir` inactive (missing cmdline + no i27 `Camera.app` pill hooks); `i16` hardcoded EXIF Orientation=`1` & `mac13` zero EXIF APP1; `i27-f45` Hotspot non-functional (`ctshimd`/`apphangd`/`net_test` unregistered); `i16` `init.c` `@apps` RUCA injection + `kStrictDomains` over-broad; `MiRemote` `NSAllowsArbitraryLoads=true` + missing `vayu_ir_clk/pins` hint; `i27-f45` unverified `sapd` spawn & `vayu_jack` codec init. |
| **P2** | **5** | `vayu_ruca_f46_logic.h` `anyEKU` / CA-without-KeyUsage leniency; `mac13_cam_photo.c` narrow AWB clamp `[0.75, 2.0]` & 4:4:4 JPEG; `mac13` CMIO DAL missing `CVImageBuffer` colorimetry attachments; PM8150B haptic `VMAX_CFG=0x22` (1972 mV vs 2800 mV) + `ILIM_CFG` readback `0x00`; `MiRemote` `CFBundleVersion` still `28`. |

---

## 1. Strict Russian-Only CA Scoping (CRITICAL USER REQUIREMENT)

### Verified Clean (PASS)
- **Zero global TrustStore modifications:** Confirmed `0` `.mobileconfig`, `TrustStore.sqlite3`, `/trustd/`, or `/Keychains/` writes in:
  - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/inject_ruca.c`
  - `macbuild:~/hakios-build/f43-work/ruca-src/inject_ruca.c`
  - `/home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/{apply_f46_01_ruca_fix.py,vayu_ruca_f46_logic.h}`
  - Live `i16_f45_5140.log` and `i27_f45_5140.log`
- **Policy engine byte-identical across all 3 trees:** `vayu_ruca_policy.h` SHA-256 = `096190e02f2d3476ab75bfdd3a808f34870efeb26e68c261bae1c33ff23b4e64` on local `f41_09`, `build` `i16-f12`, and `macbuild` `f43-work`.
- **Zero `mode=1` accidental fallback on `EPERM`:** Both `i16` and `i27` `inject_ruca.c:65-68` enforce `F42_09_RUCA_EPERM_STRICT`:
  ```c
  if (errno == EPERM) return VAYU_RUCA_MODE_STRICT_RU;
  ```
- **Zero foreign domain leaks / suffix bypasses in `mode=2`:** `vayu_ruca_validate_host_ex()` checks `CFStringGetBytes` exact length (rejects embedded `\0`), strict RFC 1035 ASCII LDH (rejects IPv4/IPv6/wildcards/ports/UTF-8), exact label boundary `host[len - dlen - 1] == '.'` in `vayu_ruca_host_matches_domain()`, single SSL server policy, fail-closed `kSecPolicyClient`, custom-anchor refusal, and exact 32-byte SHA-256 pin (`d26d2d02...cf31`).
- **Live `f45` activation:**
  - `i16-f45` cmdline (`f45_10_i16_outdoor_fixes/i16_f45_cmdline_delta.txt:36`): `vayu_ruca_scoped=2`.
  - `i27-f45` live log (`i27_f45_5140.log`): `vayu-preboot: Action RUCA: merged libhakios.ruca.dylib into kern.exec_inject (894 B, mode=2-strict-RU, 6 scoped targets ONLY, NEVER trustd/securityd)`.

### Findings

- **[P0] `f46_01_ruca_nspk_fix`: Wrong `errSecCertificateRevoked` error code & Pass-1 revocation/deny blind spot**
  - **Evidence:**
    - `f46-work/f46_01_ruca_nspk_fix/vayu_ruca_f46_logic.h:68`:
      ```c
      #define VAYU_ERR_SEC_CERT_REVOKED (-67653LL)
      ```
    - Official `iPhoneOS27.2.sdk/System/Library/Frameworks/Security.framework/Headers/SecBase.h`:
      - `:462`: `errSecResourceSignBadExtKeyUsage = -67653` *(NOT revoked!)*
      - `:463`: `errSecTrustSettingDeny           = -67654` *(missing completely!)*
      - `:629`: `errSecCertificateRevoked         = -67820`
      - `:653`: `errSecNotTrusted                 = -67843`
    - `f46-work/f46_01_ruca_nspk_fix/apply_f46_01_ruca_fix.py:466-468`: calls `vayu_ruca_f46_should_run_inproc_fallback(retry_err_code, retry_tr, false)` using **only Layer 1's offline (`NetworkFetchAllowed=false`) `retry_err_code`/`retry_tr`** and hardcoding `explicit_deny=false`. Pass 1's `orig_err` / `orig_tr` are never passed into `ruca_try_pinned_eval_sync()`.
  - **Impact:** If Apple/native `trustd` returns `errSecCertificateRevoked` (`-67820`) or `errSecTrustSettingDeny` (`-67654`) with a non-`kSecTrustResultDeny` result (e.g. `RecoverableTrustFailure`/`FatalTrustFailure`), or Pass 1 catches online revocation that offline Layer 1 misses, Layer 3 (which has zero OCSP/CRL) will **bypass revocation and allow the cert** on a Russian banking domain.
  - **Fix:**
    1. Set `VAYU_ERR_SEC_CERT_REVOKED` to `-67820LL` and add `VAYU_ERR_SEC_TRUST_SETTING_DENY (-67654LL)`.
    2. Pass Pass-1 `orig_err_code` and `orig_tr` (plus `explicit_deny`) into `ruca_try_pinned_eval_sync()` and gate Layer 3 on **both** Pass 1 and Layer 1 results.
    3. Add unit assertions in `test_f46_01.c` verifying `-67820`, `-67654`, and Pass-1 revocation all block Layer 3.

- **[P1] `i16-f45` broader `@apps` injection target + missing `f46-01` hardening & `O_CLOEXEC`/short-`read()`**
  - **Evidence:**
    - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/init.c:2238`:
      `";/redwood/lib/libhakios.ruca.dylib MobileSafari SafariViewService com.apple.WebKit.Networking nsurlsessiond Sileo ruca_selftest @apps"` (whereas `i27` `vayu_exec_inject_merge.f43.h` strictly limits to the 6 named targets).
    - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/inject_ruca.c:92-104`: `open()` lacks `O_CLOEXEC`, single `read()` doesn't loop on short reads, and `inject_ruca.c` lacks `f46-01`'s fresh `SecTrustRef`, pinned Sub CA intermediate, and `retry_err` diagnostic logging.
    - `i16_f45_5140.log` has zero `init: domain-scoped Russian CA enabled` log line captured.
  - **Fix:** Backport fixed `f46-01` `inject_ruca.c` to `i16` (`O_CLOEXEC`, full-`read` loop, clean fresh `SecTrustRef`); verify `vayu_ruca_scoped=2` runtime log and `ruca_selftest` `10/10 PASS` on `i16-f46`; confirm whether `@apps` is desired solely for Russian banking apps.

- **[P1] Policy review: `kStrictDomains` (`mode=2`) includes general portals & `kDeniedBrands` (`mode=1`) has gaps**
  - **Evidence:**
    - `f41-work/f41_09_airdrop_hotspot_nfc_ir/vayu_ruca_policy.h:183-197`: `kStrictDomains` (`mode=2`) includes `ozon.ru`, `wildberries.ru`, `wb.ru`, `yandex.ru`, `ya.ru`, `vk.ru`, `mail.ru`, `rbc.ru`, `megafon.ru`, `mts.ru`, `beeline.ru`, `tele2.ru`, `t2.ru`, `rt.ru` — several of which (`yandex.ru`, `vk.ru`, `mail.ru`, `rbc.ru`) use globally trusted roots and do not need MinCifry.
    - `vayu_ruca_policy.h:149-167` (`mode=1` only): `kDeniedBrands` omits major foreign brands (`tiktok`, `linkedin`, `nvidia`, `intel`, `amd`, `yahoo`, `bing`, `duckduckgo`, `bbc`, `cnn`, `nytimes`, `medium`, `notion`, `figma`, `shopify`, `adobe`, `oracle`, `salesforce`, `cisco`, `mega`, `twitch`, `pinterest`, `snapchat`, `uber`, `airbnb`, `booking`, `binance`, `coinbase`, `kraken`, `wise`, `revolut`, `letsencrypt`, `digicert`, `globalsign`) and exact-matches only the SLD (so `google-analytics.ru` or `telegram-app.ru` are not blocked in `mode=1`).
  - **Fix:** Keep `vayu_ruca_scoped=2` mandatory for `f46`, confirm with Vlad whether `yandex.ru`/`vk.ru`/`mail.ru`/`rbc.ru` should stay in `kStrictDomains` (safer to limit `mode=2` strictly to banks/gov/NSPK/Mir), and expand `kDeniedBrands` if `mode=1` is ever retained.

- **[P2] `vayu_ruca_f46_logic.h` minor RFC 5280 strictness items**
  - **Evidence:** `f46_01_ruca_nspk_fix/vayu_ruca_f46_logic.h:392,506` treats `id-kp-anyExtendedKeyUsage` (`2.5.29.37.0`) as `serverAuth`; `:793` accepts CA intermediates lacking a `KeyUsage` extension (`if (ca->has_key_usage && !ca->ku_key_cert_sign)`).
  - **Fix:** Optionally reject `anyEKU` on leaf certs and require `has_key_usage && ku_key_cert_sign` on intermediates unless a real NSPK/Russian bank chain requires otherwise.

---

## 2. Cameras & Flash (IMX582 1x, OV8856 0.5x, S5K3T2 Front, PM8150L Torch)

- **[P1] `i16-f45` flash-exposure race (0 ms pre-flash settle)**
  - **Evidence:** `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/camera_device.c:1265-1276, 3582-3591`. `StillImageCaptureNow` calls `torch_flash_set(dst, 500, 500)` and **immediately** increments `dst->stills_wanted++`, with no LED ramp / AE settle delay (unlike `mac13_cam_photo.c:20`, which waits `150 ms`). Line `3583` turns flash OFF immediately when `s->stills_wanted == 0`, so an already-exposing pre-flash frame can be captured as the still photo.
  - **Fix:** Record `flash_armed_at = now_ms()` when lighting the flash and skip 1–2 frames (`~100–150 ms` settle) before grabbing the still frame, then turn PM8150L OFF on post-capture exit. (Also note `camera_device.c:1384` still guards `movie_light()` on `s->torch_sync && s->recording`.)

- **[P1] `i27-f45` cameras inactive in daily boot-args & zero `i27` `Camera.app` `[0.5x | 1x]` zoom pill hooks**
  - **Evidence:** `i27_f45_5140.log` has **0** `vayu-camera`/`vayu-torch` lines (`vayu_cam27=1 vayu_camera=6 ... vayu_cam27_f39=1` appear only in `f43-work/pack_i27_f43b_daily.py`, not in `i27-f45` daily boot-args). Furthermore, `f43_03_i27_cam_torch_mic/REPORT.md` covers `cameracaptured` (`inject_media.c`) and `cam27_photo` CLI only — there are **no `i27` `Camera.app` (`inject_app.c`) `CAMCaptureCapabilities`/`CAMZoomControl` `[0.5x | 1x]` platter hooks** (those are iOS 16.5 only).
  - **Fix:** Keep `vayu_cam27` opt-in for targeted RAM probes until `cameracaptured` + i27 `Camera.app` pill hooks are ported and verified live.

- **[P1] Missing/hardcoded EXIF orientation & metadata (`i16` + `mac13`)**
  - **Evidence:**
    - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/camera_isp.c:4506`: hardcodes IFD0 `0x0112` Orientation = `1`, ignoring stream `DeviceOrientation`; Exif IFD (`:4511-4523`) omits Flash tag `0x9209`.
    - Live `f45-work/shots/mac13_f45_rear_flash.jpg` (`91 663 B`, `SOF0` `960x540` landscape): contains only `FFE0 JFIF 1.01`, `FFDB`, `FFC0`, `FFC4`, `FFDA` — **zero `APP1`/EXIF** (no Orientation, Make, Model, ExposureTime, ISO, Flash, or DateTime).
  - **Fix:** Pass `DeviceOrientation` + `flash_fired` into `isp_exif_app1()` (`i16`) and emit a minimal `APP1` EXIF header in `mac13_jpeg_enc.h` (`mac13`).

- **[P2] `mac13_cam_photo.c` narrow AWB & 4:4:4 JPEG size; `mac13` CMIO DAL colorimetry tags**
  - **Evidence:**
    - `f45-work/f45_04_mac13_camera/mac13_cam_photo.c:712`: AWB clamp `[0.75, 2.0]` (narrower than `cam27_photo.c:601-604` `[0.5, 3.0]`); `mac13_jpeg_enc.h` uses 4:4:4 (`11 11 11`) instead of 4:2:0.
    - `f45-work/f45_04_mac13_camera/vayu_mac_cmio_bridge.c:425`: outputs BT.601 video-range `'420v'` NV12 (`Y=[16..235]`), without setting `kCVImageBufferColorPrimaries` / `TransferFunction` / `YCbCrMatrix` attachments.
  - **Fix:** Widen `mac13_cam_photo` AWB clamp to `[0.5, 3.0]` and attach explicit BT.601/sRGB `CVImageBuffer` tags in `vayu_mac_cmio_bridge.c`.

- **[P2] `i16-f45` `Camera.app` zoom pill runtime log gap**
  - **Evidence:** `i16_f45_5140.log` shows `[ ok ] vayu_cam_05x=1: D22 AVCaptureSession.plist DualWide overlay` and `vayu_cam_05x_f41=1 vayu_cam_05x_f42=1`, but `Camera.app` was not launched during the headless probe, so `vayu_f42_dualwide_mult_active` / `cap HIT` for `defaultZoomFactor` must be verified on-device after `f46`.

---

## 3. AirDrop (`awdl0` + BLE Continuity + `sharingd` + `rapportd`), Personal Hotspot (`ap1`), Bluetooth

- **[P1] `i16-f45` AirDrop split state: `vayu_airdrop_f38=0` skips `sharingd` `nearby-idswake` overlay**
  - **Evidence:**
    - `i16_f45_5140.log`: `vayu-bt: adv_bridge: mode 1 (0xfce9/0xfd54 -> legacy LE 0x2006/0x2008/0x200a; vayu_airdrop_f38=0)`.
    - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/init.c:3747-3754` (`airdrop_daemons_prepare()`): returns early when `vayu_airdrop_f38=0` and `vayu_sharingd_fix=0`, **skipping the `/tmp/hakios_airdrop_ld` `com.apple.sharingd.plist` overlay granting `com.apple.private.alloy.nearby-idswake`**!
  - **Fix:** Add `vayu_airdrop_f38=1` (or `vayu_sharingd_fix=1`) to `i16-f46` cmdline so `sharingd` receives its MachService alongside the already-active `awdl0` + BLE `adv_bridge`.

- **[P1] `i27-f45` AWDL missing `awdl_tx_enabled()` / `in6_domifattach` parity & `vayu_airdrop_f38` absent**
  - **Evidence:** `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_wifi_awdl.c` only carries `F41_09_I27_AWDL_INC` (`:44`) and `F41_09_I27_AWDL_UMBRELLA` (`:226`). Unlike `i16` `vayu_wifi_awdl.c:112-128`, it lacks `awdl_tx_enabled()` (`F41_09_AWDL_TX_RESOLVE`) and explicit `in6_domifattach` gating for link-local `fe80::` mDNS (`ff02::fb:5353` `_airdrop._tcp`).
  - **Note (PASS):** `i27-f45` `vayu_bt.c` **does** carry all `F42-09` Continuity fixes (`bt_vsc_tx_emit`, `g_adv_bridge_reset_pending`, `before_randaddr`, `adv_bridge_note_host_cmd`, `g_adv_bridge_mode == 0` bypass), verified live in `i27_f45_5140.log` (`vayu-bt: i27 continuity: airpods=1 adv_bridge=1 (H4 framed RX + 0x3e/0x0d)`).
  - **Fix:** Port `awdl_tx_enabled()` + `in6_domifattach(awdl0)` parity into `vayu-shared/bsd/dev/vayu_wifi_awdl.c` and test `vayu_airdrop_f38=1` as a single-variable `i27-f46` probe.

- **[P1] `i16`/`i27` AWDL pinned to single social channel `6` (`2437 MHz`)**
  - **Evidence:** `i16` `vayu_wifi_awdl.c:187-188, 306-307, 505-514` (`awdl.chan = 6; awdl.freq = 2437; guard_time = 0; phy_tx_time = target_tx_time = awdl_now_tu()`). Same single-channel default on `i27` `vayu_wifi_awdl.c:152, 271`.
  - **Impact:** Real iPhone/Mac peers cycle across channels `6`, `44`, `149` (5 GHz data transfers); pinning channel `6` risks missed discovery windows and 2.4 GHz congestion/slow transfers.
  - **Fix:** Add optional 5 GHz social channel `44`/`149` advertisement/switching (matching STA band when associated on 5 GHz) and honest `guard_time` once WCN3990 channel-switch stability is confirmed.

- **[P1] Personal Hotspot (`ap1` / `bridge100` / `ctshimd` / `bootpd` / `pf`)**
  - **Evidence:**
    - **`i27-f45`:** As proven in `f46_02_i27_net_call/REPORT.md`, `net_test` is missing from the ramdisk and neither `ctshimd` nor `apphangd` is registered in `/xpc/launchd.plist` -> **Hotspot is non-functional on `i27-f45`**.
    - **`i16-f45`:** `init.c:3641-3662` enables `net.inet.ip.forwarding=1`, clears `Disabled` on `com.apple.bootpd` + `com.apple.MobileInternetSharing`, and verifies `/dev/pf` + `if_bridge`, **but installs no fallback PF NAT rule** (relies wholly on `misd`). `ctshimd.m:2257-2263` sets `interfaceName` dynamically to `wan_if`, yet logs hardcoded `"interfaceName pdp_ip0"`. No `*ctshim*.plist` entitlement file lives under `i16-f12/ul/userland/src/`.
    - **`mac13-f45`:** `vayu_modem_listen=3600` tears down `en0`/`awdl0` after 1 h (`f46_04_mac13_wifi_persist` ready, not yet in `mac13-f45`).
  - **Fix:** Integrate `F46-02` into `i27-f46`, integrate `F46-04` (`vayu_wifi_persist=1`) into `mac13-f46`, fix `ctshimd.m:2262` log to print `wan_if`, and confirm `misd` installs `nat on <wan>` via `pfctl -s nat` on live Hotspot toggle.

---

## 4. Audio, Haptics, App Store / Sileo, and `MiRemote.app`

- **[P1] `i27-f45` `MiRemote.app` has no `/dev/vayu-ir` kernel node & misleading demo hint; `Info.plist` enables global cleartext HTTP**
  - **Evidence:**
    - `i27_f45_5140.log` has **0** `vayu-ir` lines (`vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1` / `vayu_ir27=1` absent from `i27-f45` daily boot-args).
    - `macbuild:~/hakios-build/miremote/MiRemoteApp.m:260,1360`: shows `"(демо · нужен vayu_ir=1)"`, omitting `vayu_ir_clk=1 vayu_ir_pins=1` (all three are needed for SM8150 QUP0 SE1).
    - `macbuild:~/hakios-build/miremote/Info.plist:31`: **`NSAllowsArbitraryLoads = true`**, permitting cleartext `http://` globally (including `onImportURL` at `MiRemoteOnlineCustom.m:920-933`), even though Flipper-IRDB GitHub API and jsDelivr CDN fallback are strictly `https://`.
  - **Note (PASS):** `MiRemoteOnlineCustom.m` has RFC 3986 path encoding (`MROCEncodeIRDBPath`), HTTP 2xx checks, jsDelivr CDN fallback (CGNAT 403 safe), Latin-1 `.ir` decoding fallback, and `NECext` 16-bit preservation via `VAYU_IR_PROTO_NEC32`.
  - **Fix:** Add `vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1` to `i27-f46` daily (or test single-var probe), tighten ATS (`NSAllowsArbitraryLoads = false`, enforce `https://` in `onImportURL`), and update the hint string.

- **[P1] Audio routing / codec verification gaps (`i16-f45`, `i27-f45`, `mac13-f45`)**
  - **Evidence:**
    - `i16_f45_5140.log`: `vayu-audio: vayu_call_route=1: a call starts on the earpiece and follows CommCenter's audio path (receiver = downlink -1, speaker = downlink -1; -1: not set)`. Verify live earpiece vs speaker switch during a real `q6voice` `CONVERSATION` call and check outdoor earpiece loudness (`EAR_DVC_TOP=52` / `-18 dB` default `vayu_audio_ear_dvc=46`).
    - `i27_f45_5140.log`: logs `vayu-audio: mic: vayu_mic=1: /dev/hakios-mic will be made once vayu_jack>=2 has the codec up`, with no `vayu-jack` bring-up line visible in the top log window — verify `vayu_jack=2|3` actually creates `/dev/hakios-mic` on `i27-f45`.
    - `mac13-f45`: `f44_06_mac13_audio` **is** applied in `mac-f12/tree/bsd/dev/vayu_audio.c` (`macos_audio_f44=1`) and `f45-work/f10-mac-ul-f45/userland/src/HakiosAudioPlugin.c` (`63 611 B` vs base `61 825 B`). Confirm the `mac13-f46` packer stages `f10-mac-ul-f45`'s plugin rather than stale `f10-mac`.

- **[P1] `i27-f45` App Store (`sapd=2`) spawn unconfirmed in probe log**
  - **Evidence:** `i27-f45` cmdline sets `sapd=2 sapd_buy=1 appleid_compat=1`, yet `i27_f45_5140.log` contains zero `sapd` / `Action sapd:` / `appstored` confirmation lines.
  - **Fix:** Inspect `/private/var/tmp/sapd.log` and confirm `vayu-preboot: Action sapd: spawned ...` on the next `i27` probe. (Sileo + `libhakios.ruca.dylib` is safe under `mode=2`: foreign repos bypass RUCA completely.)

- **[P2] PM8150B Haptics amplitude & `ILIM_CFG` readback (`i16-f45` & `i27-f45`)**
  - **Evidence:** Both `i16_f45_5140.log` and `i27_f45_5140.log` show `VMAX_CFG 0x51 = 0x22 (1972 mV; vendor's 2800 mV is code 0x30)` and `2: ILIM_CFG 0x52 <- 0x02 (was 0x01), reads 0x00` (non-fatal configuration register mismatch).
  - **Fix:** Leave PMIC safe by default; if Vlad requests stronger haptics later, evaluate vendor `VMAX_CFG` behind an opt-in boot-arg after thermal/HW review.

- **[P2] `MiRemote` version metadata**
  - **Evidence:** `macbuild:~/hakios-build/miremote/Info.plist:28` still reports `CFBundleVersion = 28` while `MiRemoteOnlineCustom.m:758,782` reports `2.8` / `2.9`. Bump cleanly to `29` / `2.9.0` for `f46`.

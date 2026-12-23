# F47-08 — macOS 13.4 Polish: Stop `ControlCenter` 5.65 s Loop, Add Real EXIF + Wider AWB, Add CMIO BT.601 Colorimetry, and Audit `mac13` AirDrop/AWDL

**Deliverables directory:** [`/home/vlad/brawl2/f47-work/f47_08_mac13_cc_exif_airdrop/`](file:///home/vlad/brawl2/f47-work/f47_08_mac13_cc_exif_airdrop/)
- [`vayu_mac13_f47_polish_logic.h`](file:///home/vlad/brawl2/f47-work/f47_08_mac13_cc_exif_airdrop/vayu_mac13_f47_polish_logic.h) — Pure freestanding C11/C++17 header (boot-arg gate, slot guard, ControlCenter plist guard, Q8.8 AWB clamp, standards-compliant JPEG `APP1` EXIF 2.31 writer, CMIO `'420v'` BT.601 colorimetry gate)
- [`apply_f47_08_mac13_polish.py`](file:///home/vlad/brawl2/f47-work/f47_08_mac13_cc_exif_airdrop/apply_f47_08_mac13_polish.py) — 2-pass idempotent, brace/AST/`plistlib`-checked patcher (`--check` 100% read-only)
- [`test_f47_08.c`](file:///home/vlad/brawl2/f47-work/f47_08_mac13_cc_exif_airdrop/test_f47_08.c) — GCC + Clang ASan+UBSan unit & end-to-end test suite (`79/79` standalone, `88/88` E2E with patched camera sources)
- [`REPORT.md`](file:///home/vlad/brawl2/f47-work/f47_08_mac13_cc_exif_airdrop/REPORT.md) — This report

**Compliance:** 100% read-only against all live `build` / `gunwest` trees (all patcher & cross-compile tests ran in ephemeral `/tmp/f47_08_*` dirs cleaned on exit via `trap`), zero phone/adb/fastboot commands, zero Codex calls, zero external controller code, zero secrets. All runtime behavior changes are strictly opt-in behind **`macos_f47_polish=1`** (default `0`). Slot headroom strictly `< 16,383 × 4K` blocks (`sda35@3686399` untouched).

---

## 1. Live Forensic Audit of `mac13_f46_5140.log`

**Source inspected (read-only):** `gunwest:/home/gun/vayu-claude/part4/f46-probe/mac13-f46-run/mac13_f46_5140.log` (`8.3 MiB`, `59,854` lines) and `mac13_f46_rear_flash.jpg` (`93,620 B`).

### 1.1 `ControlCenter` 5.65 s Restart Storm — **STILL ACTIVE in `mac13-f46`**
- **PID count & cadence:** **`17` unique PIDs** (`188, 306, 312, 325, 327, 351, 353, 369, 382, 384, 397, 399, 412, 414, 427, 448, 472`), **`2,562`** log lines mentioning `com.apple.controlcenter`, **`40`** `exitStatus=0` records.
  - `PID 188` booted at `17:37:03.993` (`L12241`) and exited cleanly (`exitStatus=0`) at `17:37:17.588` (`L20796`, `L20818–L20837`).
  - Once `loginwindow[57]` finished TAL startup (`L30595–L30599`: `17:38:03.721 ... continueLoginAfterPersist`), `ControlCenter` entered a deterministic **`5.65 s`** restart loop (`17:38:03.8` → `17:39:29.5`, `16` consecutive spawns):
    - `PID 306`: `17:38:03.86` → `17:38:09.51` (`5.65 s`)
    - `PID 312`: `17:38:09.68` → `17:38:15.19` (`5.51 s`)
    - `PID 325`: `17:38:15.35` → `17:38:20.86` (`5.51 s`)
    - `PID 327..448`: identical `5.4–5.7 s` lifetime, respawned in **15–16 ms** by `xpcproxy`!
- **Exact trigger sequence right before EVERY `ControlCenter` exit (verified on PIDs `188`, `306`, `312`, `397`):**
  1. `t + 0.08 s`: `ControlCenter[312:2169] [client] No error handler for XPC error: Connection invalid` (`L33084`) followed by a **5.0 s startup stall** (`17:38:09.683` → `17:38:14.702`).
  2. `t + 5.08..5.50 s` (`0.42 s` module init burst):
     - **`344×` `NSCocoaErrorDomain Code=4099`** against MachServices absent from `macos_profile=aqua-final`:
       - `com.apple.backlightd` (`98×`, `6×`/launch) → **`16×` `[display] [1] get brightness failed`** & **`16×` `[display] [1] get preset brightness lock failed`** (`L34187–L34192`, `L49651–L49659`)
       - `com.apple.sociallayerd` (`64×`, `4×`/launch, `L33349–L33367`)
       - `com.apple.MobileTimer.timerserver` (`32×`, `2×`/launch, `L34071–L34074`)
       - `com.apple.usernotifications.usernotificationservice` (`16×`, `L33255`)
       - `com.apple.replaykit.sharingsession` (`16×`, `L33347`)
       - `VoiceShortcut` (`32×`, `L33248–L33249`, `L34176`)
     - **`16×` `[DisplayMode] -[MPDisplay bucketizeDisplayModes] -- Failed to find enough (0 of 4) valid modes.`** (`L33507`, on rotated `1080×2400` / `540×1200@2x` panel).
     - **`16×` `[sound] AudioController: spatial audio update: ...`** (`L34199`, `L49663`).
     - `WindowManager[186]`: `Connection activated | (397) Control Center` → `Resetting terminated windows for com.apple.controlcenter` (`L49629–L49631`).
     - `WindowServer[40]`: **`86×` `CGLayerKit called back with no connection`** (`L49679`, `L49699`, `L49706`, `L49708`).
     - `distnoted[152]`: **`12×` `register name: com.apple.nsquiet_safe_quit_give_reason object: com.apple.controlcenter`** (`L49680`, AppKit sudden/automatic termination handshake).
     - **`8–12 ms` later:** `WindowManager[186] Connection invalidated | (397) Control Center` (`L49696`), `diskarbitrationd: removed session` (`L49697`), `launchservicesd[42] DEATH: Received pid death ... exitStatus=0` (`L49723–L49726`).
     - **`15–16 ms` after death:** `xpcproxy(399)` immediately spawns the next `ControlCenter` (`L49719`)!
- **Why `launchd` amplifies a single clean exit into an infinite 5.65 s storm:**
  Stock `com.apple.controlcenter.plist` (`aqua-p2c` / `data-aq29.hfsx`, `1,256 B`) specifies:
  - `<key>ThrottleInterval</key><integer>1</integer>` — since `ControlCenter` lives `5.5 s > 1 s`, `launchd` **never throttles** respawns!
  - `<key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>` + `<key>LaunchEvents</key>` (`com.apple.GameController.events.controllers-changed`) + on-demand `MachServices` (`com.apple.controlcenter`, `com.apple.controlcenter.show.toggles`, airplay notifications).
- **Menu bar & Dock verification:** `SystemUIServer` (`10` log lines), `Dock` (`20` lines), and `Finder` (`100` lines) are completely independent LaunchAgents and ran stably throughout `mac13-f46`.

### 1.2 `registerassistantservice` `CLIENT_NOT_SANDBOXED` & CMIO DAL Status
- **`CMIO_DAL_PlugIn.cpp:260 Error: 1852797029` (`'nope'`):** **`0` hits** in `mac13_f46_5140.log` (down from **`153`** in `mac13-f45` — F46-11 completely fixed it!).
- **`CLIENT_NOT_SANDBOXED` (`com.apple.cmio.registerassistantservice[63]`):** **`240` hits** (`L4815..L59782`). Because `registerassistantservice` runs unsandboxed (`uid=0, sandboxed=0`), each `ControlCenter` spawn queries ~15 `videoeffects/com-apple-controlcenter/*` preference keys, generating `~15 × 16 = ~240` `CLIENT_NOT_SANDBOXED` errors. Stopping the `ControlCenter` 5.65 s restart storm eliminates **`~94%`** of this log storm immediately (leaving only the initial boot-time `AirPlayXPCHelper[54]` check).

### 1.3 `mac13_f46_rear_flash.jpg` Binary Inspection
- Size: `93,620 B`, magic `FF D8 FF E0` (`JFIF 1.01`), markers: `APP0` (`16 B`), `DQT`×2 (`67 B`), `SOF0` (`960×540`), `DHT`×4, `SOS` at offset `609`.
- **Zero `APP1` (`0xFFE1`) EXIF segment** — macOS Preview/Photos/ImageIO see no camera Make, Model, Orientation, Flash status, or capture DateTime.

### 1.4 `vayu_wifi_persist=1`, `awdl0`, `sharingd`, `rapportd`, `mDNSResponder`, `vayu-bt`
- **`vayu_wifi_persist=1`:** **ACTIVE & VERIFIED** (`L1427`: `vayu-modem: vayu_wifi_persist=1 vayu_modem_keep=0 vayu_modem_fw_wait=30 (eff=30 s)`, `L17210`: persistent GLINK/QRTR). The 1-hour Wi-Fi/AWDL kill switch is resolved.
- **`awdl0`:** Attached & armed (`L24078`, `L25467–L25485`: MTU `1484`, MAC `02:50:49:58:45:4e`, **`social ch 6` (`2437 MHz`)**, `iokit=ok`, `airdrop_hb=on`, period `220 ms`, SMMU `awdl mgmt` `4/4` pages identity-mapped in context `6`, `configd[34]` attached `IEEE80211 / airport`).
- **`mDNSResponder[148]`:** Running & healthy; receives `awdl0` `KEV_NETWORK_CLASS` attach event (`L25469`).
- **`sharingd`:** **`0` lines** (LaunchAgent absent from `aqua-final`!).
- **`rapportd`:** **`0` lines** (LaunchAgent absent from `aqua-final`!).
- **`bluetoothd` & `vayu-bt` (`0xfce9` / `0xfd48` / `adv_bridge`):**
  - F46-11 fixed the `libbt_mac_kc.dylib` dyld crash (`HakiOS bt_kc f46: loaded`, `lazy SecKeychainSetUserInteractionAllowed(false) rc=0`, `'BluT'` heartbeat `#1` sent `23×`, **`Missed heart beat: 0`**).
  - `vayu_bt_adv_bridge=1` (`L71`), `vayu_bt_randaddr=1` (`L80`), `vayu_bt_lelegacy=1` (`L79`), `vayu_bt_vsc=2` (`L76`) are all armed at boot.
  - **CRITICAL NEW FINDING (`mac13_f46_5140.log:19326-19350`):** `bluetoothd` STILL restarted **`16` times** (`PIDs 53, 201, 218, 238, 262, 275, 288, 311, 326, 352, 368, 383, 398, 413, 428, 471`) — every `~10 s` — due to **`HCI 0x200c` (`LE Set Scan Enable`) returning real WCN3990 status `0x12` (`Invalid HCI Command Parameters`)**:
    ```
    L19326: vayu-bt: lelegacy: controller CC 0x200c status 0x12 (real)
    L19328: vayu-bt: h4 < evt 0x0e len 4: 04 0e 04 01 0c 20 12 for 0x200c status 0x12
    L19329: bluetoothd[218:1491] [Stack.LE] Reset scan in LE_Scan: STATUS 718 for location 3 (status=65535)
    L19349: bluetoothd[218:1493] [Server.LE.Scan] Scan stopped improperly with result 718 -- restart
    L19350: bluetoothd[218:1493] [Stack.UNKNOWN] Bluetooth error - restarting { build=release, reason=718, context="" }
    ```
  - **Runtime `0xfce9` / `0xfd48` / `0x200a` TX count:** **`0` runtime commands** (`2` boot-banner hits for `0xfce9`, `1` for `0xfd48`, `1` for `0x200a`). Because `sharingd` & `rapportd` never started and `bluetoothd` restarted every `10 s` on `0x200c` status `0x12`, no AirDrop BLE Continuity advertisements were emitted.

---

## 2. Exact Fixes Implemented (`macos_f47_polish=1`, Default `0`)

### Fix 1: Stop `ControlCenter` 5.65 s Restart Storm (`macos_root.h` + `pack_mac13_f46.py` + `vayu_mac13_f47_polish_logic.h`)
- Adds `macos_f47_polish_overlay()` in `src/macos_root.h` (invoked right before `macos_subsystem_jobs()`, zero mounts when `macos_f47_polish=0`).
- Uses the proven `mount("bindfs", MACOS_AT "/System/Library/LaunchAgents", MNT_RDONLY | MNT_UNION, src)` overlay pattern (identical to `macos_bt_jobs()` and `macos_safari_jobs()`) to shadow **only** `com.apple.controlcenter.plist`:
  - **`macos_f47_polish=1` (recommended):**
    - Raises `ThrottleInterval` from `1` → **`300` seconds** (far exceeding `ControlCenter`'s `5.5 s` init time, breaking immediate respawn).
    - Removes `<key>KeepAlive</key>` (stops automatic respawn on `exitStatus=0`) and removes `<key>LaunchEvents</key>` (`GameController`).
    - Switches `Program` to `ProgramArguments` passing `-NSDisableAutomaticTermination YES` and `-ApplePersistenceIgnoreState YES` (disables AppKit `nsquiet_safe_quit_give_reason` auto-termination).
    - Preserves `MachServices` (`com.apple.controlcenter`, `com.apple.controlcenter.show.toggles`, airplay notifications) so explicit user invocation still works.
  - **`macos_f47_polish=2` (optional strict silence / headless bench):** mounts `f47-polish-off/LaunchAgents/com.apple.controlcenter.plist` with `<key>Disabled</key><true/>`.
  - **`SystemUIServer` (menu bar) and `Dock` are 100% untouched** (enforced by `vayu_f47_cc_validate_plist()`).
- **Expected impact:** Cuts `ControlCenter` launches from `17` / `95 s` to `<= 1` / `300 s`, eliminating `~94%` of `Code=4099` (`344×`) and `CLIENT_NOT_SANDBOXED` (`240×`) log storms.

### Fix 2: Real `APP1` EXIF 2.31 Header + Wider `[0.5, 3.0]` AWB Clamp (`mac13_jpeg_enc.h` + `mac13_cam_photo.c`)
- **`vayu_mac13_f47_polish_logic.h` (`vayu_f47_build_exif_app1`):** Freestanding big-endian TIFF (`"MM\0*"`) EXIF 2.31 builder writing a standards-compliant `0xFF 0xE1` `APP1` segment with strictly ascending tags:
  - **IFD0 (5 tags):** `0x010F Make` (`"POCO"` default, or `"Apple"` via `--exif-make Apple`), `0x0110 Model` (`"vayu HakiOS"`), `0x0112 Orientation` (`1` = normal upright), `0x0132 DateTime` (`"YYYY:MM:DD HH:MM:SS"` UTC), `0x8769 ExifIFDPointer`.
  - **Exif SubIFD (4 tags):** `0x9000 ExifVersion` (`"0231"`), `0x9003 DateTimeOriginal`, `0x9209 Flash` (`0x0009` = Fired/Compulsory when torch fired; `0x0010` = Off/Compulsory Suppression when off), `0xA001 ColorSpace` (`1` = sRGB).
  - Handles both inline (`<= 4 B` with NUL) and out-of-line 2-byte aligned TIFF ASCII strings strictly per TIFF 6.0 §2.2.
- **`mac13_jpeg_enc.h`:** Adds `mac13_write_jpeg_exif(...)` emitting `APP1` right after `APP0` when `exif != NULL`; keeps `mac13_write_jpeg(...)` 100% ABI-compatible.
- **`mac13_cam_photo.c`:**
  - Widens Q8.8 fixed-point AWB gain clamp from `[192, 512]` (`[0.75x, 2.0x]`) to **`[128, 768]` (`[0.50x, 3.00x]`)** via `vayu_f47_awb_compute_gain_q8()`.
  - Reads `macos_f47_polish=1` from `kern.bootargs` on macOS (default `0` preserves exact F45/F46 behavior); adds CLI overrides `--exif`, `--no-exif`, `--exif-make <STR>`, `--awb-wide`, `--awb-legacy`.
  - Uses zero-truncation digit formatter `mac13_f47_format_utc_datetime()` (clean under GCC 11 `-O2 -Werror=format-truncation`) and sets `flash_fired = (torch_was_set && torch_level > 0u)`.

### Fix 3: Explicit BT.601 / Rec.709 Colorimetry on CMIO DAL `'420v'` Frames (`vayu_mac_cmio_bridge.c`)
- Stores `plug->f47_polish = vayu_f47_polish_enabled(bootargs)` in `vayu_cmio_init_with_id()`.
- When `vayu_f47_cmio_needs_bt601_attachments(pix_fmt, plug->f47_polish)` is true (`macos_f47_polish=1` AND `pix_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange`):
  1. Attaches `kCVImageBufferColorPrimaries_ITU_R_709_2`, `kCVImageBufferTransferFunction_ITU_R_709_2`, and `kCVImageBufferYCbCrMatrix_ITU_R_601_4` via `CVBufferSetAttachment(..., kCVAttachmentMode_ShouldPropagate)` to every `'420v'` `CVPixelBuffer` **before** `CMVideoFormatDescriptionCreateForImageBuffer()`.
  2. Attaches matching `kCMFormatDescriptionExtension_{ColorPrimaries,TransferFunction,YCbCrMatrix}` extensions to the cached `'420v'` `CMVideoFormatDescriptionRef` in `vayu_cmio_ensure_formats()` so Photo Booth / FaceTime / QuickTime / AVFoundation see exact BT.601 video-range YCbCr + Rec.709 colorimetry.
  3. Widens `vayu_cmio_measure_awb()` to `[0.5x, 3.0x]` when `macos_f47_polish=1` (leaving `'32BGRA'` untouched by YCbCr attachments).

---

## 3. `mac13` AirDrop Readiness Audit & Coordination (`F47-02` / `F47-03`)

| Layer | Component | Live State in `mac13-f46` | Blocker / Fix Needed for `mac13-f47` AirDrop | Owner |
|---|---|---|---|---|
| **Kernel Wi-Fi Persist** | `bsd/dev/vayu_modem.c` (`vayu_wifi_persist=1`) | **READY** (`L1427`, `L17210`: persistent GLINK/QRTR) | None — 1 h kill switch is gone | Done (F46-04) |
| **Kernel AWDL 5 GHz** | `bsd/dev/vayu_wifi_awdl.c` (`awdl0`) | **PARTIAL** (`L25467–L25485`: `awdl0` attached, MTU 1484, `airdrop_hb=on`, SMMU ok, **hardcoded 2.4 GHz social ch `6`**) | Real Apple iPhone/Mac AirDrop requires **5 GHz social ch `44` (`5220 MHz`) / `149` (`5745 MHz`)** in AWDL channel sequence + real PSF/MIF TX on 5 GHz | **F47-03** (kernel) |
| **Kernel BLE Adv + Scan** | `bsd/dev/vayu_bt.c` (`vayu_bt_adv_bridge.h`) | **BLOCKED**: `vayu_bt_adv_bridge=1` armed (`L71`), `bt_kc` + `'BluT'` heartbeat fixed, **BUT** `0x200c` (`LE Set Scan Enable`) returns real WCN3990 status **`0x12`** → `bluetoothd` restarts every `10 s` (`reason=718`, `16` PIDs, `L19326–L19350`); `0xfce9` runtime TX = `0`; unrecognized `0xfce9` sub-opcodes fall through to `vayu_bt_ble_fix` (`0x01` error) | 1) Handle idempotent `0x200c` scan-enable state (or mask redundant enable returning `0x12`) in `vayu_bt.c` so `bluetoothd` stops restarting every 10 s (`reason=718`). 2) Complete `0xfce9` → `0x2005/0x2006/0x2008/0x200a` translation & Apple Continuity (`0x004C` AirDrop type `0x05`) BLE TX | **F47-02** (kernel) |
| **macOS Bluetooth Daemon** | `com.apple.bluetoothd.plist` + `libbt_mac_kc.dylib` | **READY** (once `0x200c` `0x12` fixed): `com.apple.bluetoothd.plist` already publishes **`com.apple.wirelessproxd`** MachService natively on macOS 13.4! | No separate `wirelessproxd` plist needed on macOS 13.4; keep `macos_bt_dt=1 macos_bt_hci=2 macos_bt_kc=1` | Done (F46-11) |
| **macOS Bonjour** | `mDNSResponder[148]` | **READY** (`L25469`: sees `awdl0` attach) | Ready for `_airdrop._tcp.local.` over `awdl0` once `sharingd` runs | Ready |
| **macOS AirDrop Userland Agents** | `com.apple.sharingd.plist` & `com.apple.rapportd.plist` | **MISSING (`0` lines each!)**: omitted from `macos_profile=aqua-final` (`LaunchAgents` & `LaunchDaemons`). Note: on macOS 13.4 Ventura these are **Aqua LaunchAgents** (`/System/Library/LaunchAgents/`), NOT iOS `UserName=mobile` LaunchDaemons! | Extract stock macOS 13.4 `/System/Library/LaunchAgents/com.apple.sharingd.plist` (`/usr/libexec/sharingd`, `LimitLoadToSessionType=[Aqua]`) and `/System/Library/LaunchAgents/com.apple.rapportd.plist` (`/usr/libexec/rapportd`, `com.apple.CompanionLink`, `LimitLoadToSessionType=[Aqua]`) into `share/macos-jobs/airdrop/LaunchAgents/`. **`macos_f47_polish_overlay()` in `macos_root.h` ALREADY includes the opt-in union-mount hook** gated on `macos_f47_polish=1 && vayu_mac_airdrop=1`! | **F47-08** (hook ready) + macOS 13.4 stock plists at pack time |

---

## 4. Verification Results & Slot Size Budget

All tests ran in ephemeral `/tmp/f47_08_*` directories on `build` (cleaned automatically on exit; live trees 100% untouched):

| Verification Gate | Command / Target | Result |
|---|---|---|
| **Patcher Dry-Run (`--check`)** | `apply_f47_08_mac13_polish.py --check` on `/tmp` copies of live F46 `macos_root.h`, `mac13_jpeg_enc.h`, `mac13_cam_photo.c`, `vayu_mac_cmio_bridge.c`, `pack_mac13_f46.py` | **PASS** (`total_applied=25, total_already=0`) |
| **2-Pass Idempotency** | Pass 1 apply → Pass 2 apply | **PASS** (Pass 1: `25/0`, Pass 2: `total_applied=0, total_already=25`, `delta=+0 B`) |
| **F45 Backwards-Compat Patch** | `apply_f47_08_mac13_polish.py` on F45 `vayu_mac_cmio_bridge.c` | **PASS** (`applied=7, already=0`) |
| **Python AST + `py_compile` + `plistlib`** | Patched `pack_mac13_f46.py` + emitted `f47-polish` (`1,150 B`) & `f47-polish-off` (`701 B`) plists | **PASS** (`ThrottleInterval=300`, no `KeepAlive`, no `LaunchEvents`) |
| **GCC 11.4.0 ASan+UBSan Standalone** | `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` (`test_f47_08.c`) | **PASS: `79/79` checks** |
| **Clang 14.0.0 ASan+UBSan Standalone** | `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` (`setarch x86_64 -R`) | **PASS: `79/79` checks** |
| **GCC & Clang ASan+UBSan E2E** | `test_f47_08.c -DF47_08_WITH_PATCHED_CAM` (real JPEG+EXIF write/parse, 2.5× AWB lift vs 2.0× clamp, CMIO NV12) | **PASS: `88/88` checks (both GCC & Clang)** |
| **CLI Binary Compile (`-O2 -Werror`)** | Patched `mac13_cam_photo.c` standalone binary (GCC 11 + Clang 14) | **PASS (0 warnings)** |
| **C++17 Freestanding Header Check** | `g++ -std=c++17 -Wall -Wextra -Werror -Wpedantic` on `vayu_mac13_f47_polish_logic.h` | **PASS (0 warnings)** |
| **macOS 13.4 arm64 Cross-Syntax (`MacOSX13.3.sdk`)** | `init.c` (+ patched `macos_root.h` + `libmini`), `mac13_cam_photo.c`, `vayu_mac_cmio_bridge.c` (`-Wall -Wextra -Werror`) | **PASS (all 3 targets, 0 errors)** |

### Slot Size Budget (`sda35@3686399` Safety)
- Live `hkboot-macos-f46.slot`: `61,681,664 B` = **`15,059` 4K blocks** (`1` header + `15,058` payload, last LBA `3685074 < 3686399`; **`1,324` 4K blocks / `5.17 MiB` free**).
- F47-08 delta: `~1.85 KB` plists + `~2 KB` compiled code (`< 1` 4K block uncompressed, `~0.7 KB` zlib in `resident` APFS).
- Projected `hkboot-macos-f47.slot`: **`~15,060 / 16,383` 4K blocks** (`1,323` blocks free; `sda35@3686399` completely safe).

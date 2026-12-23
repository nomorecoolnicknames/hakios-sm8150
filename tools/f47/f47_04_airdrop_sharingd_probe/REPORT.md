# Track F47-04: AirDrop Part 3 — Complete `sharingd`/`rapportd` `idswake` Overlay + Native Cross-OS `vayu_airdrop_probe` CLI

All deliverables live strictly in `/home/vlad/brawl2/f47-work/f47_04_airdrop_sharingd_probe/`. Live `build`, `macbuild`, and `gunwest` trees were inspected 100% read-only; all compilation, patching, and ramdisk-audit tests ran in ephemeral `/tmp` directories cleaned on exit. Zero phone/adb/fastboot commands were run; zero secrets (Apple IDs, emails, hashes, Wi-Fi passwords/PMKs, or raw MACs) appear in code, tests, or logs.

---

## 1. Root-Cause Audit: Why `sharingd` Still Got `EPERM (error=1)` on 3 `idswake` MachServices

### 1.1 Live Evidence (`i16_f46_airdrop_live2_5140.log`)
In today's live `i16-f46` probe log (`gunwest:/home/gun/vayu-claude/part4/f46-probe/i16-f46-airdrop-live2/i16_f46_airdrop_live2_5140.log`), `init.c` mounted `/redwood/etc/airdrop-ld-f38` (`432 copied, 4 patched`), giving `sharingd` ownership of `com.apple.private.alloy.nearby-idswake` (which succeeded for `sharingd[99]` and expectedly returned `EPERM` for `rapportd[131]`). However, `sharingd[99]` STILL failed listener activation on **3 other `idswake` endpoints**:

| Timestamp | Endpoint | Requestor | launchd Error | "already registered by owner" line? |
|---|---|---|---|---|
| `03:01:28.234` | `com.apple.private.alloy.nearby-idswake` | `rapportd[131]` | `error = 1: Operation not permitted` | Yes (`owner: com.apple.sharingd` — expected) |
| `03:01:29.461` | `com.apple.private.alloy.continuity.encryption-idswake` | `sharingd[99]` | `error = 1: Operation not permitted` | **No** |
| `03:01:30.166` | `com.apple.private.alloy.sharing.paireddevice-idswake` | `sharingd[99]` | `error = 1: Operation not permitted` | **No** |
| `03:01:30.178` | `com.apple.private.alloy.continuity.tethering-idswake` | `sharingd[99]` | `error = 1: Operation not permitted` | **No** |

### 1.2 Full Plist Scan Findings (Stock iOS 16.5 + Live `triboot-f46` Ramdisk)
We scanned every plist across:
1. Stock iOS 16.5 `/System/Library/LaunchDaemons/*.plist`, `LaunchAgents`, `LaunchAngels`, `NanoLaunchDaemons`, and `/System/Library/xpc/launchd.plist` (`build:/mnt/forge/vlad/hakios/legacy/sysimage/rootfs/`).
2. All 432 plists in `/redwood/LaunchDaemons/` and `/redwood/etc/airdrop-ld-f38/` inside `build:/mnt/rb3/hakios-spill/f46-probe/triboot-f46-i16-daily-flash.img`.

**Exact findings:**
- **NO other daemon plist claims those 3 `idswake` services** — not `com.apple.identityservicesd.plist` (which has 0 `idswake` `MachServices`), not `com.apple.rapportd.plist` (which only claims `nearby-idswake` in stock), nor any other LaunchDaemon/Agent/Angel.
- **Root cause:** `com.apple.sharingd.plist` itself is **missing** all 3 entries in its `MachServices` dict!
  - Stock `com.apple.sharingd.plist` only declares 3 `idswake` keys (`continuity.auth-idswake`, `continuity.unlock-idswake`, `sharing.ranging-idswake`).
  - Ramdisk `/redwood/LaunchDaemons/com.apple.sharingd.plist` added 2 more (`continuity.activity-idswake`, `continuity.auth.classa-idswake`).
  - F38 `/redwood/etc/airdrop-ld-f38/com.apple.sharingd.plist` added only `nearby-idswake`.
  - When `sharingd` calls `xpc_connection_create_mach_service(..., LISTENER)` for any `idswake` MachService not declared in its LaunchDaemon `MachServices` dict (and without `/System/Library/xpc/launchd.plist` + dynamic IDS registration), `launchd` rejects activation with `EPERM (error=1)`.
- **Secondary `init.c` gap fixed:** Previously `init.c:airdrop_daemons_prepare()` skipped its runtime C plist sanitizer completely whenever `/redwood/etc/airdrop-ld-f38` existed (`if (patched <= 0)`), and its fallback only ensured `nearby-idswake` on `sharingd.plist`. With our F47-04 patch, `init.c` **always** runs the idempotent freestanding C11 sanitizer over `overlay/com.apple.sharingd.plist`, `overlay/com.apple.rapportd.plist`, and `overlay/com.apple.mDNSResponder.plist` after copying `ov_src` — so both updated and legacy `airdrop-ld-f38` overlays (or fallback mode without `ov_src`) guarantee all 4 `idswake` MachServices on `sharingd` and zero conflicts on `rapportd`. Strictly gated behind `vayu_sharingd_fix=1` / `vayu_airdrop_f38=1` (default `0`).

---

## 2. Deliverables

| File | Purpose |
|---|---|
| `vayu_airdrop_f47_plist_logic.h` | Pure freestanding C11 XML plist MachServices conflict resolver (zero heap allocs, `libmini`-compatible). Rejects `bplist00` & malformed XML cleanly, skips XML comments, scopes edits strictly to root `<key>MachServices</key>`, expands self-closing `<dict/>` or missing `MachServices`, removes boolean or nested-`<dict>` conflicting entries, sanitizes `mDNSResponder.plist` (`KeepAlive=<true/>`, `EnablePressuredExit=<false/>`, `ThrottleInterval=2`, strips root `EnableTransactions` while preserving nested dicts), and provides `vayu_f47_plist_audit_pair()`. |
| `apply_f47_04_sharingd_overlay.py` | 2-pass idempotent patcher for: (1) `i16-f12/ul/userland/src/{vayu_airdrop_plist.h,init.c}` + installing `vayu_airdrop_f47_plist_logic.h`; (2) generating/updating XML overlay plists in `etc/airdrop-ld-f38` (`com.apple.sharingd.plist`, `com.apple.rapportd.plist`, `com.apple.mDNSResponder.plist`); (3) `--audit-dir` merged 432-daemon conflict audit asserting 4/4 `sharingd` ownership and 0 conflicts. |
| `vayu_airdrop_probe.c` | Native cross-OS Darwin C11 CLI linking ONLY `libSystem.B.dylib` (`<dns_sd.h>`, `<ifaddrs.h>`, `<sys/sysctl.h>`, `<net/if.h>`) and `CoreFoundation.framework`. Prints `kern.awdl_ctl` & `kern.vayu_wifi_sta`, inspects `en0` (IPv4/IPv6/flags/MTU) and `awdl0` (KAME-scope-cleaned `fe80::`/flags/MTU; skips `AF_LINK` so raw MACs are never dumped), reads `com.apple.sharingd` `DiscoverableMode` through a strict privacy allowlist (`Everyone` / `Contacts Only` / `Off` / `<unset>` / `<other-redacted>`), supports opt-in `--set-everyone` (strictly read-only by default), and runs real `DNSServiceBrowse` with `kDNSServiceFlagsIncludeP2P` (`0x20000`) on `_airdrop._tcp.` (+ optional `--companion` `_companion-link._tcp.`, `--airplay` `_airplay._tcp.`, `--all`, `--iface`, `--timeout N`, `--no-browse`), reporting per-interface (`awdl0` vs `en0`) ADD/RMV counts and machine-parseable `SUMMARY:`. |
| `build_f47_04_probe.sh` | Automated multi-OS builder & strict verification gate for `i16` (`arm64`), `i27` (`arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics`), and `mac13` (`arm64`). Enforces Mach-O arch, `LC_BUILD_VERSION` platform (`IOS` vs `MACOS`), `LC_CODE_SIGNATURE`, dylibs allowlist (`libSystem.B.dylib` + `CoreFoundation`), and `llvm-objdump --macho -d --section=__TEXT,__text` (plus `otool -tV` + `codesign --verify --strict` on Darwin) `pac_ret=0 pac_call=0`. |
| `test_f47_04.c` | Host C11 unit tests (58 checks) covering `vayu_airdrop_f47_plist_logic.h` and `vayu_airdrop_probe.c` portable helpers under both GCC and Clang with `-fsanitize=address,undefined`. |

---

## 3. Verification Matrix (All Ephemeral `/tmp`, Zero Live Mutations)

| Test | Host / Toolchain | Result |
|---|---|---|
| `test_f47_04.c` (GCC ASan+UBSan) | `build`: `gcc -std=c11 -Wall -Wextra -Werror -pedantic -O2 -fsanitize=address,undefined` | **PASS** (`58 checks, 0 failures`) |
| `test_f47_04.c` (Clang ASan+UBSan) | `build`: `clang -std=c11 -Wall -Wextra -Werror -pedantic -O2 -fsanitize=address,undefined` | **PASS** (`58 checks, 0 failures`) |
| 2-pass `src/` patcher on copy of `i16-f12/ul/userland/src` | `build`: `apply_f47_04_sharingd_overlay.py --src-dir` | **PASS** (Pass 1: `changes=3`, Pass 2: `changes=0`, `sha256sum -c` 3/3 OK) |
| Patched `init.c` freestanding compile | `build`: `xnu-clang -arch arm64 -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -Wall -Wextra` | **PASS** (`init.o` = 181,816 B, `MH_MAGIC_64 ARM64 ALL OBJECT`, 0 errors) |
| 2-pass overlay patch + 432-daemon merged audit on `triboot-f46-i16-daily-flash.img` copy | `build`: `apply_f47_04_sharingd_overlay.py --overlay-dir ... --launchdaemons-dir ... --audit-dir ...` | **PASS** (`sharingd.plist` 2597 B -> 2826 B; 4/4 `idswake` owned solely by `com.apple.sharingd`, `audit_errors=0`; Pass 2: `changes=0`, `sha256sum -c` 4/4 OK) |
| `vayu_airdrop_probe.i16` build & gate | `build`: `clang -target arm64-apple-ios16.5` + `iPhoneOS16.5.sdk` | **PASS** (69,411 B, `ARM64 ALL`, `platform ios` `sdk/minos 16.5`, `LC_CODE_SIGNATURE`, `text_pac_ret=0`, `text_pac_call=0`, full binary PAC=0) |
| `vayu_airdrop_probe.mac13` build & gate | `build`: `clang -target arm64-apple-macos13.3` + `MacOSX13.3.sdk` | **PASS** (52,901 B, `ARM64 ALL`, `platform macos` `sdk/minos 13.3`, `LC_CODE_SIGNATURE`, `text_pac_ret=0`, `text_pac_call=0`, full binary PAC=0) |
| `vayu_airdrop_probe.i27` build & gate | `macbuild`: `xcrun --sdk iphoneos clang -arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics -miphoneos-version-min=16.5` | **PASS** (52,624 B, `ARM64 E PAC00`, `platform ios` `minos 16.5`, `codesign --verify --strict` PASS, `llvm-objdump --macho -d --section=__TEXT,__text` & `otool -tV` `pac_ret=0 pac_call=0`; only linker-generated `__TEXT,__auth_stubs` contain `braa`, identical to all 9 F46-13 `arm64e pac0` binaries) |
| Native Darwin live smoke run (`--timeout 2`) | `macbuild`: `vayu_airdrop_probe.mac13 --timeout 2` | **PASS** (`en0` & `awdl0` `UP,RUNNING,BROADCAST,MULTICAST` `mtu=1500` `fe80=yes`, `CFPreferencesCopyAppValue` OK, `DNSServiceBrowse` `flags=IncludeP2P(0x20000)` `START OK` + clean `SUMMARY:` exit 0) |

---

## 4. Usage Reference for Integration

```bash
# 1. Patch i16 userland sources + overlay plists (2-pass idempotent):
python3 apply_f47_04_sharingd_overlay.py \
    --src-dir /path/to/i16-f12/ul/userland/src \
    --overlay-dir /path/to/tree/etc/airdrop-ld-f38 \
    --launchdaemons-dir /path/to/tree/LaunchDaemons \
    --audit-dir /path/to/tree/LaunchDaemons

# 2. Build cross-OS probe binaries:
# On build (Linux): produces vayu_airdrop_probe.i16 + vayu_airdrop_probe.mac13
bash build_f47_04_probe.sh --target all --out-dir /path/to/out
# On macbuild (Darwin): produces vayu_airdrop_probe.i27 (arm64e pac_ret=0 pac_call=0)
bash build_f47_04_probe.sh --target i27 --out-dir /path/to/out

# 3. Run on device (read-only by default):
/redwood/bin/vayu_airdrop_probe --timeout 10 --all
# Opt-in DiscoverableMode=Everyone (only when explicitly requested):
/redwood/bin/vayu_airdrop_probe --set-everyone --timeout 10
```

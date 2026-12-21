# Track F43-07 Report — iOS 27 Goodix GF3626 Touch ID (`SweetKeyStore.cpp` `kHK*` + `arm64e` Biometric Userland Port)

- **Target:** POCO X3 Pro (`vayu`, Qualcomm SM8150), iOS 27 (`24A446`, XNU-12377, `arm64e -fno-ptrauth-returns`)
- **Deliverables directory:** `/home/vlad/brawl2/f43-work/f43_07_i27_touchid/`
- **Constraints honored:** Zero live tree edits (`macbuild` and `build` read-only via SSH), zero Codex calls, zero DualSense/gamepad code, zero secrets, strictly opt-in behind `vayu_bio27=1` (default `0`), `sweetspeed&0x400000` contract 100% preserved.

---

## 1. Deliverables Summary

| Deliverable | Purpose | Verification |
|---|---|---|
| [`vayu_sweetkeystore_f43_logic.h`](file:///home/vlad/brawl2/f43-work/f43_07_i27_touchid/vayu_sweetkeystore_f43_logic.h) | Pure freestanding C11 / C++17 state machine for `SweetKeyStore` `kHK*` selectors (`0x100`/`0x101`/`0x102`/`0x103`), root UID gate, `BioUnlocked (7)` 15 s TTL & nil-passcode promotion, `0x208`/`0x210`/`0x204` wire lockout contract, F42-09 no-passcode & BFU precedence guards, HMAC-SHA256 verifier, DER SET encoder, and safe `vayu_bio27_hw=1` alias resolver. | Freestanding C11 (`-ffreestanding -Wall -Wextra -Werror`) PASS; C++17 (`-std=c++17 -Wall -Wextra -Werror`) PASS. |
| [`apply_f43_07_i27_sweetkeystore.py`](file:///home/vlad/brawl2/f43-work/f43_07_i27_touchid/apply_f43_07_i27_sweetkeystore.py) | Idempotent patcher for `SweetKeyStore.cpp`, `vayu_fp.c:2516`, `MiniAppleBiometric.cpp:169` (on `macbuild`), plus staged i27 `arm64e` userland sources (`vayu_biod.c`, `inject_bio.c`, `passcoded.m`). | Verified in-memory against **all 6 live files** (`macbuild` + `build`): Pass 1 applied cleanly, Pass 2 = `0` edits (byte-identical, brace-balanced). |
| [`build_f43_07_bio_arm64e.sh`](file:///home/vlad/brawl2/f43-work/f43_07_i27_touchid/build_f43_07_bio_arm64e.sh) | `macbuild` `iPhoneOS27.2.sdk` build & sign script producing `vayu_biod.f43.i27`, `libhakios.bio.f43.i27.dylib`, `passcoded.f43.i27` (`-arch arm64e -fno-ptrauth-returns`), plus `/private/bootstrap/` LaunchDaemon plists and automated `otool -tV` zero-PAC-return + entitlement verification. | `bash -n` PASS; `--dry-run` verified against `iPhoneOS27.2.sdk` (`IOKit.framework/Headers/IOKitLib.h` + `libMobileGestalt.tbd` confirmed present on `macbuild`). |
| [`vayu_biod_i27_entitlements.plist`](file:///home/vlad/brawl2/f43-work/f43_07_i27_touchid/vayu_biod_i27_entitlements.plist) | Ad-hoc Touch ID entitlements XML (`AppleBiometricServicesUserClient`, `com.apple.keystore.sik.access`, `com.apple.private.applemesa.allow`, `com.apple.private.MobileKeyBag.unlock`). | Python `plistlib` parse & key validation PASS. |
| [`test_f43_07.c`](file:///home/vlad/brawl2/f43-work/f43_07_i27_touchid/test_f43_07.c) | Host ASan + UBSan C11 test suite covering `vayu_bio27=0` invariance, non-root `EPERM` (`kIOReturnNotPrivileged`) rejection, F42-09 no-passcode & BFU override guards, root `kHKBioUnlock` -> `BioUnlocked (7)` -> nil-passcode promotion, 15 s TTL expiry, `0x208`/`0x210`/`0x204` lockout contract, DER SET encoding, and `vayu_bio27_hw=1` alias safety. | GCC 16.2.0 `-std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined`: **`87 PASS, 0 FAIL`**. |

---

## 2. Kernel Changes (`SweetKeyStore.cpp`, `vayu_fp.c`, `MiniAppleBiometric.cpp`)

### 2.1 `SweetKeyStore.cpp` (`macbuild:~/hakios-build/vayu-shared/iokit/Kernel/arm/SweetKeyStore.cpp`)
- **Strict opt-in invariance (`vayu_bio27=0` default):** When `vayu_bio27` is unset or `0`, `sweet_aks_bio27_config().bio27_enabled` is `false`; `externalMethod()` bypasses the entire F43-07 dispatch block and runs the 100% unmodified upstream `SweetKeyStore.cpp` code path.
- **Exact `MiniAppleKeyStore.cpp` `kHK*` selector ABI (when `vayu_bio27=1`):**
  - `kHKChangeSecret (0x100)`: Root-only (`kauth_cred_getuid(kauth_cred_get()) == 0`, else `kIOReturnNotPrivileged` `0xe00002c1`). Requires `vayu_passcode=1` (otherwise `kIOReturnUnsupported`, preserving no-passcode boots). Stores HMAC-SHA256 keyed verifier (salted via `read_random()`, never plaintext secret) + up to 2048-byte opaque blob.
  - `kHKCopyBlob (0x101)`: Returns stored opaque passcode metadata blob (`kIOReturnNotFound` if absent).
  - `kHKStatus (0x102)`: Exact 5-scalar `MiniAppleKeyStore.cpp` ABI (`[hasPasscode, lockState, failedAttempts, secondsBlocked, generation]`) required by `vayu_biod` and `passcoded`; when the caller provides `scalarOutputCount >= 7`, also populates `out[5] = bio_state` and `out[6] = wire_lockout_state` (`0x208` None / `0x210` AfterReboot / `0x204` BioLockout).
  - `kHKBioUnlock (0x103)`:
    1. Enforces `kauth_cred_getuid(kauth_cred_get()) == 0` **first**, before reading any keybag state (non-root callers always receive `kIOReturnNotPrivileged` with zero state disclosure).
    2. **F42-09 no-passcode guard:** When `vayu_passcode=0`, succeeds only if `(vayu_bio_unlock=1 || vayu_bio_unlock_f41=1)` and `!has_passcode`; otherwise returns `kIOReturnUnsupported`.
    3. **Passcode + BFU + lockout gate:** Refuses with `kIOReturnNotPermitted` (`kAKSBlocked`) during any backoff delay or before first unlock when strict BFU is enforced (`vayu_bio_bfu_ok=0`).
    4. **`BioUnlocked (7)` 15 s TTL & nil-passcode promotion:** Transitioning `locked: true -> false` under `vayu_bio_unlock_f41=1` arms `sls=7` (`kAKSLockBioUnlocked`) on `kAKSGetExtDeviceState (35)` for 15 s while keeping `kAKSGetDeviceState (17)` at `sls=0`. A subsequent `kAKSUnlockDevice (9)` with `length == 0` promotes `7 -> 0` and broadcasts `kAKSMessageStatusChanged` (`0xe3ffd00d`) via `IOService::messageClients`. Expired, locked, already-promoted, or verify-only nil-passcode calls strictly return `kIOReturnNotReadable` (`kAKSWrongPasscode`).
- **`sweetspeed&0x400000` contract preserved:** When no passcode is set, `ss = 0x6`, `sls = 3` (`Disabled`), and `kAKSLockDevice` / `kAKSLockDeviceNow` remain no-op successes.

### 2.2 Safe Hardware Alias (`vayu_fp.c:2516` & `MiniAppleBiometric.cpp:169`)
- Both `vayu_fp_init()` (`bsd/dev/vayu_fp.c:2516`) and `AppleBiometricServices::start()` (`iokit/Kernel/arm/MiniAppleBiometric.cpp:169`) gain a safe opt-in `vayu_bio27_hw=1` alias (default `0`):
  - `vayu_bio27=1` alone (with `vayu_bio27_hw=0` and `vayu_fp_real=0`) leaves `fp_level = 0` — **zero QUP SPI, zero GPIO reset, zero QSEECOM/SMC calls**.
  - `vayu_bio27_hw=1` (when `vayu_fp_real` is unset/0) maps strictly to **level `1`** (read-only SE3/GPIO probe + `/dev/vayu-fp` + `AppleBiometricServices` registration).
  - QSEECOM/TZ (`gfvayu` TA) is still activated **only** when explicitly requested via `vayu_fp_real=3 vayu_fp_qsee=1`.

---

## 3. `arm64e` iOS 27 Userland Port Audit & Findings

Audit of `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/{vayu_biod.c,inject_bio.c,passcoded.m}` and `macbuild` `iPhoneOS27.2.sdk`:
1. **Already in place on `build`:** F41-03 wire lockout (`0x208`/`0x210`/`0x204`), `isXARTAvailable=1`, `getBiometryAvailability` (`0 -> 2`), `SBAccessibilityMesaUnlockTrigger` Rest-Finger-to-Open swizzle, `8 KB` `gBootArgs` in `vayu_biod.c`/`inject_bio.c`/`passcoded.m:bio_bfu_ok()`, and F42-09 strict `vayu_bio_bfu_ok=0` override precedence.
2. **i27 gaps patched in staged copies by `apply_f43_07_i27_sweetkeystore.py --patch-userland-dir`:**
   - Added compile-time `-fno-ptrauth-returns` guard (`#if defined(__arm64e__) && __has_feature(ptrauth_returns) #error ...`) to all 3 sources so SM8150 never receives `pacibsp`/`retab` instructions.
   - Wired `vayu_bio27=1` recognition into `vayu_biod.c:main()`, `inject_bio.c:enabled()`, `inject_bio.c:bio_mg_active()`, and `passcoded.m:bio_bfu_ok()` (preserving `vayu_bio_bfu_ok=0` precedence), plus `vayu_bio27_hw=1` into `inject_bio.c:bio_driver_usable()`.
   - Bumped remaining `char args[4096]` in `passcoded.m:debugging()` to `char args[8192]` for the ~3.9 KB i27 boot cmdline.
   - Configured i27 `/private/bootstrap/bin/` and `/private/bootstrap/lib/` install names and LaunchDaemon plists (`com.hakios.vayu-biod.i27.plist`, `com.hakios.passcoded.i27.plist`).
3. **SDK verified on `macbuild`:** `iPhoneOS27.2.sdk` includes full `IOKit.framework/Headers/IOKitLib.h`, `IOKit.tbd`, and `usr/lib/libMobileGestalt.tbd` (exporting `_MGCopyAnswer`, `_MGCopyAnswerWithError`, `_MGGetBoolAnswer`), so all 3 `arm64e` binaries compile directly without stub workarounds.
4. **Important ABI note for future live hardware enrollment on i27:**
   - `vayu-shared/bsd/sys/vayu_fp.h` on `macbuild` currently carries the earlier `'F'`-group diagnostic ioctl ABI (`VAYU_FP_IOC_STATUS`, `VAYU_FP_STATUS_MAGIC = 0x56554650u`), whereas `i16-f12`'s `vayu_biod.c`/`inject_bio.c` speak the `'P'`-group biometric ioctl ABI (`VAYU_FP_IOC_BIO_INFO/_ENROLL/_AUTH/_IDS/_REMOVE/_CANCEL`, 120-byte `struct vayu_fp_info`).
   - `build_f43_07_bio_arm64e.sh` stages `i16-f12`'s `vayu_fp.h` + `hakios_bio.h` so `vayu_biod.f43.i27` and `libhakios.bio.f43.i27.dylib` compile with the exact F41-03 120-byte ABI. When live Goodix GF3626 enrollment/auth is turned on in `i27` (`vayu_fp_real=3 vayu_fp_qsee=1`), porting the `'P'`-group `VAYU_FP_IOC_BIO_*` handlers from `i16-f12`'s `vayu_fp.c` into `vayu-shared/bsd/dev/vayu_fp.c` completes the sensor-to-TA link.

---

## 4. Verification Results

1. **Freestanding C11 header check (`vayu_sweetkeystore_f43_logic.h`):**
   - `gcc -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -x c -c -o /dev/null vayu_sweetkeystore_f43_logic.h` -> **PASS (`0` warnings, `0` errors)**.
2. **C++17 header check (`vayu_sweetkeystore_f43_logic.h`):**
   - `g++ -std=c++17 -O2 -Wall -Wextra -Werror -x c++ -fsyntax-only` -> **PASS (`0` warnings, `0` errors)**.
3. **Host ASan + UBSan suite (`test_f43_07.c`):**
   - `gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -o test_f43_07 test_f43_07.c && ./test_f43_07` -> **`87 PASS, 0 FAIL`** (`0` ASan/UBSan issues).
4. **Live 6-file 2-pass idempotency & brace-balance verification (`apply_f43_07_i27_sweetkeystore.py`):**
   - `macbuild:~/hakios-build/vayu-shared/iokit/Kernel/arm/SweetKeyStore.cpp`: Pass 1 = `5` edits, Pass 2 = `0` edits (PASS).
   - `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_fp.c`: Pass 1 = `1` edit, Pass 2 = `0` edits (PASS).
   - `macbuild:~/hakios-build/vayu-shared/iokit/Kernel/arm/MiniAppleBiometric.cpp`: Pass 1 = `1` edit, Pass 2 = `0` edits (PASS).
   - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_biod.c`: Pass 1 = `2` edits, Pass 2 = `0` edits (PASS).
   - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/inject_bio.c`: Pass 1 = `4` edits, Pass 2 = `0` edits (PASS).
   - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/passcoded.m`: Pass 1 = `3` edits, Pass 2 = `0` edits (PASS).
5. **Entitlements & build script validation:**
   - `vayu_biod_i27_entitlements.plist`: parsed cleanly via `plistlib` with all 4 required keys (`True`).
   - `build_f43_07_bio_arm64e.sh`: `bash -n` and `--dry-run` PASS.

---

## 5. Integration Commands (for `macbuild` i27-f43 build)

```bash
# 1. Apply kernel patches (idempotent, copies vayu_sweetkeystore_f43_logic.h automatically)
python3 apply_f43_07_i27_sweetkeystore.py \
  --sweetkeystore ~/hakios-build/vayu-shared/iokit/Kernel/arm/SweetKeyStore.cpp \
  --vayu-fp       ~/hakios-build/vayu-shared/bsd/dev/vayu_fp.c \
  --biometric     ~/hakios-build/vayu-shared/iokit/Kernel/arm/MiniAppleBiometric.cpp

# 2. Stage i16-f12 biometric sources & build arm64e -fno-ptrauth-returns binaries + plists
SRC_DIR=~/hakios-build/f43-work/bio_src \
OUT_DIR=~/hakios-build/f43-work/out_bio \
  ./build_f43_07_bio_arm64e.sh
```

**Safe opt-in boot-args (1-variable progression):**
- Keystore + daemon smoke test (ZERO QSEECOM/SPI): `vayu_bio27=1 vayu_bio_unlock_f41=1`
- Read-only SE3/GPIO probe (still ZERO QSEECOM): `+ vayu_bio27_hw=1`
- Full QSEECOM TA probe (only after explicit confirmation): `+ vayu_fp_real=3 vayu_fp_qsee=1`

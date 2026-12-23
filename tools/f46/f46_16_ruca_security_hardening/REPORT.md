# Track F46-16 Report — Hardened RUCA v3 Security Fixes & iOS 16.5 / iOS 27 Parity (Drop-In Replacement for F46-01)

- **Target:** POCO X3 Pro (`vayu`, SM8150 / Snapdragon 860) — iOS 27 (`24A446`, `arm64e`, `pac_ret=0, pac_text=0`) & iOS 16.5 (`arm64`, `16K CS_ADHOC`)
- **Deliverables:** [`/home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/)
- **Built Artifacts (`macbuild`):** `~/hakios-build/f46-work/f46_16_out/{libhakios.ruca.f46.i27.dylib,ruca_selftest.f46.i27,libhakios.ruca.f46.i16.dylib,ruca_selftest.f46.i16}`
- **Hard Constraints Honored:** Zero Codex calls, zero subagents, zero phone/`adb`/`fastboot` commands, zero mutations to live source trees, zero DualSense/gamepad code, zero secrets, **ZERO** `.mobileconfig` / `TrustStore.sqlite3` / `/trustd/` / `/Keychains/` modifications. MinCifry RUCA remains **100% strictly scoped to Russian banking/gov/NSPK/Mir domains ONLY (`vayu_ruca_scoped=2`, fail-strict Mode 2 on Seatbelt `EPERM`)**, ALWAYS rejects `google.com`, `telegram.org`, `apple.com`, `evilnspk.ru`, `qr.nspk.ru.evil.com`, and all non-Russian domains, and **NEVER** overrides certificate revocation or explicit user/`trustd` deny!

---

## 1. Security Fixes Implemented (Closing All R46-06 P0 / P1 / P2 RUCA Findings)

### 1.1 [P0 FIX #1] Real Apple `SecBase.h` Revocation & Explicit-Deny Error Codes (+ Compile-Time `_Static_assert`)
- **Bug in `F46-01`:** `f46_01_ruca_nspk_fix/vayu_ruca_f46_logic.h:68` defined `VAYU_ERR_SEC_CERT_REVOKED = (-67653LL)`, which in Apple `SecBase.h:462` is actually `errSecResourceSignBadExtKeyUsage`, completely missing `errSecCertificateRevoked` (`-67820`) and `errSecTrustSettingDeny` (`-67654`).
- **Fix in [`vayu_ruca_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/vayu_ruca_f46_logic.h):**
  - Verified verbatim against BOTH `macbuild` `iPhoneOS27.2.sdk/.../Security.framework/Headers/SecBase.h` AND `build` `iPhoneOS16.5.sdk/.../Security.framework/Headers/SecBase.h` (plus `MacOSX27.2.sdk/.../cssmerr.h`):
    - `VAYU_ERR_SEC_CERT_REVOKED = -67820LL` (`errSecCertificateRevoked`, `SecBase.h:629` / `i16:623`)
    - `VAYU_ERR_SEC_CERT_SUSPENDED = -67821LL` (`errSecCertificateSuspended`, `SecBase.h:630` / `i16:624`)
    - `VAYU_ERR_SEC_TRUST_SETTING_DENY = -67654LL` (`errSecTrustSettingDeny`, `SecBase.h:463` / `i16:457`)
    - `VAYU_ERR_SEC_INCOMPLETE_REVOCATION = -67635LL` (`errSecIncompleteCertRevocationCheck`, `SecBase.h:444` / `i16:438`)
    - `VAYU_ERR_SEC_OCSP_BAD_RESPONSE = -67630LL` (`errSecOCSPBadResponse`, `SecBase.h:439` / `i16:433`)
    - `VAYU_ERR_SEC_OCSP_NOT_TRUSTED = -67637LL` (`errSecOCSPNotTrustedToAnchor`, `SecBase.h:446` / `i16:440`)
    - `VAYU_ERR_SEC_OCSP_SIG_ERROR = -67639LL` (`errSecOCSPSignatureError`, `SecBase.h:448` / `i16:442`)
    - `VAYU_ERR_SEC_OCSP_NONCE_MISMATCH = -67646LL` (`errSecOCSPResponseNonceMismatch`, `SecBase.h:455` / `i16:449`)
    - `VAYU_ERR_SSL_PEER_CERT_REVOKED = -9827LL` (`errSSLPeerCertRevoked`, `SecBase.h:836` / `i16:829`)
    - `VAYU_ERR_SSL_BAD_CERT_STATUS_RESPONSE = -9862LL` (`errSSLBadCertificateStatusResponse`, `SecBase.h:883` / `i16:876`)
    - `VAYU_CSSMERR_TP_CERT_REVOKED = -2147409652LL` (`cssmerr.h:427`)
    - `VAYU_CSSMERR_TP_CERT_SUSPENDED = -2147409651LL` (`cssmerr.h:428`)
  - Added **11 compile-time `_Static_assert()` checks** in [`apply_f46_16_ruca_hardening.py`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/apply_f46_16_ruca_hardening.py) (`F46_16_SECBASE_STATIC_ASSERTS`) against Apple's real SDK headers so an incorrect error code can never compile again.

### 1.2 [P0 FIX #2] Dual-Pass (Pass-1 + Layer-1) Revocation & Explicit-Deny Gating Across All 4 Hooks
- **Bug in `F46-01`:** `apply_f46_01_ruca_fix.py:466-468` passed only offline Layer-1 `retry_err_code`/`retry_tr` with hardcoded `explicit_deny=false`, never passing Pass-1 `orig_err_code`/`orig_tr` into `ruca_try_pinned_eval_sync()` or `vayu_ruca_f46_should_run_inproc_fallback()`.
- **Fix:**
  - Added `vayu_ruca_f46_is_hard_block_err()`, `vayu_ruca_f46_pass1_allows_retry()`, and upgraded `vayu_ruca_f46_should_run_inproc_fallback(orig_err_code, orig_tr, retry_err_code, retry_tr, explicit_deny)` to gate on **BOTH** Pass-1 (`orig_tr`, `orig_err_code`) AND Layer-1 (`retry_tr`, `retry_err_code`) plus `explicit_deny`.
  - Added `ruca_f46_extract_err_code(CFErrorRef)` inspecting both top-level `CFErrorGetCode()` and wrapped `kCFErrorUnderlyingErrorKey` errors.
  - Updated ALL 4 interposed hooks (`hk_SecTrustEvaluateWithError`, `hk_SecTrustEvaluate`, `hk_SecTrustEvaluateAsyncWithError`, `hk_SecTrustEvaluateAsync`) to propagate `(orig_tr, orig_err_code, explicit_deny)` into `ruca_try_pinned_eval_sync()`. If Pass-1 reports `kSecTrustResultDeny` or any revocation/deny error, **neither Layer 1 (offline), nor Layer 2, nor Layer 3** can run.

### 1.3 [P1 FIX #3] iOS 16.5 / iOS 27 Feature & Hardening Parity
- Upgraded BOTH `iOS 27` (`arm64e`, `pac_ret=0, pac_text=0`) and `iOS 16.5` (`arm64`, `16K CS_ADHOC`) to the exact same RUCA v3 codebase:
  - Clean fresh `SecTrustRef` (Layer 1, offline-safe, zero in-place mutation of caller's `SecTrustRef`).
  - SHA-256-pinned official `Russian Trusted Sub CA` (`serial=0x1005`) as an untrusted intermediate candidate.
  - Hardened Layer 3 in-process RFC 5280/6125 + `SecKeyVerifySignature` fallback when `com.apple.trustd` XPC fails (including `i16_f43b_5140.log:44756`).
  - `O_RDONLY | O_CLOEXEC` + `S_ISREG(st.st_mode)` + EINTR/short-read full loop (`ruca_read_full_exact()` with trailing-byte EOF check) in BOTH `inject_ruca.c` AND `ruca_selftest.c`.

### 1.4 [P2 FIX #4] Tightened RFC 5280 / Apple HT210176 Checks in `vayu_ruca_f46_logic.h`
- **Strict Leaf EKU:** Separated `eku_server_auth` (`1.3.6.1.5.5.7.3.1` ONLY) from `eku_any` (`2.5.29.37.0`). Leaf certificates MUST carry EKU with explicit `id-kp-serverAuth` and MUST NOT assert `anyExtendedKeyUsage`.
- **Strict Intermediate CA EKU:** If an intermediate CA carries an EKU extension, it MUST permit `serverAuth` (blocks email/code-signing-only intermediates from issuing TLS server certs).
- **Strict CA `KeyUsage`:** Root CA and ALL intermediate CAs MUST carry `KeyUsage` with `keyCertSign` (closes CA-without-KeyUsage leniency).
- **Strict Leaf `KeyUsage` + BIT STRING unused-bits masking:** Masks unused trailing bits on 1-octet `KeyUsage` BIT STRINGs; leaf with `KeyUsage` MUST NOT assert `keyCertSign` or `cRLSign`, and MUST assert `digitalSignature` or `keyEncipherment`.

---

## 2. Deliverables & Drop-In Replacement for `F46-01` (`i27` + `i16`)

| File | Role |
|---|---|
| [`vayu_ruca_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/vayu_ruca_f46_logic.h) | Hardened v3 freestanding C11 X.509 v3 DER parser, dual-pass revocation/deny gate, RFC 5280/6125 validator & chain verifier (drop-in replacement for `f46_01_ruca_nspk_fix/vayu_ruca_f46_logic.h`). |
| [`apply_f46_16_ruca_hardening.py`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/apply_f46_16_ruca_hardening.py) | 2-pass idempotent, brace-checked patcher upgrading EITHER base `i16-f42`/`f43-work` OR already-`F46-01`-patched `inject_ruca.c` + `ruca_selftest.c` to RUCA v3. |
| [`build_f46_16_ruca_all.sh`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/build_f46_16_ruca_all.sh) | Self-contained `macbuild` Xcode 27.2 builder compiling & verifying ALL 4 artifacts (`i27` `arm64e pac=0` + `i16` `arm64 16K CS_ADHOC`) + live macOS 27 Smoke 1/2/3. |
| [`test_f46_16.c`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/test_f46_16.c) | Host C11 ASan+UBSan + real OpenSSL RSA-2048/4096 security regression suite (`776 PASS, 0 FAIL`). |
| [`ruca_sub_der.h`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/ruca_sub_der.h), [`f46_test_nspk_leaf_der.h`](file:///home/vlad/brawl2/f46-work/f46_16_ruca_security_hardening/f46_test_nspk_leaf_der.h) | Public official Russian Trusted Sub CA (`serial=0x1005`) and test `qr.nspk.ru` leaf DER headers. |

### Exact Drop-In Staging Paths
- **iOS 27 (`i27-f46` HFSX bootstrap ramdisk, replacing `F46-01`):**
  - `/lib/libhakios.ruca.dylib` <- `macbuild:~/hakios-build/f46-work/f46_16_out/libhakios.ruca.f46.i27.dylib` (`install_name=/private/bootstrap/lib/libhakios.ruca.dylib`)
  - `/bin/ruca_selftest` <- `macbuild:~/hakios-build/f46-work/f46_16_out/ruca_selftest.f46.i27`
- **iOS 16.5 (`i16-f46` `/redwood` userland stage, replacing old `f42` RUCA):**
  - `/redwood/lib/libhakios.ruca.dylib` <- `macbuild:~/hakios-build/f46-work/f46_16_out/libhakios.ruca.f46.i16.dylib` (`install_name=/redwood/lib/libhakios.ruca.dylib`)
  - `/redwood/bin/ruca_selftest` <- `macbuild:~/hakios-build/f46-work/f46_16_out/ruca_selftest.f46.i16`
- **Source-tree drop-in (when ready to update `i16-f12` / `f43-work/ruca-src`):**
  - Copy `vayu_ruca_f46_logic.h` + `ruca_sub_der.h` alongside `inject_ruca.c` and run `python3 apply_f46_16_ruca_hardening.py --inject-ruca .../inject_ruca.c --selftest .../ruca_selftest.c`.

---

## 3. Verification Evidence (100% PASS, 0 FAIL)

### 3.1 Static, Freestanding, Patcher, and Host ASan/UBSan + OpenSSL Suites (`build` VM)

| Check | Toolchain / Flags | Result |
|---|---|---|
| Freestanding C11 (`vayu_ruca_f46_logic.h`) | GCC 11.4.0 & Clang 14.0.0 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror`) | **PASS (0 warnings)** |
| Patcher 2-pass idempotency (base `i16-f12`) | `apply_f46_16_ruca_hardening.py --self-test` | **PASS** (`5+3` edits -> `0` edits, byte-identical, brace-balanced) |
| Patcher 2-pass upgrade (`F46-01` -> `F46-16`) | Apply `F46-01`, then 2 passes of `F46-16` | **PASS** (`3+2` edits -> `0` edits, byte-identical) |
| Host Suite + Real OpenSSL RSA-2048/4096 + Synthetic P2 X.509 + DER Fuzz + `O_CLOEXEC` | GCC 11.4.0 (`-std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -DF46_USE_OPENSSL -lcrypto`) | **`TEST_F46_16: 776 PASS, 0 FAIL`** |
| Host Suite + Real OpenSSL RSA-2048/4096 + Synthetic P2 X.509 + DER Fuzz + `O_CLOEXEC` | Clang 14.0.0 (`setarch $(uname -m) -R`, `-fsanitize=address,undefined -DF46_USE_OPENSSL -lcrypto`) | **`TEST_F46_16: 776 PASS, 0 FAIL`** |

### 3.2 Built Target Artifacts (`macbuild` Xcode 27.2, `iPhoneOS27.2.sdk`, `-Wall -Wextra -Werror`, all 11 `SecBase.h` `_Static_assert`s PASS)

| Artifact | Arch | `pac_ret` / `pac_text` | CodeSign (`CodeDirectory`) | `install_name` / `minos` | Size | SHA-256 |
|---|---|---:|---|---|---:|---|
| `libhakios.ruca.f46.i27.dylib` | `arm64e` | `0 / 0` | `16K CS_ADHOC` (`flags=0x2`, `pageSize=16384`), `--strict` OK | `/private/bootstrap/lib/libhakios.ruca.dylib`, `minos=16.5`, `__DATA,__interpose` | `90,560 B` | `94d81b2fd542b566e558bc3368457ed1ddc8b273bf9f5d7a8725f80cd4275b70` |
| `ruca_selftest.f46.i27` | `arm64e` | `0 / 0` | `16K CS_ADHOC` (`flags=0x2`, `pageSize=16384`), `--strict` OK | executable, `minos=16.5` | `52,944 B` | `a826904362139e9b871590b8a0c5b14e2bdf5adc9c01a079f63de09e883419d2` |
| `libhakios.ruca.f46.i16.dylib` | `arm64` | `0 / 0` | `16K CS_ADHOC` (`flags=0x2`, `pageSize=16384`), `--strict` OK | `/redwood/lib/libhakios.ruca.dylib`, `minos=16.5`, `__DATA,__interpose` | `90,560 B` | `9f750bbbad59e09b4805ce01a49e17c68faf0e478e3fa0c99c9d9df442491208` |
| `ruca_selftest.f46.i16` | `arm64` | `0 / 0` | `16K CS_ADHOC` (`flags=0x2`, `pageSize=16384`), `--strict` OK | executable, `minos=16.5` | `52,944 B` | `05365ba12df60be90c01e7c553bae3ea8a11968f5934dc5d407b31afdc5ae086` |

- `nm -u libhakios.ruca.f46.i16.dylib` verified: 100% of imported symbols (`CF*`, `Sec*`, `CC_SHA256`, POSIX) exist in iOS <= 15.0 / `iPhoneOS16.5.sdk`; zero iOS 17..27-only imports.

### 3.3 Live macOS 27 Host Smoke Tests (`DYLD_INSERT_LIBRARIES`)
- **Smoke 1 (Layer 1 — native fresh `SecTrustRef`, offline):** **`RUCA_SELFTEST: 10/10 PASS`**
  - `qr.nspk.ru` sync & async SSL -> `got=1`
  - `google.com`, `telegram.org`, `apple.com`, `qr.nspk.ru.evil.com`, `1.1.1.1`, `BasicX509`, `custom-pin`, `trust-reuse -> google.com` -> ALL `got=0` (100% REJECT)
- **Smoke 2 (Layer 3 — forced in-process RFC 5280/6125 + `SecKeyVerifySignature`):** **`RUCA_SELFTEST: 10/10 PASS`**
  - `qr.nspk.ru` sync & async SSL -> `got=1` (`ALLOW host=qr.nspk.ru (inproc X.509+SecKey, pinned Russian Trusted Root CA)`)
  - All 8 negative/foreign/pin/reuse cases -> ALL `got=0` (100% REJECT)
- **Smoke 3 (Live Revoked/Deny Rejection Regression Suite):** **`RUCA_REVOKE_DENY_SMOKE: 10/10 PASS`**
  - Pass-1 `errSecCertificateRevoked (-67820)` blocks Layer 1+3 AND forced Layer 3 -> `got=0`
  - Pass-1 `errSecTrustSettingDeny (-67654)` blocks Layer 1+3 AND forced Layer 3 -> `got=0`
  - Pass-1 `kSecTrustResultDeny (3)` blocks Layer 1+3 AND forced Layer 3 -> `got=0`
  - Pass-1 `errSecOCSPBadResponse (-67630)` blocks forced Layer 3 -> `got=0`
  - Layer-1 `errSecCertificateRevoked (-67820)` blocks forced Layer 3 -> `got=0`
  - Layer-1 `errSecTrustSettingDeny (-67654)` blocks forced Layer 3 -> `got=0`
  - Layer-1 `kSecTrustResultDeny (3)` blocks forced Layer 3 -> `got=0`

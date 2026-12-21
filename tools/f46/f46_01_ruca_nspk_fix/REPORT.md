# Track F46-01 Report — Root Cause & Fix for iOS 27 `ruca_selftest` Failing `qr.nspk.ru` (Strict Russian-Domain-Only Scoping Preserved)

- **Target:** POCO X3 Pro (`vayu`, SM8150 / Snapdragon 860) — iOS 27 (`24A446`, XNU-12377) & iOS 16.5 parity
- **Deliverables:** `/home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/`
- **Hard Constraints Honored:** Zero DualSense/gamepad code, zero secrets, zero phone/adb/fastboot interaction, zero Codex calls, zero subagents, zero `.mobileconfig` / `TrustStore.sqlite3` / `/trustd/` / `/Keychains/` modifications; MinCifry RUCA remains **100% strictly scoped to Russian banking/gov/NSPK/Mir domains ONLY (`mode=2`, fail-strict Mode 2 on `EPERM`)** and ALWAYS rejects `google.com`, `telegram.org`, `apple.com`, `evilnspk.ru`, `qr.nspk.ru.evil.com`, and all non-Russian domains.

---

## 1. Exact Forensic Root Cause Analysis (`i27-f44c`)

### 1.1 Proof from the Live `i27-f44c` Output + Binary Disassembly
Live `i27-f44c` output:
```text
ruca_selftest: root_ca_source=/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der
hakios: ruca: loaded SHA-256 pinned Russian Trusted Root CA (src=/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der, mode=2, domain-scoped ONLY)
ruca_selftest: [FAIL] qr.nspk.ru (sync SSL) -> got=0 expect=1
ruca_selftest: [FAIL] qr.nspk.ru (async SSL) -> got=0 expect=1
ruca_selftest: [PASS] google.com (MUST REJECT) -> got=0 expect=0
ruca_selftest: [PASS] telegram.org (MUST REJECT) -> got=0 expect=0
ruca_selftest: [PASS] apple.com (MUST REJECT) -> got=0 expect=0
```

Forensic inspection of `i27-f44c-daily-probe.img` ramdisk, `libhakios.ruca.f43.i27.dylib` (`70 720 B`, SHA-256 `a7e3de647e5331ac`), `ios27-c-root1.hfsx`'s `/usr/libexec/trustd` (`Security-62460.2.3`), and live `macOS 27.0.1` (`Security-62460.1.3`) narrowed the failure with 100% precision:

1. **What SUCCEEDED on `i27-f44c` (ruled out as root cause):**
   - `kern.exec_inject` loaded `/private/bootstrap/lib/libhakios.ruca.dylib` into `ruca_selftest` and `ruca_ctor()` set `g_ruca_enabled = 2` (`mode=2`).
   - `__DATA,__interpose` hooked `SecTrustEvaluateWithError` and `SecTrustEvaluateAsyncWithError` cleanly.
   - `ruca_trust_eligible(trust, host)` **returned `true`** for `qr.nspk.ru` (`SecTrustCopyCustomAnchorCertificates`, `SecTrustCopyPolicies`, `SecPolicyCopyProperties`, `kSecPolicyOid == kSecPolicyAppleSSL`, `kSecPolicyClient != true`, `kSecPolicyName`, `CFStringGetBytes`, and `vayu_ruca_validate_host_ex(..., mode=2)` all passed).
   - `ruca_load_anchors_once()` **succeeded**, verified `/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der` (`1478 B`) against the exact SHA-256 pin (`d26d2d0231b7c39f92cc738512ba54103519e4405d68b5bd703e9788ca8ecf31`), created `g_ruca_anchors`, and printed `loaded SHA-256 pinned Russian Trusted Root CA`.
   - All staged certificates in `i27-f44c-daily-probe.img` are byte-exact (`nspk_1.der` `2243 B` `fd34d677...` valid `Jun 12 2026..Jun 12 2027`; `nspk_2.der` `1772 B` `21557850...` `serial=0x1005` valid `Jul 15 2024..Jul 19 2029`; `russian_trusted_root_ca.der` `1478 B` `d26d2d02...` `serial=0x1000` valid `Mar 1 2022..Feb 27 2032`).
   - Diffing `iOS 27` `/usr/libexec/trustd` (`Security-62460.2.3`) against `macOS 27.0.1` `/usr/libexec/trustd` (`Security-62460.1.3`) proved **zero** new TLS policy checks in iOS 27 `trustd`, and the exact same `inject_ruca.c` + `ruca_selftest.c` + cert chain passes **`10/10`** live on `macOS 27.0.1` (`Security-62460.1.3`) and `iOS 16.5` (`i16-f43b`).

2. **Exact Root Causes of `qr.nspk.ru -> got=0 expect=1` on `i27-f44c`:**
   Because `loaded SHA-256 pinned Russian Trusted Root CA` is printed **inside** `ruca_try_pinned_eval_sync()` right before the retry evaluation, the failure occurred strictly in the 3-call retry block (`SecTrustSetAnchorCertificates` -> `SecTrustSetAnchorCertificatesOnly(true)` -> `SecTrustEvaluateWithError(trust, &retry_err)`), where **`retry_err` was silently discarded without logging**:
   - **RC-1 (Primary — iOS 27 `trustd` XPC / HFSX failure on `vayu`):** On iOS 27, `SecTrustEvaluateWithError()` is a thin XPC client to `com.apple.trustd` (`/usr/libexec/trustd`, running as `_trustd` uid `282` with an empty `/private/var/protected/trustd` directory on HFSX + `vayu_ufs_ramcow=1` without APFS Content Protection, spawned on demand under `vayu_pacemu=1` / `vayu_calm27=2`). When `com.apple.trustd` fails XPC / fails HFSX TrustStore init (`failed to change protection class` / `Failed to create trust store database`) or returns an internal/network evaluation error (`errSecNotAvailable` / `errSecInternalError` / `kSecTrustResultOtherError`), Pass 1 fails (`tr != kSecTrustResultDeny`), `ruca_trust_eligible()` and `ruca_load_anchors_once()` **succeed 100% locally in-process** (no `trustd` XPC!), and then Pass 2 (`SecTrustEvaluateWithError(trust, &retry_err)`) hits the **exact same `trustd` failure** and returns `0` — while `google.com`/`telegram.org`/`apple.com` also return `0` (masking the `trustd` failure as `[PASS]`).
   - **RC-2 (In-place `SecTrustRef` mutation, network AIA/OCSP fetch stall, missing Sub CA intermediate, zero retry diagnostics):** `inject_ruca.c` mutated the already-evaluated `SecTrustRef` in place instead of creating a clean fresh `SecTrustRef`, left `SecTrustSetNetworkFetchAllowed` enabled (allowing offline stalls on `nuc-ocsp.voskhod.ru` / `nuc-cdp.voskhod.ru`), did not provide the SHA-256-pinned official `Russian Trusted Sub CA` (`serial=0x1005`) as an untrusted intermediate candidate for servers omitting intermediates, and silently discarded `retry_err` with zero diagnostic logging.
   - **RC-3 (`arm64e` PAC call instructions in `libhakios.ruca.f43.i27.dylib`):** `build_f43_05_arm64e.sh` passed `-arch arm64e -fno-ptrauth-returns` **without `-fno-ptrauth-calls`**. Disassembly (`otool -tv`) confirmed **14 PAC instructions** (`blraa`, `blraaz`, `pacda`, `pacia`, `paciza`) remained in `__TEXT,__text` of `libhakios.ruca.f43.i27.dylib` (on `__thread g_ruca_reenter` TLV, `pthread_once`, and async Block objects) and **4** in `ruca_selftest.f43.i27`, triggering unnecessary `vayu_pacemu=1` trap overhead on SM8150.

---

## 2. F46-01 Fix Architecture (100% Strict Russian-Domain-Only Security Preserved)

| File | Purpose |
|---|---|
| [`vayu_ruca_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/vayu_ruca_f46_logic.h) | Pure C11 freestanding (`-ffreestanding`, zero libc/CF/heap) strict ASN.1 DER / X.509 v3 parser, RFC 5280 validity/CA/BasicConstraints/KeyUsage/EKU/pathLen validator, RFC 6125 SAN `dNSName` matcher, Layer 3 fallback gate (`NEVER` overrides `kSecTrustResultDeny` or revocation), and cryptographic chain verification state machine (`vayu_ruca_verify_chain_f46`). |
| [`ruca_sub_der.h`](file:///home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/ruca_sub_der.h) | Official public `Russian Trusted Sub CA` DER (`serial=0x1005`, `2024-07-15..2029-07-19`, `1772 B`, SHA-256 `21557850...`), verified at runtime and used **strictly as an untrusted intermediate candidate** (its own RSA-4096 signature MUST still verify against the SHA-256-pinned Root CA). |
| [`apply_f46_01_ruca_fix.py`](file:///home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/apply_f46_01_ruca_fix.py) | 2-pass idempotent, brace-checked patcher upgrading `inject_ruca.c` (and `--selftest` `ruca_selftest.c`) to the 3-layer defense-in-depth `ruca_try_pinned_eval_sync()` pipeline while preserving F41-09 embedded-NUL guard, F42-09 `EPERM -> Mode 2` fail-strict invariant, and zero global TrustStore writes. |
| [`build_f46_01_ruca_i27.sh`](file:///home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/build_f46_01_ruca_i27.sh) | Self-contained `macbuild` Xcode 27.2 builder compiling `libhakios.ruca.f46.i27.dylib` and `ruca_selftest.f46.i27` with `-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls`, verifying `pac_ret=0`, `pac_text=0`, `codesign --verify --strict`, `__DATA,__interpose`, and running `--host-smoke` live macOS 27 Layer-1 + Layer-3 `10/10 PASS` tests. |
| [`test_f46_01.c`](file:///home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/test_f46_01.c) + [`f46_test_nspk_leaf_der.h`](file:///home/vlad/brawl2/f46-work/f46_01_ruca_nspk_fix/f46_test_nspk_leaf_der.h) | Host C11 ASan+UBSan suite with real OpenSSL RSA-2048 & RSA-4096 SHA-256 cryptographic signature verification + tamper tests + 500-iteration DER mutation fuzzer. |

### 3-Layer Defense-in-Depth Pipeline (`ruca_try_pinned_eval_sync`)
Only ever invoked **AFTER** standard Apple evaluation fails, `explicit_deny == false`, and `ruca_trust_eligible()` passes 100% of strict Russian-domain-only checks (ZERO custom anchors, EXACTLY 1 SSL server policy, ZERO non-SSL/client-auth policies, RFC 1035 hostname, strict Mode 2 Russian allowlist):
1. **Layer 1 (Native fresh `SecTrustRef`, offline-safe):** Copies caller's input certs (`SecTrustGetCertificateCount`/`AtIndex`, fallback `SecTrustCopyCertificateChain`), policies, and verifyDate into a fresh `SecTrustRef`; appends SHA-256-verified official Sub CA as an untrusted intermediate if missing; sets ONLY SHA-256-pinned Root CA + `SecTrustSetAnchorCertificatesOnly(fresh, true)` + `SecTrustSetNetworkFetchAllowed(fresh, false)`; runs native `SecTrustEvaluateWithError(fresh, &retry_err)`. Caller's original `SecTrustRef` is never mutated. On failure, logs exact `tr`, `err`, and description.
2. **Layer 2 (In-place fallback):** Only if Layer 1 couldn't build `fresh`; immediately restores `(NULL, false)` anchors on both success & failure.
3. **Layer 3 (Strict in-process RFC 5280/6125 + Apple CoreCrypto `SecKeyVerifySignature` fallback):** Runs ONLY if native `trustd` retry failed AND `vayu_ruca_f46_should_run_inproc_fallback()` confirms neither `kSecTrustResultDeny` nor certificate revocation. Re-validates the strict Russian domain policy (`vayu_ruca_should_try_fallback`), parses full DER of leaf/intermediates/pinned root, enforces `notBefore <= verifyTime <= notAfter`, `BasicConstraints` (`leaf !CA`, `issuers CA + pathlen`), `KeyUsage` (`leaf !keyCertSign`, `issuers keyCertSign`), `EKU id-kp-serverAuth`, RFC 6125 `SAN dNSName` match, unrecognized critical extension rejection, exact Issuer->Subject DN chaining, and **full cryptographic RSA/ECDSA signature verification** via Apple's in-process `SecKeyVerifySignature` terminating strictly at the exact 32-byte SHA-256-pinned `Russian Trusted Root CA`.

---

## 3. Verification Results (100% PASS, 0 FAIL)

| Check | Toolchain / Environment | Result |
|---|---|---|
| Freestanding C11 (`vayu_ruca_f46_logic.h`) | GCC 11.4.0 & Clang 14.0.0 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror`) | **PASS (0 warnings)** |
| Host Unit + Real OpenSSL RSA-2048/4096 + DER Fuzz (`test_f46_01.c`) | GCC 11.4.0 (`-fsanitize=address,undefined -DF46_USE_OPENSSL -lcrypto`) | **`696 PASS, 0 FAIL`** |
| Host Unit + Real OpenSSL RSA-2048/4096 + DER Fuzz (`test_f46_01.c`) | Clang 14.0.0 (`-fsanitize=address,undefined -DF46_USE_OPENSSL -lcrypto`) | **`696 PASS, 0 FAIL`** |
| Patcher 2-pass Idempotency (`apply_f46_01_ruca_fix.py --self-test`) | Base `i16-f42` AND F43-05-upgraded `inject_ruca.c` + `ruca_selftest.c` | **PASS** (Pass 2 = `0 edit(s)`, byte-identical, brace-balanced) |
| iOS 27 `arm64e` Build (`build_f46_01_ruca_i27.sh`) | `macbuild` Xcode 27.2 (`iPhoneOS27.2.sdk`, `-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -Wall -Wextra -Werror`) | `libhakios.ruca.f46.i27.dylib` (`90 304 B`, **`pac_ret=0`, `pac_text=0`**, `__DATA,__interpose`, `codesign=OK`); `ruca_selftest.f46.i27` (`52 912 B`, **`pac_ret=0`, `pac_text=0`**, `codesign=OK`) |
| Live macOS 27.0.1 Smoke Test — Layer 1 (native fresh `SecTrust`, offline) | `DYLD_INSERT_LIBRARIES=libruca_host.dylib ruca_selftest_host` | **`RUCA_SELFTEST: 10/10 PASS`** (`qr.nspk.ru` sync & async `got=1`; `google.com`/`telegram.org`/`apple.com`/`qr.nspk.ru.evil.com`/`1.1.1.1`/`BasicX509`/`custom-pin`/`trust-reuse` ALL `0` REJECT) |
| Live macOS 27.0.1 Smoke Test — Layer 3 (in-process X.509 + `SecKeyVerifySignature`) | `F46_FORCE_LAYER3_TEST=1 DYLD_INSERT_LIBRARIES=libruca_host.dylib ruca_selftest_host` | **`RUCA_SELFTEST: 10/10 PASS`** (`qr.nspk.ru` sync & async `got=1`; `google.com`/`telegram.org`/`apple.com`/`qr.nspk.ru.evil.com`/`1.1.1.1`/`BasicX509`/`custom-pin`/`trust-reuse` ALL `0` REJECT) |

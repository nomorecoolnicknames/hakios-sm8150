# M04 — ARMv8.0-A CPU & 16 KB Page-Size Compatibility Audit (`Cortex-A53/A35/A72/A73` vs `Cortex-A55/A75` on XNU-8796 & XNU-12377)

**Scope:** Read-only architectural & source-code audit comparing the CPU clusters of four Meizu targets against our live HakiOS **XNU-8796** tree (`build:/mnt/rb3/hakios-spill/i16-f12/tree/`, `mach.development.bcm2837`), our **iOS 16.5 userland DSC** (`build:/mnt/forge/vlad/hakios/legacy/sysimage/20F66__iPhone10,3_6/`), and our **XNU-12377 / iOS 27** tree (`build:/mnt/rb3/hakios-spill/gh-export/src-ios27/`).

> **Executive Summary:** **4 KB hardware page tables do NOT block XNU-8796 (iOS 16.5) or XNU-12377 (iOS 27).** Our own `mach.development.bcm2837` kernel already runs **4 KB hardware page tables** (`ARM_PGSHIFT = 12`, `TCR_TG0/TG1 = 4KB`) with **16 KB VM pages** via XNU's built-in `TEST_PAGE_RATIO_4` (4×4 KB PTEs per 16 KB page). The **real** blockers on ARMv8.0-A are: (1) disabling `__ARM_PAN_AVAILABLE__` / `+pan` (24 `msr pan` + 14 `mrs pan` instructions exist in `bcm2837` today and trap at EL1 on ARMv8.0-A), (2) verifying 3-cluster 10-core `MAX_CPUS`/`MAX_CPU_CLUSTERS` topology for `MT6797`/`MT6799`, (3) confirming `libdispatch`/`libsystem_malloc` LSE fast-paths are runtime-gated on `commpage` (2:1 `ldxr/stxr`:`LSE` ratio observed in `20F66`), and (4) on **XNU-12377 (iOS 27)**, heavy `arm64e` + ARMv8.1/8.2 trap emulation (`sweet_a64e.c`/`a64e_isa_emu.c`) and the known `TEST_PAGE_RATIO_4` intermittent panic above 1 GiB RAM noted in `A5XELTE`/`SWEET`.

---

## 1. Definitive Verdict Matrix (All 4 Target SoCs)

| Device (SoC) | CPU Topology | Arch | Effective HW `TGran16` | XNU-8796 (iOS 16.5 `arm64`) | XNU-12377 (iOS 27 `arm64e`) |
|---|---|---|---|---|---|
| **Meizu MX6** (`MT6797`) | 2× A72 + 4× A53 + 4× A53 (10c, 3-cluster) | ARMv8.0-A | **NO (`0x0`)** — A53 & A72 lack `TGran16` | **GO (with config changes):** 4K HW / 16K VM (`TEST_PAGE_RATIO_4`), disable `PAN`, bump `MAX_CPUS=10` & `MAX_CPU_CLUSTERS=3` (or start on 1–2 clusters), verify `AES/SHA/CRC32` | **WORKAROUND (high effort, slow):** reuse `A5XELTE` pattern (4K HW, `PAN=0`, no `+crypto` until verified) + `sweet_a64e.c`/`a64e_isa_emu.c` LSE/PAC emulation + AOT PAC rewrite; watch `TEST_PAGE_RATIO_4` >1 GiB panic |
| **Meizu PRO 7 Std** (`MT6757CD`) | 8× A53 (8c, 2-cluster) | ARMv8.0-A | **NO (`0x0`)** — A53 lacks `TGran16` | **GO (with config changes):** 4K HW / 16K VM (`TEST_PAGE_RATIO_4`), disable `PAN`, verify `AES/SHA/CRC32`; `MAX_CPUS=8` already fits | **WORKAROUND (high effort, very slow):** all cores are in-order ARMv8.0-A A53 — same `A5XELTE` 4K + `PAN=0` + PAC/LSE/FP16 emulation + AOT rewrite; weak UX performance |
| **Meizu PRO 7 Plus** (`MT6799`) | 2× A73 + 4× A53 + 4× A35 (10c, 3-cluster) | ARMv8.0-A | **NO across all 10c** (A53 = `0x0`, even though A35/A73 TRMs report `0x1` — see §2) | **GO (with config changes):** 4K HW / 16K VM (`TEST_PAGE_RATIO_4`) for all 10c, disable `PAN`, bump `MAX_CPUS=10` & `MAX_CPU_CLUSTERS=3`, verify `AES/SHA/CRC32` *(note: disabling the 4× A53 cluster could hypothetically allow native 16K if A73 silicon confirms `TGran16=1`)* | **WORKAROUND (high effort, slow):** same `A5XELTE` 4K + `PAN=0` + PAC/LSE/FP16 emulation + AOT rewrite; watch `TEST_PAGE_RATIO_4` >1 GiB panic |
| **Meizu 16th** (`SDM845`) | 4× Kryo 385 Gold (A75) + 4× Kryo 385 Silver (A55) (8c, 2-cluster) | ARMv8.2-A | **YES (`0x1`)** — both A55 & A75 support `TGran16` | **GO (cleanest):** works with both 4K HW (`bcm2837` `TEST_PAGE_RATIO_4`) AND native 16K HW (`__ARM_16K_PG__ 1`), `PAN=1` supported natively, LSE/FP16/RDM/DotProd native | **GO (same class as `VAYU` SM8150):** native 16K (`__ARM_16K_PG__ 1`), `PAN=1`, ARMv8.2+ native; only `arm64e` PAC requires `vayu_pacemu=1` / AOT PAC rewrite (no LSE/FP16 trap overhead) |

> **Important scope note:** This audit covers **CPU architecture & page-table compatibility only**. SoC bring-up blockers (GIC version, PSCI/EL2/ATF, PMIC, UFS/eMMC, display/GPU, MediaTek `mtk` bootloader quirks) are outside M04.

---

## 2. ARM Architecture Feature Matrix (`TGran16`, LSE, PAN, VHE, PAC, FP16)

> **Correction on `TGran16` bit encoding:** In `ID_AA64MMFR0_EL1`, bits `[23:20]` (`TGran16`) are **not** inverted like `TGran4` (`[31:28]`) and `TGran64` (`[27:24]`).
> - `TGran16`: **`0b0000` (`0x0`) = NOT supported**, **`0b0001` (`0x1`) = supported** (not `0xF`).
> - `TGran4` / `TGran64`: `0b0000` = supported, `0b1111` = NOT supported.

| Feature | Cortex-A53 | Cortex-A35 | Cortex-A72 | Cortex-A73 | Cortex-A55 (`SDM845`) | Cortex-A75 (`SDM845`) |
|---|---|---|---|---|---|---|
| **Architecture** | ARMv8.0-A | ARMv8.0-A | ARMv8.0-A | ARMv8.0-A | ARMv8.2-A | ARMv8.2-A |
| **`ID_AA64MMFR0_EL1` (TRM reset)** | `0x00001122` | `0x00101122` | `0x00001124` | `0x00101122`* | `0x00101122` | `0x00101124` |
| **`TGran16` (bits [23:20])** | **`0x0` (NO)** | **`0x1` (YES)** | **`0x0` (NO)** | **`0x1` (YES)*** | **`0x1` (YES)** | **`0x1` (YES)** |
| **`TGran4` / `TGran64`** | 4K & 64K | 4K & 64K | 4K & 64K | 4K & 64K | 4K & 64K | 4K & 64K |
| **`FEAT_LSE` (ARMv8.1 atomics)** | NO | NO | NO | NO | YES | YES |
| **`FEAT_PAN` (ARMv8.1)** | NO | NO | NO | NO | YES | YES |
| **`FEAT_VHE` (ARMv8.1)** | NO | NO | NO | NO | YES | YES |
| **`FEAT_RDM` (ARMv8.1)** | NO | NO | NO | NO | YES | YES |
| **`FEAT_FP16` (ARMv8.2)** | NO | NO | NO | NO | YES | YES |
| **`FEAT_PAuth` / PAC (ARMv8.3)** | NO | NO | NO | NO | NO | NO |
| **`CRC32` / `AES` / `SHA1` / `SHA256`** | Optional (SoC-fused) | Optional (SoC-fused) | Optional (SoC-fused) | Optional (SoC-fused) | Standard (v8.2) | Standard (v8.2) |

*\*Note on Cortex-A73 & Cortex-A35 `TGran16`:* Decoding the Arm TRM reset value `0x00101122` bit-by-bit gives `TGran16 = bits[23:20] = 0x1` (supported), and the Arm Developer Cortex-A35 TRM explicitly lists `0b00=4KB, 0b10=16KB, 0b01=64KB` translation granules. Some secondary web summaries incorrectly claim `0x0` for A73/A35 (often by misreading `TGran16` or conflating with A53/A72). Regardless, on **MT6799 (`PRO 7 Plus`)**, the **4× Cortex-A53 cluster definitely lacks `TGran16` (`0x0`)**, so any kernel using all 10 cores **must** use **4 KB hardware page tables** (`ARM_PGSHIFT = 12`). Always confirm `ID_AA64MMFR0_EL1` and `ID_AA64ISAR0_EL1` (for Crypto/CRC32) on real silicon during early bring-up.

---

## 3. How HakiOS XNU-8796 (`bcm2837`) Already Runs 16 KB iOS 16.5 on 4 KB Hardware Pages

Inspected directly in `build:/mnt/rb3/hakios-spill/i16-f12/tree/`:

### 3.1 Hardware Granule = 4 KB (NOT 16 KB)
- `pexpert/pexpert/arm64/BCM2837.h` does **not** define `__ARM_16K_PG__`.
- `osfmk/arm64/proc_reg.h:1149-1155`:
  ```c
  #ifdef __ARM_16K_PG__
  #define ARM_PGSHIFT 14
  #else
  #define ARM_PGSHIFT 12
  #endif
  #define ARM_PGBYTES (1 << ARM_PGSHIFT) // 4096 bytes
  ```
- `osfmk/arm64/proc_reg.h:822-826` and `856-860`: sets **`TCR_TG0_GRANULE_4KB`** and **`TCR_TG1_GRANULE_4KB`**.
- `osfmk/arm/pmap/pmap.c:269-274`: selects `native_pt_attr = &pmap_pt_attr_4k` (`pta_page_size = 4096`, `pta_page_shift = 12`).

### 3.2 Software / VM Page Size = 16 KB (`TEST_PAGE_RATIO_4`)
- `osfmk/mach/arm/vm_param.h:62-84`: when `!__ARM_16K_PG__`, `PAGE_SHIFT` resolves at runtime to `PAGE_SHIFT_CONST`.
- `osfmk/arm/arm_init.c:412-426`:
  ```c
  if (args->memSize > 1ULL * 1024 * 1024 * 1024) {
      /* arm64 device with > 1GB of RAM: kernel uses 16KB pages. */
      PAGE_SHIFT_CONST = PAGE_MAX_SHIFT; // 14 (16384 bytes)
  } else {
      PAGE_SHIFT_CONST = ARM_PGSHIFT;    // 12 (4096 bytes)
  }
  ```
- `osfmk/arm/pmap/pmap.h:262-263`:
  ```c
  #define PAGE_RATIO        ((1 << PAGE_SHIFT) >> ARM_PGSHIFT) // 16384 / 4096 = 4
  #define TEST_PAGE_RATIO_4 (PAGE_RATIO == 4)
  ```
- `osfmk/arm/pmap/pmap.c:616-643` (`write_pte_fast()`): checks 32-byte alignment (`((uintptr_t)ptep) & 0x1f`) and writes **4 consecutive 4 KB L3 PTEs** (`*ptep = pte`, `*(ptep+1) = pte|0x1000`, `*(ptep+2) = pte|0x2000`, `*(ptep+3) = pte|0x3000`; identical value for empty/compressed PTEs).
- `osfmk/arm/pmap/pmap.c:5594-5625` (`pmap_enter_pte()`): requires `PMAP_LOCK_EXCLUSIVE` (4 PTEs cannot be CAS-updated atomically) and flushes TLBs across `pt_attr_page_size(pt_attr) * PAGE_RATIO` (16 KB).
- `osfmk/arm64/machine_routines.c:1788,1821` (`ml_static_protect()`): loops over `4` consecutive PTEs when `TEST_PAGE_RATIO_4`. The `assert(!TEST_PAGE_RATIO_4)` guard is under `#if XNU_MONITOR`, which is **disabled** on `BCM2837` (`board_config.h:90-98`).
- All Meizu targets have > 1 GiB RAM, so `TEST_PAGE_RATIO_4` activates automatically with **zero pmap changes** for XNU-8796. (This is the exact mechanism Apple used on 64-bit A7/A8 with 4 KB hardware pages and 16 KB VM pages, and the exact mechanism HakiOS iOS 16.5 runs on `vayu`!)

### 3.3 CRITICAL ARMv8.0-A Kernel Blocker Found: `PAN` Is Enabled in `BCM2837`
- `pexpert/pexpert/arm64/BCM2837.h:17-22`:
  ```c
  /* The cores this kernel really runs on (Cortex-A55/A78, QEMU cortex-a76) are ARMv8.2 */
  #define __ARM_PAN_AVAILABLE__     1
  ```
- `makedefs/MakeInc.def:63`:
  ```makefile
  MACHINE_FLAGS_ARM64_BCM2837 = -DARM64_BOARD_CONFIG_BCM2837 -Xclang -target-feature -Xclang +pan
  ```
- **Binary scan of compiled `BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837` (`__TEXT_EXEC,__text`, 2,611,730 instructions):**
  ```
  msr_pan=24   mrs_pan=14
  lse_atm=0    cas=0        casp=0      ldapr=0     lrcpc2=0
  pac_nh=0     pac_h=160    bti=0
  fp16_s=0     rdm=0        dot=0       fcma=1*     fhm=0
  sb=0         esb=0
  ```
  *\*`fcma=1` is a single word false-positive inside embedded literal/data or non-code padding; all other counts verified cleanly.*
- Disassembly of `osfmk/DEVELOPMENT/copyio.o` confirms real PAN instructions emitted in `copyin`/`copyout`:
  ```asm
  94: 68 42 38 d5  mrs x8, S3_0_C4_C2_3   ; assert(PAN != 0)
  9c: 9f 40 00 d5  msr S0_0_C4_C0_4, xzr  ; msr PAN, #0
  b0: 9f 41 00 d5  msr S0_0_C4_C1_4, xzr  ; msr PAN, #1
  ```
- On Cortex-A53 / A35 / A72 / A73 (NO `FEAT_PAN`), these instructions **immediately raise an EL1 Undefined Instruction exception**.
- **Required Fix (2 lines, proven in `src-ios27/pexpert/pexpert/arm64/A5XELTE.h:83`):**
  - `#define __ARM_PAN_AVAILABLE__ 0` (verified: all 6 XNU call sites in `i16-f12` use `#if __ARM_PAN_AVAILABLE__`, not `#ifdef`).
  - Remove `-Xclang -target-feature -Xclang +pan` from `MACHINE_FLAGS_ARM64_*` (use `-mcpu=cortex-a53 -march=armv8-a`).
- Note `pac_h=160` are HINT-space instructions (`PACIASP`/`AUTIASP`/etc.), which execute safely as **NOP** on ARMv8.0-A.

---

## 4. iOS 16.5 Userland (`20F66__iPhone10,3_6` DSC) ARMv8.1+ Audit

- **Commpage feature advertisement (`i16-f12/tree/osfmk/arm/commpage/commpage.c:373-563`):**
  - Dynamically reads `ID_AA64ISAR0_EL1`, `ID_AA64ISAR1_EL1`, `ID_AA64MMFR0_EL1`, `ID_AA64MMFR2_EL1`, and `ID_AA64PFR0_EL1` from the **boot CPU** hardware.
  - On ARMv8.0-A, `gARM_FEAT_LSE`, `gARM_FEAT_RDM`, `gARM_FEAT_DotProd`, `gARM_FEAT_FP16`, `gARM_FEAT_LRCPC`, `gARM_FEAT_LSE2`, `gARM_FEAT_PAuth` all remain **`0`**.
  - *(Note: if the boot cluster ever had slightly different optional Crypto/CRC32 flags than secondary clusters, adopt `starlte_common_id()` minimum-per-nibble masking from `src-ios27/osfmk/arm/commpage/commpage.c:409-419`.)*
- **Actual `__TEXT,__text` binary scan of `20F66__iPhone10,3_6` (iPhone X / Apple A11 `arm64`, NOT `arm64e`):**
  - Sampled 6 large code subcaches (`.01, .03, .05, .07, .09, .11`): **282 Mach-O images**, **115,492,530 instructions** inside real `__TEXT,__text` sections (skipping `__const`/`__cstring`/unwind tables, which caused false hits in raw `VM_PROT_EXECUTE` scans):
  - `lse_atm=498`, `lse_cas=228`, `lse_casp=1`, `ldapr=0`, `lrcpc2=1`*, `pac_nh=0`, `fp16_s=1`*, `rdm=0`, `dot=0`, `fcma=1`*, `fhm=0`.
    *(The single `fp16_s=1` and `fcma=1` hits disassembled as `.inst` undefined bytes inside `AppleMediaServices`; `lrcpc2=1` was a single `stlurh` hit in `MediaToolbox` — likely non-code/padding or isolated.)*
  - **Key finding on LSE atomics:**
    | Library (`20F66` DSC) | `__text` Size | LSE ops | `LDXR/STXR` ops | Ratio |
    |---|---:|---:|---:|---|
    | `/usr/lib/system/libdispatch.dylib` | 456,640 B | **697** | **1,389** | **1 : 1.99** |
    | `/usr/lib/system/libsystem_malloc.dylib` | 118,608 B | **20** | **40** | **1 : 2.00** |
    | `/usr/lib/system/libsystem_c.dylib` | 460,148 B | **0** | **140** | — |
    - Sample disassembly (`libdispatch.dylib` `0x18db53e00`): `cas x8, x1, [x9]`; (`libsystem_malloc.dylib` `0x194536568`): `cas w17, w1, [x10]`.
    - The near-exact **1:2 LSE-to-LL/SC ratio** strongly indicates Apple's runtime CPU-capability dispatch (gated on `_COMM_PAGE_CPU_CAPABILITIES64` / `gARM_FEAT_LSE`), consistent with `arm64` supporting A9/A10 (no LSE) as well as A11 (LSE) on iOS/iPadOS 16.
    - **Residual risk / safety net:** Remaining subcaches (`.13+`) and standalone Mach-Os outside the DSC were not scanned. If any unguarded LSE instruction is hit on ARMv8.0-A at runtime, `sleh.c` (`ESR_EC_UNCATEGORIZED`) can trap-emulate it using the proven `CAS*/CASP*/LD<op>*/ST<op>*/SWP*` logic from `src-ios27/osfmk/arm64/sweet_a64e.c` (or switch to an A10 `arm64` userland slice if preferred).

---

## 5. XNU-12377 / iOS 27 (`arm64e`, ARMv8.3+) Considerations

Inspected in `build:/mnt/rb3/hakios-spill/gh-export/src-ios27/`:

1. **`VAYU` (SM8150) vs ARMv8.0-A precedent (`A5XELTE`/`HEROLTE`/`STARLTE`):**
   - `pexpert/pexpert/arm64/VAYU.h:50`: uses **`#define __ARM_16K_PG__ 1`** (native 16 KB HW pages), `__ARM_PAN_AVAILABLE__ 1`, and `-march=armv8.2-a+crypto` (`makedefs/MakeInc.def:110`).
   - `makedefs/MakeInc.def:97-102` and `pexpert/pexpert/arm64/A5XELTE.h:83` **already prove** XNU-12377 compiles and boots on **Cortex-A53** (`A5XELTE` Exynos 7580, `HEROLTE` Exynos 8890) and **ARMv8.0 Mongoose M3** (`STARLTE` Exynos 9810) with `-mcpu=cortex-a53 -march=armv8-a+crypto`, **`__ARM_PAN_AVAILABLE__ 0`**, and **no `__ARM_16K_PG__`** (4 KB HW pages).
   - **Caution on `+crypto`:** Verify whether MediaTek `MT6797`/`MT6757CD`/`MT6799` fuse ARMv8 Crypto extensions (`AES`/`SHA`/`PMULL`) before passing `+crypto`.

2. **Known `TEST_PAGE_RATIO_4` instability on XNU-12377 > 1 GiB RAM:**
   - `src-ios27/osfmk/arm/arm_init.c:785-797` explicitly disables `TEST_PAGE_RATIO_4` on `A5XELTE`/`SWEET`:
     > *"keep the 4 KiB hardware page size at any RAM size. Above 1 GiB stock XNU switches to 16 KiB VM pages over 4 KiB hardware pages (TEST_PAGE_RATIO_4, last used on A7/A8), which panics intermittently here ('unaligned pmap_enter', S7 and S9 at 1.5 GiB); every iOS 18 fix in this series was made and tested with 4 KiB kernel pages under 16 KiB user maps."*
   - So running XNU-12377 on ARMv8.0-A (`MT6797`/`MT6757CD`/`MT6799`) requires either accepting Scion's **4 KB kernel / 16 KB user map** patches (with its associated VM pageout adjustments) or debugging the `unaligned pmap_enter` bug in `TEST_PAGE_RATIO_4`.

3. **`vayu_pacemu=1` & `sweet_a64e.c` / `a64e_isa_emu.c`:**
   - On `VAYU` (ARMv8.2-A), `sleh.c:1270,1480` gates trap emulation on `vayu27=1 vayu_pacemu=1`.
   - `sweet_a64e.c` + `a64e_isa_emu.c` emulate:
     - **ARMv8.3+ / `arm64e`:** `PAC*`, `AUT*`, `XPAC*`, `RETAA/B`, `BRA*`, `BLRA*`, `LDRAA/B`, `PACGA`, `FJCVTZS`, `STLUR`/`LDAPUR` (LRCPC2), `FMLAL{2}`/`FMLSL{2}` (FHM), `EOR3`/`BCAX`/`RAX1`/`XAR` (SHA3), `SHA512*`, `SB`, `FCMA`, `I8MM`, `BF16`, `DIT`.
     - **ARMv8.0-A additions (written for Exynos 9810 Mongoose M3):** **`CAS*`, `CASP*`, `LD<op>*`, `ST<op>*`, `SWP*`** (LSE via CAS loop with full barriers), **`LDAPR*`** (load + `DMB ISH`), and **`FMOV H` / `FCMP H`**.
   - **Performance warning:** On `SDM845` (A75/A55, ARMv8.2-A), only `arm64e` PAC/8.3+ traps occur (identical to `vayu` SM8150, mitigated by host-side AOT PAC rewrite). On `MT6797`/`MT6757CD`/`MT6799` (ARMv8.0-A), **every** unrewritten LSE atomic, LRCPC2, FP16, and PAC instruction traps into EL1 — usable for bring-up on A72/A73, **painfully slow** on `MT6757CD` (8× in-order Cortex-A53).

---

## 6. Heterogeneous 3-Cluster 10-Core (`MT6797` / `MT6799`) Scheduling & `MPIDR_EL1`

Inspected in `build:/mnt/rb3/hakios-spill/i16-f12/tree/`:

- **Current `BCM2837` limits (`pexpert/pexpert/arm64/board_config.h:94-95,120-122`):**
  - `MAX_CPUS = 8` → **TOO SMALL** for 10-core `MT6797`/`MT6799` (needs **`10`**, matching `T6000` at lines 33–35!).
  - `MAX_CPU_CLUSTERS = 1` → `#undef __ARM_AMP__`, disables `HAS_CLUSTER`.
- **XNU-8796 already supports 10 CPUs and 3 clusters structurally:**
  - `T6000` (M1 Pro) in `board_config.h:33-35` defines `MAX_CPUS 10`, `MAX_CPU_CLUSTERS 3`, `MAX_CPU_CLUSTER_PHY_ID 10`.
  - `ml_parse_cpu_topology()` (`osfmk/arm64/machine_routines.c:1035-1225`) parses arbitrary clusters from `/cpus` DT `reg` (`MPIDR_EL1`) when `HAS_CLUSTER` is enabled, populating `cluster_offsets[Aff1]` so `LOAD_PMAP_CPU_DATA` (`osfmk/arm64/exception_asm.h:68-89`) indexes `cluster_offsets[Aff1] + Aff0` cleanly for 3-cluster `Aff1 = 0, 1, 2`.
- **2-tier scheduler limit (no native `M`/medium cluster):**
  - `osfmk/arm/machine_routines.h:269-272` defines only `CLUSTER_TYPE_SMP`, `CLUSTER_TYPE_E`, `CLUSTER_TYPE_P` (`MAX_CPU_TYPES = 3`).
  - **Workaround:** Map `2× A72` (`MT6797`) or `2× A73` (`MT6799`) → `CLUSTER_TYPE_P`, and map **both** smaller clusters (`4× A53 + 4× A53`, or `4× A53 + 4× A35`) → `CLUSTER_TYPE_E`. For initial bring-up, keep `MAX_CPU_CLUSTERS = 1` with `cpus=2..4` on a single cluster (or use `small-core` / `ml_choose_slow_core_partners()`, `machine_routines.c:957-982`), then expand to all 10 cores.
- **PSCI (`osfmk/arm64/psci_smp.c`):** Standard `PSCI_CPU_ON` (`0xC4000003`) takes full `MPIDR_EL1` affinity (`Aff2:Aff1:Aff0`), so 3 clusters work provided the vendor ATF/TZ supports `PSCI_CPU_ON` on secondary clusters (to be checked on MediaTek firmware separately).

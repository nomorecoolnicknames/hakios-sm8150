# M03 — MediaTek Bootchain (`BROM` / `Preloader` / `LK` / `ATF BL31` / `PSCI` / `EL1`) & `xnuloader-mtk` Porting Report

> **Scope:** Read-only architectural research and bare-metal loader design for booting XNU (`DEVELOPMENT_ARM64_BCM2837`, iOS 16.5 / `xnu-8796.121.2`) from stock MediaTek Little Kernel (`LK`) on:
> - **Meizu MX6 (`m95`)** — `MT6797` (Helio X20, 2×A72 + 4×A53 + 4×A53)
> - **Meizu PRO 7 (`M1792` / `M792H` / `M792Q`)** — `MT6757CD` (Helio P25, 8×A53)
> - **Meizu PRO 7 Plus (`M1793`)** — `MT6799` (Helio X30, 2×A73 + 4×A53 + 4×A35)
>
> **Evidence labels:** **FACT** (directly verified in local source trees, docs, or cited public references), **INFERENCE** (derived from verified facts), **UNKNOWN** (must be measured on the physical phone before flashing). No phones were touched, no builds were run, no secrets are included.

---

## Executive Summary

1. **You do NOT need UEFI / EDK2 on MediaTek.** While `vayu` (SM8150) boots XNU through `ABL -> BootShim -> Mu-Silicium UEFI -> xnuloader (loader.efi)`, upstream HakiOS already proves a direct bare-metal path on MediaTek (`remotes/upstream/mtk:mtkloader/`):
   `BROM -> Preloader -> stock LK -> boot.img ("kernel" = gzip(mtkloader.bin | pad | Android Image | "XNUP")) -> XNU`.
   Stock `LK` treats `mtkloader.bin` as a standard ARM64 Linux `Image` (`0x644d5241` magic at `+0x38`), loads it at **`0x40080000`** with MMU/caches off and `x0 = FDT`, and enters it directly.
2. **All three target SoCs share `0x40000000` DRAM base and `0x40080000` kernel load address**, not SM8150's `0x80000000`. However, their **reserved-memory holes (`ATF BL31`, `TEE`, `modem/CCCI`, `framebuffer`, `ramoops`) are dynamic (`mblock`) and MUST be read from live FDT / `/proc/iomem`** — never hardcoded across models or RAM sizes.
3. **Major platform split (do NOT ignore):**
   - **MX6 (`MT6797`)** and **PRO 7 Plus (`MT6799`)** have **GICv3** (closer to upstream `mtkloader` / `xnu/files/osfmk/arm64/gic_v3_irq.c`), though at *different* MMIO bases (`0x19000000` vs `0x0c000000`).
   - **PRO 7 (`MT6757CD`)** has **GIC-400 (GICv2)** at `0x10231000` (same family as `MT6755` / M3 Note, requiring a GICv2 MMIO driver rather than HakiOS's GICv3 driver).
4. **Boot image format gotcha:** Upstream `tools/chainboot.py` asserts `header_version == 2`, whereas Nougat-era Meizu `MX6` / `PRO 7` stock `boot.img` uses **header `v0`** (`ANDROID!`, 2048-byte page, `Image.gz-dtb`, no 512-byte MTK header). `chainboot-mtk.py` must support `v0` (and keep `dtb` appended after the blob or preserve the stock `Image.gz-dtb` layout).
5. **Verified boot:** `MT6797` / `MT6757CD` / `MT6799` predate AVB 2.0 (no `vbmeta` partition). Chain is `Preloader -> LK -> boot.img` gated by `seccfg` / OEM lock state (`Orange State` = unlocked with 5s delay + LK overlay layer 3 warning; `Red State` = signature failure halt). All three chips are listed in `mtkclient/config/brom_config.py` (`XFLASH` mode), and the lab MX6 already runs a `Kaeru`-patched LK that accepts unsigned `boot`/`recovery`.

---

## 1. How `vayu` Boots XNU vs How MediaTek Boots XNU

### 1.1 `vayu` (SM8150) — UEFI / `xnuloader` Path (**FACT**)

Sources: [mkxnuimg.py](file:///home/vlad/brawl2/wt-vayu-dev/mkxnuimg.py), [loader.c](file:///home/vlad/brawl2/wt-vayu-dev/xnuloader/loader.c), [uefi-boot.md](file:///home/vlad/brawl2/wt-vayu-dev/docs/uefi-boot.md), [f12-08-xnuloader29.patch](file:///home/vlad/brawl2/fanout12/patches/f12-08-xnuloader29.patch).

```
ABL (Android Bootloader, SM8150)
  └─ loads boot.img (header v1): kernel = gzip(BootShim.bin + SILICIUM_UEFI.fd + ["XNUP"]) + DTB
       └─ BootShim (with REQUIRES_KERNEL_HEADER=1 Linux ARM64 Image header)
            ├─ copies UEFI FD to FD_BASE (e.g., 0x9FD00000, size 0x200000 on redwood)
            └─ copies "XNUP" payload to PAYLOAD_BASE = 0xF0000000 (max 0x04000000 = 64 MiB)
                 └─ Project Silicium UEFI (Boot Manager hook)
                      └─ starts xnuloader (loader.efi, PE/COFF EFI app)
                           ├─ parses "XNUP" ("kernel" Mach-O, "ramdisk", cmdline, kernel.ver)
                           ├─ allocates free DRAM [physBase, physBase + memSize) (32 MiB aligned, BASE_ALIGN=0x02000000)
                           ├─ copies LC_SEGMENT_64, patches "XNULDRST" return slot
                           ├─ builds Apple DeviceTree + boot_args rev 2
                           ├─ puts full cmdline in /chosen/hakios-bootargs (loader 1.9; boot_args.commandLine holds 607 chars)
                           ├─ optional: PSCI boots secondary big core (bootcpu=N)
                           └─ jump_to_kernel(entry_va + slide, ba_pa):
                                daifset #0xf -> clean stack -> clear SCTLR_EL1.{M,C,I} -> ic iallu -> dsb sy -> isb -> mov x0, ba_pa -> br entry
```

> **Note:** The remote VM path `build:/mnt/rb3/hakios-spill/f12-xnuloader29/` was not fetched (read-only local inspection only); the loader 2.9 menu/bounds-check changes were inspected via [f12-08-xnuloader29.patch](file:///home/vlad/brawl2/fanout12/patches/f12-08-xnuloader29.patch) (`hkcheck.h` validates `"XNUP"` and Mach-O bounds before jumping; `hkcmd.h` handles safe-mode boot-arg filtering).

### 1.2 Upstream MediaTek (`MT6768` / `X6826B`) — Bare-Metal `mtkloader` Path (**FACT**)

Sources: `wt-upstream-main` branch `remotes/upstream/mtk`:
- `docs/mtk-porting.md`
- `mtkloader/start.S`, `mtkloader/link.ld`, `mtkloader/build.sh`, `mtkloader/mtkloader.c`, `mtkloader/mtkdbg.h`, `mtkloader/mtkconnsys.h`
- `tools/chainboot.py`
- Earlier local summary: [M2-boot-platform.md](file:///home/vlad/brawl2/reports/mt6755/M2-boot-platform.md)

```
BROM -> Preloader -> LK (stock, untouched)
  └─ LK loads boot.img as an Android kernel (ARM64 Linux Image) to 0x40080000, MMU/caches OFF, x0 = LK FDT
       └─ kernel = gzip(mtkloader.bin | zero pad to CHAIN_OFFSET=0x40000 | Android Image | [16-align] "XNUP")
            ├─ mtkloader.bin header carries:
            │    +0x10 image_size = covering total (1 MiB aligned)
            │    +0x28 res2       = Android Image length
            │    +0x30 res3       = "XNUP" payload offset from _start
            │    +0x38 magic      = "ARM\x64" (0x644d5241)
            ├─ Checks DRAM marker (MARKER_PA):
            │    MARK_DONE    ("NXDN") -> chain_android() (XNU log already saved)
            │    MARK_RUNNING ("NXRN") -> rescue_log() to ramoops -> chain_android()
            ├─ Checks one-shot trigger in ramoops pmsg ("DARWIN-REDWOOD:BOOT-XNU"):
            │    absent -> chain_android() (copies Android Image down to 0x40080000 via position-independent chain_stub at CHAIN_STUB_PA and br KERNEL_PA with x0 = lk_dtb)
            └─ present -> run_xnu():
                 ├─ parses "XNUP" right after Android Image (no 0xF0000000 hardcoded copy!)
                 ├─ copies Mach-O LC_SEGMENT_64 into reserved-free XNU DRAM window
                 ├─ builds minimal Apple DT + boot_args rev 2 (using LK's framebuffer!)
                 ├─ disables OVL0 per-pixel alpha & hides LK's layer-3 "Orange State" overlay
                 ├─ fixes ICC_CTLR_EL1.EOImode (GICv3 only!) + optional PSCI watcher core
                 └─ jump_to_kernel(kva_to_pa(entry_va), ba_pa) -> EL1h, MMU/caches OFF
```

### 1.3 Key Comparison: `vayu` `xnuloader` vs `mtkloader` (**FACT**)

| Aspect | `vayu` / SM8150 (`xnuloader`) | `MTK` (`mtkloader`) |
| --- | --- | --- |
| Bootloader layer | `ABL -> BootShim -> Mu-Silicium UEFI -> loader.efi` | `LK -> mtkloader.bin` (**no UEFI / EDK2 needed**) |
| Image container | `boot.img` v1, gzip(`BootShim + UEFI FD + XNUP`) + DTB | `boot.img` v2 (needs **v0** for MX6/PRO 7!), gzip(`mtkloader + pad + Android Image + XNUP`) |
| Kernel load PA | `BootShim` relocates FD to `0x9FD00000`, `XNUP` to `0xF0000000` | LK decompresses straight to `0x40080000`; `XNUP` read in-place via `res3` |
| Entry CPU state | UEFI runs with MMU **on** (normal memory); `jump_to_kernel` flushes stack & turns M/C/I off | LK enters with MMU & caches **off** (device memory); must compile with `-mgeneral-regs-only -mstrict-align -fno-builtin` |
| Default boot target | HakiOS (or `boot_menu` via UEFI `ButtonsDxe`) | **Android** by default; one-shot XNU via `pmsg` marker (`chain_android()` fallback) |
| Log return channel | `loader_return_stub` -> UEFI stays resident -> writes GPT `logdump` or USB fastboot upload | `xnu_return_stub` (with `dcache_clean_all`) -> writes **ramoops** console zone -> PSCI warm reset -> Android reads `/sys/fs/pstore/console-ramoops-0` |
| `boot_args.commandLine` | 607 chars + full line in `/chosen/hakios-bootargs` | 607 chars (`BOOT_LINE_LENGTH=608`); adopt `hakios-bootargs` too |
| Build toolchain | PE/COFF via clang/lld (`loader.efi`) | Flat ELF->bin via `clang` + `ld.lld` (or `zig ld.lld`) at `-T link.ld` (`. = 0x40080000`), `-Os` |

**INFERENCE:** MediaTek `LK` natively boots a standard ARM64 Linux `Image` inside `boot.img` with MMU off — **we do NOT need UEFI/EDK2** on MX6, PRO 7, or PRO 7 Plus.

---

## 2. MediaTek Bootchain & SoC Hardware Conditions

### 2.1 SoC Comparison Table (`MT6797` vs `MT6757CD` vs `MT6799` vs `MT6768` ref)

| Property | **MT6797** (Meizu MX6 `m95`) | **MT6757CD** (Meizu PRO 7 `M1792`) | **MT6799** (Meizu PRO 7 Plus `M1793`) | **MT6768** (`X6826B` ref) |
| --- | --- | --- | --- | --- |
| CPU topology | 10-core tri-cluster: 4×A53 + 4×A53 + 2×A72 (ARMv8.0) | 8-core dual-cluster: 4×A53 + 4×A53 (ARMv8.0) | 10-core tri-cluster: 4×A35 + 4×A53 + 2×A73 (ARMv8.0) | 8-core: 6×A55 + 2×A75 (ARMv8.2) |
| DRAM base | **`0x40000000`** (**FACT**, MX6 `DEVICE_FACTS` / DTS) | **`0x40000000`** (**FACT**, MT6757 DTS / `BoardConfig`) | **`0x40000000`** (**FACT**, MT6799 scatter / DTS) | `0x40000000` (**FACT**) |
| Kernel load PA | **`0x40080000`** (**FACT**, MX6 stock boot) | **`0x40080000`** (typical; some configs set `base=0x40078000, offset=0x8000` → still `0x40080000`) | **`0x40080000`** (**FACT** web ref; verify live) | `0x40080000` (**FACT**) |
| `boot.img` header | **`v0`**, 2048B page, `Image.gz-dtb`, no 512B MTK hdr (**FACT**, `M5-mx6-mt6797.md`) | `v0` (Android 7.0 Nougat) — **UNKNOWN** exact page/offsets until dumped | `v0` (Android 7.0 Nougat) — **UNKNOWN** exact page/offsets until dumped | `v2` (`ANDROID!`, 32 MiB `boot_a`) |
| `ramdisk` / `tags` | `0x45000000` / `0x44000000` (**FACT**, `M5`) | ~`0x45000000` / `0x44000000` (verify stock header!) | **UNKNOWN** (verify stock header!) | kept from stock |
| **GIC version & base** | **`arm,gic-v3`**: GICD **`0x19000000`** (64K), GICR **`0x19200000`** (2M) (**FACT**, MX6 DTS + upstream `mt6797.dtsi`) | **`arm,gic-400` (GICv2)**: GICD **`0x10231000`**, GICC `0x10232000` (+ sysirq `0x10200620`) (**FACT** family DTS; verify live) | **`arm,gic-v3`**: GICD **`0x0c000000`** (256K), GICR **`0x0c040000`** (2M) (**FACT** DTS snippet; verify live) | `arm,gic-v3`: GICD `0x0c000000`, GICR `0x0c040000` |
| **Watchdog (`TOPRGU`)** | `0x10007000` (**FACT**, `mtkclient brom_config.py`) | `0x10007000` (**FACT**, `mtkclient brom_config.py`) | **`0x10211000`** (**FACT**, `mtkclient brom_config.py` — *different!*) | `0x10007000` |
| **UART0** | `0x11002000` (**FACT**, `mtkclient brom_config.py`) | `0x11002000` (**FACT**, `mtkclient brom_config.py`) | **`0x11020000`** (**FACT**, `mtkclient brom_config.py` — *different!*) | `0x11002000` |
| `mtkclient` chip / DA | `0x6797` (`0x279`), `XFLASH`, `mt6797_payload.bin` | `0x6757` (`0x551`), `XFLASH`, `mt6757_payload.bin` | `0x6799` (`0x562`), `XFLASH`, `mt6799_payload.bin` | `0x6768`, `XFLASH` |
| GPU (context only) | Mali-T880 MP4 (Midgard v5) | Mali-T880 MP2 (Midgard v5) | PowerVR 7XTP-MT4 (not Mali) | Mali-G52 (Bifrost v7) |

### 2.2 Exception Level (`EL1` vs `EL2`) at LK Entry

- **FACT (Architecture & MediaTek flow):**
  1. `BROM` → `Preloader` (initializes DRAM, clocks, loads `ATF BL31` + `TEE BL32` + `LK`).
  2. `ATF BL31` initializes **EL3** Secure Monitor (PSCI, SMC routing, EMI MPU / TZC lockdown) and drops to Non-Secure world to run `LK`.
  3. `LK` loads `boot.img` kernel at `0x40080000` and jumps with `x0 = dtb_pa` (usually via `ATF` or directly if `LK` runs NS-EL1).
  4. On **production MediaTek phones of this generation (3.18 / 4.4)**, `LK` + `BL31` typically enter the kernel at **Non-Secure `EL1h`**, with `MMU` off, `D-cache` off, `I-cache` off, and `DAIF` masked. However, if GenieZone or a hypervisor stub is present, entry may be **`EL2`**.
- **FACT (`mtkloader/start.S` already handles both):**
  - Checks `CurrentEL >> 2`: installs `vbar_el2` if `EL2`, `vbar_el1` if `EL1`.
  - In `jump_to_kernel(entry_pa, boot_args_pa)`: if `CurrentEL == 2`, writes `HCR_EL2 = (1 << 31)` (RW=1, AArch64 EL1), `SPSR_EL2 = 0x3c5` (`EL1h`, DAIF masked), `ELR_EL2 = entry_pa`, and executes `eret`. If already `EL1`, clears `SCTLR_EL1.{M,C,I}`, executes `ic iallu; dsb sy; isb; br x16`.
- **UNKNOWN (verify on phone):** Actual `CurrentEL`, `SCTLR_EL1`, `CPACR_EL1`, `CNTKCTL_EL1`, `CNTFRQ_EL0`, and `CNTPCT_EL0 - CNTVCT_EL0` delta (if non-zero virtual counter offset exists from EL2, XNU timers break!). Our stage-1 diagnostic (`fbdiag`) prints all of these to `ramoops` before touching XNU.

### 2.3 DRAM Base (`0x40000000`) & Reserved Memory Holes (`ATF BL31` / `TEE` / `mblock`)

- **FACT:** Unlike SM8150 (`0x80000000`), **all three MediaTek SoCs start physical DRAM at `0x40000000`**.
- **FACT (Reserved holes you MUST NOT overwrite or hand to XNU):**
  - On MediaTek platforms, **Preloader & LK track memory via `mblock`** and dynamically patch `/memory` and `/reserved-memory` (with `no-map`) in the FDT passed in `x0`.
  - **EMI MPU / TZC hardware protection:** `ATF BL31` locks down secure ranges via the External Memory Interface Memory Protection Unit (`EMI MPU`). Any Normal-World read/write into an `ATF BL31` or `TEE` (`Trustonic Kinibi` / `t-base` or `Microtrust`) region causes an immediate **Synchronous External Abort / security violation reset** — even if XNU's allocator thinks it's free DRAM!
  - **Known examples (DO NOT hardcode; for sizing intuition only):**
    - `MT6797` boot log reference: `[TZ_INIT] ATF entry addr, dram addr: 0x101000, 0x44600000`, `[TZ_EMI_MPU] MPU [0x44600000-0x4460FFFF]` (64 KiB+ ATF region; `mblock` also carves `tee-reserved`, `SPM-reserved`, `framebuffer`, `ramoops`, `ccci` modem).
    - `MT6757` BSP examples: `BL31` / `atf-log-reserved` / `tee-secmem` carved out statically or via `mblock` (`no-map`), commonly sitting in the first ~1–2 GiB alongside modem/CCCI and `ramoops` (exact addresses vary by SKU and RAM size — 4 GiB vs 6 GiB).
    - `MT6768` (`X6826B`) lesson: `mtkloader` avoids *all* low-DRAM holes (`0x40000000..0xbfffffff` containing LK, Android Image, ATF, TEE, FB, ramoops, modem) by giving XNU a single clean contiguous window above them (`0xc0000000`, size `0xfe000000`).
- **INFERENCE (Window selection rule for MX6 / PRO 7 / PRO 7 Plus):**
  - On a **4 GiB** phone (`0x40000000..0x13fffffff`) or **6 GiB** phone (`0x40000000..0x1bfffffff`), `0x40000000..0x7fffffff` (or `0x80000000..`) is crowded with `kernel`, `chain_stub`, `ramoops`, `LK FB`, `ATF BL31`, `TEE`, and `CCCI` modem!
  - **Parse the live FDT `/memory` and `/reserved-memory` (and cross-check `/proc/iomem` from Android root)**, compute the **largest contiguous gap** clear of *all* `no-map` regions + `loader/payload` + `framebuffer` + `ramoops` + `ccci`, align `physBase` up to `BASE_ALIGN = 0x02000000` (32 MiB, required for XNU 16K-page L2 blocks), and align `memSize` down to `0x02000000`.
  - **Never assume `0xc0000000` is clear on 3 GiB / 4 GiB devices without checking the live FDT first!** (Example: on a 3 GiB MX6, RAM ends at `0x40000000 + 0xc0000000 = 0x100000000`, so `0xc0000000` only has 1 GiB left!)
  - Check **where `XNU_PHYS_BASE` fits relative to `marker`/`panic_log`**: keep `PANIC_LOG_BASE` and `MARKER_PA` *outside* XNU's `[physBase, physBase + memSize)` or in a dedicated unallocated slice so XNU cannot clobber the run marker.

### 2.4 `PSCI` (`SMC #0`, `CPU_ON`) & Multi-Cluster `SMP`

- **FACT (SMC IDs & convention):**
  - Standard ARM PSCI 0.2/1.0 via `smc #0` into EL3 (`ATF BL31`):
    - `PSCI_CPU_ON_64` = **`0xC4000003`** (`x0 = fid`, `x1 = target_mpidr`, `x2 = entry_pa`, `x3 = context_id`) — used by `mtkloader/start.S`!
    - `PSCI_CPU_ON_32` = **`0x84000003`** — **IMPORTANT:** `meizu6797_6c_m_flat.dts:85-91` explicitly lists `cpu_on = <0x84000003>`! (`BL31` usually implements both `0xC4000003` for AArch64 callers and `0x84000003` for AArch32/legacy bindings, **but our loader & XNU `psci_smp.c` must test/confirm which FID returns `0` (SUCCESS) on live `MT6797`/`MT6757`/`MT6799` BL31**!)
    - `PSCI_SYSTEM_RESET` = **`0x84000009`** (keeps DRAM self-refreshed on `MT6768`, unlike a raw `TOPRGU` reset — verify DRAM retention on Meizu!).
- **FACT (Cluster / `MPIDR` layout — verify exact `reg` values from live FDT `/cpus`):**
  - **`MT6797` (Helio X20, 10 cores):**
    - Cluster 0 (`0x000..0x003`): 4× Cortex-A53 (little)
    - Cluster 1 (`0x100..0x103`): 4× Cortex-A53 (mid)
    - Cluster 2 (`0x200..0x201`): **2× Cortex-A72 (big)** — confirmed in MX6 flat DTS (`cpu@200`, `cpu@201`, [M5-mx6-mt6797.md](file:///home/vlad/brawl2/reports/mt6755/M5-mx6-mt6797.md))
  - **`MT6799` (Helio X30, 10 cores):**
    - Tri-cluster: 4× Cortex-A35 + 4× Cortex-A53 + **2× Cortex-A73 (big)** (`cpu@0..`, `cpu@100..`, `cpu@200..`; verify cluster↔core-type assignment in live `mt6799` FDT — *do not guess which cluster ID is A73!*)
  - **`MT6757CD` (Helio P25, 8 cores):**
    - Dual-cluster: 4× Cortex-A53 (`0x000..0x003`) + 4× Cortex-A53 (`0x100..0x103`).
- **FACT (Upstream `mtkloader` lessons for SMP & GIC):**
  1. **Offer `core_order[]` starting with the boot core** (usually `0x000`), then the **big cores** (e.g., on MX6: `{0x000, 0x200, 0x201, 0x100, ...}`), so even `cpus=3` gives iOS both big cores!
  2. **Never put the loader's watchdog/watcher core inside the set of CPUs offered in ADT `/cpus`!** If `PSCI CPU_ON` returns `ALREADY_ON` to XNU, every rendezvous hangs forever.
  3. **GICv3 `EOImode` trap (`MT6797`, `MT6799`):** On `MT6768`, `ATF` leaves `ICC_CTLR_EL1.EOImode = 1`, so XNU (which writes only `ICC_EOIR1_EL1`, not `ICC_DIR_EL1`) takes **one timer interrupt and goes deaf forever**. Check `ICC_CTLR_EL1` bit 1 on boot core AND patch/clear it in `gic_v3_irq_cpu_init()` for secondary cores!
  4. **GICv2 (`MT6757CD`):** No `ICC_*_EL1` system registers exist — GIC-400 uses MMIO (`GICD=0x10231000`, `GICC=0x10232000`) plus `sysirq` polarity controller (`0x10200620`). Requires a dedicated GICv2 driver in XNU (not `gic_v3_irq.c`).

### 2.5 Verified Boot, `boot.img` Signing, Meizu Lock State & `mtkclient`

- **FACT (No AVB 2.0 / `vbmeta`):** `MT6797`, `MT6757CD`, and `MT6799` predate Android Verified Boot 2.0 (`vbmeta` partition does not exist). You **cannot** use `fastboot --disable-verity --disable-verification flash vbmeta`.
- **FACT (Chain of trust & states):**
  - `Preloader` verifies `LK` signature against OEM eFUSE root-of-trust.
  - `LK` checks `seccfg` lock state and `boot.img` / `recovery.img` signature:
    - **Green State (0):** Locked, valid OEM signature.
    - **Orange State (1):** Unlocked (`seccfg` unlocked or patched `LK`). Prints `"Orange State: your device has been unlocked"` (5s delay + **LK overlay layer 3**, which stays visible over iOS unless `OVL_SRC_CON` is cleared!).
    - **Red State (2/3):** Signature mismatch on locked device → boot halt / reboot loop.
- **FACT (Meizu-specific unlock & bypass status):**
  - Stock Meizu bootloaders reject `fastboot oem unlock` (historically locked / required proprietary token files).
  - **Lab MX6 (`MT6797`)** ([M5-mx6-mt6797.md](file:///home/vlad/brawl2/reports/mt6755/M5-mx6-mt6797.md)): Runs a **`Kaeru`-patched LK** that forces unlocked state and bypasses signature/flash checks — already accepts unsigned `boot` (`p26`) and `recovery` (`p1`). Do *not* overwrite it with Flyme 8 LK/preloader.
  - **`mtkclient` (BROM mode):** Supports all three chips (`MT6797` `0x6797`, `MT6757` `0x6757`, `MT6799` `0x6799`) in `brom_config.py` with `XFLASH` DA mode and per-chip payload bins (`mt6797_payload.bin`, `mt6757_payload.bin`, `mt6799_payload.bin`). Provides:
    1. Full partition backup (mandatory before any flash!).
    2. `seccfg` unlock attempt (`python mtk da seccfg unlock`) — note older Meizu custom preloaders/LK may require either a matching DA or a version-specific `LK` patch (`Kaeru`-style) if `seccfg` alone isn't accepted.
    3. **Emergency unbrick:** If a bad `boot.img` hangs before LK checks fastboot keys, BROM download mode restores stock `boot` directly (`mtk w boot boot_backup.img`). **Verify BROM entry works BEFORE the first flash.**
- **UNKNOWN:** Whether `fastboot boot <img.img>` (RAM boot without flashing!) works on stock/Kaeru MX6, PRO 7, or PRO 7 Plus. Always test `fastboot boot` with a harmless diagnostic image before ever flashing `boot`.

---

## 3. Exact Design of Bare-Metal `xnuloader-mtk`

### 3.1 Image Packing Format (`chainboot-mtk.py` — Supports `boot.img` `v0` & `v2`)

Unlike `upstream/mtk:tools/chainboot.py` (hardcoded `assert hver == 2`), Meizu MX6 / PRO 7 stock images are **`header_version == 0`**.

```
boot.img (ANDROID! header v0, page_size = 2048 or 4096)
  ├─ kernel  = gzip(blob) [+ appended DTB if LK requires Image.gz-dtb!]
  │            blob layout:
  │              +0x00000  xnuloader-mtk.bin  (<= CHAIN_OFFSET, e.g. 0x40000 = 256 KiB)
  │              +0x40000  Android's uncompressed Image (from stock Image.gz[-dtb])
  │              +align16  "XNUP" container (XNU Mach-O "kernel", small "ramdisk", optional "cmdline")
  ├─ ramdisk = stock Android ramdisk (untouched)
  ├─ second  = stock second (untouched)
  └─ SHA1 id = updated over (new_kernel, ramdisk, second) per AOSP bootimg v0
```

> **Header check for `Image.gz-dtb`:** On `MT6797`/`MT6757` (`3.18` / `4.4`), LK scans past the gzip stream inside `kernel` for the appended `FDT` magic (`0xd00dfeed`) and hands the patched copy's physical address in `x0`. `chainboot-mtk.py` **MUST** split the stock `Image.gz-dtb` into `(gzip_stream, trailing_dtb)`, decompress `gzip_stream` to get Android's `Image`, pack `gzip(xnuloader-mtk + pad + Image + XNUP)`, and **re-append `trailing_dtb`**! Verify the resulting `boot.img` size fits the `boot` partition size (check GPT, often 16–32 MiB on Nougat MTK!).

### 3.2 ARM64 Linux `Image` Header + `start.S` Entry Contract

```asm
/* xnuloader-mtk/start.S — linked at 0x40080000, built with:
 * -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os */
.section .text.boot
.global _start
_start:
    /* Standard 64-byte ARM64 Linux Image header (Documentation/arm64/booting.rst) */
    b       primary_entry           /* +0x00 code0 */
    .word   0                       /* +0x04 code1 */
    .quad   0x80000                 /* +0x08 text_offset (DRAM 0x40000000 + 0x80000 = 0x40080000) */
    .quad   0x02000000              /* +0x10 image_size  (patched by chainboot-mtk.py, 1 MiB align) */
    .quad   0x0a                    /* +0x18 flags: LE, 4K pages, anywhere in DRAM */
    .quad   0                       /* +0x20 res2: Android Image length (patched by chainboot-mtk.py) */
    .quad   0                       /* +0x28 res3: "XNUP" payload offset from _start (patched) */
    .quad   0                       /* +0x30 res4: reserved (optional: flags/board tag) */
    .ascii  "ARM\x64"               /* +0x38 magic = 0x644d5241 (LE) */
    .word   0                       /* +0x3c res5: PE/COFF header offset (0 = unused) */

primary_entry:
    msr     daifset, #0xf           /* mask D, A, I, F */
    mov     x19, x0                 /* save LK FDT (or ATAGs) pointer */

    /* Install early exception vectors for whichever EL LK entered us in */
    mrs     x1, CurrentEL
    lsr     x1, x1, #2
    adrp    x2, mtk_vectors
    add     x2, x2, :lo12:mtk_vectors
    cmp     x1, #2
    b.ne    1f
    msr     vbar_el2, x2
    b       2f
1:  msr     vbar_el1, x2
2:
    /* Stack 32 KiB below _start (0x40078000); ensure below LK's safe area */
    adr     x0, _start
    sub     x0, x0, #0x8000
    mov     sp, x0

    /* Zero .bss (device memory: 8-byte aligned stores only) */
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
3:  cmp     x0, x1
    b.ge    4f
    str     xzr, [x0], #8
    b       3b
4:
    mov     x0, x19                 /* arg0 = FDT/ATAGs physical address */
    bl      xnuloader_mtk_main
5:  wfe
    b       5b
```

**Handoff stub (`jump_to_kernel(entry_pa, boot_args_pa)`):**
- If `CurrentEL == 2`: set `HCR_EL2 = (1 << 31)` (AArch64 EL1), clear `CNTVOFF_EL2` (`msr cntvoff_el2, xzr` — **critical** so virtual timers match physical counter!), set `SCTLR_EL1` M/C/I off (`0x30d00800` safe reset mask or read-modify-write bic `0x1005`), `SPSR_EL2 = 0x3c5` (`EL1h`, DAIF masked), `ELR_EL2 = entry_pa`, `x0 = boot_args_pa`, `eret`.
- If `CurrentEL == 1`: clear `SCTLR_EL1.{M,C,I}` (`bic x2, x2, #0x1; #0x4; #0x1000`), `isb; ic iallu; dsb sy; isb; mov x0, x1; br x16`.

**Return & PSCI stubs (direct reuse from `mtkloader/start.S`):**
- `psci_cpu_on(mpidr, entry_pa, ctx)`: probe `0xC4000003` (SMC64) first, fallback to `0x84000003` (SMC32) if `NOT_SUPPORTED` (`-1`).
- `psci_system_reset()`: `0x84000009`, fallback to board-specific `TOPRGU` reset (`0x10007000` for MT6797/MT6757; `0x10211000` for MT6799).
- `xnu_return_stub`: `dcache_clean_all` (set/way `dc cisw` across LoC) -> disable M/C/I -> `ic iallu; tlbi vmalle1; dsb sy; isb` -> restore `vbar_el1`, `sp` -> `xnu_returned(...)` -> write log to `ramoops` -> reset to Android.

### 3.3 Parsing LK's `x0` Input (FDT + MediaTek `atag,*` Properties)

On ARM64 MediaTek LK, `x0` points to a **Flattened Device Tree (`FDT`)** (magic `0xd00dfeed`, big-endian), **never** legacy 32-bit ARM `ATAGs` (though checking `*(uint32_t *)x0 == 0xd00dfeed` vs `0x54410001` guards safely). Reuse the tiny zero-allocation FDT walker from `mtkloader/mtkconnsys.h` (`dt_be32`, `FDT_BEGIN_NODE`, `FDT_PROP`, `FDT_END_NODE`).

Extract dynamically into `struct mtk_boot_info`:
1. **`/memory@*` (`reg`)**: all physical DRAM banks (`base`, `size`) — handles 3/4/6 GiB SKUs cleanly.
2. **`/reserved-memory/*` (`reg`, `no-map`, `compatible`)**: build an exclusion list of *every* reserved hole (`atf`, `bl31`, `tee`, `secmem`, `gz`, `spm`, `ccci`/modem, `ramoops`/pstore, `framebuffer`/`consys`).
3. **`/chosen`:**
   - `atag,videolfb` (MediaTek custom property): framebuffer physical base (`fb_base`), size (`vram`), width/height/fps/LCM name — fallback to reading `OVL0_L0_ADDR` & `OVL0_L0_PITCH` directly.
   - `atag,mem` (if present): cross-check DRAM ranks against `/memory`.
   - `atag,boot` / `bootargs`: capture `boot_reason`, `androidboot.*` (diagnostic print only).
4. **`/ramoops` or `reserved-memory/ramoops`**: locate `pstore` region (`dump_records -> console -> ftrace -> pmsg`) so `plog_*` never relies on a hardcoded address!
5. **`/cpus/cpu@*` (`reg`, `compatible`)**: discover exact MPIDRs and core microarchitecture (`cortex-a73` / `cortex-a72` / `cortex-a53` / `cortex-a35`) to populate `core_order[]` automatically (boot core first, big cluster next, mid/little last).
6. **`interrupt-controller` (`compatible`, `reg`)**: detect `arm,gic-v3` vs `arm,gic-400` and record exact `GICD`/`GICR` (or `GICD`/`GICC`) bases.
7. **`uart0` (`reg`, `compatible`)**: record `mediatek,mt6577-uart` base for ADT `/arm-io/uart0`.

### 3.4 Carving XNU's Contiguous Memory Window (Hole Avoidance)

```
Given:
  ram_banks[]      from FDT /memory
  reserved[]       from FDT /reserved-memory (ALL nodes, esp. no-map)
                   ∪ [0x40000000, end_of(xnuloader + Android Image + XNUP + chain_stub)]
                   ∪ [fb_base, fb_base + fb_size]
                   ∪ [ramoops_base, ramoops_base + ramoops_size]
                   ∪ [marker_pa, marker_pa + 0x1000]
                   ∪ [panic_log_pa, panic_log_pa + 0x80000]

Algorithm:
  Subtract reserved[] from ram_banks[] → free_spans[].
  Pick largest span where align_up(start, 32 MiB) < align_down(end, 32 MiB).
  XNU_PHYS_BASE = align_up(best.start, 0x02000000)
  XNU_MEM_SIZE  = align_down(best.end - XNU_PHYS_BASE, 0x02000000)
  Cap XNU_MEM_SIZE <= 0x180000000 (6 GiB; bootstrap page tables cover 8 GiB).
```

> **Critical:** `XNU_PHYS_BASE` **must** also satisfy `XNU_PHYS_BASE > end_of(payload)` (or relocate `"XNUP"` before copying Mach-O segments) so `memset(dst_pa, 0, sg->vmsize)` never overwrites the loader or `"XNUP"` payload while reading it!

### 3.5 Memory Layout Inside `[XNU_PHYS_BASE, XNU_PHYS_BASE + XNU_MEM_SIZE)`

```
XNU_PHYS_BASE + 0x00000000  (32 MiB aligned; maps to KERNEL_VIRT_BASE = 0xfffffff004000000)
  ├─ +0x03000000            XNU Mach-O segments (LC_SEGMENT_64; text ~0xfffffff007004000)
  │                         Patch "XNULDRST" slot: [1]=xnu_return_stub, [2]=checkpoint, [3]=XNU_SLIDE
  │                         Patch vmapple_uart stubs (if no PL011) & vc_colors alpha |= 0xff000000
  │                         (GICv3 only: check/patch EOImode clear in gic_v3_irq_cpu_init!)
  ├─ kern_hi (16K aligned)  ramdisk (small root.apfs from "XNUP")  → ADT "RAMDisk1" (or "RAMDisk" if no eMMC)
  ├─ dt_pa                  Apple DeviceTree (ADT)
  ├─ ba_pa (16K aligned)    struct boot_args (revision=2, version=2)
  └─ top = ba_pa + 0x4000   → boot_args.topOfKernelData
```

### 3.6 Exact `struct boot_args` (Verified Offsets from `mtkloader.c`)

```c
struct boot_video {
    uint64_t v_baseAddr;    /* LK framebuffer PA (from atag,videolfb / OVL0_L0_ADDR) */
    uint64_t v_display;     /* 0 = text console (-v), 1 = graphics mode */
    uint64_t v_rowBytes;    /* stride in bytes (LK aligns width to 32 px!) */
    uint64_t v_width;       /* panel width */
    uint64_t v_height;      /* panel height */
    uint64_t v_depth;       /* 32 */
};

struct boot_args {
    uint16_t revision;          /* +0x000 = 2 */
    uint16_t version;           /* +0x002 = 2 */
    uint32_t pad_;
    uint64_t virtBase;          /* +0x008 = 0xfffffff004000000ULL */
    uint64_t physBase;          /* +0x010 = XNU_PHYS_BASE (32 MiB aligned) */
    uint64_t memSize;           /* +0x018 = XNU_MEM_SIZE */
    uint64_t topOfKernelData;   /* +0x020 = 16K-aligned end of boot_args */
    struct boot_video video;    /* +0x028 (48 bytes) */
    uint32_t machineType;       /* +0x058 = 0 */
    uint32_t pad2_;
    uint64_t deviceTreeP;       /* +0x060 = dt_pa - XNU_SLIDE (virtual addr!) */
    uint32_t deviceTreeLength;  /* +0x068 = dt_len */
    char     commandLine[608];  /* +0x06c (first 607 chars + NUL) */
    uint32_t pad3_;
    uint64_t bootFlags;         /* +0x2d0 = 0 */
    uint64_t memSizeActual;     /* +0x2d8 = XNU_MEM_SIZE */
};
/* XNU_SLIDE = XNU_PHYS_BASE - 0xfffffff004000000ULL */
```

> Also emit the full command line under ADT `/chosen/hakios-bootargs` (as `xnuloader` 1.9 does) so bring-up flags longer than 607 chars aren't silently truncated.

### 3.7 Minimal Apple DeviceTree (ADT) Nodes

| ADT Path | Required Properties | Notes for MX6 / PRO 7 / PRO 7 Plus |
| --- | --- | --- |
| `/` | `identity_root`, `platform-name` (`"t8015"`), `serial-number` (placeholder), `#address-cells=<2>`, `#size-cells=<2>` | Use same `identity.h` conventions as `xnuloader` |
| `/chosen` | `darwin-board` (`"mx6"` / `"pro7"` / `"pro7p"`), `dram-base`, `dram-size`, `psci-method` (`"smc"`), `random-seed`, `debug-enabled=1`, `display-scale=2`, `embedded-panic-log-size`, `nvram-proxy-data`, `hakios-bootargs` | Add `boot-manifest-hash`, dummy MACs, `chip-id=0x8015`, `board-id=0x06` |
| `/chosen/memory-map` | `RAMDisk` or `RAMDisk1` = `{pa, size}` | Use `RAMDisk1` when eMMC root is enabled (`emmc_root=1 rd=md0`) |
| `/defaults` | `kern.vm_compressor=<2>` | Standard iOS 16 default |
| `/pram` | `reg = {PANIC_LOG_BASE, PANIC_LOG_SIZE}` | Keep outside XNU window |
| `/cpus/cpuN` | `device_type="cpu"`, `state=("running"\|"waiting")`, `reg=(mpidr)`, `cpu-id=N`, `timebase-frequency=CNTFRQ`, `fixed-frequency=CNTFRQ`, `clock-frequency`, `small-core=1` (non-big clusters) | Start with `cpus=1` (boot core only), then scale to big cluster (`A72` / `A73`) |
| `/arm-io` | `device_type=<board>`, `ranges={0, io_base, io_span}`, `#address-cells=<2>`, `#size-cells=<2>` | `io_base` covers both GIC & UART! (**MX6:** `0x10000000..0x1a000000`, **PRO 7:** `0x10000000..0x14000000`, **PRO 7 Plus:** `0x0c000000..0x14000000`) |
| `/arm-io/gic` | **MX6 / PRO 7 Plus:** `compatible="arm,gic-v3"`, `reg={GICD-io_base, GICD_SZ, GICR-io_base, GICR_SZ}`<br>**PRO 7 (`MT6757CD`):** `compatible="arm,gic-400"`, `reg={0x10231000-io_base, 0x1000, 0x10232000-io_base, 0x1000}` | **MT6757CD requires GICv2 driver in XNU!** |
| `/arm-io/uart0` | `compatible="mediatek,mt6577-uart"`, `reg={UART0-io_base, 0x1000}`, `boot-console=1` | `0x11002000` (MX6/PRO 7), `0x11020000` (PRO 7 Plus) |

---

## 4. Recommended Staged Bring-Up Order (Safety First)

Do **not** skip steps or flash an unverified image:

1. **Backup & BROM check:** Confirm `mtkclient` BROM access & dump `boot`, `recovery`, `lk`, `seccfg`, `preloader`, `tee1`/`tee2`, and GPT.
2. **Android root reconnaissance (read-only):** Save `/sys/firmware/devicetree/base` (`dtc -I fs`), `/proc/iomem`, `/proc/cpuinfo`, and stock `boot.img` header (exact `header_version`, `pagesize`, `base`, `ramdisk_offset`, `tags_offset`, `Image.gz-dtb` split, `boot` partition size). Verify `/sys/fs/pstore/console-ramoops-0` works across a reboot.
3. **Stage 1 — `fbdiag-mtk` (`fastboot boot` first if supported):** Chain-boot a tiny probe before Android's `Image` that logs `CurrentEL`, `SCTLR_EL1`, `MPIDR_EL1`, `CNTFRQ_EL0`, `CNTPCT-CNTVCT`, `ICC_CTLR_EL1` (GICv3 only), live FDT `memory`/`reserved-memory`/`atag,videolfb`, and tests **6 alpha bars** on the framebuffer + **chain-boots straight back to Android**.
4. **Stage 2 — `PSCI` & DRAM retention check:** Confirm `PSCI CPU_ON` FID (`0xC4000003` vs `0x84000003`) on one spare core, and verify `MARKER_PA` / `ramoops` survive `PSCI SYSTEM_RESET` vs `TOPRGU`.
5. **Stage 3 — `xnuloader-mtk` (`cpus=1`, Android default):** Trigger one-shot XNU via `pmsg`, boot to XNU `LOADER_CHECKPOINT` milestones, verify `xnu_return_stub` saves the log to `ramoops` and returns to Android.
6. **Stage 4 — Timers & GIC:**
   - `MT6797` / `MT6799`: verify virtual timer PPI 27 + clear `ICC_CTLR_EL1.EOImode`.
   - `MT6757CD`: implement/enable GIC-400 (GICv2) driver + check `sysirq` polarity.
7. **Stage 5 — SMP (big cluster + remaining cores) & eMMC/UFS root:** Never offer `WATCH_CORE` to XNU; verify `msdc0` PIO GPT read (check if PRO 7 Plus uses UFS instead of eMMC before assuming MSDC!).

---

## 5. Open Questions / Must Verify on Physical Hardware (`UNKNOWN`)

1. Exact **live `CurrentEL`** (`EL1` vs `EL2`) and **`CNTVOFF_EL2`** delta on MX6, PRO 7, and PRO 7 Plus.
2. Exact **live `/reserved-memory` & `EMI MPU` layout** (ATF BL31, Trustonic/Microtrust TEE, CCCI modem, `ramoops` offset/size, `LK` framebuffer base/pitch/alpha).
3. Whether **`fastboot boot`** (RAM boot) works on `Kaeru` MX6, PRO 7 (`M1792`), and PRO 7 Plus (`M1793`).
4. Exact **`boot.img` partition size** and header offsets on `M1792` (`MT6757CD`) and `M1793` (`MT6799`) — and whether kernel + small `root.apfs` fits inside `boot` (otherwise load `"XNUP"` from a separate partition!).
5. Exact **MPIDR cluster assignment** on `MT6799` (which cluster ID is 2×A73 vs 4×A53 vs 4×A35) and whether `BL31` accepts `0xC4000003` (`CPU_ON_64`) or requires `0x84000003` (`CPU_ON_32`).
6. Whether **PRO 7 (`MT6757CD`)** uses `arm,gic-400` at `0x10231000` (expected) and **PRO 7 Plus (`MT6799`)** uses `arm,gic-v3` at `0x0c000000` (expected) — confirm from live FDT before writing drivers.
7. Whether **`PRO 7 Plus` (`MT6799`)** uses UFS rather than eMMC (`MSDC0`), which changes the root-storage reader.
8. Whether **`PSCI SYSTEM_RESET`** preserves DRAM on Meizu firmware (for hung-kernel `rescue_log()`).

---

## 6. Key References

- Local HakiOS `vayu` loader: [loader.c](file:///home/vlad/brawl2/wt-vayu-dev/xnuloader/loader.c), [mkxnuimg.py](file:///home/vlad/brawl2/wt-vayu-dev/mkxnuimg.py), [uefi-boot.md](file:///home/vlad/brawl2/wt-vayu-dev/docs/uefi-boot.md), [f12-08-xnuloader29.patch](file:///home/vlad/brawl2/fanout12/patches/f12-08-xnuloader29.patch)
- Local upstream MediaTek port (`wt-upstream-main` ref `remotes/upstream/mtk`): `docs/mtk-porting.md`, `mtkloader/start.S`, `mtkloader/link.ld`, `mtkloader/build.sh`, `mtkloader/mtkloader.c`, `mtkloader/mtkdbg.h`, `mtkloader/mtkconnsys.h`, `mtkloader/fbdiag_start.S`, `tools/chainboot.py`
- Prior local Meizu / MTK reports: [M2-boot-platform.md](file:///home/vlad/brawl2/reports/mt6755/M2-boot-platform.md), [M5-mx6-mt6797.md](file:///home/vlad/brawl2/reports/mt6755/M5-mx6-mt6797.md)
- Public references (via web search):
  - `bkerler/mtkclient` `mtkclient/config/brom_config.py` (MT6797/MT6757/MT6799 watchdog/UART/DA/payload mappings)
  - `mt6797.dtsi` (`arm,gic-v3` at `0x19000000`/`0x19200000`, `psci` `0x84000003`) & `mt6799` DTS (`arm,gic-v3` at `0x0c000000`/`0x0c040000`) & `mt6755`/`mt6757` DTS (`arm,gic-400` at `0x10231000`, `sysirq` `0x10200620`)
  - MediaTek LK FDT handoff conventions (`atag,videolfb`, `atag,mem`, `mblock`, `[TZ_INIT] ATF`, `EMI MPU`)
  - ARM64 Linux Booting Specification (`Documentation/arm64/booting.rst`, magic `0x644d5241`) & ARM PSCI specification (`0xC4000003` / `0x84000003` / `0x84000009`)

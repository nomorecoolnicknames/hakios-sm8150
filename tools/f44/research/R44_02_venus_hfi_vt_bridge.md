# R44-02: SM8150 Venus HFI Coherency, M2/M3 HW Encode/Decode & iOS 27 `VideoToolbox` Bridge

**Role:** R44-02 (read-only research; zero edits to `macbuild`, `build`, or phone)  
**Target:** POCO X3 Pro (`vayu`, SM8150-AC), iOS 27 (`XNU-12377`, `arm64e -fno-ptrauth-returns`), plus parity check for iOS 16.5 & macOS 13.4 (`XNU-8796`)  
**Primary Sources Inspected:**
- `macbuild:~/hakios-build/vayu-shared/bsd/sys/vayu_dma_compat.h`
- `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_venus.c` (4,432 lines; post-F42/F43/N03)
- `macbuild:~/hakios-build/vayu-shared/bsd/sys/vayu_venus.h`, `vayu_venus_hfi.h`, `vayu_venus_hfi_ext.h`, `vayu_venus_ioctl.h`
- `macbuild:~/hakios-build/vayu-shared/osfmk/arm64/vayu_mem.c`, `arm_vm_init.c`, `caches_asm.s`, `machine_routines.c`
- `macbuild:~/hakios-build/vayu-shared/osfmk/arm/vayu_mem_rules.h`, `io_map.c`, `pmap/pmap.c`
- `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_adreno.c`, `vayu_usbnet.c`, `vayu_camera.c`, `vayu_pas.c`
- Local: [W02_venus_hw_videotoolbox.md](file:///home/vlad/brawl2/f39-work/web_research/W02_venus_hw_videotoolbox.md), [n03_venus_hw_vt/REPORT.md](file:///home/vlad/brawl2/f40-work/n03_venus_hw_vt/REPORT.md), [libhakios_venus_vt.m](file:///home/vlad/brawl2/f40-work/n03_venus_hw_vt/libhakios_venus_vt.m), [venus_vt_ctl.c](file:///home/vlad/brawl2/f40-work/n03_venus_hw_vt/venus_vt_ctl.c), [f41_07_i27_replay_venus_parity/REPORT.md](file:///home/vlad/brawl2/f41-work/f41_07_i27_replay_venus_parity/REPORT.md), [f42_06_i27_venus_hw/REPORT.md](file:///home/vlad/brawl2/f42-work/f42_06_i27_venus_hw/REPORT.md), [f43_02_i27_venus_smmu/REPORT.md](file:///home/vlad/brawl2/f43-work/f43_02_i27_venus_smmu/REPORT.md), [f38-work/ctx/i16_k/vayu_venus.c](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_venus.c), [f38-work/ctx/mac13_k/vayu_venus.c](file:///home/vlad/brawl2/f38-work/ctx/mac13_k/vayu_venus.c), [f38-work/ctx/i16_k/vayu_venus_pwr.h](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_venus_pwr.h)

---

## Executive Summary

1. **Why `vayu_venus_hfi=1` is architecturally blocked on WB RAM (`vayu_dma_compat.h` rule 3):** The HFI 4xx queue table (`VENUS_TABLE_OFF = 0x1000`, `0xc0` bytes = three 64-byte cache lines) packs `read_idx` and `write_idx` as adjacent `uint32_t` dwords inside the **same 64-byte line**, AND overlaps `CMD` with `MSG` (line 1) and `MSG` with `DBG` (line 2). Because `vayu_dma_sync_for_cpu()` calls `FlushPoC_DcacheRegion()` (`dc civac`, clean+invalidate), **any** clean or eviction on lines 1–2 can write back stale CPU bytes over the firmware's updated `read_idx`/`write_idx`. Splitting fields across lines is impossible because the `0x38`-byte `struct hfi_queue_header` layout is fixed by Venus ARM9 firmware.
2. **SMMU side is ALREADY Normal NC!** `vayu_venus.c:1388-1390` sets `SMMU_MAIR0 = 0xf404ff44` (`AttrIndx 0 = 0x44`, Normal Non-Cacheable) and `VENUS_PTE = (3 | 1<<6 | 2<<8 | 1<<10 | 1<<11)` (`AttrIndx 0`, RW, **Outer Shareable**). So the mismatch is strictly on the **CPU side** (`vayu_dma_alloc()` WB RAM + WB L2-block physical aperture).
3. **Why other `vayu` drivers' tricks do NOT satisfy `vayu_dma_compat.h` rule 2:**
   - `vayu_adreno.c` `block_uncached()` (`ml_io_map_wcomb(kvtophys(block->memory), block->size)`) and `i16`/`mac13` `vayu_venus.c:1540` (`ml_io_map_unmappable(kvtophys(g_shared_kva), ..., VM_WIMG_WCOMB)`) **both leave WB aliases** (`kmem_alloc` VA + L2-block physmap).
   - `pmap_set_cache_attributes()` and `IOBufferMemoryDescriptor` (`kIOMapInhibitCache` / `kIOMapWriteCombineCache`) **also leave the WB L2-block physmap alias** because `__ARM_PTE_PHYSMAP__ == 0` and `XNU_MONITOR == 0` (`osfmk/arm64/vayu_mem.c:60-65`, `pmap.c:11418-11425`).
4. **The 100% XNU-12377-legal fix (zero WB alias, matching cacheability on CPU & SMMU):**
   - **Recommended Option A (zero pmap change):** Carve out **4 MiB** (covers SFR `0x1000` + table `0xc0` + 3 rings `0x258000` = `0x2590c0` ≈ 2.35 MiB; **or** just the 16 KiB–64 KiB page containing SFR+table if keeping rings WB!) **outside** `gDramBase..gDramBase+gDramSize` via a loader DT record (e.g. `/chosen/hakios-dma-pool`), add it to `vayu_wcomb_handoff[]` (`pmap.c:1952-2015` — **1 of 4 slots is currently free!**), map it on the CPU **exclusively** via `ml_io_map_wcomb()` (Normal NC, Outer Shareable), and map those physical pages in `smmu_up()` with `VENUS_PTE` (Normal NC, Outer Shareable). Wait: keep the **buffer pool** (`VENUS_POOL_IOVA = 0x27e00000`) and trailing unused `UC_REGION` slack as ordinary WB `vayu_dma_alloc()` RAM (single-writer per phase, fast cached `copyin`/`copyout`!).
   - **Alternative Option B2 (no loader change, zero runtime BBM):** Carve out the HFI queue pages inside `arm_vm_physmap_init()` / `arm_vm_prot_finalize()` **before** `ml_static_mfree()` and **before** SMP starts, excluding them from the WB physmap and `vm_pages`, and registering them via `vayu_wcomb_handoff_add()`.
5. **`/dev/vayu-venus` & `libhakios-venus-vt.dylib` bridge audit:** The kernel cdev/ioctl ABI (`vayu_venus_ioctl.h` v1) and Annex-B↔AVCC/HVCC converter (`venus_vt_conv.c`) are solid, and `libhakios-venus-vt.f41.dylib` is already compiled on `macbuild`. However, **7 concrete gaps** still block real end-to-end `VideoToolbox` HW encode/decode (most critically: `venus_hevc_encoder_create_instance()` and `venus_h264_encoder_create_instance()` in `libhakios_venus_vt.m` are still stubs with **no bound `CMBaseObject` vtable**, decoder vtable is gated off, `vt_process_frame_locked()` is strictly synchronous 1-ETB/1-FTB with no B-frame/DPB pipelining, and XPC daemon placement in `mediaserverd`/`VTDecoderXPCService`/`VTEncoderXPCService` is not wired yet).
6. **iOS 16.5 & macOS 13.4 parity:** `build` VM (`136.119.156.208:22`) refused connection (offline/stopped; not started). Comparing the local byte-identical `f38-work/ctx/{i16_k,mac13_k}/vayu_venus.c` (3,178 lines, XNU-8796) shows they **do NOT have** the R43-06 uninitialized-`g_smmu_sid` bug, **DO have** the `SCM_FOUR_VALUES` (`0x11114ull`) bug, and **lack** Mode 4 power plan, `g_voted` handling, `show_sfr()` cache order, bidirectional SMR overlap/CB-skip, and `/dev/vayu-venus` entirely. The exact same HFI NC carveout + Mode 4 + `vayu_venus_vt` fixes port cleanly to all three OSes.

---

## 1. Exact Root Cause: HFI Queue Header Cache-Line Collision (`vayu_dma_compat.h` Rule 3)

### 1.1 Fixed Firmware Layout in `VENUS_TABLE_OFF` (`0x1000`, `0xc0` bytes = 3 × 64B Cache Lines)

From `bsd/sys/vayu_venus_hfi.h:126-172` and `bsd/dev/vayu_venus.c:1805-1838`:
- `struct hfi_queue_table_header` = `0x18` (24 bytes)
- `struct hfi_queue_header` = `0x38` (56 bytes = 14 `uint32_t` dwords)
- Three queue headers packed back-to-back (`0x18 + 3 * 0x38 = 0xc0` = 192 bytes):

| Cache Line (64B) | Offset from `0x1000` | Fields Inside This Line | Writers |
| --- | --- | --- | --- |
| **Line 0** | `0x00..0x3f` | Table header (`0x00..0x17`), `CMD` qhdr `[0..9]` (`status`, `start_addr`, `type`, `q_size`, ..., `rx_req`, `tx_req`) | CPU (init + `rx_req`/`tx_req`), FW (may update `tx_req`/irq status) |
| **Line 1** | `0x40..0x7f` | `CMD` qhdr `[10..13]` (`read_idx` @ **`0x48`**, `write_idx` @ **`0x4c`**); `MSG` qhdr `[0..11]` (`rx_req` @ **`0x70`**, `tx_req` @ **`0x74`**) | **CPU writes `CMD.write_idx` (`0x4c`), `MSG.rx_req` (`0x70`), clears `MSG.tx_req` (`0x74`). FW writes `CMD.read_idx` (`0x48`), `MSG.tx_req` (`0x74`).** |
| **Line 2** | `0x80..0xbf` | `MSG` qhdr `[12..13]` (`read_idx` @ **`0x80`**, `write_idx` @ **`0x84`**); entire `DBG` qhdr (`0x88..0xbf`, `read_idx` @ `0xb8`, `write_idx` @ `0xbc`) | **CPU writes `MSG.read_idx` (`0x80`). FW writes `MSG.write_idx` (`0x84`), `DBG.write_idx` (`0xbc`).** |

### 1.2 Why Manual Cache Maintenance Cannot Fix It

In `osfmk/arm64/vayu_mem.c:398-429` and `osfmk/arm64/caches_asm.s:453-479`:
- Both `vayu_dma_sync_for_device()` and `vayu_dma_sync_for_cpu()` call **`FlushPoC_DcacheRegion()`**, which executes **`dc civac`** (Clean **AND** Invalidate to PoC).
- Even if `vayu_dma_sync_for_cpu()` were changed to `dc ivac` (invalidate-only), **`hfi_write()` (`vayu_venus.c:2221`) writes `CMD.write_idx` (`0x4c`) and calls `table_for_device()` (`dc civac` on lines 0–2)**, which flushes the **entire 64-byte line 1**, clobbering any `CMD.read_idx` (`0x48`) update the ARM9 wrote concurrently. Same for `hfi_read()` (`vayu_venus.c:2302-2311`) writing `MSG.read_idx` (`0x80`) next to FW's `MSG.write_idx` (`0x84`) in line 2.
- Ordinary speculative cache fills or evictions on a WB mapping create the same race even between sync calls.

### 1.3 Actual Shared Block Footprint (`vayu_venus.c:1805-1824`)

- `VENUS_SFR_BYTES` = `0x1000` (4 KiB)
- `VENUS_TABLE_BYTES` = `0x00c0` (192 B, lives inside `0x1000..0x10bf` — **same 16 KiB CPU page as SFR!**)
- `3 × VENUS_QUEUE_BYTES` = `3 × (1024 × 50 × 16)` = `3 × 0xc8000` = `0x258000` (2,400 KiB)
- **Total actually used by SFR + table + 3 rings = `0x2590c0` (~2.35 MiB)**, even though `VENUS_SHARED_BYTES = 0x2600000` (38 MiB, hardcoded so `VENUS_POOL_IOVA = 0x27e00000`).
- **Key insight:** `smmu_up()` (`vayu_venus.c:1646-1652`) maps **individual 4 KiB pages** in its L3 table! So the 38 MiB IOVA window does **NOT** need 38 MiB of contiguous uncached DRAM — only the SFR+table+rings (~2.4 MiB, rounded to 4 MiB — or even just the first 16 KiB page for SFR+table if keeping the 3 rings WB with careful single-writer sync) need NC memory! The remaining ~35.6 MiB slack and the M2/M3 buffer pool (`0x27e00000`) can stay normal WB RAM (or be mapped from `vayu_dma_alloc()`).

*(Verify on phone whether the ARM9 writes anything into the trailing `0x25a000..0x2600000` of `UC_REGION_SIZE` before splitting `g_shared` into separate NC + WB backing blocks; keeping all `0x2590c0` bytes NC + WB slack behind SMMU preserves exact IOVA geometry.)*

---

## 2. Driver & Kernel Memory Mechanism Comparison on XNU-12377

| Mechanism / Driver | Source Reference | CPU Mapping | SMMU / Device Mapping | WB Alias Exists? | Legal under `vayu_dma_compat.h`? |
| --- | --- | --- | --- | --- | --- |
| **`vayu_venus.c` (current i27)** | `vayu_venus.c:1388-1390, 1941` | WB (`vayu_dma_alloc()`) | Normal NC, Outer Shareable (`MAIR0[7:0]=0x44`, `VENUS_PTE`) | Yes (by design, WB only) | Rule 1 OK for data buffers; **FAILS rule 3 for HFI table!** |
| **`vayu_usbnet.c`** | `vayu_usbnet.c:469-505` | WB (`vayu_dma_alloc_contig_below4g()`) | Device DMA | Yes (WB only) | Legal because rings are laid out so **each 64B line has one writer** (impossible for Venus HFI `0x38` qhdr). |
| **`vayu_camera.c`** | `vayu_camera.c:2771, 2793-2799` | WB (`kmem_alloc_contig()`) + `dc civac` | SMMU Normal NC | Yes (WB only) | Legal for single-writer frame buffers (IFE writes, CPU reads after done). |
| **`vayu_adreno.c` `block_uncached()`** | `vayu_adreno.c:1324-1335, 1783` | `kmem_alloc()` (WB) **+** `ml_io_map_wcomb()` (Normal NC) | SMMU | **YES (3 aliases: `block->memory` WB + physmap WB + `ml_io_map_wcomb` NC!)** | **NO — violates Rule 2!** Works only empirically if `block->memory` is never touched and no speculative WB fill happens. |
| **`i16_k`/`mac13_k` `vayu_venus.c`** | `f38-work/ctx/i16_k/vayu_venus.c:1529-1540` | `kmem_alloc_contig()` (WB, unused after `dc civac`) **+** `ml_io_map_unmappable(..., VM_WIMG_WCOMB)` | SMMU Normal NC (`0x44`, OSH) | **YES (`g_shared_kva` WB + physmap WB + `g_shared` NC)** | **NO on XNU-12377 (Rule 2)!** |
| **`pmap_set_cache_attributes()` / `IOBufferMemoryDescriptor` (`kIOMapInhibitCache` / `kIOMapWriteCombineCache`)** | `pmap.c:11359-11428`, `vayu_mem.c:60-65`, `StarbiteMali.cpp:436, 507` | Non-WB on caller VA | — | **YES — `__ARM_PTE_PHYSMAP__ == 0`, so L2-block physmap stays WB!** (`vayu_pmap_alias_pages` counts these.) | **NO — explicitly forbidden by Rule 2!** |
| **`vayu_pas.c` `image_write()`** | `vayu_pas.c:2408` | `ml_io_map_unmappable(rp->memory, ..., VM_WIMG_WCOMB)` | TZ PIL (outside `gDram`) | **NO** (if `rp->memory` `0x97600000` is outside `gDram` window) | Wait: check `vayu_wcomb_safe=1` — **outside `gDram` and NOT in `vayu_wcomb_handoff[]`, `ml_io_map_wcomb` becomes Device memory** (`pmap.c:2018-2087`)! |
| **Dedicated Carveout + `vayu_wcomb_handoff[]` (Option A)** | `vayu_mem_rules.h:90-198`, `pmap.c:1938-2015` | **`ml_io_map_wcomb()` -> Normal NC, Outer Shareable (`PMAP_MAP_BD_WCOMB` / `VM_WIMG_WCOMB`)** | **`VENUS_PTE` -> Normal NC, Outer Shareable (`0x44`, `SH=2`)** | **NO — ZERO WB alias anywhere!** | **YES — 100% legal under Rules 1–5!** |

### Exact Kernel Verification of `vayu_wcomb_safe=1` (`pmap.c:1938-2087`, `vayu_mem_rules.h:109-198`)

- `VAYU_HANDOFF_MAX` is `4` (`vayu_mem_rules.h:109`).
- `VAYU_HANDOFF_MAX_BYTES` is `64 MiB` (`64ull << 20`, `vayu_mem_rules.h:110`).
- Current callers of `vayu_wcomb_handoff_add()` in `pmap.c:1995-2013`:
  1. `boot_args.Video`
  2. `/sweet-fbcon`
  3. `/pram`
  - **Slot 4 is currently FREE** (zero constant bump needed for one `/chosen/hakios-dma-pool` record!).
- `pmap.c:6259-6265` and `2130-2145`: when `pmap_wcomb_normal(pa)` returns `true` (which it does for `VAYU_MEM_HANDOFF`), `VM_WIMG_WCOMB` maps the range as **`ARM_PTE_ATTRINDX(CACHE_ATTRINDX_WRITECOMB)`** + **`ARM_PTE_SH(SH_OUTER_MEMORY)`** (Normal Non-Cacheable, Outer Shareable) — **matching `VENUS_PTE` (`AttrIndx=0` -> `0x44` Normal NC, `SH=2` Outer Shareable) identically**!

*(Note: verify on `vayu_venus.c` that `d_mmap` stays unused and no code calls `phystokv()` on the carveout PA.)*

---

## 3. Recommended Coherency Solutions (Ranked, Zero Rule Violations)

### Option A — Loader-Provided `/chosen/hakios-dma-pool` Carveout (BEST, Zero `pmap` Risk)

1. **Loader (`xnuloader` / `nbdboot`):** Reserve **4 MiB** (16 KiB-aligned, strictly below 4 GiB if desired for consistency, though SMMU translates 64-bit PA!) **outside** `gDramBase..gDramBase+gDramSize`, zero it before kernel entry, expose its `[pa, size]` as `/chosen/hakios-dma-pool` (and also list it in `/reserved-memory` so `vayu_mem_guard=1` forbids anyone else from allocating it).
2. **`osfmk/arm/pmap/pmap.c` (`vayu_wcomb_safe` init, ~6 lines):** Look up `/chosen/hakios-dma-pool` `reg` and call `vayu_wcomb_handoff_add("/chosen/hakios-dma-pool", reg[0], reg[1]);` (uses the free 4th handoff slot; `4 MiB <= 64 MiB`).
3. **`bsd/dev/vayu_venus.c` (`queues_alloc()` / `shared_for_*()` / `table_for_*()`):**
   - Map the carveout `[pool_pa, pool_pa + 0x260000)` **exclusively** via `ml_io_map_wcomb(pool_pa, 0x260000)` (use `ml_io_map_unmappable(..., VM_WIMG_WCOMB)` if tearing down and re-mapping, and verify `vayu_wcomb_safe` classified it `VAYU_MEM_HANDOFF` — refuse to start HFI if it fell back to Device!).
   - Keep `VENUS_SHARED_BYTES = 0x2600000` (38 MiB IOVA) by backing the unused trailing slack (`0x260000..0x2600000`) with a single `vayu_dma_alloc()` block (or reuse zeroed pages — check if Venus ARM9 touches it) and stitching both PA ranges into `smmu_up()`'s 4 KiB L3 table. Or carve out the full 38 MiB (`38 MiB <= 64 MiB` `VAYU_HANDOFF_MAX_BYTES`!) for the simplest possible single-block mapping.
   - Replace `table_for_device()` / `table_for_cpu()` / `shared_for_device()` / `shared_for_cpu()` on the NC queue region with pure barriers (`__asm__ volatile ("dmb sy" ::: "memory")` — or `dsb st` before `hfi_doorbell()` and `dmb ld` after observing updated `write_idx`), **zero `dc cvac`/`dc civac` on the queue table**.
   - **Note on Device vs Normal NC:** Because `ml_io_map_wcomb()` produces Normal NC (NOT Device) for `VAYU_MEM_HANDOFF`, `memcpy`/byte accesses work without alignment faults; still use aligned 32-bit `volatile` loads/stores for `qhdr[0..13]` and keep `dmb sy` ordering strictly.
   - **Note on `M2/M3` buffer pool (`0x27e00000`):** Keep `g_pool_kva` as normal WB `vayu_dma_alloc()` RAM! Data buffers are strictly single-writer per phase (CPU writes input -> `cache_clean` -> `ETB`; FW writes output -> `FBD` -> `cache_invalidate` -> CPU reads), so WB + manual cache ops is **100% legal and much faster** for 1080p NV12 `copyin`/`copyout`.
   - **Bonus:** The exact same `/chosen/hakios-dma-pool` can simultaneously unblock **`vayu_usbnet`**, **`vayu_ufs`**, and **`vayu_adreno` GMU HFI** (eliminating Adreno's rule-2 `block_uncached()` alias too)!

### Option B2 — Kernel-Only Early Reservation (No Loader Change, Zero Runtime BBM)

If modifying `xnuloader`/`nbdboot` is inconvenient in this round:
1. Inside `arm_vm_physmap_init()` (`osfmk/arm64/arm_vm_init.c:1854`, `#else` branch when `XNU_MONITOR == 0`), **before** `arm_vm_physmap_slide()` builds the WB L2-block aperture and **before** `ml_static_mfree()` hands the pre-kernel range to VM:
   - Carve out a 2 MiB-aligned (or 4 MiB) slice (e.g. just below `args->topOfKernelData` or at the end of `real_avail_end` — adjusting `real_avail_end -= 0x400000`!) so it is **never mapped in `physmap`** and **never enters `vm_pages`**.
   - Zero it before dropping its initial boot mapping (or zero via `ml_io_map_wcomb()` after registration).
   - Register that `[pa, 0x400000)` range into `vayu_wcomb_handoff[]` (using a new boot-arg, e.g. `vayu_dma_reserve=1`, default off).
   - Export `vayu_nc_dma_alloc()` / `g_vayu_nc_pool_{pa,size}` to `vayu_venus.c`.
2. **Advantages:** No loader update, no runtime break-before-make across CPUs, no extra L3 tables for 6 GiB of RAM, **zero WB alias**, **100% ARMv8 & rule-3 clean**.
3. **Care required:** Check `mem_size` / `max_mem` / `sane_size` accounting and verify `real_avail_end` adjustment does not collide with `topOfKernelData`, DT, RAMDisk, or `boot_args` (see `arm_vm_init.c:1866`).

### Option B1 — Full `vayu_dma_pte=1` (NOT Recommended Right Now)

Converting the entire 6 GiB WB L2-block aperture to 16 KiB L3 PTEs (noted as "not implemented" in `vayu_dma_compat.h:37-40`) costs ~3 MiB of L3 tables, adds TLB pressure across the whole system, and requires SMP-safe break-before-make + cache clean + cross-CPU TLBI. Option A or B2 achieves the exact same safety guarantee in ~25 lines with zero runtime TLB penalty.

### Why NOT to Copy `vayu_adreno.c` `block_uncached()` Even Though It "Works"

- `vayu_adreno.c:1334` leaves **three** aliases (two WB + one NC) on Cortex-A76/A55. Under ARMv8 architecture (ARM DDI 0487, mismatched memory attributes), a speculative WB cache fill or stale clean through the physmap alias yields **unpredictable coherency loss** — especially under heavy ReplayKit/backboardd/Metal pressure. Treat it strictly as a diagnostic-only last resort (behind its own opt-in boot-arg), never as the shipping design.

---

## 4. Audit of `/dev/vayu-venus` Ioctl ABI & iOS 27 `VideoToolbox` Bridge

### 4.1 What Already Exists (Verified on `macbuild` & Locally)

- **Kernel cdev (`vayu_venus.c:3555-4053`):**
  - Opt-in behind `vayu_venus_vt=1` (or `vayu_i27_f43=1`), creating `/dev/vayu-venus` (`0666`), poll-only (`WRAPPER_INTR_MASK=0`), mutex-serialized (`g_vt_lock`), lockless quiesce fencing (`g_vt_state`), orphan session cleanup in `d_close`.
  - ABI v1 (`vayu_venus_ioctl.h`, `VAYU_VENUS_MAGIC = 0x564E5553`): `GET_CAPS` (128B), `SESSION_OPEN` (64B), `SESSION_CLOSE` (16B), `PROCESS_FRAME` (80B), `FLUSH` (16B), `RESET`.
  - F41 `out_capacity` fix **is live** in `macbuild` `vayu_venus.c:3712` (`VAYU_VENUS_MAX_FRAME_BYTES`), F42 Mode 4 power plan **is live** (`g_pwr=4`, `g_voted=1`), F43-02 SMMU fixes **are live** (`sees` after `smmu_find()`, bidirectional SMR overlap, active-CB skip, `SCM_FOUR_VALUES = 4ull`, `show_sfr()` cache order, 500 ms `VIDC_CTRL_INIT` poll).
- **Userspace (`f41-work/out/` on `macbuild`):**
  - `venus_vt_ctl.f41` (standalone probe + 30-frame encode selftest + Annex-B↔AVCC round-trip).
  - `libhakios-venus-vt.f41.dylib` (compiled from `libhakios_venus_vt.m` + `venus_vt_conv.c`, with `-fno-ptrauth-returns` enforced).
  - `venus_vt_conv.c`: bounds-checked Annex-B ↔ AVCC/HVCC converter + SPS/PPS/VPS extractors + RBSP emulation prevention stripper (26,110 host checks + 10k fuzz iters clean per `n03_venus_hw_vt/REPORT.md`).

### 4.2 Concrete Gaps Blocking Real `VideoToolbox` HW Encode/Decode (Prioritized)

| # | Severity | Location | Exact Gap | Clean Fix |
| --- | --- | --- | --- | --- |
| 1 | **Blocker** | `libhakios_venus_vt.m:515-560` | **Encoder factory functions are stubs!** `venus_hevc_encoder_create_instance()` creates & immediately destroys a dummy `1920x1080` encoder handle and falls straight back to `VCPHEVC`. `venus_h264_encoder_create_instance()` always returns `kVTCouldNotFindVideoEncoderErr`. | Reverse `CMBaseObject` / `VTVideoEncoder` vtable layout from target iOS 27 `VideoToolbox.framework` + `VCPHEVC.videocodec` (`HEVCVideoEncoder_CreateInstance`) / `H264SW.videocodec`, and bind `hakios_venus_vt_encoder_{create,encode_pixelbuffer,destroy}` directly to it. |
| 2 | **Blocker** | `libhakios_venus_vt.m:562-596` | **Decoder registration is gated off** (`VAYU_VENUS_DEC_ABI_VERIFIED=1` unimplemented). | Disassemble `HEVCVideoDecoder_CreateInstance` / `H264VideoDecoder_CreateInstance` from target `dyld_shared_cache` to verify exact `VTVideoDecoderClass` vtable offsets (`BeginSession`, `DecodeFrame`, `SetProperty`, `CopyProperty`, `WaitForAsynchronousFrames`, `Reset`), then implement AVCC/HVCC → Annex-B + `CVPixelBufferCreateWithIOSurface` (linear NV12 `'420v'`). |
| 3 | **Blocker** | System integration (`W02` §3.1) | **Daemon/XPC injection & sandbox access:** Calling `VTRegisterVideo*WithInfo` in an app alone misses Safari, Photos, Camera, ReplayKit, and AVAssetWriter, which run codecs in `mediaserverd`, `VTDecoderXPCService`, `VTEncoderXPCService`. | Load `libhakios-venus-vt.dylib` (or `/System/Library/VideoCodecs/HakiOSVenus.videocodec`) inside `mediaserverd`, `VTDecoderXPCService`, and `VTEncoderXPCService`, and allow opening `/dev/vayu-venus` in their sandbox profiles. |
| 4 | **High** | `vayu_venus.c:3739-3780` | **Strict synchronous 1-ETB + 1-FTB per ioctl:** Blocks pipelining and **breaks DEC streams with B-frames / DPB reorder** (where firmware emits `EMPTY_BUFFER_DONE` before any `FILL_BUFFER_DONE` is ready -> `hfi_wait(FILL_BUFFER)` times out!). | Add multi-buffer async ring/queue state inside kernel (at least 4 queued FTB output buffers + non-blocking/pollable `EAGAIN` when `EBD` arrives without `FBD`), or split ioctl into `QUEUE_IN`/`QUEUE_OUT`/`DEQUEUE` in ABI v2. |
| 5 | **Medium** | `vayu_venus.c:2766-2773, 3733, 3803, 3847` | **Buffer sizing & full-buffer cache flushes:** `venus_input_and_output()` clamps `in_size >= w*h*3/2` even for compressed DEC input (wastes pool!) and flushes full `in_buf->bytes` / `out_buf->bytes` instead of `line_end(f->in_bytes)` / `line_end(fbd.offset + fbd.filled_len)`. Also caps resolution at `1920x1080` (`vayu_venus.c:3569, 3914-3915`) and `max_sessions = 1` (`vayu_venus.c:3916`). | Size DEC `in_size` from FW `BUFFER_REQUIREMENTS` only; flush only actual payload byte span rounded to 64B lines; lift `1920x1080` cap to `3840x2160` after pool + OPP clock vote scaling; add per-fd session table (`session_id` multiplexer) so `replayd` + Safari can run concurrently. |
| 6 | **Medium** | `libhakios_venus_vt.m:480-496` | **Missing `kCMSampleAttachmentKey_NotSync`:** `hakios_venus_vt_encode_pixelbuffer()` does not attach `kCMSampleAttachmentKey_NotSync = kCFBooleanTrue` on non-IDR (P/B) frames, breaking seekable MP4/HLS muxing in `AVAssetWriter`/`replayd`. | Inspect `fr.flags & VAYU_VENUS_FRAME_KEYFRAME` and set `kCMSampleAttachmentKey_NotSync` via `CMSampleBufferGetSampleAttachmentsArray(*out_sbuf, true)` when clear. |
| 7 | **Phase 2 (Perf)** | `vayu_venus_ioctl.h:158`, `vayu_venus.c:3728-3856`, `libhakios_venus_vt.m:430-455` | **CPU `copyin`/`copyout` instead of zero-copy `IOSurfaceRef`:** Phase 1 packs NV12 into `in_stage` and copies through kernel `copyin`/`copyout`. For 1080p60/4K60 this is ~186–746 MB/s extra DRAM traffic. | Pin backing `IOSurfaceRef` pages in kernel (`vayu_surface_pool` / `IOMemoryDescriptor`) and map their 4 KiB PAs dynamically into the Venus SMMU context (`SMMU_CB_TLBIASID` + sync) as `HFI_BUFFER_INPUT` (ENC) / `HFI_BUFFER_OUTPUT` (DEC). Keep linear `NV12` (`'420v'`) until Adreno/DPU UBWC import is ready. |

*(Minor note: `libhakios_venus_vt.m:13` build comment still mentions `-arch arm64` for iOS 16.5; iOS 27 builds must use `-arch arm64e -fno-ptrauth-returns`. Also note `vayu_venus.c:3903` `GET_CAPS` reads `g_vt_session_active` and `g_vt_fw_version` without `g_vt_lock` — low risk, trivial to lock or copy atomically. Also note `vayu_venus.c:3637` sets `VAYU_HFI_RATE_CONTROL_VBR_CFR` + `HFI_HEVC_PROFILE_MAIN` L5.1; verify H.264 `PROFILE_LEVEL_CURRENT` is also explicitly sent when `codec == VAYU_HFI_CODEC_H264`.)*

### 4.3 Clean End-to-End Pipeline Blueprint (iOS 27)

```
Step 1 (Kernel): Option A/B2 Normal NC HFI queue carveout (zero WB alias, matches VENUS_PTE)
       -> Boot-arg probe: vayu_venus27=1 vayu_venus_hfi=1 vayu_venus_pwr=4 vayu_venus27_voted=1
       -> Confirm: SYS_INIT OK, firmware version printed, ping ack 0xbeef OK, smmu_faults=0
Step 2 (Kernel): M2/M3 single-frame encode proof
       -> vayu_venus27=2 vayu_venus_hfi=1 vayu_venus_dump=1 (1080p HEVC/H.264 -> /private/var/tmp/venus_out.h265)
Step 3 (CLI): /dev/vayu-venus userspace proof
       -> vayu_venus_vt=1 -> run venus_vt_ctl.f41 --probe && venus_vt_ctl.f41 --frames 30
       -> Verify Annex-B NALs + AVCC/HVCC round-trip + clean SESSION_CLOSE & pool reset
Step 4 (VideoToolbox ENC): Bind VTVideoEncoder vtable in libhakios-venus-vt.f41.dylib
       -> Add kCMSampleAttachmentKey_NotSync + inject into VTEncoderXPCService/mediaserverd
       -> Test ReplayKit screen record (near-0% CPU, zero PACEMU starvation!)
Step 5 (VideoToolbox DEC): Add async multi-buffer DEC queue + bind VTVideoDecoder vtable
       -> Inject into VTDecoderXPCService/mediaserverd -> test Safari/Photos H.264 & HEVC
Step 6 (Zero-Copy): Map linear NV12 IOSurfaceRef pages directly into Venus SMMU context
```

---

## 5. iOS 16.5 & macOS 13.4 Compatibility (`i16-f12` / `mac-f12`)

- **VM availability:** `ssh build` (`136.119.156.208:22`) closed the connection immediately (VM appears stopped; left off per read-only rule).
- **Local reference inspected:** `/home/vlad/brawl2/f38-work/ctx/i16_k/vayu_venus.c` and `/home/vlad/brawl2/f38-work/ctx/mac13_k/vayu_venus.c` (XNU-8796 line) are **byte-for-byte identical** (`3,178` lines; `vayu_venus_hfi.h`, `vayu_venus_pwr.h`, `vayu_venus.h` also identical).

| Item | iOS 27 (`vayu-shared`, XNU-12377) | iOS 16.5 & macOS 13.4 (`f38-work/ctx`, XNU-8796) | Same Fix Reusable? |
| --- | --- | --- | --- |
| **`smmu_up()` `sees` bug (R43-06)** | Fixed in F43-02 (`sees` moved after `smmu_find()`) | **Not present** (`line 1300`: uses `VENUS_SID`/`VENUS_SID_MASK` directly) | N/A (add bidirectional overlap + active-CB skip as hardening) |
| **`SCM_FOUR_VALUES` bug** | Fixed in F43-02 (`4ull`) | **BUG PRESENT (`line 2724`: `0x11114ull`)** | **Yes** (1-line fix) |
| **Power plan Mode 4 (`g_pwr=4`) & `g_voted`** | Fixed in F42-06 | **MISSING** (`vayu_venus_pwr.h` only has modes `0..3`, no `g_voted`!) | **Yes** (direct port of `vayu_venus_pwr.h` + F42-06) |
| **`show_sfr()` cache order & `VIDC_CTRL_INIT` 500 ms poll** | Fixed in F43-02 | **MISSING** | **Yes** |
| **HFI shared-queue coherency** | WB RAM + manual sync (blocked by Rule 3!) | `kmem_alloc_contig()` + `ml_io_map_unmappable(..., VM_WIMG_WCOMB)` (still has WB alias!) | **Yes** (Option A/B2 removes the WB alias cleanly on all 3 OSes!) |
| **`/dev/vayu-venus` cdev + `vayu_venus_vt`** | Present (N03 + F41) | **MISSING** | **Yes** (100% identical ioctl ABI v1; compile `libhakios-venus-vt.dylib` with `-arch arm64` on i16, `-arch arm64e -fno-ptrauth-returns` on i27, `arm64`/`arm64e` on mac13) |

**Conclusion:** Yes — the **exact same** Venus Mode 4 power plan, F43-02 SMMU/SCM hardening, Option A/B2 Normal NC HFI queue carveout, `/dev/vayu-venus` ABI v1, and `libhakios-venus-vt.dylib` bridge enable SM8150 HW Venus across **iOS 27, iOS 16.5, and macOS 13.4**.

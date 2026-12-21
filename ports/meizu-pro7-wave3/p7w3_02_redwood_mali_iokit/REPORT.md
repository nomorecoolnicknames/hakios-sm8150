# P7W3-02 — Real IOKit `RedwoodMali.cpp` (`IOService` + `IOUserClient`) for Panfrost Midgard v5 Mali-T880 MP2

**Deliverable Directory:** `/home/vlad/brawl2/meizu-pro7-wave3/p7w3_02_redwood_mali_iokit/`  
**Target SoC / GPU:** MediaTek `MT6757CD` (Meizu PRO 7 Standard, ARMv8.0-A Cortex-A53, ARM Mali-T880 MP2, Midgard v5, `GPU_PROD_ID = 0x0880`) and `MT6797` (Meizu MX6, MP4)  
**Target Kernel Tree Verified (Read-Only):** `build:/mnt/rb3/hakios-spill/i16-f12/tree/` (`DEVELOPMENT_ARM64_BCM2837`, XNU-8796)  
**Upstream Reference Inspected:** `wt-upstream-main` (`remotes/upstream/mtk:xnu/files/iokit/Kernel/RedwoodMali.cpp`, `tools/mesa/redwood-drm/{redwood_drm.c,xf86drm.h}`)  
**Zero-Mutation Proof:** All compilation, ASan/UBSan execution, disassembly auditing, and `llvm-nm` symbol verification ran in an ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7w3_02.XXXXXX` directory cleaned automatically via `trap "rm -rf $TD" EXIT`. Live kernel trees were never mutated and zero binaries remain in the workspace.

---

## 1. Deliverables & `i16-f12` Adaptation Summary

| File | Purpose |
|---|---|
| `RedwoodMali.cpp` | Full XNU-8796 C++ `IOService` (`RedwoodMali`) + `IOUserClient` (`RedwoodMaliUserClient`) ported from upstream `RedwoodMali.cpp`, adapted cleanly to `i16-f12/tree`, and wired directly to `bsd/dev/mtk_mali_t880.c` via `mtk_mali_t880_iokit_glue.{h,c}`. Exports strong `RedwoodMaliStart()` and `gMali{Clients,Buffers,Submits,Failed,Shown}` overriding `bsd/dev/mtk_pro7_registry.c`'s weak defaults. |
| `mtk_mali_t880_iokit_glue.h` | Shared C11 / C++17 ABI header defining every `redwood_drm.c` selector (`0x09`, `0x40..0x48`, `0x7c..0x7f`), exact wire structures with compile-time `static_assert` / `_Static_assert` size guards, backend `redwood_mali_*` declarations, and glue helper prototypes. |
| `mtk_mali_t880_iokit_glue.c` | Small C11 glue layer implementing the strict `meizu_mali=1|2` boot-arg gate, `meizu_mali_sync` query (default `1`), unified JS0/JS1/JS2 submission bridge, non-coherent PoC D-cache flush (`FlushPoC_DcacheRegion`), selector input-size table, 48-bit Midgard `ARM_MALI_LPAE` VA bounds validation, `redwood_show` overflow guards, and per-client BO slot/refcount helpers. |
| `test_p7w3_02_mali_abi.c` | Host C11 ASan/UBSan ABI & hardware-model test suite verifying all selectors, struct sizes/offsets, `0x0880` T880 MP2 `GET_PARAM` table, 4-level LPAE page walk/unmap, BO refcounting/dedup/VA bounds, JS0/JS1/JS2 synchronous submit & `0x7d` wait, and zero-MMIO opt-out when `meizu_mali=0`. |
| `REPORT.md` | This report: exact selector table, `xnu-clang++` zero-PAN/zero-LSE proof, `llvm-nm` symbol closure proof, and `iokit/conf/files` + `bsd/conf/files` registration lines. |

### Key Adaptations for `i16-f12` XNU-8796 & Mali-T880 MP2
1. **`MiniIOSurface.h` compatibility:** `i16-f12/tree/iokit/Kernel/MiniIOSurface.h` stores GPU completion state in `uint32_t drawn` (atomic release/relaxed, read by `MiniIOSurfaceDrawn()`) rather than upstream's `maliSeq`, and supports both standard surfaces (`s->memory` at `PAGE_SIZE`) and display scanout-pool surfaces (`s->scanout` at offset `0`). `RedwoodMali.cpp` supports both backing types natively and updates `surface->drawn` via `os_atomic_store(..., release)`.
2. **Non-coherent MT6757CD `IOSurface` D-cache maintenance:** Mali-T880 on MediaTek MT6757CD runs with `MALI_COHERENCY_NONE` (`31`). Regular BOs (`CREATE_BO`) are allocated write-combined (`kIOMapWriteCombineCache`), while imported `MiniIOSurface` pixel buffers are CPU-cached. `RedwoodMali.cpp` flushes cached `IOSurface` buffers to PoC via `mtk_mali_iokit_flush_surface()` (`FlushPoC_DcacheRegion`) on import, pre-submit, and post-submit.
3. **Logging without `redwood_keep`:** `i16-f12/tree` does not define upstream's `redwood_keep()`; rate-limited diagnostics use standard `IOLog()`.
4. **Strict `meizu_mali=1|2` opt-in gate:** When `meizu_mali=0` (default), `RedwoodMaliStart()` returns immediately before `IOLockAlloc()`, `OSTypeAlloc(RedwoodMali)`, or `registerService()`. `RedwoodMali::start()`, `RedwoodMaliUserClient::start()`, `externalMethod()`, `mtk_mali_iokit_submit()`, and `mtk_mali_iokit_flush_surface()` all enforce the same gate (zero work / zero MMIO / zero D-cache flushes when off).
5. **Minimum struct-size & bounds hardening:** `externalMethod()` validates `minSize <= size <= sizeof(r)` per selector (`mtk_mali_iokit_min_input_size()`), checks GPU IOVA bounds inside `[0x1000000, 1ULL << 40)` (`mtk_mali_iokit_validate_va_range()`), checks overflow-safe `redwood_show` limits (`<= 4096x4096`, `<= 64 MiB`), and tears down any lingering BOs in `RedwoodMaliUserClient::free()` as well as `clientClose()`.

---

## 2. Exact `redwood_drm.c` / Panfrost DRM Selector Table

Every selector matches `remotes/upstream/mtk:tools/mesa/redwood-drm/redwood_drm.c` (`IOConnectCallStructMethod` on service `"RedwoodMali"`) and Linux `include/uapi/drm/panfrost_drm.h`:

| Selector | Constant | Struct | Size (B) | Exact Field Offsets | Behavior |
|---:|---|---|---:|---|---|
| `0x09` | `kDrmGemClose` | `struct drm_gem_close` | `8` | `handle@0, pad@4` | Decrements BO slot refcount; when `0`, waits on `last_seq`, unmaps 4-level `ARM_MALI_LPAE`, releases `IOMemoryDescriptor` and drops `MiniIOSurface` ref. |
| `0x40` | `kPanfrostSubmit` | `struct drm_panfrost_submit` | `40` | `jc@0, in_syncs@8, in_sync_count@16, out_sync@20, bo_handles@24, bo_handle_count@32, requirements@36` | Flushes cached `IOSurface` BOs, dispatches to JS0 (`PANFROST_JD_REQ_FS`), JS1 (`0`), or JS2 (`PANFROST_JD_REQ_COMPUTE`) synchronously (`meizu_mali_sync=1`), records `last_seq` + `surface->drawn`, returns job `seq` in `jc`. |
| `0x41` | `kPanfrostWaitBO` | `struct drm_panfrost_wait_bo` | `16` | `handle@0, pad@4, timeout_ns@8` | Lock-free wait on BO's `last_seq` via `redwood_mali_wait()` (`kIOReturnNotFound` if invalid handle, `kIOReturnTimeout` on expiry). |
| `0x42` | `kPanfrostCreateBO` | `struct drm_panfrost_create_bo` | `24` | `size@0, flags@4, handle@8, pad@12, offset@16` | Allocates write-combined `IOBufferMemoryDescriptor` (page-rounded, `<= 256 MiB`), assigns 64 KB-guarded 48-bit IOVA, maps every 4 KB leaf page into 4-level `ARM_MALI_LPAE`, returns `handle` (`1..4096`) and GPU VA in `offset`. |
| `0x43` | `kPanfrostMmapBO` | `struct drm_panfrost_mmap_bo` | `16` | `handle@0, flags@4, offset@8` | Validates `flags == 0` and live handle; returns `offset = (uint64_t)handle << 12`. User-space `redwood_drm_map()` maps via `IOConnectMapMemory64(conn, handle, ...)` -> `clientMemoryForType()`. |
| `0x44` | `kPanfrostGetParam` | `struct drm_panfrost_get_param` | `16` | `param@0, pad@4, value@8` | Queries `redwood_mali_parameter()` -> `meizu_mali_get_param()` (`GPU_PROD_ID = 0x0880`, `SHADER_PRESENT = 0x3`, `TILER_PRESENT = 0x1`, `L2_PRESENT = 0x1`, `TEXTURE_FEATURES0..3`, `JS_FEATURES0..15`, `NR_CORE_GROUPS = 1`, `THREAD_TLS_ALLOC`, `AFBC_FEATURES = 0`). |
| `0x45` | `kPanfrostGetBOOffset` | `struct drm_panfrost_get_bo_offset` | `16` | `handle@0, pad@4, offset@8` | Returns BO's 4-level `ARM_MALI_LPAE` GPU VA (`b->address`) or `kIOReturnNotFound`. |
| `0x46` | `kPanfrostPerfcntEnable` | — | — | — | Explicitly returns `kIOReturnUnsupported` (`ENOSYS`). |
| `0x47` | `kPanfrostPerfcntDump` | — | — | — | Explicitly returns `kIOReturnUnsupported` (`ENOSYS`). |
| `0x48` | `kPanfrostMadvise` | `struct drm_panfrost_madvise` | `12` | `handle@0, madv@4, retained@8` | Validates live handle and returns `retained = 1` (wired kernel BOs are never purged behind Panfrost's back), or `kIOReturnNotFound` with `retained = 0`. |
| `0x7c` | `kRedwoodSurfaceSeq` | `struct redwood_surface_seq` | `16` | `surface@0, pad@4, seq@8` | Looks up `MiniIOSurfaceCopy(surface)`, logs rate-limited warning if `seq == ~0ull && useCount[0] != 0`, atomically updates `surface->drawn` (`0xFFFFFFFFu` if pending, else `(uint32_t)seq`), drops ref. |
| `0x7d` | `kRedwoodWait` | `struct redwood_wait` | `16` | `seq@0, timeout_ns@8` | Lock-free fence/syncobj wait via `redwood_mali_wait(seq, timeout_ns)` (`kIOReturnSuccess` if `seq == 0` or completed, `kIOReturnTimeout` otherwise). |
| `0x7e` | `kRedwoodSurface` | `struct redwood_surface` | `40` | `surface@0, handle@4, size@8, offset@16, rowBytes@20, width@24, height@28, pixelFormat@32, planes@36` | Describes (`handle == 0xffffffffu`) or imports/deduplicates a `MiniIOSurface` (both `s->memory + PAGE_SIZE` and `s->scanout + 0`) into the 4-level `ARM_MALI_LPAE` address space with PoC D-cache flush. |
| `0x7f` | `kRedwoodShow` | `struct redwood_show` | `24` | `pixels@0, width@8, height@12, rowBytes@16, pad@20` | Overflow-checked `copyin` (`1..4096`, `<= 64 MiB`) + `MiniIOMobileFramebufferShow()` debug panel blit + increments `gMaliShown`. |

---

## 3. Host C11 ASan/UBSan Verification (`build` VM)

Compiled and executed under both `gcc` and `clang` (`-std=c11 -Wall -Wextra -Werror -Wpedantic -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer`, run under `setarch $(uname -m) -R`):

| Compiler | Suites Passed | Failures | Warnings | Coverage |
|---|---:|---:|---:|---|
| `gcc` (ASan + UBSan) | **6 / 6** | **0** | **0** | Selectors `0x09`, `0x40..0x48`, `0x7c..0x7f`; all struct sizes & field offsets; `0x0880` T880 MP2 param table; 4-level LPAE walk/unmap; BO refcounting/dedup/exhaustion/VA bounds; JS0/JS1/JS2 sync submit + fault + flush + `0x7f` bounds; `meizu_mali=0` zero-MMIO opt-out. |
| `clang` (ASan + UBSan) | **6 / 6** | **0** | **0** | Identical 6 / 6 test pass with zero sanitizer findings. |

---

## 4. Real `xnu-clang++` / `xnu-clang` Mach-O Compile & Zero-PAN / Zero-LSE Audit

Compiled on `build` VM using exact `i16-f12` `DEVELOPMENT_ARM64_BCM2837` `iokit/DEVELOPMENT/{.CFLAGS,.CXXFLAGS}` and `bsd/DEVELOPMENT/.CFLAGS` with `-Xclang -target-feature -Xclang +pan` stripped, `-mcpu=cortex-a53 -mno-outline-atomics -DMEIZU_MTK_ARMV80=1 -DMEIZU_MTK_BOARD_PRO7=1`, and `-Wall -Wextra -Werror`:

| Object | Compiler | Size (Bytes) | Instructions | PAN Insns | LSE Atomics | Status |
|---|---|---:|---:|---:|---:|---|
| `RedwoodMali.o` | `xnu-clang++` | `278,608` | `1,510` | **0** | **0** | **PASS** |
| `mtk_mali_t880_iokit_glue.o` | `xnu-clang` | `14,296` | `386` | **0** | **0** | **PASS** |
| `mtk_mali_t880.o` | `xnu-clang` | `126,272` | `2,970` | **0** | **0** | **PASS** |
| **TOTAL** | — | **`419,176`** | **`4,866`** | **0** | **0** | **3 / 3 PASS** |

---

## 5. `llvm-nm` Symbol Closure Proof (`mtk_mali_t880.o` + Glue + `RedwoodMali.o` + `i16-f12`)

Audited against live linked `i16-f12/tree/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped` (+ `_sysctl__kern_meizu_children` from `bsd/dev/mtk_pro7_registry.c`):

- **Defined global symbols across the 3 objects:** `87` (`RedwoodMali.o`: `56`, `mtk_mali_t880_iokit_glue.o`: `14`, `mtk_mali_t880.o`: `17`)
- **Duplicate global symbols across the 3 objects:** **`0`**
- **Cross-object internal symbols resolved cleanly (`24 / 24`):**
  - `RedwoodMali.o` -> `mtk_mali_t880.o`: `_RedwoodMaliStart`, `_gMaliFailed`
  - `RedwoodMali.o` -> `mtk_mali_t880_iokit_glue.o`: `_mtk_mali_iokit_{bo_alloc_slot,bo_find_surface,bo_lookup,bo_release_slot,bo_table_init,flush_surface,hw_enabled,min_input_size,submit,sync_mode,validate_show_req,validate_va_range}`
  - `RedwoodMali.o` / `mtk_mali_t880_iokit_glue.o` -> `mtk_mali_t880.o`: `_redwood_mali_{address,enqueue,map,mapped,parameter,ready,submit_req,tag,unmap,wait}`
- **External kernel symbols required:** `249`
- **External kernel symbols resolved in `i16-f12` (+ P7-01 registry):** **`249 / 249` (`0` missing)**
- **Global symbol clashes with `i16-f12` kernel:** **`0`**
- **Strong overrides of `mtk_pro7_registry.c` weak symbols verified in `RedwoodMali.o`:**
  `_RedwoodMaliStart`, `_gMaliClients`, `_gMaliBuffers`, `_gMaliSubmits`, `_gMaliFailed`, `_gMaliShown` — **6 / 6 strong definitions confirmed**.

---

## 6. Kernel Tree Registration Lines (`iokit/conf/files` & `bsd/conf/files`)

Copy headers & sources into the PRO 7 XNU working tree:
- `iokit/Kernel/RedwoodMali.cpp`
- `iokit/Kernel/mtk_mali_t880_iokit_glue.h` (or `bsd/dev/mtk_mali_t880_iokit_glue.h` exported to `iokit` include path)
- `bsd/dev/mtk_mali_t880_iokit_glue.c`

Register in `iokit/conf/files` (immediately after `MiniAppleBiometric.cpp`, line 94):
```text
iokit/Kernel/RedwoodMali.cpp				optional iokitcpp
```

Register in `bsd/conf/files` (immediately after `bsd/dev/mtk_mali_t880.c`):
```text
bsd/dev/mtk_mali_t880_iokit_glue.c			standard
```

Runtime bring-up boot-args (strictly opt-in; default `meizu_mali=0` performs zero work):
```text
meizu_mali=2 meizu_mali_sync=1
```

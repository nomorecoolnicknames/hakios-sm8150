# R44-01 — SM8150 Venus `VIDC_CTRL_INIT` (`arg0=0x4` vs `arg0=0`) Root-Cause Analysis & Fix Spec

- **Date:** 2026-12-21
- **Target:** POCO X3 Pro (`vayu`, SM8150-AC, `11cc4e72`), Venus / Iris 1 (`hw=0x5010002f`, `pas_id=9`)
- **Primary source inspected (read-only):** `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_venus.c` (4432 lines), `bsd/sys/vayu_venus_hfi.h`, `bsd/sys/vayu_venus.h`, `bsd/sys/vayu_venus_pwr.h`, `osfmk/arm64/vayu_mem.c`, `bsd/dev/vayu_camera.c`
- **Local context inspected:** [`f43-results.md`](file:///home/vlad/brawl2/reports/f43-results.md), [`f43_02_i27_venus_smmu/REPORT.md`](file:///home/vlad/brawl2/f43-work/f43_02_i27_venus_smmu/REPORT.md), [`f42_06_i27_venus_hw/REPORT.md`](file:///home/vlad/brawl2/f42-work/f42_06_i27_venus_hw/REPORT.md), [`W02_venus_hw_videotoolbox.md`](file:///home/vlad/brawl2/f39-work/web_research/W02_venus_hw_videotoolbox.md)
- **External references:** Linux mainline `drivers/media/platform/qcom/venus/{hfi_venus.c,hfi_venus_io.h,firmware.c}`, Qualcomm CAF `msm-4.14` `drivers/media/platform/msm/vidc/venus_hfi.c`, upstream Linux `media: qcom: iris` VPU 1.0 (`SM8150`/`SC8180X`) patch series.

> **Access / Evidence Note (honest gap):**
> `build` VM (`136.119.156.208`, ProxyJump to `gunwest`) is currently stopped (`Connection closed by 136.119.156.208 port 22`), and neither `i27_f43b_5140.log` nor `venus.b02` exists locally or on `macbuild`. Therefore:
> - **NOT read in this session:** exact `venus_regs_dump("VIDC_CTRL_INIT")` output from `gunwest:/home/gun/vayu-claude/part4/f43-probe/i27b-run/i27_f43b_5140.log`, and ARM9 disassembly/strings of `build:/mnt/forge/vlad/hakios/fw/fw-poco-x3-pro/venus.b02`.
> - Every finding below is strictly labeled **VERIFIED** (proven from source/live A/B/Linux) or **HYPOTHESIS** (requires `i27_f43b_5140.log` / `venus.b02` / next live boot to confirm).

---

## 1. Executive Summary

The `i27-f43` → `i27-f43b` A/B test proved that **SM8150 Venus power, clocks, PLL0, GDSCs, Apps-SMMU (`context 9, match 11, 0x2300/0x60`), TrustZone PAS (`AUTH_AND_RESET = 0`, `SET_REMOTE_STATE(1) = 0`), and ARM9 firmware execution ALL SUCCEEDED**: in `i27-f43`, the real ARM9 firmware executed and returned **`arg0 = 0x4`** (`invalid setting for UC_REGION`).

Comparing `vayu_venus.c` line-by-line against Linux `drivers/media/platform/qcom/venus/hfi_venus.c` reveals **two concrete, VERIFIED structural mismatches** directly introduced by our current shared-memory layout and the one-line `i27-f43b` change:

1. **CRITICAL — `SFR` sits at offset `0` (`0x25800000`), colliding with `UC_REGION_ADDR`, while `CPU_CS_SCIACMDARG2` still points to `0x25801000` (`vayu_venus.c:1805-1807, 3168-3174`).**
   - Linux `hfi_venus.c` puts **`ifaceq_table` FIRST** (`UC_REGION_ADDR == CPU_CS_SCIACMDARG2 == ifaceq_table.da == 0x25800000`, **1 MiB-aligned!**) and **`SFR` in a separate buffer AFTER the queues** (`sfr.da = 0x25a59000`).
   - In `i27-f43`: `UC_REGION_ADDR = 0x25801000` (not 1 MiB-aligned; `0x25801000 + 0x2600000 = 0x27e01000`, overflowing the 38 MiB block by 4 KiB) → firmware rejected it with **`arg0 = 0x4`**.
   - In `i27-f43b`: changing only `UC_REGION_ADDR` to `0x25800000` made the `UC_REGION` alignment/bounds check pass, **but pointed `UC_REGION_ADDR` at the `SFR` (`{0x1000, 0, 0, 0, 0, 0}`) instead of the queue table header**, and made `UC_REGION_ADDR (0x25800000) != CPU_CS_SCIACMDARG2 (0x25801000)` and `UC_REGION_ADDR == SFR_ADDR (0x25800000)`!
2. **HIGH — `VENUS_SHARED_BYTES = 0x2600000` (38 MiB) is ~12.6× larger than Linux's `SHARED_QSIZE = 0x300000` (3 MiB) (`vayu_venus.c:1815`).**
   - Exact Linux `hfi_venus.c` math with `1024 × 50 × 16`: `IFACEQ_QUEUE_SIZE = 0xc8000`, `QUEUE_SIZE = 0xc0 + 3 × 0xc8000 = 0x2580c0`, `ALIGNED_QUEUE_SIZE = 0x259000`, `ALIGNED_SFR_SIZE = 0x1000`, `ALIGNED_QDSS_SIZE = 0x1000`, **`SHARED_QSIZE = ALIGN(0x25b000, SZ_1M) = 0x300000` (3 MiB)** — **NOT `0x2600000` (38 MiB)**! The comment at line 1815 (`ALIGN(4K + table + 3 rings + 4K, 1M)`) literally confirms an extra zero typo (`0x258000` → `0x2580000`).
3. **HIGH (diagnostic blind spot) — `show_sfr()` is NOT called when `VIDC_CTRL_INIT` times out (`vayu_venus.c:3190-3195`).** If the ARM9 crashed/asserted into `SFR` while leaving `arg0 = 0`, we threw the crash string away.
4. **MEDIUM — `WRAPPER_INTR_MASK` (`+0x10`) is written to `0` before `AUTH_AND_RESET` and never written in `venus_run()` (`vayu_venus.c:167, 1200`).** Linux writes `WRAPPER_INTR_MASK_A2HVCODEC_MASK (0x8)` alongside `VIDC_CTRL_INIT` (bit `1` = masked, bit `0` = unmasked; `0x8` unmasks `A2HCPU` + `A2HWD` and masks `A2HVCODEC`).

*(Also verified CLEAN / ruled out: `vayu_dma_alloc()` cache flush, Apps-SMMU PTE/MAIR0/TCR/TCR2 vs working `vayu_camera.c`, `vayu_venus_hfi.h` table/qhdr fields, and `CPU_CS_SCIACMDARG3` which must **NOT** be written on V4+/VPU 1.0.)*

---

## 2. Side-by-Side Comparison: Linux `hfi_venus.c` vs `i27-f43` vs `i27-f43b`

### 2.1 Boot Registers (`CPU_CS_BASE = 0x0aa00000 + 0xd2000`)

From Linux `drivers/media/platform/qcom/venus/hfi_venus.c` / `msm-4.14` `venus_hfi.c`:
```c
venus_writel(hdev, UC_REGION_ADDR,     hdev->ifaceq_table.da);
venus_writel(hdev, UC_REGION_SIZE,     SHARED_QSIZE);
venus_writel(hdev, CPU_CS_SCIACMDARG2, hdev->ifaceq_table.da);
venus_writel(hdev, CPU_CS_SCIACMDARG1, 0x01);
if (hdev->sfr.da)
    venus_writel(hdev, SFR_ADDR,       hdev->sfr.da);
/* in venus_boot_core(): */
venus_writel(hdev, VIDC_CTRL_INIT,     BIT(VIDC_CTRL_INIT_CTRL_SHIFT)); /* 1 */
venus_writel(hdev, WRAPPER_INTR_MASK,  WRAPPER_INTR_MASK_A2HVCODEC_MASK); /* 0x8 */
/* NOTE: CPU_CS_SCIACMDARG3 (0x58) = 1 is MSM8916 (V1/V2) ONLY — omit on V4+/VPU 1.0! */
```

| Register | Offset | Linux `hfi_venus.c` | `i27-f43` (`vayu_venus.c`) | `i27-f43b` (`vayu_venus.c`) | Status |
|---|---|---|---|---|---|
| `UC_REGION_ADDR` | `CPU_CS + 0x64` | `ifaceq_table.da` (1 MiB-aligned) | `0x25801000` (not 1 MiB-aligned!) | `0x25800000` (**points at SFR!**) | **BUG** |
| `UC_REGION_SIZE` | `CPU_CS + 0x68` | `SHARED_QSIZE` (`0x300000`) | `0x2600000` (38 MiB; ends `0x27e01000`) | `0x2600000` (38 MiB; ends `0x27e00000`) | **BUG (12.6×)** |
| `CPU_CS_SCIACMDARG2` | `CPU_CS + 0x54` | `ifaceq_table.da` (== `UC_REGION_ADDR`) | `0x25801000` (`table`) | `0x25801000` (**≠ `UC_REGION_ADDR`!**) | **MISMATCH** |
| `CPU_CS_SCIACMDARG1` | `CPU_CS + 0x50` | `0x01` | `0x01` | `0x01` | OK |
| `SFR_ADDR` | `CPU_CS + 0x5c` | `sfr.da` (separate, **after** queues) | `0x25800000` (before table) | `0x25800000` (**== `UC_REGION_ADDR`!**) | **COLLISION** |
| `VIDC_CTRL_INIT` | `CPU_CS + 0x48` | `0x01` | `0x01` | `0x01` | OK |
| `CPU_CS_SCIACMDARG0` | `CPU_CS + 0x4c` | polled (`& 0xfe == 4` → bad `UC_REGION`) | **`0x4`** (rejected!) | **`0x0`** (500 ms timeout) | SYMPTOM |
| `WRAPPER_INTR_MASK` | `WRAPPER + 0x10` | `0x8` (`A2HVCODEC` masked, `A2HCPU`/`A2HWD` unmasked) at boot | `0x0` before `AUTH_AND_RESET` | `0x0` before `AUTH_AND_RESET` | **ORDER/MASK** |
| `CPU_CS_SCIACMDARG3` | `CPU_CS + 0x58` | **NOT written on V4+/V6/VPU 1.0** | not written | not written | OK (do NOT add) |
| `CPU_CS_VCICMD` | `CPU_CS + 0x20` | Linux `iris` VPU 1.0 disables ARP here (verify in `venus.b02` / `i27_f43b` log) | not written | not written | **HYPOTHESIS** |

### 2.2 Why `arg0` flipped from `0x4` (`i27-f43`) to `0x0` (`i27-f43b`)

- **`i27-f43` (`UC_REGION_ADDR = 0x25801000`, `UC_REGION_SIZE = 0x2600000`):**
  - `0x25801000 & 0xfffff == 0x1000` (fails 1 MiB alignment), AND `0x25801000 + 0x2600000 = 0x27e01000` (not aligned).
  - Venus firmware immediately writes `CPU_CS_SCIACMDARG0 = 0x4` and halts init.
- **`i27-f43b` (`UC_REGION_ADDR = 0x25800000`, `UC_REGION_SIZE = 0x2600000`):**
  - `0x25800000` passes the `UC_REGION` alignment/range check (no `arg0 = 0x4`).
  - Immediately afterward, firmware proceeds to read/use `UC_REGION_ADDR`, `CPU_CS_SCIACMDARG2`, `SFR_ADDR`, and/or `UC_REGION_SIZE`:
    1. **Primary (VERIFIED mismatch):** `UC_REGION_ADDR` (`0x25800000`) points to `SFR` (`sfr[0] = 0x1000`, rest zero) instead of the `hfi_queue_table_header`, and collides with `SFR_ADDR` (`0x25800000`). Meanwhile `CPU_CS_SCIACMDARG2` (`0x25801000`) disagrees with `UC_REGION_ADDR`.
    2. **Secondary (VERIFIED size mismatch):** `UC_REGION_SIZE = 0x2600000` (38 MiB) instead of `0x300000` (3 MiB). (Wait: if the firmware maps/zeroes/scans `UC_REGION_SIZE` or validates against an internal limit, `0x2600000` can also stall or reject.)
    3. **Secondary (HYPOTHESIS):** Without `show_sfr()` on timeout, we cannot tell if Venus wrote an error string into `0x25800000` (`SFR`) during `i27-f43b`! Wait — if `UC_REGION_ADDR == SFR_ADDR == 0x25800000`, Venus could also overwrite `sfr[0]`!
    4. **Secondary (HYPOTHESIS):** Missing `qcom_scm_mem_protect_video_var()` (`g_memprot = 0` by default — note F43-02 already fixed `SCM_FOUR_VALUES = 4ull` at `vayu_venus.c:3258`). On SM8150, non-pixel/CP XPU windows (`0x01000000 + 0x24800000` ending right at `0x25800000`) are normally configured by TZ `MEM_PROTECT_VIDEO_VAR` before `AUTH_AND_RESET` (`vayu_venus.c:3268-3278`). Note `vayu_venus_memprot=1` or `2` is already implemented and ready as a **one-variable** boot-arg test!
    5. **Secondary (HYPOTHESIS):** `WRAPPER_INTR_MASK` not written to `0x8` after `AUTH_AND_RESET`, or `CPU_CS_VCICMD` (`+0x20`) ARP disable (seen in upstream Linux `iris` VPU 1.0 SM8150 patch).
    6. **Secondary (HYPOTHESIS — needs `i27_f43b_5140.log`):** `venus_regs_dump("VIDC_CTRL_INIT")` printed `WRAPPER_CPU_STATUS` (`WFI` bit 0), `WRAPPER_INTR_STATUS`, `WRAPPER_POWER_STATUS`, `WRAPPER_VCODEC0_STATUS`, and `WRAPPER_CPU_CGC_DIS`. Checking whether `cpu_status` has bit 0 (`WFI`) set and whether `intr_status` is non-zero will immediately distinguish "ARM9 halted in WFI waiting for IRQ/host" from "ARM9 hung in loop/bus stall".

---

## 3. Audit of Ruled-Out Subsystems (VERIFIED CLEAN)

1. **`vayu_dma_alloc()` cacheability & zeroing (`osfmk/arm64/vayu_mem.c:324-379`):**
   - Uses `kmem_alloc_contig(..., KMA_KOBJECT | KMA_DATA | KMA_ZERO | KMA_NOPAGEWAIT, ...)`.
   - Verifies every single `PAGE_SIZE` page is physically contiguous via `kvtophys()`.
   - Calls `FlushPoC_DcacheRegion(addr, bytes)` + `dsb sy` at lines 374-375 **before returning**, so the entire 38 MiB block is already clean & zeroed in DRAM. (No stale unzeroed rings in DRAM.)
2. **Apps-SMMU context & PTEs (`vayu_venus.c:1361-1390, 1582-1715` vs `vayu_camera.c:2820-2844`):**
   - `SMMU_MAIR0 = 0xf404ff44` (AttrIndx 0 = `0x44`, Normal Inner/Outer Non-Cacheable).
   - `VENUS_PTE = (3ull | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)` (valid page, AP[1]=1 RW, SH=2 Outer Shareable, AF=1, nG=1, AttrIndx=0).
   - `SMMU_TCR_39_BITS = (25u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23)` (39-bit VA, 4 KiB granule, WBWA inner/outer, Inner Shareable, EPD1=1).
   - `SMMU_TCR2 = (1u | 1u << 4 | 7u << 15)` (PASize=1 → 36-bit PA / 64 GiB, AS=1 → 16-bit ASID, SEP=7).
   - **Byte-for-byte identical** to working `vayu_camera.c`!
   - `root[(0x25800000 >> 30) & 0x1ff] = root[0]`; `second[(0x25800000 >> 21) & 0x1ff] = second[300]`, 51 L3 tables (`300..350 < 512`, does not cross 1 GiB boundary).
   - Live hardware confirmed `smmu: context 9, match 11, streams 0x2300/0x60`, **`fsr=0, sgfsr=0`** on both `i27-f43` and `i27-f43b`.
   - Minor note: `vayu_venus.c:1648-1649` maps 4 KiB slices `pa + 4096 * index` inside 16 KiB-aligned contiguous `vayu_dma_alloc` runs — exact and aligned.
3. **HFI queue table & header encoding (`bsd/sys/vayu_venus_hfi.h:118-172`):**
   - `table[0..5]` = `{0, 0xc0, 0x18, 0x38, 3, 3}` — exact match to Linux `struct hfi_queue_table_header`.
   - `qhdr[0..13]` = `{1, start_addr, 0x01010000 | i, 0x32000, 0, 0, 1, 1, (i==2)?0:1, 0, 0, 0, 0, 0}` — exact match to `venus_set_qhdr_defaults()` (`0x32000` dwords = `0xc8000` bytes).
   - Note: `queues_alloc()` (`vayu_venus.c:1959-1960`) passes `start_addr = 0x25800000 + VENUS_QUEUES_OFF + i * 0xc8000`, matching Linux's `ifaceq_table.da + IFACEQ_TABLE_SIZE + i * IFACEQ_QUEUE_SIZE`.
4. **`CPU_CS_SCIACMDARG3` (`0x58`):**
   - Linux `hfi_venus.c` restricts writing `1` to `CPU_CS_SCIACMDARG3` to **Venus V1/V2 (MSM8916)**; V4+/V6/VPU 1.0 omit it (writing it on newer cores can break/hang boot). **Do NOT add it.**
5. **`vayu_venus.c:3258` (`SCM_FOUR_VALUES`):**
   - Already fixed to `4ull` by `F43-02`.

---

## 4. Concrete Line-by-Line Fix Specification for `vayu_venus.c`

> **One-variable discipline:** Keep the layout fix (`table` at `0x25800000`, `SFR` after queues, `UC_REGION_ADDR == CPU_CS_SCIACMDARG2 == 0x25800000`) as the primary fix; gate optional `SHARED_QSIZE = 0x300000`, `WRAPPER_INTR_MASK`, and `vayu_venus_memprot=1/2` cleanly so we get **`arg0 == 1`** on the very next boot (with zero ambiguity if another knob is needed).

### Fix 1 (PRIMARY — MANDATORY): Match Linux `hfi_venus.c` shared memory layout (`table` at offset `0`, `SFR` after queues)

**File:** `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_venus.c`

1. **Lines `1805-1824`** — move `VENUS_TABLE_OFF` to `0`, `VENUS_QUEUES_OFF` to `0xc0`, and `VENUS_SFR_OFF` to `0x259000` (4 KiB-aligned immediately after `0xc0 + 3 * 0xc8000 = 0x2580c0`):
```c
#define VENUS_TABLE_OFF         0
/* The table and the queue headers are sys/vayu_venus_hfi.h's, so the host test checks these bytes. */
#define VENUS_TABLE_BYTES       VAYU_HFI_TABLE_BYTES          /* 0xc0 */
#define VENUS_QHDR_OFF          VAYU_HFI_QHDR_OFFSET          /* 0x18 */
#define VENUS_QHDR_BYTES        VAYU_HFI_QHDR_BYTES           /* 0x38 */
#define VENUS_QUEUE_COUNT       VAYU_HFI_IFACEQ_NUM           /* 3 */
#define VENUS_QUEUE_BYTES       VAYU_HFI_QUEUE_BYTES          /* 0xc8000 */
#define VENUS_QUEUES_OFF        (VENUS_TABLE_OFF + VENUS_TABLE_BYTES) /* 0xc0 */
#define VENUS_QUEUE_AREA_BYTES  ((VENUS_QUEUES_OFF + VENUS_QUEUE_COUNT * VENUS_QUEUE_BYTES + 0xfffu) & ~0xfffu) /* 0x259000 */
#define VENUS_SFR_OFF           VENUS_QUEUE_AREA_BYTES        /* 0x259000 */
#define VENUS_SFR_BYTES         0x1000
#define VENUS_QDSS_OFF          (VENUS_SFR_OFF + VENUS_SFR_BYTES) /* 0x25a000 */
#define VENUS_QDSS_BYTES        0x1000
/* Exact Linux hfi_venus.c SHARED_QSIZE = ALIGN(0x259000 + 0x1000 + 0x1000, 0x100000) = 0x300000 (3 MiB). */
#define VENUS_SHARED_BYTES      0x300000
#define VENUS_POOL_IOVA         (VENUS_IOVA + VENUS_SHARED_BYTES) /* 0x25b00000 */
```
*(Update the two compile-time `#if` checks at lines `1819-1824`: check `VENUS_SHARED_BYTES < (VENUS_QDSS_OFF + VENUS_QDSS_BYTES)` and `VENUS_POOL_IOVA != 0x25b00000ull`. Update comment at lines `414`, `1836-1837`, `1905`. Note: `VENUS_TABLE_OFF (0)` and `VENUS_QUEUES_OFF (0xc0)` remain 64-byte cache-line aligned, so `cache_line_ok()` passes cleanly!)*

2. **WAIT — keep `VENUS_SHARED_BYTES` safety check against `vayu_venus_uc_size`:**
   If you want to isolate **layout** from **size** in one build without rebuilding:
   - Keep `vayu_dma_alloc` allocation size = `0x300000` (3 MiB — also saves 35 MiB of precious contiguous kernel RAM!) OR if keeping `0x2600000`, expose `vayu_venus_uc_size` (default `VENUS_SHARED_BYTES = 0x300000`, max `g_shared_bytes`).
   - Check `queues_alloc()` at **line `1963`**:
     Previously:
     ```c
     if (!shared_for_device(VENUS_SFR_OFF, VENUS_TABLE_OFF + VENUS_TABLE_BYTES))
     ```
     **MUST BE UPDATED** (otherwise `table` at `0` wouldn't be synced, or you'd sync 2.35 MiB unnecessarily!):
     ```c
     if (!shared_for_device(VENUS_TABLE_OFF, VENUS_TABLE_BYTES) ||
         !shared_for_device(VENUS_SFR_OFF, VENUS_SFR_BYTES))
     ```
   - Check `show_sfr()` at **lines `2346-2355`**: already uses `VENUS_SFR_OFF` and `VENUS_SFR_BYTES` dynamically, and already invalidates cache before reading `sfr[0]` (F43-02 fix). **No change needed** once `VENUS_SFR_OFF = 0x259000`!

3. **Lines `3168-3179` (`venus_run()`):**
```c
	/* F44_01_VENUS_LAYOUT_MATCH_LINUX: UC_REGION_ADDR == CPU_CS_SCIACMDARG2 == g_table_iova (0x25800000, 1 MiB-aligned); SFR sits after queues (0x25a59000). */
	uint32_t uc_base = g_table_iova;        /* == (uint32_t)VENUS_IOVA == 0x25800000 */
	uint32_t uc_size = (uint32_t)g_shared_bytes; /* == 0x300000 (Linux SHARED_QSIZE) */
	if (!put(venus_va + CPU_CS_BASE, "UC_REGION_ADDR", UC_REGION_ADDR, uc_base, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "UC_REGION_SIZE", UC_REGION_SIZE, uc_size, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG2", CPU_CS_SCIACMDARG2, g_table_iova, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG1", CPU_CS_SCIACMDARG1, 1, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "SFR_ADDR", SFR_ADDR, g_sfr_iova, ~0u)) {
		say("vayu-venus: 1: FAILED: the firmware's registers did not take what was written\n");
		return false;
	}
```
Notice the exact register values written:
- `UC_REGION_ADDR     (0x64)` = **`0x25800000`** (1 MiB-aligned, points to `hfi_queue_table_header`)
- `UC_REGION_SIZE     (0x68)` = **`0x00300000`** (3 MiB = exact Linux `SHARED_QSIZE`)
- `CPU_CS_SCIACMDARG2 (0x54)` = **`0x25800000`** (matches `UC_REGION_ADDR`!)
- `CPU_CS_SCIACMDARG1 (0x50)` = **`0x00000001`**
- `SFR_ADDR           (0x5c)` = **`0x25a59000`** (`0x25800000 + 0x259000`, no collision!)

### Fix 2 (DIAGNOSTIC — MANDATORY): Call `show_sfr()` on `VIDC_CTRL_INIT` failure (`vayu_venus.c:3190-3205`)

Add `show_sfr();` immediately after `venus_regs_dump("VIDC_CTRL_INIT");` on both the timeout path (line `3193`) and the error path (line `3203`), and also after line `3197` (`arg0 == 0x4`). That way, if Venus writes ANY fatal string into `SFR` during `VIDC_CTRL_INIT`, the boot log prints it immediately.

### Fix 3 (RECOMMENDED — match `hfi_venus.c` `venus_boot_core()`): Clear `ARG0`, write `WRAPPER_INTR_MASK` after `AUTH_AND_RESET`

In `venus_run()` right before line `3181`:
```c
	wr(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0, 0);
	/* hfi_venus.c venus_boot_core(): unmask A2HCPU|A2HWD, keep A2HVCODEC masked (0x8).
	 * Gate behind vayu_venus_imask (default 0x8) if we want A/B against 0x0 or 0x1c. */
	wr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, g_intr_mask);
	wr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);
	__asm__ volatile ("dsb sy" : : : "memory");
```
*(Wait: remember GIC SPI 174 is NOT installed yet in M1 — confirm `WRAPPER_INTR_MASK = 0x1c` vs `0x8` cannot trigger an unhandled GIC SPI. In `i27-f43` and `i27-f43b`, `vayu_venus.c:1200` already wrote `0` (all unmasked in wrapper) with zero interrupt storm because GIC SPI 174 is disabled in the GIC distributor; so `0x8` is strictly safer than `0x0`.)*

### Fix 4 (Optional follow-up boot-args already wired or trivial to add — DO NOT change defaults blindly)

1. **`vayu_venus_memprot=1` (`0x70800000` / `0x01000000+0x24800000`) or `=2` (`0x25800000` / `0x01000000+0x24800000`)**: already exists in `vayu_venus.c:3275-3328` with `SCM_FOUR_VALUES = 4ull` fixed in F43-02! If Fix 1 still returns `arg0 = 0`, test `vayu_venus_memprot=1` (1-variable run) right away.
2. **`CPU_CS_VCICMD` (`CPU_CS_BASE + 0x20`)**: upstream Linux `iris` VPU 1.0 (`SM8150`) disables ARP via `CPU_CS_VCICMD`. Verify the exact value/timing in `iris_vpu1` / `venus.b02` before writing unconditionally.

---

## 5. Immediate Commands to Run Once `build` VM Is Up (Before Flashed Run)

1. Read the exact `i27-f43b` register dump we couldn't access while `build` was stopped:
   ```bash
   ssh gunwest 'grep -n -C 5 "vayu-venus" /home/gun/vayu-claude/part4/f43-probe/i27b-run/i27_f43b_5140.log'
   ```
   Look specifically at the `VIDC_CTRL_INIT` `venus_regs_dump` line: `cpu status` (`WFI`?), `intr status`, `intr mask`, `cgc_dis`, `power`, `vcodec0`.
2. Inspect `venus.b02` on `build` for `UC_REGION` validation and `SFR` / `SCIACMDARG*` checks:
   ```bash
   ssh build 'strings -t x /mnt/forge/vlad/hakios/fw/fw-poco-x3-pro/venus.b02 | grep -iE "uc_region|sfr|qtbl|sciacmd|ctrl_init|memprot|err_fatal|version" | head -n 60'
   ```
   And disassemble references to `0x0aa00000 + 0xd2048..0xd2068` (`VIDC_CTRL_INIT` / `SCIACMDARG0..2` / `SFR_ADDR` / `UC_REGION_ADDR` / `UC_REGION_SIZE`) in `venus.b02` (ARM32/Thumb ELF, load offset `0x0f500000`) to confirm the **exact** validation condition that produced `arg0 = 0x4` vs `arg0 = 0`!

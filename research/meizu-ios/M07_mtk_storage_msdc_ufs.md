# M07 — MediaTek Storage (`MSDC` eMMC 5.1 vs `UFS` UFSHCI) Driver Feasibility

> **Scope:** Read-only feasibility research comparing XNU storage bringup across four Meizu targets (MX6 `MT6797`, PRO 7 Standard `MT6757CD`, PRO 7 Plus `MT6799`, Meizu 16th `SDM845`) against the existing HakiOS `vayu` (`SM8150`) storage stack.  
> **Key caveat:** Items marked *unverified from target dump* (exact `MT6799` MMIO base/IRQ, live GPT sector offsets, `HS400`/`CQE`/crypto state left by Meizu LK) must be confirmed from the phone's stock DTB/GPT before coding. No secrets, no Codex, no DualSense.

---

## Executive Summary & Recommendation

1. **Fastest & lowest-risk bringup: Meizu 16th (`SDM845`, `M1882`).**  
   Same Qualcomm `ufshc@1d84000` (`UFSHCI 2.1`, 4096 B multi-LUN) as `vayu` (`SM8150`). Can reuse **both** `edk2-sdm845` (`--device m1882`, though UFS status is `"u"` in `devices.json` and must be tested) + existing `vayu_ufs.c` mailbox **or** adapt `hakios.ufshc.c` directly with minimal delta (~150–350 LOC delta + ~200 LOC GPT parser if running without `edk2`).
2. **Best MediaTek target for fast, self-contained storage bringup: `MT6797` (MX6) / `MT6757CD` (PRO 7 Standard) via `MSDC0` PIO-first.**  
   Because LK has already powered, pinmuxed, clocked, and initialized eMMC 5.1 before jumping to XNU, a minimal **PIO-only** `mtk_msdc.c` (no tuning, no DMA descriptors, no IRQs) is **~350–500 LOC** and can read/write `CMD17/18/24/25` in **2–4 days**. Upgrade to GPD/BD DMA (+~250–350 LOC) once iOS userland throughput matters.
3. **Hardest-to-verify MediaTek target (but highest MTK speed): PRO 7 Plus (`MT6799`).**  
   Uses MediaTek **UFS 2.1**. Once LK hands off with the link up, data-path registers (`UTRLBA`/`UTRLDBR`/`UTRLRSR`/`IS`/`HCS`) match standard **JEDEC UFSHCI** (`hakios.ufshc.c`). Vendor differences in `ufs-mediatek.c` (`MTK_SIP_UFS_CONTROL` SMCs, `REG_UFS_MPHYCTRL`, `REG_UFS_REFCLK_CTRL`, `hce_enable_notify`, `pwr_change_notify`) are concentrated on init/link-startup/power/crypto paths — **not** the transfer queue. Main risks are unverified `MT6799` DTS base/IRQ, inline-crypto/auto-hibern8 state left by LK, and Meizu SLA/DA flashing lock.

---

## 1. Exact Storage Hardware & Partition Layout Across Targets

| Target | Model Codes | SoC | Storage | Controller / MMIO | Logical Block | Partition Table | Bootloader Handoff |
|---|---|---|---|---|---|---|---|
| **Meizu MX6** | `M681Q` / `M681H` | `MT6797` (Helio X20) | eMMC 5.1, 32 GB | `MSDC0` @ `0x11230000` (size `0x1000`–`0x10000`, confirm in DTB) | 512 B | GPT (`EMMC_USER`; `preloader` on `EMMC_BOOT_1/2`; `MT6797_Android_scatter.txt`) | LK exits (no resident UEFI `BlockIo`) |
| **Meizu PRO 7 Standard** | `M792H` / `M792Q` | `MT6757CD` (Helio P25) | eMMC 5.1, 64 GB | `MSDC0` @ `0x11230000` (standard MTK `MSDC0` base; confirm in DTB) | 512 B | GPT (`EMMC_USER`; `MT6757_Android_scatter.txt`) | LK exits (no resident UEFI `BlockIo`) |
| **Meizu PRO 7 Plus** *(and PRO 7 High Ed.)* | `M793H` / `M793Q` / `M1793` | `MT6799` (Helio X30) | **UFS 2.1**, 64 / 128 GB | MediaTek `ufshci` (**unverified** — `0x11270000` size `0x2300` is common MTK base, confirm in stock DTB!) | 4096 B (multi-LUN) | GPT per LUN (`MT6799_Android_scatter.txt`; Meizu uses SLA/DA auth) | LK exits (no resident UEFI `BlockIo`) |
| **Meizu 16th** | `M1882` *(Plus: `M1892`)* | `SDM845` | **UFS 2.1**, 64 / 128 GB | `qcom,sdm845-ufshc` @ `0x01d84000`, size `0x2500`, `GIC_SPI 265` | 4096 B (multi-LUN) | GPT per LUN (`rawprogram0.xml`..`N.xml` via QFIL/EDL) | `edk2-sdm845` (`--device m1882`) exists; UFS marked `"u"` in `devices.json` |

### Partition-Table Notes
- **MX6 (`MT6797`) & PRO 7 (`MT6757CD`):** Newer MTK Android platforms use **GPT** (LBA 0 protective MBR, LBA 1 header, LBA 2–33 entries) inside `EMMC_USER` mapped by `*_Android_scatter.txt` (typical partitions: `proinfo`, `nvram`, `protect1`, `protect2`, `seccfg`, `lk`, `boot`, `recovery`, `para`, `logo`, `expdb`, `frp`, `persist`, `metadata`, `nvdata`, `system`, `cache`, `userdata`). *Warning:* some older web guides conflate `MT65xx` MBR/EBR/PMT tables with `MT6797`; verify directly against a live `dd` of LBA 0–33 or the target's actual scatter file.
- **PRO 7 Plus (`MT6799`):** Uses UFS LUNs (`sda`, `sdb`, `sdc`, ...) with GPT; exact LUN numbering and byte offsets are **not** publicly standardized across Flyme firmware revisions. Note that **Meizu PRO 7 High Edition** also uses `MT6799` + UFS 2.1 (128 GB) — always check the exact unit's SoC before picking a driver.
- **Meizu 16th (`SDM845`):** Standard Qualcomm multi-LUN GPT (`xbl`, `xbl_config`, `pmic`, `rpm`, `tz`, `hyp`, `modem`, `boot`, `recovery`, `system`, `vendor`, `persist`, `splash`, `userdata`). Same LUN/GPT model as `vayu`.
- **In-kernel GPT parsing requirement:** On `vayu`, the loader passes an already-parsed `loader_block_part[]` table in `ufs_shared_pa=`. Any standalone native driver (`mtk_msdc.c`, `mtk_ufs.c`, or standalone `sdm845_ufs.c`) needs a small in-kernel GPT parser (~150–250 LOC; CRC-32 is already available via `<libkern/crc.h>` in XNU).

---

## 2. Existing HakiOS Storage Stack Reference (Critical Distinction)

From local copies in `/home/vlad/brawl2`:

| File | LOC | Role | Reusable directly on Meizu? |
|---|---:|---|---|
| [vayu_ufs.c](file:///home/vlad/brawl2/f38-work/ctx/i27_k/vayu_ufs.c) | 1,391 | **Mailbox client** (`ufs=2`, `ufs_shared_pa=`). Sends single-request `RDWBLOCK` RPCs to resident Qualcomm UEFI `UFSDxe` on core 0; includes `ramcow`, `diag`, `buf_guard`, `bcb_reboot`. | Only on **Meizu 16th (`SDM845`)** *if* `edk2-sdm845` provides resident `UFSDxe`. **No** on MediaTek (no resident UEFI). |
| [vayu_ufs_mailbox.h](file:///home/vlad/brawl2/f38-work/ctx/i27_k/vayu_ufs_mailbox.h) | 98 | Shared-page ABI (`struct loader_block`, `BLOCK_MAX_PARTS = 160`, `BLOCK_MAGIC = "RDWBLOCK"`). | Only with UEFI/loader mailbox. |
| [vayu_ufs_ramcow.h](file:///home/vlad/brawl2/f38-work/ctx/i27_k/vayu_ufs_ramcow.h) | 190 | RAM-COW volatile overlay over read-only root. | **Yes — 100% bus-agnostic!** |
| [vayu_ufs_root.h](file:///home/vlad/brawl2/f38-work/ctx/i27_k/vayu_ufs_root.h) | 46 | Root-partition matching helpers (`ufsroot=`). | **Yes — 100% bus-agnostic!** |
| [hakios.ufshc.c](file:///home/vlad/brawl2/wt-vayu-dev/drivers/storage/hakios.ufshc.c) | 1,351 | **Real native JEDEC UFSHCI driver** targeting `UFSHC_PHYS = 0x1d84000ULL` (`UFSHCI` regs `0x00..0x80`, 32 slots, UTRD/UCD/PRDT, read-only SCSI whitelist, UEFI `UTRLBA` switch-in/switch-out dance). | **Yes** as the core engine for `sdm845_ufs.c` and `mtk_ufs.c` (strip UEFI list-swap when LK exits; add write path if needed). |
| [hakios.ufs.c](file:///home/vlad/brawl2/wt-vayu-dev/drivers/storage/hakios.ufs.c) | 1,952 | Legacy full 8796-line block/char/write/native glue. | Reference for bdev/cdev registration & write path. |

> **Architectural takeaway:** On `vayu`, `vayu_ufs.c` does **not** touch the UFS controller — `hakios.ufshc.c` does. On MediaTek (`MT6797`, `MT6757CD`, `MT6799`), LK exits before XNU runs, so XNU **must** drive the controller directly — and ironically **does not** need the complex `switch_in` / `switch_out` / `hc_take_back` coexistence logic from `hakios.ufshc.c`.

---

## 3. MediaTek `MSDC0` (`mtk_msdc.c`) Feasibility — MX6 & PRO 7 Standard

### Upstream Reference Drivers
- Linux mainline: `drivers/mmc/host/mtk-sd.c` (full-featured: tuning, HS400, SDIO, CQE, runtime PM, clocks, DMA).
- U-Boot: `drivers/mmc/mtk-sd.c` (compact; explicitly supports **`.use_dma_mode = false` PIO fallback** when BootROM/IRQ state differs).
- FreeBSD review: Differential `D61960` (`mtk_msdc.c` — clean standalone BSD-style reference for PIO/FIFO handling).
- LK: `msdc.c` (already runs on target before XNU!).

### Minimal Register Map Needed (LK Already Initialized Card & Clocks)

| Offset | Register | Purpose in Minimal Driver |
|---:|---|---|
| `0x00` | `MSDC_CFG` | Set `MSDC_CFG_PIO` (`BIT(3)`) for PIO mode; clear for DMA mode |
| `0x04` | `MSDC_IOCON` | I/O config (leave LK values in Stage 1) |
| `0x08` | `MSDC_PS` | Pad status (debug / busy checks) |
| `0x0C` | `MSDC_INT` | Poll & W1C interrupt status (`CMD_READY`, `CMDRESP_CRCERR`, `CMDRESP_TMO`, `DATA_XFER_COMPL`, `DATA_CRCERR`, `DATA_TMO`) |
| `0x10` | `MSDC_INTEN` | Mask all IRQs in polling mode |
| `0x14` | `MSDC_FIFOCS` | `RXCNT` (`[7:0]`) & `TXCNT` (`[23:16]`) byte counts for PIO FIFO draining/filling |
| `0x18` | `MSDC_TXDATA` | 32-bit / 8-bit TX FIFO port (PIO writes) |
| `0x1C` | `MSDC_RXDATA` | 32-bit / 8-bit RX FIFO port (PIO reads) |
| `0x30` | `SDC_CFG` | Bus width (8-bit) & clock div — keep LK's setting in Stage 1 |
| `0x34` | `SDC_CMD` | Command index, response type, RW, block/multi-block flags; writing triggers command |
| `0x38` | `SDC_ARG` | 32-bit command argument (sector LBA for HC eMMC) |
| `0x3C` | `SDC_STS` | `SDCBUSY` / `CMDBUSY` polling |
| `0x40..0x4C` | `SDC_RESP0..3` | Command response registers |
| `0x50` | `SDC_BLK_NUM` | Block count for current transfer |
| `0x8C` | `DMA_SA_H4BIT` | *(Stage 2 DMA)* Upper 4 address bits (36-bit PA) |
| `0x90` | `MSDC_DMA_SA` | *(Stage 2 DMA)* Physical address of GPD/BD list (or basic buffer) |
| `0x98` | `MSDC_DMA_CTRL` | *(Stage 2 DMA)* `START` / `STOP` / burst / mode |
| `0x9C` | `MSDC_DMA_CFG` | *(Stage 2 DMA)* `MSDC_DMA_CFG_STS` active/busy poll before stop/reset |
| `0xA8` | `MSDC_DMA_LEN` | *(Stage 2 DMA)* Transfer length |
| `0xB0`/`0xB4` | `MSDC_PATCH_BIT` / `1` | Preserve LK values (do **not** clobber unless resetting) |

### Why Stage 1 PIO Is Dramatically Simpler
Because LK has already done `CMD0 → CMD1 → CMD2 → CMD3 → CMD7 → CMD6 (8-bit, HS200/HS400)`, power rails, pinmux, clocks, and pad tuning:
- **Zero** regulator / PMIC / clock / pinctrl code.
- **Zero** HS200/HS400 tuning (`CMD21` / delay-line sweep).
- **Zero** interrupt routing (poll `MSDC_INT` and `MSDC_FIFOCS` with mutex serialization).
- Just implement: `msdc_send_cmd()`, `msdc_pio_read()` / `msdc_pio_write()` (`MSDC_RXDATA`/`MSDC_TXDATA`), `CMD17/18/24/25` (+ `CMD12` stop for multi-block, `CMD13` wait-for-tran-state).

### Key `MT6797`/`MT6757CD` Pitfalls to Watch
1. **HS400 / CQE handoff state:** If LK leaves eMMC in HS400 enhanced-strobe or Command Queuing (CQE/CMDQ), simple `CMD17/18` works **only** if CQE is disabled (and HS400 timing remains valid without changing `MSDC_PATCH_BIT`/clock!). If reads CRC-error, issue `CMD6` in early init to drop back to HS/50 MHz or HS200 (safe fallback).
2. **PIO throughput:** Sufficient for kernel selftests, GPT dump, ramdisk/small roots, and debugging — **too slow** for multi-GB iOS userland cold boot / heavy paging. Plan Stage 2 GPD/BD DMA early.
3. **MediaTek GPD checksum quirk (Stage 2 DMA):** In `mtk-sd.c`, the hardware validates a checksum across GPD/BD descriptors (`msdc_dma_calcs`). Even for a single-segment transfer, **allocate at least 2 GPDs** with `gpd[0].next` pointing to `gpd[1]` and valid checksums — a single GPD triggers a GPD checksum error interrupt. Also avoid writing undocumented offsets near the DMA register block.
4. **D-cache coherency (Stage 2 DMA):** Clean/invalidate DMA buffers via `FlushPoC_DcacheRegion()`, map descriptors uncached (same pattern as `hakios.ufshc.c`).

---

## 4. MediaTek `UFSHCI` (`mtk_ufs.c`, `MT6799`) vs Standard JEDEC UFSHCI (`vayu` / `SDM845`)

### How Closely Does `ufs-mediatek.c` Match `hakios.ufshc.c`?

**Very closely on the I/O data path; divergent only on init/power/crypto.**

In Linux `drivers/ufs/host/ufs-mediatek.c` (formerly `drivers/scsi/ufs/ufs-mediatek.c`), MediaTek hooks `ufs_hba_variant_ops` for:
- `ufs_mtk_init` — host caps, clocks, regulators (`VA09`), clock gating.
- `ufs_mtk_hce_enable_notify` — reset/power/clock sequencing around `HCE`.
- `ufs_mtk_link_startup_notify` — UniPro / M-PHY setup before/after link startup.
- `ufs_mtk_pwr_change_notify` — Gear/HS/PWM/Hibern8 transitions (`PRE_CHANGE` / `POST_CHANGE`).
- Vendor register offsets (`REG_UFS_REFCLK_CTRL`, `REG_UFS_MPHYCTRL`, `REG_UFS_EXTREG`) and ARM SMCCC SiP calls (`MTK_SIP_UFS_CONTROL`: `VA09_PWR_CTRL`, `DEVICE_RESET`, `CRYPTO_CTRL`, `REF_CLK_NOTIFICATION`).

**Crucial insight:** None of those vendor hooks sit in the **SCSI command submission / completion loop**! Once LK has already brought up the `MT6799` UFS 2.1 link (`HCE = 1`, `HCS.DP = 1`, `HCS.UTRLRDY = 1`), the transfer request path is standard **JEDEC UFSHCI (JESD223)**:
- `CAP (0x00)`, `VER (0x08)`, `IS (0x20)`, `IE (0x24)`, `HCS (0x30)`, `HCE (0x34)`
- `UTRLBA (0x50)`, `UTRLBAU (0x54)`, `UTRLDBR (0x58)`, `UTRLCLR (0x5C)`, `UTRLRSR (0x60)`, `UTRLCNR (0x64)`
- Standard 32-byte UTRD, UCD (UPIU Command / Response / PRDT), and SCSI `READ(10)/READ(16)/WRITE(10)/WRITE(16)/TEST UNIT READY` UPIUs — identical to [hakios.ufshc.c](file:///home/vlad/brawl2/wt-vayu-dev/drivers/storage/hakios.ufshc.c)!

### `MT6799`-Specific Risks to Check First
1. **Unverified MMIO base / window size / IRQ:** `MT6799` has minimal mainline Linux DTS coverage. While `0x11270000` (size `0x2300`) is used on multiple MediaTek platforms (`MT8195`, etc.), you **must** extract the real `ufshci` node from the Meizu PRO 7 Plus stock `boot.img` DTB (and confirm `UFSHC_VER` / `CAP` on first read).
2. **Inline Crypto (ICE/FDE) & Auto-Hibern8:** Confirm LK didn't leave inline crypto enabled on the host controller (or keep `CC = 0` in UTRD dw0 for unencrypted partitions; `MTK_SIP_UFS_CONTROL` / `UFS_MTK_SIP_CRYPTO_CTRL` exists in TF-A if needed). Watch `AHIT (0x18)` / `HCS.DP`: if auto-hibern8 or clock-gating drops the link idle, polling `HCS.DP` or disabling `AHIT` before ringing `UTRLDBR` may be required.
3. **No resident UEFI on MT6799:** Remove `hakios.ufshc.c`'s `switch_in`/`switch_out`/`hc_take_back` coexistence logic and allocate UTRL/UCD in XNU-owned physically contiguous memory directly — this actually **removes ~250–300 LOC** of complexity compared to `hakios.ufshc.c`.
4. **Device flashing lock:** Meizu `MT6799` enforces SLA/DA authentication for SP Flash Tool; raw low-level recovery is harder than Qualcomm EDL (`SDM845`).

---

## 5. Meizu 16th (`SDM845`, `M1882`) — `sdm845_ufs.c` Feasibility

- **Hardware match:** `qcom,sdm845-ufshc` at **`0x01d84000`** (`size 0x2500`, `GIC_SPI 265`), `UFSHCI 2.1`, 4096 B multi-LUN — exact same base address and register family as `vayu` (`SM8150` `0x1d84000`).
- **Two viable paths:**
  1. **Mailbox path (fastest if EDK2 works):** `edk2-porting/edk2-sdm845` already has `--device m1882` (note: UFS is marked `"u"` in `devices.json` — test `UFSDxe` first!). If `UFSDxe` reads blocks cleanly, reuse **`vayu_ufs.c` verbatim** (~0–50 LOC config change).
  2. **Native UFSHCI path (`sdm845_ufs.c`):** Directly adapt [hakios.ufshc.c](file:///home/vlad/brawl2/wt-vayu-dev/drivers/storage/hakios.ufshc.c) (same `UFSHC_PHYS = 0x1d84000ULL`, same UTRD/UCD/PRDT, add `WRITE(10)/WRITE(16)` if persistent `/var` is needed, drop UEFI list-swap if LK/ABL exits without resident `UFSDxe`, add ~200 LOC GPT parser).

---

## 6. LOC & Bringup Time Comparison

Estimates assume a working XNU early boot with serial/framebuffer logging and a clean block/char registration template adapted from `vayu_ufs.c`.

| Driver / Target | Core Engine LOC | Write + DMA/Perf Delta | GPT + bdev/devfs Glue | **Total LOC** | Stage 1 (RO Boot/Selftest) | Stage 2 (Fast RW Daily) | Primary Risk |
|---|---:|---:|---:|---:|---:|---:|---|
| **`sdm845_ufs` via `edk2` mailbox** (Meizu 16th) | 0 (reuse `vayu_ufs.c`) | 0 (uses `UFSDxe`) | 0–50 (loader port) | **~50 delta** *(1,391 reused)* | **1–2 days** | **3–5 days** *(if EDK2 UFS works)* | `m1882` UFS status is `"u"` in `edk2-sdm845` |
| **`sdm845_ufs.c` native** (Meizu 16th) | ~750–900 (adapted from `hakios.ufshc.c`) | +~150–200 (`WRITE(10)/(16)`) | ~400–500 (GPT + bdev/cdev) | **~1,300–1,600** *(net new: ~350–500)* | **2–4 days** | **5–8 days** | Minimal (same `0x1d84000` controller as `vayu`) |
| **`mtk_msdc.c`** (MX6 `MT6797`, PRO 7 `MT6757CD`) | ~350–500 (PIO-only, LK-initialized) | +~250–350 (GPD/BD DMA + chksum) | ~400–500 (GPT + bdev/cdev) | **~1,000–1,350** *(Stage 1: ~750–1,000)* | **2–4 days** | **6–10 days** | HS400/CQE left active by LK; GPD 2-desc checksum quirk |
| **`mtk_ufs.c`** (PRO 7 Plus `MT6799`) | ~750–950 (adapted from `hakios.ufshc.c`) | +~150–250 (`WRITE`, `AHIT`/clock guard) | ~400–500 (GPT + bdev/cdev) | **~1,300–1,700** *(net new: ~400–650)* | **3–6 days** | **7–14 days** | Unverified `MT6799` MMIO base/IRQ; ICE/auto-hibern8; SLA/DA lock |

---

## 7. Concrete Verification Checklist (Before Writing Code)

1. **Meizu 16th (`M1882`):** Boot `edk2-sdm845` (`--device m1882`) and check if `UFSDxe` enumerates LUNs and reads GPT; also dump `rawprogram0.xml` or `0x1d84000` `VER`/`CAP`/`HCS`/`UTRLBA` registers.
2. **MX6 (`MT6797`) / PRO 7 Standard (`MT6757CD`):** Extract stock DTB (`msdc0` `reg`, `interrupts`), scatter file (`MT6797_`/`MT6757_Android_scatter.txt`), and dump `MSDC_CFG`, `SDC_CFG`, `MSDC_PATCH_BIT0/1`, `EMMC_IOCON`, plus `EXT_CSD` timing byte right after LK handoff (to see if HS400/CQE is enabled).
3. **PRO 7 Plus (`MT6799`):** Extract stock `boot.img` DTB to lock down exact `ufshci` MMIO base, window size, IRQ, and confirm whether LK leaves `HCS.DP = 1`, `AHIT = 0`, and inline crypto disabled.

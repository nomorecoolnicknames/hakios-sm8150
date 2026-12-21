# Task MZ06 — MediaTek `MSDC0` (`0x11230000`) eMMC 5.1 Driver Report (Meizu PRO 7 & MX6)

## 1. Deliverables (`/home/vlad/brawl2/meizu-ios-work/mz06_emmc_msdc/`)

| File | Role |
| --- | --- |
| `mtk_meizu_msdc_logic.h` | Pure freestanding C11 (`-DKERNEL` + host `-Wpedantic -Werror`) MSDC0 PIO + GPD/BD DMA + 512B GPT CRC32 parser + Android critical-partition write-protection denylist + `meizu_emmc_ramcow` volatile DRAM overlay. |
| `mtk_meizu_emmc.c` | XNU-8796 (`bsd/dev/`) block & raw char driver (`/dev/emmc0`, `/dev/remmc0`, `meizu_emmc_root`, `meizu_emmc_devfs`, `sysctl kern.meizu.emmc`) adapted from upstream `redwood_emmc.c` + `vayu_ufs_ramcow.h`. |
| `test_mz06_emmc.c` | Host C11 ASan+UBSan test suite with simulated MSDC0 FIFO/register bank, GPD/BD DMA hardware walker, fault injector, and synthetic 512B GPT + APFS image. |
| `REPORT.md` | Hardware register audit (`MT6768` vs `MT6757CD` vs `MT6797`) and verification record. |

---

## 2. Stock DTB Truth (`msdc0@11230000`)

| Property | Meizu PRO 7 (`MT6757CD`) | Meizu MX6 (`MT6797`) | Upstream X6826B (`MT6768`) |
| --- | --- | --- | --- |
| Source | `pro7s-stock-boot-dtb.dts:27-49` | `mx6-stock-boot-dtb.dts:32-52` | `wt-upstream-main` (`remotes/upstream/mtk:xnu/files/bsd/dev/redwood_emmc.c:38`) |
| Compatible | `"mediatek,mt6757-mmc"` | `"mediatek,mt6797-mmc"` | MediaTek MSDC0 |
| MMIO `reg` | `<0x11230000 0x10000>` | `<0x11230000 0x10000>` | `0x11230000` (mapped `0x1000`) |
| Interrupt | `<0x00 0x4f 0x08>` (SPI 79 = GIC IRQ 111, active-low level) | `<0x00 0x4f 0x08>` (SPI 79 = GIC IRQ 111, active-low level) | Polled (no IRQ required) |
| Clock | `infracfg_ao` cell `0x1f` (`MSDC0-CLOCK`), `clk_src=[01]` | `infracfg_ao` cell `0x21` (`msdc0-clock`), `clk_src=[01]` | Left active by LK |
| Bus & Modes | 8-bit, 200 MHz (`0xbebc200`), DDR / HS200 / HS400, `cap-mmc-hw-reset`, `bootable` | 8-bit, 200 MHz (`0xbebc200`), DDR / HS200 / HS400, `bootable` | Left in transfer state by LK |

---

## 3. Verified Register & Behavior Audit (`MT6768` vs `MT6757CD` vs `MT6797`)

Audited directly against `n8n` vendor kernels:
- **MT6757CD (PRO 7)**: `/srv/forge/android/pro7s-kernel-lts44/drivers/mmc/host/mediatek/mt6757/{msdc_reg.h,mtk_sd.h,sd.c}`
- **MT6797 (MX6)**: `/srv/forge/android/meizu_mx6_m95/kernel/m685/drivers/mmc/host/mediatek/mt6797/{msdc_reg.h,mt_sd.h,sd.c}`
- **MT6768 (Upstream HakiOS)**: `remotes/upstream/mtk:{xnu/files/bsd/dev/redwood_emmc.c,mtkloader/msdc.h}`

### 3.1 Identical Core Register Map (`0x00`..`0x60`, `0x70`..`0x224`)

All Stage-1 PIO and Stage-2 DMA registers share **100% identical offsets and bit layouts** across `MT6768`, `MT6757CD`, and `MT6797`:
- Common/PIO: `MSDC_CFG (0x00)`, `MSDC_IOCON (0x04)`, `MSDC_PS (0x08)`, `MSDC_INT (0x0c)`, `MSDC_INTEN (0x10)`, `MSDC_FIFOCS (0x14)`, `MSDC_TXDATA (0x18)`, `MSDC_RXDATA (0x1c)`.
  - FIFO size is `128` bytes (`32 x u32`) on both `MT6757CD` (`mtk_sd.h:103`) and `MT6797` (`mt_sd.h:108`); `RXCNT = bits[7:0]`, `TXCNT = bits[23:16]`, `CLR = bit 31`.
- SDC Command/Status: `SDC_CFG (0x30)`, `SDC_CMD (0x34)`, `SDC_ARG (0x38)`, `SDC_STS (0x3c)`, `SDC_RESP0..3 (0x40..0x4c)`, `SDC_BLK_NUM (0x50)`, `SDC_DCRC_STS (0x60)`.
- DMA Engine: `MSDC_DMA_SA_HIGH (0x8c)`, `MSDC_DMA_SA (0x90)`, `MSDC_DMA_CA (0x94)`, `MSDC_DMA_CTRL (0x98)`, `MSDC_DMA_CFG (0x9c)`, `MSDC_DMA_LEN (0xa8)`.
- Patch/Tune/eMMC5: `MSDC_PATCH_BIT0..2 (0xb0..0xb8)`, `MSDC_PAD_TUNE0..1 (0xf0..0xf4)`, `MSDC_VERSION (0x114)`, `EMMC51_CFG0 (0x204)`, `EMMC50_CFG0..4 (0x208..0x224)`.

### 3.2 Documented SoC Deltas & Quirks

| # | Area | `MT6768` (Upstream HakiOS) | `MT6757CD` (PRO 7) | `MT6797` (MX6) | Driver Handling |
| --- | --- | --- | --- | --- | --- |
| 1 | `0x64` (`SDC_CMD_STS`) | Unused | Present (`msdc_reg.h:41,421-426`) | **Absent** (`msdc_reg.h:51-52` skips `0x60 -> 0x70`) | Not accessed in common PIO/DMA paths. |
| 2 | `0x228` | Unused | `SDC_FIFO_CFG` (`msdc_reg.h:89,721-726`, adds bits `[27:16]`) | `EMMC50_BLOCK_LENGTH` (`msdc_reg.h:99,624`, bits `[8:0]` only) | Preserved from LK (zero-reinit). |
| 3 | `0x234..0x264`, `0x500..0x514` | Unused | eMMC 5.1 HW CMDQ (`msdc_reg.h:115-133`) | **Absent** | Not used; standard CMD17/18/24/25/12 only. |
| 4 | `MSDC_CFG[31:28]` | Only RMWs bit 3 (`PIO`) | Adds `DVFS_HW(28)`, `BW_SEL(29)`, `RE_TRIG(31)` (`msdc_reg.h:292-295`) | Only `DVFS_EN(30)` (`msdc_reg.h:211`) | Strict RMW of `MSDC_CFG_PIO (1u << 3)` only; never clobber clock/HS400/DVFS bits. |
| 5 | `SDC_CFG[14:2]` & `SDC_STS[30:17]` | Unused | Adds `SDC_CFG_WRDTOC[14:2]` (`msdc_reg.h:385`), `SDC_STS` timeout/DVFS fields (`msdc_reg.h:409-411`) | Absent | Zero-reinit preserves LK's `SDC_CFG`; only poll `SDC_STS[1:0]` (`SDCBUSY \| CMDBUSY`). |
| 6 | **`SDC_CMD[9:7]` (`RSP_R1B`)** | Used `6u << 7` (`redwood_emmc.c:64`, `msdc.h:54` — R6 in MTK table; worked for RO CMD12 only because `wait_idle()` followed) | **`7u << 7`** (`sd.c:138`, `msdc_rsp[RESP_R1B] = 7`) | **`7u << 7`** (`sd.c:233`, `msdc_rsp[RESP_R1B] = 7`) | Fixed to **`7u << 7`** (`MTK_MSDC_CMD_RSP_R1B`) so hardware natively monitors DAT0 busy on `CMD12`! |
| 7 | **36-bit DMA PA (`0x8C` `DMA_SA_HIGH` + `ptrh4`/`nexth4`)** | PIO only | **36-bit active** (`sd.c:155, 2950-2952, 3029-3031, 5258, 5265, 5273` write `DMA_SA_HIGH` & `ptrh4/nexth4`; `PB2_SUPPORT64G` at `sd.c:1031-1034`) | **32-bit only in vendor `sd.c`** (`sd.c:250, 2747, 2825, 5250-5261` truncate to `(u32)` and never program `DMA_SA_HIGH` or `ptrh4/nexth4`, despite register existing at `0x8C`) | `mtk_msdc_dma_pa_valid()` enforces `< 4 GiB` (32-bit) on `MT6797` and `< 64 GiB` (36-bit) on `MT6757CD`/`MT6768`, returning `MTK_MSDC_ERR_PA_RANGE` + falling back to PIO if exceeded. |
| 8 | **2-GPD Linked List & 16B Checksum** | PIO only | `MAX_GPD_NUM = 2` (`mtk_sd.h:85`, `sd.c:5256-5266`); 28B `gpd_t` + 16B `bd_t` (24-bit `buflen`); 16-byte checksum `0xFF - (u8)sum(b[0..15])` (`sd.c:2916-2923, 2977, 3009`), `CS12B=0`, `DECSEN=1` | Identical (`mt_sd.h:70, 297-325`, `sd.c:2712-2719, 2773, 2807, 5249-5256`) | Explicit `uint32_t` wire structs (`_Static_assert` 28B/16B), mandatory null `gpds[1]` (`HWO=0`), 16B checksum with `CS12B=0, DECSEN=1`. |

---

## 4. Safety Architecture & Boot-Arg Contract

- **Default Hardware Read-Only**: `ctrl.write_enabled = false` by default (`meizu_emmc_rw=0`, `meizu_emmc_ro=1`). Both `mtk_msdc_pio_write_blocks()` and `mtk_msdc_dma_xfer_blocks(..., is_write=true)` hard-reject writes with `MTK_MSDC_ERR_RO` when disabled.
- **Day-1 Volatile RAM-COW Overlay (`meizu_emmc_ramcow`)**: Adapted from `vayu_ufs_ramcow.h` (16 KiB COW pages, coalesced clean-page reads, atomic multi-page allocation/rollback on `NOSPC`/`NOMEM`, zero hardware write callback). Allows mounting an iOS APFS image from `xnusys` or `userdata` while redirecting all writes to DRAM (`meizu_emmc_cow_mb=64` default).
- **Guarded Hardware Write Opt-In**: Requires explicit `meizu_emmc_rw=1` (and NOT `meizu_emmc_ro=1`, which always wins) **AND** passing `mtk_gpt_check_write_allowed()` on every write:
  1. Rejects MBR (LBA 0), primary GPT (`< first_usable_lba`), and backup GPT (`> last_usable_lba`).
  2. Rejects any target partition on the hardcoded critical denylist (case-insensitive + `_a`/`_b` slot suffix stripping): `preloader`, `pgpt`, `sgpt`, `lk`, `lk2`, `seccfg`, `sec1`, `boot`, `recovery`, `tee1`, `tee2`, `nvram`, `nvdata`, `nvcfg`, `proinfo`, `protect1`, `protect2`, `efuse`, `frp`, `persist`, `vbmeta`, `dtbo`, `md1img`, `md1dsp`, `md1arm7`, `md3img`, `scp1`, `scp2`, `spmfw`, `mcupmfw`, `para`, `misc`.
  3. Enforces strict bounds `[first_lba, last_lba]` inside the target partition.
  4. Scans every protected partition in the parsed GPT to block overlapping/malformed partition-table attacks.

---

## 5. Verification Results

All builds and tests executed cleanly on `build` VM (`/tmp/mz06_verify`, zero live trees mutated, zero phone contact):

| Verification Target | Command / Flags | Result |
| --- | --- | --- |
| Host GCC 11.4 ASan+UBSan | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 test_mz06_emmc.c` | **7/7 PASS (0 failed, 0 warnings, 0 ASan/UBSan findings)** |
| Host Clang 14.0 ASan+UBSan | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1 test_mz06_emmc.c` | **7/7 PASS (0 failed, 0 warnings, 0 ASan/UBSan findings)** |
| AArch64 Freestanding `-DKERNEL` Header | `aarch64-linux-gnu-gcc -std=c11 -DKERNEL -ffreestanding -Wall -Wextra -Wpedantic -Werror -O2 -c` | **PASS** (`ELF 64-bit LSB relocatable, ARM aarch64`) |
| XNU-8796 ARM64 Kernel Driver Cross-Compile | `clang-18 -target arm64-apple-ios16.0 -std=gnu11 -Os -Wall -Wextra -Werror -DKERNEL -mkernel ... -c mtk_meizu_emmc.c` against XNU-8796 headers | **PASS** (`Mach-O 64-bit arm64 object`, 33,520 B; exports `_meizu_emmc_root`, `_meizu_emmc_devfs`, `_sysctl__kern_meizu_emmc`; 0 warnings/errors) |

### Test Coverage Breakdown (`test_mz06_emmc.c`, 7/7 Passed)
1. `test_pio_single_and_multi_read` — `CMD17`, `CMD18` + `CMD12` (`RSP_R1B = 7 << 7`) across 64 FIFO refills, `SDC_STS` busy wait, coalesced `CMDRDY | XFER_COMPL`, and verification that LK's `MSDC_CFG`/`SDC_CFG` bits are untouched.
2. `test_pio_crc_and_timeout_recovery` — mid-transfer `INT_DATCRCERR` and `INT_DATTMO` fault injection recovered via `CMD12` + FIFO clear + single retry; persistent CRC failure cleanly propagates `MTK_MSDC_ERR_CRC`.
3. `test_pio_write_gating` — verifies `CMD24`/`CMD25` refused by default (`MTK_MSDC_ERR_RO`, 0 hardware write cmds, flash untouched) and byte-exact write+readback when explicitly unlocked.
4. `test_dma_gpd_bd_checksum_and_pa_caps` — 2-GPD null terminator, 16B checksum math (`sum(b[0..15]) & 0xff == 0xff`, `CS12B=0`, `DECSEN=1`), 36-bit PA `> 4 GiB` (`DMA_SA_HIGH`, `ptrh4`, `nexth4`) on `MT6757CD`, strict `< 4 GiB` rejection on `MT6797`, `< 64 GiB` rejection on `MT6757CD`, simulated DMA execution, and hardware `GPDCSERR` detection on tampered checksum.
5. `test_gpt_parse_and_corruption_checks` — full PMBR (`0x55AA` + `0xEE`), GPT header CRC32, entry array CRC32, UTF-16LE lookup (`xnusys`, `userdata`, `system`), APFS `NXSB` container measurement, and rejection of corrupted header/entries/PMBR.
6. `test_critical_partition_denylist_enforcement` — 100% rejection (`MTK_MSDC_ERR_PROTECTED`) for all 16 critical partitions (`preloader`, `lk`, `lk2`, `seccfg`, `boot`, `recovery`, `tee1`, `tee2`, `nvram`, `nvdata`, `proinfo`, `protect1`, `protect2`, `efuse`, `boot_a`, `lk_b`), case/slot variants, MBR/GPT LBAs, out-of-bounds LBAs, and adversarial overlapping-GPT entries even when `rw=1`.
7. `test_ramcow_overlay_and_budget` — clean-page read coalescing, unaligned cross-page read-after-write overlay, atomic `MTK_MSDC_ERR_NOSPC` budget enforcement without corrupting state, and **0 hardware writes** to simulated eMMC flash.

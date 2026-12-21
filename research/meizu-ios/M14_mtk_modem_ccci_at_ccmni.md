# M14 — MediaTek Cellular Modem (`CCCI` / `CLDMA` / `AT` / `CCMNI`) vs Qualcomm QMI Feasibility

**Scope:** Cellular LTE data, voice calls, and SMS bringup feasibility on XNU/HakiOS for:
- **MT6797** (Helio X20/X25/X27 — **Meizu MX6**, `m685` / `m95`)
- **MT6757CD** (Helio P25 — **Meizu PRO 7 Standard**)
- **MT6799** (Helio X30 — **Meizu PRO 7 Plus**)

**Method:** Read-only web/GitHub research plus direct line-count/section comparison against the existing Qualcomm modem implementation in this workspace ([hakios.mpss.c](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/hakios.mpss.c), [hakios.qmi.c](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/hakios.qmi.c), [hakios.ipa.c](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/hakios.ipa.c), [hakios.cell.c](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/hakios.cell.c), [hakios.nas.c](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/hakios.nas.c)) and the MX6 report ([M5-mx6-mt6797.md](file:///home/vlad/brawl2/reports/mt6755/M5-mx6-mt6797.md)).

---

## Executive Verdict

**Yes — for LTE data + SMS + CSFB voice *control plane* and data path, MediaTek `CLDMA` + `AT` + `CCMNI` is substantially simpler than Qualcomm `PAS` + `SMP2P` + `GLINK` + `QRTR` + `pd-mapper` + `TFTP` + `QMI` + `IPA v4/GSI`.**

However, **the "just open `ttyC0` and type `ATD`" myth is false.** MediaTek's integrated `MD1` modem still has **four major catches** that dominate real bringup cost on XNU:

1. **`ccci_fsd` (remote NVRAM/filesystem RPC) is mandatory** — without answering `FS_CCCI_OP_OPEN` (`0x1001`) / `SEEK` / `READ` / `WRITE` / `CLOSE` over `CCCI_FS_RX/TX` (`14/15`) backed by `nvdata`, `nvcfg`, `protect_f`, and `protect_s`, stock commercial `MD1` firmware stalls, loses RF calibration/IMEI, or resets.
2. **Closed-source, out-of-tree `eccci` / `cldma` kernel contract** — unlike MediaTek's modern PCIe 5G `mtk-t7xx` driver in mainline Linux (`drivers/net/wwan/t7xx`), **MT6797/MT6757CD/MT6799 have zero mainline modem support**. Every SoC generation differs in `MD1` register bases, `INFRA_AO` power/reset sequences, `EMI-MPU` SMC/SiP calls, and `md1img` boot contracts (and LK often participates in loading `md1img` and locking EMI-MPU).
3. **Voice audio is NOT on `ttyC0`** — call control (`ATD`/`ATH`/`ATA`) is trivial, but call audio requires routing PCM between `MD1` and the SoC **AFE** (`MD_PCM` / `PCM1` / `PCM2` / `DAI` interconnect matrix) **plus** MediaTek's `ccci_aud` speech control handshake (`SpeechMessengerECCCI` / `SpeechDriverNormal` messages).
4. **VoLTE / IMS is NOT plain `ATD`** — on carriers without 2G/3G CSFB, LTE voice (and often SMS-over-IMS) requires an AP-side IMS/SIP/RTP stack (`volte_imcb`/`volte_ua`/`volte_stack` equivalent) on a dedicated IMS `ccmni` PDN using MediaTek extended `AT+E...` commands, which is comparable in difficulty on either Qualcomm or MediaTek.

**Estimated kernel driver footprint for MTK minimal bringup (boot + HS1/HS2/HS3 + `ccci_fsd` + `ccci_rpc` stub + AT control + 1× `ccmni0` raw IP + basic `MD_WDT` handling):**
- **~1,500–2,800 LOC** of C in XNU (excluding voice audio/AFE and VoLTE/IMS), vs. **8,781 LOC** already written in `hackios-xnu-kernel-vayu/drivers/modem/` for Qualcomm (not yet including UIM/WMS/VOICE/IMS).
- That is roughly a **3×–5× simpler transport + control stack**, *provided* you already have the exact vendor `eccci` source and device DTS for the target phone.

---

## 1. Existing Open-Source Reference Landscape (`eccci`, `cldma`, `ccmni`, Linux/oFono/MM)

### 1.1 Out-of-tree Android BSP (`drivers/misc/mediatek/eccci/`)
All three SoCs rely on MediaTek's proprietary **Enhanced CCCI (ECCCI)** framework inside legacy Android vendor kernels (typically Linux 3.18 / 4.4 / 4.9):
- **Core & lifecycle:** `drivers/misc/mediatek/eccci/` (`ccci_core.c`, `ccci_md_main.c`, `modem_cldma.c`, `hif/ccci_hif_cldma.c`, platform folders like `mt6797/`).
- **Network device:** `drivers/misc/mediatek/ccmni/ccmni.c` (or `ccmni_net.c`).
- **Meizu MX6 (MT6797) official/community kernel trees confirmed:**
  - Official Meizu repo: `meizuosc/m685` (GitHub)
  - Community mirror: `mirsys/mt6797` (GitHub)
  - Active LineageOS 20 / A13 MX6 3.18.22 trees cited in [M5-mx6-mt6797.md](file:///home/vlad/brawl2/reports/mt6755/M5-mx6-mt6797.md#L11-L15): `ReMeizu/android_kernel_meizu_mt6797` (`mx6-3.18-a13` / `mx6-k41`) and `nomorecoolnicknames/android_kernel_meizu_m95` (`lineage-20.0`).
- **Other relevant public references:**
  - `deadman96385/android_kernel_zte_mt6761` (`drivers/misc/mediatek/eccci/hif/ccci_hif_cldma.c`) — clean modern `eccci` HIF CLDMA reference.
  - `Comsecuris/mtk-baseband-sanctuary` — legacy `eccci`/`dual_ccci` code plus `md1img` extraction/analysis tools.
  - `cyrozap/mediatek-lte-baseband-re` — notes on CCCI/CLDMA AP↔BP transport and MTK LTE baseband architecture.
  - `nccgroup` / `ghidra-mtk-loader` & `taszk.io` MTK baseband write-ups — `md1img` container structure and `ccci_rpc` / `ccci_fsd` architecture.

> **Not confirmed in this research:** exact public GitHub kernel source URLs for **Meizu PRO 7 Standard (MT6757CD)** or **PRO 7 Plus (MT6799)**, and exact per-SoC CLDMA MMIO base addresses (must be pulled from each phone's stock DTS / `boot.img` / kernel tree; see §5).

### 1.2 Mainline Linux (`mtk-t7xx`) vs. Legacy `eccci`
Do **not** confuse upstream `CONFIG_MTK_T7XX` (`drivers/net/wwan/t7xx`, Linux 5.19+/6.x) with these phones:

| Aspect | Mainline `mtk-t7xx` | MT6797 / MT6757CD / MT6799 `eccci` |
|---|---|---|
| Target hardware | Standalone PCIe 5G M.2 modems (T700/T800, e.g., Fibocom FM350-GL) | Integrated on-SoC 4G LTE `MD1` baseband |
| Bus | PCIe | Internal SoC shared memory + MMIO (`CLDMA`, `CCIF`/`PCCIF`, `INFRA_AO`) |
| Mainline Linux status | Upstream (`drivers/net/wwan/t7xx`) | **Never mainlined** (out-of-tree BSP only) |
| Reuse value for XNU | Good **conceptual/struct** reference for `ccci_header` & CLDMA concepts (`t7xx_hif_cldma.h`, `t7xx_port_proxy.h`) | Actual register maps, boot handshake, EMI-MPU, and `ccci_fsd` protocol must come from each SoC's BSP `eccci` |

### 1.3 `postmarketOS` / `Sailfish OS` / `oFono` / `ModemManager`
- **Planet Computers Gemini PDA (MT6797)** is the closest public non-Android reference: Debian/Sailfish/Kali builds work by **reusing the stock Android 3.18 kernel + `eccci` + Android userspace blobs (Halium/libhybris)**. In pure mainline efforts (`gemini-pda-mainline`), the internal modem remains non-functional because `eccci`, SPM/power domains, and modem init blobs have no mainline replacement.
- **oFono (`rilmodem/ofono`, `plugins/mtk.c`):** MTK support in oFono primarily talks to **Android `rild` / Binder** (`ofono-binder-plugin-ext-mtk`), **not** directly to `/dev/ttyC0`! Generic AT (`drivers/atmodem/gprs.c`) uses `AT+CGDCONT` / `AT+CGACT`, but real MediaTek Android modems rely heavily on extended `AT+E...` commands (`AT+EGDCONT`, `AT+EGACT`, `AT+EGTYPE`, `AT+ECSQ`, `AT+ESIMS`).
- **ModemManager:** No native `eccci`/`ccci_fsd` plugin; it only speaks standard AT if the kernel + daemon stack (`ccci_mdinit` + `ccci_fsd` + `ccci_rpcd`) has already booted `MD1` and exposed `/dev/ttyC0` (plus a network interface like `ccmni0`).

### 1.4 SoC-Specific Notes: MT6797 vs. MT6757CD vs. MT6799

| Property | MT6797 (MX6 / Helio X20) | MT6757CD (PRO 7 Std / Helio P25) | MT6799 (PRO 7 Plus / Helio X30) |
|---|---|---|---|
| Era / Kernel | 2016, stock 3.18.22 | 2017, stock 3.18/4.4 | 2017, stock 4.4 |
| Modem generation | MTK Gen91/Gen92 family (exact ID per fw) | MTK Gen91/Gen92 family (Cortex-R4 / DSP) | Newer Gen92/Gen93 era (exact ID per fw) |
| Embedded MCU refs | Public briefs mention MIPS interAptiv MCU subsystems | Public briefs mention ARM Cortex-R4 | Public briefs mention MIPS interAptiv MCU subsystems |
| Driver subsystem | `eccci` + `CLDMA` + `CCIF/PCCIF` | `eccci` + `CLDMA` + `CCIF/PCCIF` | `eccci` + `CLDMA` (verify vs. `DPMAIF` in 4.4 tree) |
| Public Meizu kernel | **Confirmed** (`meizuosc/m685`, `ReMeizu/android_kernel_meizu_mt6797`) | **Not confirmed** (check vendor releases) | **Not confirmed** (check vendor releases) |
| Proven modem on device | **Confirmed** on LOS20/A13 3.18.22: SIM, `ccmni0`, IMS SMS, VoLTE ([M5-mx6-mt6797.md](file:///home/vlad/brawl2/reports/mt6755/M5-mx6-mt6797.md#L26)) | Unknown in local reports | Unknown in local reports |

> **Important verification item for MT6799:** MediaTek introduced `DPMAIF` (Data Path Modem Application Interface) in later Gen93+ modems alongside `CCCI`. Verify in the actual MT6799 stock kernel/DTS whether `MD1` data path uses pure `CLDMA` or `CLDMA` + `DPMAIF`.

---

## 2. How MediaTek `MD1` Actually Works (Architecture Deep Dive)

### 2.1 Firmware Container (`md1img`) & Memory Protection (`EMI-MPU`)
- **`md1img` partition** holds the primary modem (`MD1`) container image:
  - `md1rom` — main RTOS / 3GPP protocol stack binary
  - `md1dsp` — DSP firmware for L1/PHY & speech processing
  - `md1arm7` — auxiliary co-processor blob (on older/certain MTK layouts)
  - `cert1md` / `cert2` — MediaTek Secure Boot certificates/signatures & headers (`md1_img_hdr`)
- **Loading & EMI-MPU:**
  - MediaTek's **EMI-MPU** (External Memory Interface Memory Protection Unit) enforces hardware DRAM access boundaries so AP OS cannot corrupt `MD1` code/data and vice-versa.
  - Depending on platform/LK version, **LK (Little Kernel)** often reads `md1img` from storage into reserved DRAM, checks signatures (`MTK_SEC_MODEM_AUTH`), configures `EMI-MPU`, and passes region info to the kernel via Device Tree (`/emimpu`, `/mddriver`, reserved memory). Post-boot MPU changes require TrustZone **SMC/SiP calls** (`MTK_SIP_...`).
  - **Key XNU implication:** Check what LK *already* leaves loaded/configured in DRAM before XNU boots! If LK already loads `md1img` and locks EMI-MPU, XNU may skip flash-loading/auth — **but** XNU must strictly reserve those exact DRAM regions in its memory map so it never touches protected memory (which causes an EMI-MPU violation / hard hang).

### 2.2 Boot & Handshake (`md_cd_power_on` → `md_cd_let_md_go` → `HS1/HS2/HS3`)
In `eccci` (`modem_cldma.c` / `ccci_md_main.c`):
1. Enable `MD1` power domain (MTCMOS / `INFRA_AO` bus clocks/protects) and release reset (`md_cd_power_on` → `md_cd_let_md_go`).
2. **HS1 (MD → AP):** Modem boots internal code and raises an interrupt via `CCIF`/`PCCIF` (`AP_RCHNUM`) / sends `MD_INIT_START_BOOT` (`0x0`, magic `MD_INIT_CHK_ID`) on `CCCI_CONTROL_RX` (`0`).
3. **HS2 (AP → MD):** AP writes runtime configuration (`struct modem_runtime`: `"CCIF"` magic, boot attributes, shared memory layout/offsets/sizes, feature flags) and replies on `CCCI_CONTROL_TX` (`1`).
4. **HS3 (Sync / Ready):** Control channels come up, modem begins querying **`ccci_fsd`** (NVRAM/calibration) and **`ccci_rpc`** (AP-owned hardware queries).
5. **Exception & Watchdog (`MD_WDT` / `MD_EX`):** If the modem hangs or asserts, `MD_WDT` IRQ fires on AP; `eccci` captures `MD_EX_TYPE` and shared-memory crash dumps and can reset `MD1`. (Note: exact heartbeat/keepalive behavior varies by firmware; monitor `MD_WDT` IRQ and `CCCI_CONTROL_RX`.)

### 2.3 CLDMA Hardware Transport & Packet Framing
- **Descriptors (`struct cldma_tgpd` / `struct cldma_rgpd`):**
  - Linked circular rings of General Purpose Descriptors (GPDs) in DMA-accessible memory.
  - Core fields used by `ccci_hif_cldma.c`:
    - `gpd_flags` (8-bit): includes **HWO** (Hardware Owner, bit 0; e.g., `0x1` / `0x81` with IOC/checksum flags). `1` = hardware owns, `0` = software owns.
    - `next_gpd_ptr` (32-bit physical address; upper bits for >32-bit DMA via `msb.msb_byte` extension byte on 64-bit SoCs).
    - Data buffer physical pointer + length.
  - Separate **TX (UL)** and **RX (DL)** queues (`CLDMA_TXQ_NUM`, `CLDMA_RXQ_NUM`), controlled via MMIO registers such as `CLDMA_AP_UL_START_ADDR`, `CLDMA_AP_SO_START_ADDR`, and L2 interrupt mask/status registers (e.g., `CLDMA_AP_L2TIMSR0`).
  - Network traffic (`CCMNI`) maps across dedicated TX rings (commonly 4 TX queues `0..3` via `net_tx_queue2ring`), keeping control/AT/FS channels isolated from bulk data starvation.
- **16-byte `ccci_header`** (prepended to every logical message/packet):
  ```c
  struct ccci_header {
      uint32_t packet_header;  // magic / control identifier
      uint32_t packet_len;     // payload length (incl. header conventions per version)
      uint32_t status;         // flags: bit31 AST, bits[30:16] SEQ, bits[15:0] CHN
      uint32_t ex_msg;         // reserved / extended message / error code
  };
  ```
  - Note: Exact `packet_len` / header-inclusion semantics should be double-checked against the specific `eccci` version in `meizuosc/m685` or `ReMeizu/android_kernel_meizu_mt6797`.

### 2.4 Logical CCCI Channels (Selected Standard IDs)
From MediaTek `mt_ccci_common.h`:

| Channel | ID | Direction | Purpose |
|---|---:|---|---|
| `CCCI_CONTROL_RX` / `TX` | `0` / `1` | MD→AP / AP→MD | Boot handshake (`HS1–HS3`), `MD_EX`, lifecycle |
| `CCCI_SYSTEM_RX` / `TX` | `2` / `3` | MD→AP / AP→MD | System / monitor messages |
| `CCCI_PCM_RX` / `TX` | `4` / `5` | MD→AP / AP→MD | Legacy PCM / audio hook (verify `ccci_aud` mapping) |
| `CCCI_UART1_RX` / `RX_ACK` / `TX` / `TX_ACK` | `6` / `7` / `8` / `9` | bidir | UART1 (META/logging on some configs; **verify exact AT port map in target `eccci`!**) |
| `CCCI_FS_RX` / `TX` | `14` / `15` | MD→AP / AP→MD | **`ccci_fsd` file system RPC** (NVRAM/calibration) |
| `CCCI_CCMNI1_RX` / `RX_ACK` / `TX` / `TX_ACK` | `20` / `21` / `22` / `23` | bidir | **`ccmni0` raw IPv4/IPv6 data** |

*(Additional AT/RIL/IMS/RPC/AUD channels follow in the table; always verify exact channel numbers and `ttyC0`↔`CCCI_CH` binding in the target SoC's `modem_cldma.c` `md_cd_ports_normal[]` table.)*

### 2.5 `CCMNI` Raw IP Data Path
- `ccmni.c` registers pure Layer-3 **Raw IP** interfaces (`IFF_NOARP`, no MAC/ARP/Ethernet framing).
- Each active PDN maps to a virtual interface (`ccmni0`, `ccmni1`, … — e.g., default internet, IMS/VoLTE, MMS).
- TX (`ccmni_start_xmit`): prepend 16-byte `ccci_header` → submit GPD on CLDMA net TX queue → kick doorbell.
- RX: harvest completed RGPD → strip 16-byte `ccci_header` → hand raw IPv4/IPv6 packet to network stack.
- On XNU/HakiOS, the existing fake-Ethernet shim pattern in [hakios.cell.c](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/hakios.cell.c) (358 lines) can be reused **almost verbatim** to adapt raw IP from `ccmni0` to XNU's `ifnet` / iOS expectations!

### 2.6 `ccci_fsd` & `ccci_rpc` — The Mandatory Support Daemons
- **`ccci_fsd`** (channel `14/15`): Modem has no eMMC/UFS access, so it sends POSIX-like RPC requests (`FS_CCCI_OP_ID` in `ccci_fsd.h`):
  - `0x1001` = `FS_CCCI_OP_OPEN`
  - `0x1002` = `FS_CCCI_OP_SEEK`
  - `0x1003` = `FS_CCCI_OP_READ`
  - `0x1004` = `FS_CCCI_OP_WRITE`
  - `0x1005` = `FS_CCCI_OP_CLOSE`
  - `0x1021` = `FS_CCCI_OP_RESTORE` (NVRAM restore)
  - Backed by AP partitions: **`nvdata`**, **`nvcfg`**, **`protect_f`**, **`protect_s`** (containing RF calibration, carrier configs, IMEI/device identity — **never commit/log contents!**).
  - **Can you skip `ccci_fsd`?** **No** on stock commercial `MD1` firmware. Without it, the modem hangs or resets because calibration/NVRAM reads fail.
- **`ccci_rpc` (`ccci_rpcd`)**: Modem asks AP for board/hardware values via `RPC_OP_ID` (e.g., `IPC_RPC_GET_GPIO_VAL` for SIM tray/antenna/RF pins, battery/thermal checks, etc.). Must implement at least the subset of opcodes that the target `MD1` firmware actually calls during boot (often 5–15 small handlers).

### 2.7 AT Commands (`ttyC0`) vs. Extended `AT+E...` Commands
- Standard 3GPP AT commands handle the basics:
  - Radio/SIM: `AT+CFUN=1`, `AT+CPIN?`, `AT+CEREG?` / `AT+CREG?`
  - Data PDP: `AT+CGDCONT`, `AT+CGACT`, `AT+CGPADDR`
  - SMS (PDU/text): `AT+CMGF`, `AT+CNMI`, `AT+CMGS`
  - CS voice control: `ATD<num>;`, `ATA`, `ATH`
- **Catch:** MediaTek modems use proprietary `AT+E...` extensions heavily (`AT+EGDCONT`, `AT+EGACT`, `AT+EGTYPE`, `AT+ECSQ`, `AT+ESIMS`). In particular, binding a PDP context ID (`cid`) to a specific `ccmni<N>` interface and bringing up dual-stack/IMS bearers often requires the exact MTK `AT+E...` sequence observed from Android RIL logs on that firmware.

### 2.8 Voice Audio Path (`AFE` + `MD_PCM` + `ccci_aud`)
- **Control plane** (`ATD`/`ATA`/`ATH`) ≠ **media plane**.
- For **CS / CSFB voice** (2G/3G fallback):
  - Audio travels over an internal digital PCM/DAI link between `MD1` and the SoC **AFE** (`MD_PCM` / `PCM1` / `PCM2` / `AFE_DAI_BASE`), routed through AFE interconnect registers (`AFE_CONN*`) to mic/earpiece/speaker/headset.
  - AP must also exchange speech state/enhancement control messages with `MD1`'s DSP via **`ccci_aud`** (Android's `SpeechDriverNormal` / `SpeechMessengerECCCI`). Without custom speech params, the modem can fall back to default speech enhancement parameters, **but** the call setup/audio-on handshake and AFE routing still have to happen.
- For **VoLTE / IMS** (4G LTE voice):
  - Requires a dedicated IMS `ccmni` PDN + SIP/SDP/RTP/RTCP engine on AP (no `ATD` audio over modem alone). Even on Android 13 (LineageOS 20 on MX6), VoLTE relies on vendor IMS daemons.

---

## 3. Head-to-Head: MediaTek (`CCCI/CLDMA/AT/CCMNI`) vs. Qualcomm SM8150/SM7325 (`HakiOS`)

Measured directly from `/home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/` (**8,781 total LOC**):

| Layer | Qualcomm HakiOS (Measured in Repo) | MediaTek `MD1` Equivalent | Winner |
|---|---|---|---|
| Shared-mem bootstrap | SMEM (~200 L) + SMP2P (~100 L) + IPCC/AOSS mailbox (~180 L) + RPMh rails (~250 L) | `INFRA_AO` power/reset + `CCIF`/`PCCIF` doorbell + `HS1/HS2/HS3` runtime struct | **MTK (simpler)** |
| Firmware load & auth | TrustZone PAS/PIL (`modem.mdt` + `.b00–.b29`, 85 MB) (~190 L) + **`ipa_fws` (~620 L)** | `md1img` (often LK-loaded + EMI-MPU locked; **verify!**) — no separate IPA fw | **MTK (if LK loads)** |
| IPC framing / routing | GLINK (~495 L) + QRTR (~380 L) + `pd-mapper` (~195 L) | 16-byte `ccci_header` over CLDMA rings | **MTK (much simpler)** |
| Remote FS & config | **RMTFS (~520 L)** + **TFTP/QRTR `tqftpserv` (~440 L)** | **`ccci_fsd` (~300–500 L)** + **`ccci_rpc` (~150–300 L)** | **MTK (smaller, still mandatory!)** |
| Control protocol | **QMI TLV encoder/decoder (`hakios.qmi.c`: 963 L)** + DMS/NAS/WDS/WDA (~1,065 L) + UIM/WMS/VOICE (not yet done!) | **Text AT commands** over `ttyC0` channel (~300–500 L incl. MTK `AT+E...` parsing) | **MTK (dramatically simpler)** |
| Data-path DMA | **IPA 4.11 + GSI 2.11** (`hakios.ipa.c`: 874 L) + **`ipa_qmi.c` (~310 L)** + QMAP agg | **CLDMA TGPD/RGPD rings** (~400–600 L) + 16-byte `ccci_header` + raw IP | **MTK (simpler, no IPA tables)** |
| Raw IP ↔ XNU `ifnet` | `hakios.cell.c` (358 L) | **Reuse `hakios.cell.c`!** | Tie (reusable) |
| Voice audio (CS/CSFB) | ADSP/APR/AFE + QMI Voice | `AFE` `MD_PCM`/`PCM1`/`PCM2` + `ccci_aud` speech handshake | **Rough tie (both painful)** |
| VoLTE / IMS | Full IMS/SIP/RTP stack required | Full IMS/SIP/RTP stack required | **Tie (very hard)** |
| **Total (data + SMS + CS ctl)** | **~8,800+ LOC** (already 8,781 L without UIM/WMS/VOICE) | **~1,500–2,800 LOC est.** | **MTK (~3×–5× smaller)** |

**Bottom line of the comparison:**
- **Qualcomm** is **harder in the transport/control/data-engine stack** (especially `IPA v4` + `GSI` + `GLINK` + `QRTR` + `TFTP` + `QMI` TLV), **but** has the huge advantage that HakiOS **already wrote 8,781 lines of it** and SM8150/SM7325 are mainline-documented.
- **MediaTek** has a **genuinely cleaner, far smaller protocol surface** (`CLDMA` rings + 16-byte header + `AT` text + raw IP `CCMNI`), **but** is completely **out-of-tree/undocumented**, still needs `ccci_fsd`/`ccci_rpc`, and still hits the exact same **AFE audio** and **VoLTE/IMS** walls for voice.

---

## 4. Minimal Bringup Roadmap for LTE Data + SMS + Calls on MediaTek XNU

### Phase 0 — Mandatory Target Extraction (Do First, Read-Only)
1. **Acquire exact vendor kernel source** (`meizuosc/m685` / `ReMeizu/android_kernel_meizu_mt6797` for MX6; find/confirm PRO 7 Std & Plus trees before committing to them).
2. **Extract exact DTS & `eccci` config** for the target device:
   - `CLDMA` AP MMIO base addresses (AO/PDN/UL/DL/SO), IRQ lines, `CLDMA_TXQ_NUM` / `CLDMA_RXQ_NUM`.
   - `CCIF`/`PCCIF` base address & IRQ, `MD_WDT` IRQ, `INFRA_AO` reset/clock registers.
   - `md_cd_ports_normal[]` table mapping `ttyC0` (AT), `CCCI_FS`, `CCCI_RPC`, `CCCI_AUD`, and `CCCI_CCMNI1` to exact queue + channel numbers.
   - Exact `md1img` reserved DRAM range & EMI-MPU region settings (and verify whether LK already loads `md1img`!).
3. **Capture a reference Android boot + call + data trace** (once, without secrets):
   - Which `FS_CCCI_OP_*` files `ccci_fsd` opens and in what order.
   - Which `RPC_OP_ID` calls `ccci_rpcd` actually receives during boot.
   - Exact `AT+E...` command sequence from RIL for SIM init, attach, PDP activation on `ccmni0`, and SMS.

### Phase 1 — Modem Boot & Handshake (`~400–600 LOC`, behind boot-arg)
- Strictly reserve `MD1` DRAM + shared memory regions in XNU boot memory map (never write inside EMI-MPU-protected modem RAM).
- Enable `MD1` power/clocks (or reuse LK state if already loaded), release reset (`md_cd_let_md_go`), handle `MD_WDT` IRQ safely (log & stop, no panic loop).
- Bring up `CCIF`/`PCCIF` + CLDMA control ring (TGPD/RGPD with cache flush/invalidate around descriptor/buffer handoff!).
- Complete **HS1 → HS2 (`struct modem_runtime`) → HS3** on `CCCI_CONTROL_RX/TX` (`0/1`).

### Phase 2 — `ccci_fsd` + `ccci_rpc` Backing Services (`~450–800 LOC`)
- Expose read-only (initially) / controlled RW access to `nvdata`, `nvcfg`, `protect_f`, `protect_s` (from flash partitions or a local root image copy — **never in git/logs!**).
- Implement `FS_CCCI_OP_OPEN` (`0x1001`), `SEEK` (`0x1002`), `READ` (`0x1003`), `WRITE` (`0x1004`), `CLOSE` (`0x1005`), plus `RESTORE` (`0x1021`) if requested.
- Implement minimal `ccci_rpc` responders for the exact `RPC_OP_ID` queries observed in Phase 0 (e.g., `IPC_RPC_GET_GPIO_VAL` reading real pin state or returning board constants).
- **Milestone 1:** `MD1` reaches `READY` without asserting (`MD_EX`) or tripping `MD_WDT`.

### Phase 3 — AT Control Channel + SIM + Registration + SMS (`~300–500 LOC`)
- Attach a line-oriented AT client to the `ttyC0` CCCI channel (keep TX/RX mutexed; handle unsolicited URCs cleanly).
- Verify: `AT`, `AT+CPIN?` / `AT+ESIMS`, `AT+CFUN=1`, `AT+CEREG?`, `AT+ECSQ` / `AT+CSQ`.
- SMS (CS/NAS mode): `AT+CMGF=0` (PDU) or `1` (text), `AT+CNMI`, `AT+CMGS` — note: some LTE-only networks require SMS-over-IMS instead.
- **Milestone 2:** Registered on cellular network, signal bars exported to `sysctl`, SMS send/receive works (where CS/SGs SMS is supported by carrier).

### Phase 4 — LTE Data via `CCMNI0` (`~400–600 LOC` + reuse `hakios.cell.c`)
- Bring up 1× RX and 1× TX CLDMA net ring (`CCCI_CCMNI1_RX/TX` = `20/22` — verify per target).
- Frame outgoing IPv4/IPv6 packets with the 16-byte `ccci_header` + proper cache maintenance (`dc civac`).
- Activate PDP context via `AT+CGDCONT` + `AT+CGACT` (or MTK `AT+EGDCONT` / `AT+EGACT` / `AT+EGTYPE` as captured in Phase 0) and query IP/DNS via `AT+CGPADDR`.
- Plug raw IP straight into XNU using the existing [hakios.cell.c](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/modem/hakios.cell.c) fake-Ethernet shim.
- **Milestone 3:** Working LTE IPv4 connectivity (`ping`, HTTP/TLS) over `ccmni0`.

### Phase 5 — Voice Calls (Separate, Major Effort)
- **CSFB / 2G/3G voice** (only viable where carrier still has 2G/3G):
  - Control: `ATD<num>;`, `ATA`, `ATH`, `+CLCC` / `+CRING`.
  - Audio: Bring up SoC **AFE** driver + route `MD_PCM`/`PCM1`/`PCM2` ↔ mic/earpiece/speaker **and** send `ccci_aud` speech-on/off/mode control messages (`SpeechMessengerECCCI` protocol).
- **VoLTE / IMS** (required on LTE-only / 2G/3G-sunset carriers):
  - Requires a dedicated IMS `ccmni` PDN + AP-side SIP/IMS/RTP stack (far larger than Phases 1–4 combined).

---

## 5. Key Risks & Unknowns Requiring Hardware/Source Verification
1. **Meizu MX6 (MT6797) is by far the best first MTK target** for modem research because official/working kernel trees (`meizuosc/m685`, `ReMeizu/android_kernel_meizu_mt6797`) exist and cellular/IMS is already proven on the lab device ([M5-mx6-mt6797.md](file:///home/vlad/brawl2/reports/mt6755/M5-mx6-mt6797.md#L26)).
2. **Exact `CLDMA` register map, `CCCI_CH` port table, and `ccci_header.packet_len` rules** differ slightly across `eccci` generations and must be taken directly from each target's vendor kernel source — never guessed across SoCs (especially **MT6799**, which may use `DPMAIF` or a newer `CLDMA` layout).
3. **Cache coherency & EMI-MPU:** Wrong cache maintenance on TGPD/RGPD rings corrupts packets silently; touching any EMI-MPU-protected `MD1` DRAM triggers an instant hardware fault/watchdog reset.
4. **NVRAM / `ccci_fsd` writes & safety:** Test `ccci_fsd` strictly read-only against a backup copy first — buggy `WRITE`/`RESTORE` handlers can corrupt real `nvdata`/`protect_f`/`protect_s` calibration/IMEI!
5. **iOS integration:** Even with working AT + `ccmni0`, hooking native iOS `CommCenter` / Telephony UI (rather than a userspace/CLI shim) is a separate major userland task common to both Qualcomm and MediaTek ports.

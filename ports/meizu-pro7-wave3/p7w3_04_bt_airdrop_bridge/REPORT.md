# Task P7W3-04 — Meizu PRO 7 (`CONSYS_6757`) Bluetooth `BTIF`/`STP`/`WMT` -> `RedwoodBluetooth` / `/dev/meizu-bt` + AirDrop BLE Continuity Bridge

## 1. Deliverables

All deliverables live exclusively inside `/home/vlad/brawl2/meizu-pro7-wave3/p7w3_04_bt_airdrop_bridge/`:

| File | Role |
| --- | --- |
| [mtk_pro7_bt_ios_bridge_logic.h](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_04_bt_airdrop_bridge/mtk_pro7_bt_ios_bridge_logic.h) | Pure freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) `MT6757CD` (`CONSYS_6757` / `MT6625L`) bring-up/quiesce FSM, `BTIF`/`STP` (ARC-16 `0xA001`) + HCI-H4 (`0x01`/`0x02`/`0x03`/`0x04`) multiplexer with bounded 16 KB rings & `kqueue`/`select`/`poll` readiness flags, iOS 16.5 `bluetoothd` init & `F45-02` heartbeat shield, and AirDrop BLE Continuity (`0x004C` + `0xFCE9`/`0xFD54` -> `0x2006`/`0x2008`/`0x2009`/`0x200A`) advertising bridge. |
| [mtk_pro7_bt_ios_bridge.c](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_04_bt_airdrop_bridge/mtk_pro7_bt_ios_bridge.c) | XNU-8796 `bsd/dev/` kernel module gated by `meizu_connsys_bt=0|1|2` (default `0`: 0 MMIO, 0 `/dev/` conflicts), exposing `/dev/meizu-bt` (`cdevsw` + `selrecord`/`selwakeup` + `cdevsw_setkqueueok`), optional `/dev/vayu-bt` dispatch hooks (`mtk_pro7_bt_vayu_*`), `SYSCTL_DECL(_kern_meizu);`, `sysctl kern.meizu.bt_status`, and `delay()` (never `clock_delay_usec`). |
| [test_p7w3_04_bt_bridge.c](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_04_bt_airdrop_bridge/test_p7w3_04_bt_bridge.c) | Host C11 ASan/UBSan test suite (`256` assertions) with full simulated `INFRACFG_AO`/`SCPSYS`/`TOPRGU`/`CONSYS_MCU`/`BTIF`/`STP`/`WMT` loopback model. |
| [REPORT.md](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_04_bt_airdrop_bridge/REPORT.md) | Compatibility matrix, silicon citations, test counts, and real `xnu-clang` Mach-O 0-PAN / 0-LSE proof. |

---

## 2. Verified `MT6757CD` (`CONSYS_6757`) Bring-Up & Quiesce Hardware Sequence

| Stage | Physical Register / Mask | Action & Bounded Safety |
| --- | --- | --- |
| Default Inert (`meizu_connsys_bt=0`) | None mapped | **0 MMIO reads, 0 MMIO writes, 0 `/dev/` nodes, 0 `/dev/vayu-bt` conflicts**. |
| Read-Only Probe (`meizu_connsys_bt=1`) | `INFRA_SW_CG_0/1_STA`, `SPM_PWR_STATUS`, `CONSYS_CHIP_ID`, `BTIF_LSR` | Read-only snapshot; **0 MMIO writes**. |
| Clock Ungate (`meizu_connsys_bt=2`) | `INFRACFG_AO (0x10001000)` `+0x84` `BIT(31)` (`BTIF`), `+0x8C` `BIT(18)` (`AP_DMA`) | Write `*_CLR`, bounded poll `STA == 0` (`MTK_PRO7_BT_POLL_MAX=5000`). |
| `SYS_CONN` MTCMOS & `TOPAXI` | `SPM (0x10006000)` `+0x00=0x0B160001`, `+0x32C` (`PWR_ON`->`ACK`, `PWR_ON_2ND`->`ACK_2ND`, `CLK_DIS=0`, `ISO=0`, `PWR_RST_B=1`); `TOPRGU (0x10007000)+0x18` `BIT(12)` + key `0x88`; `INFRA+0x220` clear `BIT(13)|BIT(14)` & poll `+0x228 == 0` | Bounded polls; verifies `CONSYS_CHIP_ID (0x18070008) == 0x0551`. |
| `BTIF` + `WMT FUNC_ON(BT=0)` | `BTIF (0x1100C000)` `FAKELCR=0`, `HANDSHAKE|=1`, `FIFOCTRL` clear, `DMA_EN=AUTO_RST`, `WAK` pulse | Over `STP` (CRC-16/ARC `0xA001`), sends `WMT_HWVER` (`0x08`) + `WMT_FUNC_CTRL(BT=0, ON=1)` (`01 06 02 00 00 01`), safely skipping unsolicited `0x16` events. |
| STP BT Channel | Default `0x00` (`MT6757 stp_exp.h` `BT_TASK_INDX` / `redwood_connsys.c:1926`) | Selectable via `meizu_bt_stp_ch=0|2` to support both real `CONSYS_6757` channel `0x00` and legacy STP BT wire type `0x02`. |
| Clean Quiesce (`mtk_pro7_bt_ios_bridge_quiesce`) | `0x200A(0)` (if advertising) -> `WMT_FUNC_CTRL(BT=0, OFF=0)` -> assert `TOPAXI[13|14]` -> poll `STA1` -> `SYS_CONN` power-down | Bounded timeouts; transitions FSM cleanly to `OFF` and wakes pollers with `POLL_HUP`. |

---

## 3. iOS 16.5 `bluetoothd` / HCI-H4 / `F45-02` Heartbeat / AirDrop Compatibility Table

| HCI Opcode / Packet | Category | Bridge Behavior & Rationale |
| --- | --- | --- |
| `0x01` CMD / `0x02` ACL / `0x03` SCO / `0x04` EVT | H4 Multiplexer | Full byte-by-byte stream reassembly, strict length validation (`<= 1032` bytes), malformed rejection, 16 KB TX/RX rings, `FIONREAD` + `kqueue`/`select`/`poll` readiness flags. |
| `0x0C03` `HCI_Reset` | Standard Init | Resets advertising bridge mirror state (`hw_adv_on=false`, `rand_addr_set=false`) and forwards over STP. |
| `0x1001` `Read_Local_Version_Information` | Standard Init | Passes controller version (MediaTek `0x0046`); deterministic local fallback available for offline loopback. |
| `0x1002` `Read_Local_Supported_Commands` | Standard Init Quirk | ORs octet `18` bit `3` (`0x0C5B`), octet `24` (`0x60` LE Host Support), and octets `25..28` (`F7 FF FF 7F` Legacy LE) so `bluetoothd` never aborts with `HCI initialization failed` or reason `0x6C`. |
| `0x1003` / `0x1005` / `0x2002` / `0x2003` | Standard & LE Caps | `Read_Local_Supported_Features`, `Read_Buffer_Size`, `LE_Read_Buffer_Size`, `LE_Read_Local_Supported_Features` supported natively. |
| `0x1009` `Read_BD_ADDR` | Identity | Passes real NVRAM MAC when non-zero; substitutes deterministic locally-administered unicast fallback (`02:67:57:66:25:01`) if chip returns all `00`s (prevents `No bluetooth on this device`). Zero real MACs or secrets logged. |
| `0x0C5B` `Write_Default_Erroneous_Data_Reporting` | Init Quirk | Answered with Command Complete status `0x00` (TX + RX fallback rewrite). |
| `0xFCE2` sub `0x0D` (`READ_PROFILING_STATS`) | **`F45-02` Heartbeat** | Answered with Command Complete status `0x00` + **8 zero bytes** (4 x `uint16_t`), preventing periodic ~32.5 s `AssertFail` SIGABRT / `Missed heart beat`. |
| `0xFCE2` sub `0x15` / `0x36` | Apple VSC Shield | Answered with Command Complete status `0x00` + **16 zero bytes**, preventing 15 s `VSCommandStall` (reason `3602`). |
| `0xFD1B` (`FACTORY_CAL_READ_TABLE`) | Apple VSC Shield | Answered with Command Complete status `0x00` + **64 bytes** (`0x51` + 63 zeros), satisfying `bluetoothd` byte-stream callback (`size > 1`). |
| `0xFD48` (`CREATE_MADV_INST` type 1) | Random Addr Bridge | Pauses active advertising (`0x200A(0)`), emits real `0x2005` (`LE_Set_Random_Address`), answers `0xFD48` with status `0x00` + instance `0x00`, and resumes advertising on `0x2005` CC. |
| `0xFCE9` (`LE_META`) & `0xFD54` (`MULTI_ADV`) | **AirDrop BLE Continuity Bridge** | Translates sub-ops `0x01`/`0x02`/`0x03`/`0x04`/`0x05`/`0x1E`/`0x32`/`0x35` into spec-compliant Bluetooth Core 5.x Legacy LE commands (`0x2006` 15B, `0x2008`/`0x2009` 32B zero-padded, `0x200A` 1B). Validates Apple `0xFF` Company ID `0x004C` + compound Continuity sub-TLVs (`0x05` AirDrop, `0x07` AirPods, `0x10` Nearby Info, etc.) without logging payload hashes. Answers `0xFCE9` with **empty** CC status `0x00` and suppresses controller CCs for bridge-emitted commands while passing `0x3E` LE Advertising Reports untouched. |
| Other `0xFCxx` / `0xFDxx` (OGF `0x3F`) | **`F45-02` Heartbeat Shield** | Safe Command Complete status `0x00` (0 extra params) on TX + RX `Command Status 0x01` fallback rewrite. |

---

## 4. Verification Results (`build` VM Isolated Sandbox `mktemp -d` + `trap EXIT`)

| Verification Check | Toolchain & Flags | Result |
| --- | --- | --- |
| Host Unit Suite (GCC + ASan/UBSan) | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **256 passed, 0 failed** (0 ASan/UBSan errors) |
| Host Unit Suite (Clang + ASan/UBSan) | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **256 passed, 0 failed** (0 ASan/UBSan errors) |
| Real XNU-8796 ARM64 Mach-O Build | `/mnt/rb3/hakios-spill/f27-work/bin/xnu-clang` + `i16-f12/tree` `bsd/DEVELOPMENT/.CFLAGS` (`+pan` stripped) + `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror` | **PASS** — `mtk_pro7_bt_ios_bridge.o` (`209,696` bytes, `Mach-O 64-bit arm64 object`, 0 warnings, 0 errors) |
| ARMv8.0-A Cortex-A53 ISA Audit | `llvm-objdump -d mtk_pro7_bt_ios_bridge.o` | **PASS** — `7,214` instructions, **`0` PAN** instructions, **`0` LSE** atomics |
| Exported Kernel Symbols Audit | `llvm-nm -gU mtk_pro7_bt_ios_bridge.o` | `_mtk_pro7_bt_ios_bridge_init`, `_mtk_pro7_bt_ios_bridge_quiesce`, `_mtk_pro7_bt_vayu_hook_active`, `_mtk_pro7_bt_vayu_dispatch_tx`, `_mtk_pro7_bt_vayu_dispatch_rx`, `_mtk_pro7_bt_vayu_poll_flags`, `_sysctl__kern_meizu_bt_status` |

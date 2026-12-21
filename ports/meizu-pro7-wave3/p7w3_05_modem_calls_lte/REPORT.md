# P7W3-05 — Meizu PRO 7 Cellular Modem iOS 16.5 Bridge (`CCMNI1` -> `pdp_ip0` + `/dev/mtk-at` + `/dev/meizu-voice` + `mtk_at_ctshim_adapter`)

**Target:** Meizu PRO 7 / PRO 7S (`MT6757` / `MT6757CD`, ARMv8.0-A Cortex-A53) on HakiOS (XNU-8796 + iOS 16.5)  
**Deliverables Directory:** `/home/vlad/brawl2/meizu-pro7-wave3/p7w3_05_modem_calls_lte/`  
**Safety Policy:** Strict `meizu_ccci=0` default -> **0 MMIO reads/writes, 0 interfaces, 0 devfs nodes**. Never collides with `vayu_cell_net` or QEMU (`pdp_ip0` attach is guarded by `meizu_ccci=2` AND `ifnet_find_by_name("pdp_ip0")`). Uses `delay()` (never `clock_delay_usec`). Strictly synthetic `001-01` PLMN / `55501xx` / RFC IP test placeholders — **zero real phone numbers, IMEIs, ICCIDs, IMSIs, or secrets**.

---

## 1. Deliverables Summary

| File | Description |
| --- | --- |
| [mtk_pro7_modem_ios_bridge_logic.h](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_05_modem_calls_lte/mtk_pro7_modem_ios_bridge_logic.h) | Pure freestanding C11 (`-DKERNEL` + host) implementing `CCMNI1` (`CH 20/22`) `pdp_ip0` (`MTU 1410`) raw IPv4/IPv6 header strip/prepend & ring accounting, `UART2` (`CH 10/12`) bounded AT stream assembly & URC demux, full MediaTek AT parser/builder FSM (SIM, Network/CSQ, LTE PDP, Voice `+ECPI`/`+CLCC`/`+CLIP`, SMS PDU `AT+CMGF=0`/`AT+CMGS`/`+CMT`), `MTK_AFE` `MOD_DAI`/`PCM2` voice audio handoff state, and exact binary ABI exporters for iOS 16.5 `ctshimd` (`152 B` `vayu_cell_record`) & `apphangd` (`vayu_voice_record` + `VAYU_VOICE_IOC_RECORD`). |
| [mtk_pro7_modem_ios_bridge.c](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_05_modem_calls_lte/mtk_pro7_modem_ios_bridge.c) | XNU-8796 `bsd/dev/` kernel module attaching `pdp_ip0` (`IFT_CELLULAR`, `DLT_RAW`, `MTU 1410`, only when `meizu_ccci=2` and not already owned), `/dev/mtk-at`, `/dev/meizu-voice`, `/dev/meizu-cell`, `SYSCTL_DECL(_kern_meizu);`, and `sysctl kern.meizu.modem_status`. |
| [mtk_at_ctshim_adapter.c](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_05_modem_calls_lte/mtk_at_ctshim_adapter.c) | Native iOS 16.5 ARMv8.0-A userland daemon (`/redwood/bin/mtk_at_ctshim_adapter`) bridging `/dev/mtk-at` ↔ `ctshimd` (`vayu_cell_record` + Darwin `network_change` notify) & `apphangd` (`/dev/meizu-voice`) + `pdp_ip0` `SIOCSIFADDR`/`SIOCSIFNETMASK`/`SIOCSIFMTU`/`SIOCSIFFLAGS` & DNS config, with self-contained `--dry-run` self-test mode (`34/34` checks). |
| [test_p7w3_05_modem.c](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_05_modem_calls_lte/test_p7w3_05_modem.c) | Host C11 ASan/UBSan test suite (`263` assertions) covering `meizu_ccci=0` zero-interference, `CCMNI1` IPv4/IPv6 TX/RX & drops, `UART2` chunked line assembly & URC demux, SIM/Network/CSQ/PDP FSM, `+ECPI`/`+CLCC`/`+CLIP` voice lifecycle + `PCM2` handoff, SMS PDU encode/decode, and malformed input rejection. |
| [REPORT.md](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_05_modem_calls_lte/REPORT.md) | This architecture, AT-to-iOS mapping, and verification report. |

---

## 2. End-to-End Architecture

```
                        iOS 16.5 Telephony & Network Stack
         +-----------------------+    +----------------------+    +-------------------+
         |  SpringBoard / Phone  |    |   CoreTelephony /    |    |  BSD IPv4 / IPv6  |
         |    (TUCallCenter)     |    |  CommCenter clients  |    |   Routing Stack   |
         +-----------+-----------+    +----------+-----------+    +---------+---------+
                     | NSXPC                     | NSXPC                    | ifnet
                     v                           v                          v
                 apphangd                     ctshimd                    pdp_ip0
          (APPHANG_VOICE=               (reads 152B binary          (IFT_CELLULAR,
           /dev/meizu-voice)             vayu_cell_record)           DLT_RAW, MTU 1410)
                     |                           ^                          |
                     +-------------+-------------+                          |
                                   |                                        |
                       /redwood/bin/mtk_at_ctshim_adapter                   |
                        (userland AT <-> IPC + pdp_ip0 IP/DNS)              |
                                   |                                        |
    ====================================================================================
    XNU-8796 Kernel (mtk_pro7_modem_ios_bridge.c, gated by meizu_ccci=0|1|2)
    ------------------------------------------------------------------------------------
      /dev/mtk-at          /dev/meizu-voice         /dev/meizu-cell    CCMNI1 Bridge
      (read/write/poll)    (text + IOC_RECORD +     (152B snapshot)    (0x40/0x60 check,
            |               MTK_AFE PCM2/MOD_DAI)          ^            16B CCCI hdr)
            v                      |                       |                 |
      mtk_uart2_stream_t ----------+---- mtk_modem_fsm_t --+                 v
      (CH 10/12, Q1)                     (MTK AT + URC)             CCCI_CCMNI1 (CH 20/22, Q3)
            |                                                                |
            +-------------------------------+--------------------------------+
                                            v
                         MT6757 CLDMA AP AO (0x10014000) / PDN (0x1021B000)
                                            |
                                    MediaTek LTE Modem (MD1)
```

### Boot-Arg Safety Matrix

| `meizu_ccci` | Behavior | MMIO Writes | Dev Nodes | `pdp_ip0` |
| --- | --- | --- | --- | --- |
| **`0` (default)** | Completely inert (zero-interference with `vayu` & QEMU) | **0** | **0** | **Not attached** |
| `1` | Read-only CLDMA status probe + dry-run AT/voice loopback | **0** | `/dev/mtk-at`, `/dev/meizu-voice`, `/dev/meizu-cell` | **Not attached** |
| `2` | Active CLDMA L2 mask/checksum init (`delay(100)`), `pdp_ip0` attach (if unclaimed) | Gated to mode `2` | `/dev/mtk-at`, `/dev/meizu-voice`, `/dev/meizu-cell` | **Attached (`MTU 1410`)** |

---

## 3. MediaTek AT ↔ iOS 16.5 Telephony Mapping Table

| Domain | MediaTek AT Command / URC | Internal FSM Representation | iOS 16.5 Target Surface |
| --- | --- | --- | --- |
| **SIM Status** | `AT+CPIN?`, `+CPIN: READY\|SIM PIN\|SIM PUK\|NOT INSERTED`, `+ESIMS: <ins>,<cause>` | `sim_state` (`ABSENT=1`, `PRESENT=2`, `PIN_REQUIRED=3`, `READY=4`), `sim_known` | `vayu_cell_record.sim_state` + `VAYU_CELL_FLAG_CARD_STATUS` (`ctshimd`) |
| **Network Reg** | `AT+CREG?` / `AT+CEREG?`, `+CREG:` / `+CEREG:` (URC & query forms) | `reg_state` (`0..3`), `roaming`, `lac`, `cid`, `radio` (`AcT 0/1/3->4 GSM`, `2/4/5/6->5 UMTS`, `7->8 LTE`) | `vayu_cell_record.{reg_state,roam,lac,cid,radio}` (`ctshimd` -> `kCTRegistrationStatus*`) |
| **Operator** | `AT+COPS?`, `+COPS: <mode>,<fmt>,"<oper>"[,<act>]` | Numeric (`fmt=2`) -> `mcc`/`mnc`; Alpha (`fmt=0/1`) -> `operator_name` | `vayu_cell_record.{mcc,mnc,operator_name}` (`ctshimd`) |
| **Signal** | `AT+CSQ`, `+CSQ: <rssi>,<ber>` | `rssi 0..31 -> -113 + 2*rssi` dBm (`99 -> INT32_MIN`), iOS 5-bar curve (`-75/-85/-95/-105/-140`) | `vayu_cell_record.signal_dbm` (`ctshimd` status bar bars) |
| **LTE Data PDP** | `AT+CGDCONT=1,"IP","<apn>"`, `AT+CGACT=1,1`, `AT+CGPADDR=1`, `AT+CGCONTRDP=1`, `+CGEV:` | `pdp.{active,ipv4_addr,ipv4_mask,ipv4_gw,ipv4_dns1,ipv4_dns2,ipv6_str}` | `pdp_ip0` (`IFT_CELLULAR`, `MTU 1410`, `SIOCSIFADDR`/`SIOCSIFNETMASK`/`SIOCSIFFLAGS`) + `/var/run/meizu-pdp-dns.conf` + `CCMNI1` (`CH 20/22`) |
| **Voice Dial/Ctrl** | `ATD<num>;`, `ATA`, `ATH`, `AT+CLCC`, `AT+VTS="<d>"`, `AT+ECPI=4294967295` | `mtk_voice_parse_text_cmd()` (`dial`/`answer`/`end`/`dtmf`/`calls`/`route`/`status`) | `/dev/meizu-voice` text protocol & `ioctl(VAYU_VOICE_IOC_RECORD)` (`apphangd`, `APPHANG_VOICE=/dev/meizu-voice`) |
| **Call Progress** | `+ECPI: <id>,<msg>,<ibt>,<tch>,<dir>,<mode>,"<num>",<toa>`, `+CLCC:`, `+CLIP:`, `NO CARRIER` | `msg`: `0->INCOMING/DIALING`, `130->DIALING`, `2->ALERTING`, `131->TCH_SYNC`, `6->ACTIVE`, `133->IDLE` | `vayu_voice_record.call[]` (`VAYU_VOICE_STATE_{ORIGINATION,INCOMING,ALERTING,CONVERSATION,HOLD,WAITING}`) |
| **Voice Audio PCM** | `+ECPI` (`is_tch=1`, `131`, `6`, `133`) & `route earpiece\|speaker\|headset` | `pcm.state` (`OFF`/`ARMED`/`ACTIVE`/`HELD`), `AFE_PCM2_INTF_CON` (`0x053C`, 16 kHz WB / 8 kHz NB), `AFE_CONN12` (`0x0050`, MOD_DAI I14) | `vayu_voice_record.{audio,path,route}` -> `MTK_AFE` `MOD_DAI`/`PCM2` handoff |
| **SMS PDU** | `AT+CMGF=0`, `AT+CMGS=<tpdu_len>` + hex PDU, `+CMGS: <mr>`, `+CMT: [<alpha>],<len>` + hex PDU | 3GPP TS 23.040 SMS-SUBMIT GSM-7 encoder & SMS-DELIVER GSM-7/8-bit/UCS-2 decoder -> `sms_inbox[16]` | `/dev/mtk-at` SMS PDU bridge (ready for `ctshimd` / `smsd`) |

---

## 4. Verification Results (Executed on `build` VM in Temporary `mktemp -d` Workspace)

All temporary build files were created inside `/mnt/rb3/hakios-spill/p7w3_05.XXXXXX` with `trap "rm -rf $TD" EXIT` and automatically cleaned up. Zero live trees were mutated and zero binaries remain in the workspace.

| Verification Check | Toolchain & Flags | Result |
| --- | --- | --- |
| **Host Unit Tests (GCC)** | `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g` (`setarch -R`) | **`263 passed, 0 failed`** (0 ASan/UBSan findings) |
| **Adapter `--dry-run` (GCC)** | `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g` (`setarch -R`) | **`34 passed, 0 failed`** (0 ASan/UBSan findings) |
| **Host Unit Tests (Clang)** | `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g` (`setarch -R`) | **`263 passed, 0 failed`** (0 ASan/UBSan findings) |
| **Adapter `--dry-run` (Clang)** | `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g` (`setarch -R`) | **`34 passed, 0 failed`** (0 ASan/UBSan findings) |
| **XNU-8796 Kernel Mach-O Build** | `xnu-clang` (`i16-f12` real BSD `.CFLAGS` with `+pan` stripped, `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror`) | **PASS** — `mtk_pro7_modem_ios_bridge.o` (`241,208 B`, `28,320 B` exec, `Mach-O 64-bit arm64 object`), **`PAN=0, LSE=0`**, `build_meizu_ios16_rootfs.py --target pro7s --strict-hints`: **`traps=0, hints=0`** |
| **iOS 16.5 `arm64` Userland Build** | `xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 -mno-outline-atomics -O2 -Wall -Wextra -Werror -Wl,-adhoc_codesign` | **PASS** — `mtk_at_ctshim_adapter` (`85,330 B`, `25,348 B` exec, `Mach-O 64-bit arm64 executable`), **`PAN=0, LSE=0`**, `build_meizu_ios16_rootfs.py --target pro7s --strict-hints`: **`traps=0, hints=0`** |

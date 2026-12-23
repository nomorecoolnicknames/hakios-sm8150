# Track F47-02 — AirDrop Part 1: BLE Continuity TX Bridge (`0xfd48..0xfd4e` + macOS `tty` `leinit`)

## 1. Executive Root Cause (Proven by Live Log + `bluetoothd` Disassembly)

In today's live `i16-f46` AirDrop probe (`i16_f46_airdrop_live2_5140.log`), BLE RX worked (81+ real Apple Continuity `0x004C` beacons received), while BLE TX emitted **zero** `0x2006`/`0x2008`/`0x200a` commands.

Static disassembly of iOS 16.5 `20F66` `/usr/sbin/bluetoothd` (`btd.od` `0x100123340`, `0x100126250`, `0x10012d970..0x10012e6a0`, `0x100137e94..0x100149530`, `0x100179224..0x100179cf4`) and symbol inspection of macOS `/usr/sbin/bluetoothd` prove **three exact root causes**:

### RC-1: `0xfce9` is 100% RX Scan-Matching Offload (`_BCM_LEMeta*`), NEVER TX Advertising
Every `0xfce9` sub-opcode seen in `i16_f46_airdrop_live2_5140.log` maps to Broadcom RX scan-filter functions:
- `0xfce9/0x01` (`len=5`) -> `_BCM_LEMetaEnableFeatures(uint32_t mask)` (`0x100137e94`)
- `0xfce9/0x05` (`len=9/14`) -> `_BCM_LEMetaPCFServiceUUID` / `DisableServiceUUID` (`0x10013863c`, `0x100138954`)
- `0xfce9/0x07` (`len=9/26`) -> `_BCM_LEMetaScanFilterUUID` / `PCFClearFilterUUID` (`0x100138ba0`, `0x100138ec4`)
- `0xfce9/0x1e` (`len=1`) -> `_BCM_LEMetaClearAllMatchingRules` (`0x10013a41c`)
- `0xfce9/0x32` (`len=54`, `body_len=52`, `first_nz_off=50`) -> `_BCM_LEMetaMatchingRules` / enhanced RX matching rule (22B pattern + 22B mask + 6B addr + 2B flags; bytes `0..49` are zeros and bytes `50..51` are rule flags — never BLE AD data!)
- `0xfce9/0x35` (`len=2: 35 02`) -> `_BCM_LEMetaClearDevicesFromMatchingAddressList` (`0x10013af84`)

Answering `0xfce9` with an empty-body CC `status=0x00` remains mandatory (required by `_BCM_SubOpcodeChecker` at `0x1001261bc` to avoid a 15 s `VSCommandStall`), but waiting for advertising payloads on `0xfce9/0x32` can never produce BLE TX.

### RC-2: Real Apple BLE Continuity TX Uses `0xfd48..0xfd4e`, and `0xfd48` Returned `status 0x01`
Both iOS 16.5 and macOS `bluetoothd` use seven consecutive Broadcom Multi-Adv VSC opcodes for BLE advertising:

| Opcode | OCF | `bluetoothd` Function | Wire Payload | Reply Parser & Required CC |
|---|---|---|---|---|
| **`0xfd48`** | `0x148` | `_BCM_CreateMultipleAdvInstance` (`0x10012d970`) | `len=7`: `addr_type(1), addr(6)` | `_BCM_CreateMultiAdvInstParser` (`0x100126250`): **`status=0x00` + 1B `inst_id`** (`04 0e 05 01 48 fd 00 <inst>`) |
| **`0xfd49`** | `0x149` | `_BCM_RemoveMultipleAdvInstance` (`0x10012dacc`) | `len=1`: `inst(1)` | `0x100123340` status-only (`04 0e 04 01 49 fd 00`) |
| **`0xfd4a`** | `0x14a` | `_BCM_SetMultipleAdvInstanceParams` (`0x10012db98`) | `len=8`: `inst(1), min_le16(2), max_le16(2), adv_type(1), ch_map(1), filter_policy(1)` | `0x100123340` status-only (`04 0e 04 01 4a fd 00`) |
| **`0xfd4b`** | `0x14b` | `_BCM_SetMultipleAdvInstanceData` (`0x10012df20`) | `len=33`: `inst(1), dlen(1), data(31)` (**carries `0xFF 0x4C 0x00` Continuity / AirDrop `0x05`!**) | `0x100123340` status-only (`04 0e 04 01 4b fd 00`) |
| **`0xfd4c`** | `0x14c` | `_BCM_SetMultipleScanRspInstanceData` (`0x10012e10c`) | `len=33`: `inst(1), dlen(1), data(31)` | `0x100123340` status-only (`04 0e 04 01 4c fd 00`) |
| **`0xfd4d`** | `0x14d` | `_BCM_SetMultipleAdvInstanceEnable` (`0x10012e2f8`) | `len=7`: `inst(1), en(1), dur_le32(4), flag(1)` | `0x100123340` status-only (`04 0e 04 01 4d fd 00`) |
| **`0xfd4e`** | `0x14e` | `_BCM_UpdateMultipleAdvInstanceAddress` (`0x10012e58c`) | `len=8`: `inst(1), addr_type(1), addr(6)` | `0x100123340` status-only (`04 0e 04 01 4e fd 00`) |

In the live log (line 10278), `vayu_airdrop_f38=1` enabled `adv_bridge=1` with `randaddr=1`, which answered `0xfd48` with `status 0x01`. `_BCM_CreateMultiAdvInstParser` therefore passed `inst = 0xff` and aborted before ever issuing `0xfd4a..0xfd4e`. Furthermore, neither `vayu_bt.c` nor `vayu_bt_adv_bridge.h` had handlers for `0xfd49..0xfd4e`, so even under `randaddr=2` those commands were silently swallowed as fake status-0 without emitting `0x2006`/`0x2008`/`0x2009`/`0x200a`.

### RC-3: macOS 13.4 (`mac-f12`) `reason=718` (`Scan stopped improperly`)
In `mac-f12/tree/bsd/dev/vayu_bt.c`:
1. `bt_leinit_before_scan_params()` checked `if (tx != &g_vsc_kctl || ...)`, so `leinit` (`0x200c(0)` + `0x2005` NVM static-random addr before `0x200b`) **never fired** on macOS `/dev/cu.bluetooth` (`&g_vsc_tty`), leaving `Own_Address_Type=0x01` without a random address -> WCN3990 rejected `0x200c` with `0x12` (16x `reason=718` restarts).
2. `0xfce2/0x36` (`RETAIN_LE_SCAN_DUPLICATES_ON_START`, `vayu_bt_vsc_dup=16`) was missing on `mac-f12`.
3. `bt_tty_open()` / `bt_tty_close()` did not reset `leinit` / bridge state on macOS reconnects, and `vayu_bt_io_thread()` omitted the bridge flags in its TX bypass checks.

---

## 2. F47-02 Solution Architecture

### Pure Freestanding Logic Header: [vayu_bt_airdrop_f47_logic.h](file:///home/vlad/brawl2/f47-work/f47_02_airdrop_ble_tx/vayu_bt_airdrop_f47_logic.h)
- **8-Slot Multi-Instance Manager (`0xfd48..0xfd4e`)**:
  - `0xfd48` allocates a unique free `inst_id` (`0..7`), returns `CC status=0x00 + inst_id` (or `0x07 Memory Capacity Exceeded` with 0 extra bytes if full — never asserts `_BCM_CreateMultiAdvInstParser`).
  - Tracks per-instance `(addr_type, addr, params, adv_data, scan_rsp, enabled, continuity_type, seq)`.
  - Priority-multiplexes active instances onto WCN3990's single legacy LE advertiser:
    1. **Tier 4**: Apple Continuity **AirDrop (`0x05`)** (including compound `0x004C` sub-TLVs such as `0x10 + 0x05`)
    2. **Tier 3**: **NearbyAction (`0x0f`)** / **NearbyInfo (`0x10`)** / **Handoff (`0x0c`)** / **AirPods (`0x07`)**
    3. **Tier 2**: Any other Apple `0x004C` Continuity payload
    4. **Tier 1**: Generic CoreBluetooth BLE advertisement
    - Tie-breaker: latest update sequence (`seq`). When AirDrop stops/removes, automatically falls back to the next highest-priority enabled instance (e.g., NearbyInfo `0x10`), or emits `0x200a(0)` if none remain.
- **Strict Bluetooth Core 5.x Ordering & WCN3990 Compliance**:
  - Pauses active advertising (`0x200a(0)`) before `0x2005`/`0x2006`.
  - Per Core 5.x Vol 4 Part E §7.8.4, pauses active LE scanning (`0x200c(0, dup)`) before `0x2005` and immediately resumes `0x200c(1, dup)` afterward whenever `hw_scan_on == true` and the random address changes.
  - Coerces unsafe `0xfd4a` values (`adv_type=0x01` directed -> `0x00`, `ch_map=0` -> `0x07`, `filter_policy > 3` -> `0x00`, non-connectable/AirPods interval floor `>= 0x00a0` = 100 ms) so WCN3990 never returns `0x12`.
  - Live `0xfd4b` updates on the active instance emit only `0x2008` (zero TX gap).
  - Preserves `0xfd54` and legacy `0xfce9` compatibility (RX scan-filter `0xfce9` acked cleanly with empty CC `status=0x00`, zero bogus `no-ad` log spam).
- **Full H4 Packet-Boundary RX Filter (`vayu_f47_rx_filter`)**:
  - Continuously frames all H4 packet types (`0x01` CMD, `0x02` ACL, `0x03` SCO, `0x04` EVT, `0x05` ISO) across arbitrary chunk sizes (including 1-byte reads).
  - Hides ONLY 7-byte Command Completes matching active bridge pending counters (`0x2005`, `0x2006`, `0x2008`, `0x2009`, `0x200a`, `0x200c`) and reconciles HW mirror state on non-zero controller errors.
  - Zero corruption of `0x3e` LE Advertising Reports (legacy `0x02` and extended `0x0d`), `0x02` ACL packets, or host-originated `0x2007`/`0x200b`/`0x200c` CCs.
- **Zero-Secret Logging**:
  - Never prints raw private MACs/RPAs or Apple ID hashes — only opcode, `inst_id`, `ad_len`, Continuity type name (`AirDrop`, `NearbyInfo`, etc.), emitted byte count, and CC status.

### Opt-In Boot-Args (Default `0` Everywhere; `vayu_airdrop_f38=1` Untouched)
- `vayu_airdrop_f47=1` (default `0`):
  - On `i16`, `i27`, `mac13`: enables F47-02 bridge in mode `3` (`0xfd48..0xfd4e` -> legacy LE TX + redacted diagnostics) and `g_lelegacy_enabled = true`.
  - On `mac13`: additionally enables `g_tty_leinit_enabled = true` (`leinit` on `/dev/cu.bluetooth`, curing `reason=718`) and defaults `vayu_bt_vsc_dup=16` (`0xfce2/0x36`).
- `vayu_bt_adv_bridge=0|1|2|3` (default `0`):
  - `0`: off
  - `1`: legacy F38 bridge unchanged (`vayu_airdrop_f38=1` safe)
  - `2`: F47-02 Multi-Adv TX bridge
  - `3`: F47-02 Multi-Adv TX bridge + verbose redacted Continuity TX logging
- `vayu_bt_tty_leinit=0|1` (mac13, default `0`, auto-enabled by `vayu_airdrop_f47=1` unless explicitly `=0`).

---

## 3. Deliverables & Verification Summary

All deliverables live in `/home/vlad/brawl2/f47-work/f47_02_airdrop_ble_tx/`:
- [vayu_bt_airdrop_f47_logic.h](file:///home/vlad/brawl2/f47-work/f47_02_airdrop_ble_tx/vayu_bt_airdrop_f47_logic.h) — Pure freestanding C11 BLE Continuity Multi-Adv TX bridge + H4 RX filter.
- [apply_f47_02_ble_tx.py](file:///home/vlad/brawl2/f47-work/f47_02_airdrop_ble_tx/apply_f47_02_ble_tx.py) — 2-pass idempotent, brace-checked patcher for `i16`, `i27`, and `mac13`.
- [test_f47_02.c](file:///home/vlad/brawl2/f47-work/f47_02_airdrop_ble_tx/test_f47_02.c) — Host unit test suite reproducing real `bluetoothd` sequences from `i16_f46_airdrop_live2_5140.log` + multi-instance preemption + 1-byte-chunk poisoned `0x3e`/ACL RX stress tests + macOS `tty` `leinit` ordering.
- [REPORT.md](file:///home/vlad/brawl2/f47-work/f47_02_airdrop_ble_tx/REPORT.md) — This report.

### Verification Results (100% Read-Only Against Live Trees; Ephemeral `/tmp` Copies Cleaned)
| Check | Result |
|---|---|
| GCC `-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -fsanitize=address,undefined` (`test_f47_02.c`) | **PASS (7/7 tests, 0 warnings, 0 ASan/UBSan findings)** |
| Clang `-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -fsanitize=address,undefined` (`test_f47_02.c`) | **PASS (7/7 tests, 0 warnings, 0 ASan/UBSan findings)** |
| Clang `-target aarch64-linux-gnu -ffreestanding -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow` | **PASS (12 KB clean object)** |
| `apply_f47_02_ble_tx.py --target i16` (dry-run + pass 1 + pass 2 idempotency + brace check + symbol/secret audit) | **PASS (`+75` lines, P2 `c_changed=False h_changed=False`, `braces=OK`)** |
| `apply_f47_02_ble_tx.py --target i27` (dry-run + pass 1 + pass 2 idempotency + brace check + symbol/secret audit) | **PASS (`+80` lines, P2 `c_changed=False h_changed=False`, `braces=OK`)** |
| `apply_f47_02_ble_tx.py --target mac13` (dry-run + pass 1 + pass 2 idempotency + brace check + symbol/secret audit) | **PASS (`+125` lines, P2 `c_changed=False h_changed=False`, `braces=OK`)** |

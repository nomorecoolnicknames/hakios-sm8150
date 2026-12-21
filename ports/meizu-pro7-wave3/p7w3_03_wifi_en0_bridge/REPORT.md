# P7W3-03 — Meizu PRO 7 (`MT6757CD` / `MT6625L`) Wi-Fi `en0` / `Apple80211` / `vayu_wifi_rsn` Bridge & Clean-Room Firmware Stager

## 1. Deliverables

All deliverables live strictly inside `/home/vlad/brawl2/meizu-pro7-wave3/p7w3_03_wifi_en0_bridge/`:

- [`mtk_pro7_wifi_en0_bridge_logic.h`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_03_wifi_en0_bridge/mtk_pro7_wifi_en0_bridge_logic.h) — Pure freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) implementing:
  - Exact iOS 16.5 `Apple80211` ABI (`_Static_assert`-verified sizes/offsets matching `IO80211.framework` / `redwood_apple80211.c` / `hakios.apple80211.c`) and full `SIOCGA80211`/`SIOCSA80211` state machine.
  - Complete IEEE 802.11i / 802.1X-2004 WPA2-PSK 4-way EAPOL (`0x888E`) & Group Key Rekey (`M1/2 -> M2/2` with `vayu_wifi_gtk_fix` retransmit parity) bridge with freestanding SHA-1, HMAC-SHA1-128, PRF-384, PBKDF2-SHA1, AES-128-ECB, RFC 3394 AES Key Unwrap, RFC 2202/3394 runtime self-test, strict monotonic 64-bit replay counter check, BSSID filtering, and fail-CLOSED key wipe on error/deauth/beacon-loss.
  - Strict outdoor fail-CLOSED link-loss hygiene (`F45-10` parity): stale BSS cache pruning, beacon/RX silence watchdog (`8..20 s`), unicast-only TX failure streak (`>= 8` failures + `>= 3 s` silence while ignoring multicast/broadcast TX completions), immediate `en0` DOWN + `IFF_RUNNING` clear + `kern.meizu.wifi_sta` `state=0 active=0`, and involuntary `EVENT_LINK_CHANGED(down=1, involuntary=1, reason=4)`.
- [`mtk_pro7_wifi_en0_bridge.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_03_wifi_en0_bridge/mtk_pro7_wifi_en0_bridge.c) — XNU-8796 `bsd/dev/` module attaching `en0` (`ifnet_allocate_extended` + `ifnet_attach` + `ether_demux`/`ether_add_proto`/`ether_del_proto`/`ether_check_multi`/`ether_frameout_extended` + `ifnet_ioctl` + `ifnet_output` + `ifnet_input`), strictly gated on `meizu_wifi=1` (0 overhead and never steals `en0` on Qualcomm `vayu` or QEMU), `SYSCTL_DECL(_kern_meizu);`, `sysctl kern.meizu.wifi_sta` + `kern.meizu.wifi_en0`, using `delay()` only (never `clock_delay_usec`).
- [`pro7_fw_stage_tool.py`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_03_wifi_en0_bridge/pro7_fw_stage_tool.py) — Clean-room Python 3 stdlib utility (zero embedded vendor blobs!) verifying stock PRO 7/7S `WIFI_RAM_CODE_6757` (accepting stock alias `WIFI_RAM_CODE_6755` per `wlan/gen2/os/linux/hif/ahb/ahb.c:455`) + `ROMv2_lm_patch_1_0_hdr.bin` (+ optional `ROMv2_lm_patch_1_1_hdr.bin` & `WMT_SOC.cfg`) from either an extracted stock directory or raw ext4 `system.img`, and atomically staging into `/private/var/meizu-fw/`.
- [`test_p7w3_03_wifi_en0.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_03_wifi_en0_bridge/test_p7w3_03_wifi_en0.c) — Host C11 ASan/UBSan test suite (`157` assertions).
- [`test_p7w3_03_fw_stage.py`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_03_wifi_en0_bridge/test_p7w3_03_fw_stage.py) — Clean-room Python `unittest` suite (`14` test cases using 100% synthetic fixtures + synthetic ext4 image).

---

## 2. Apple80211 IOCTL Coverage (`SIOCGA80211` / `SIOCSA80211`)

| IOCTL ID | Name | Direction | Implemented Behavior |
| --- | --- | --- | --- |
| `1` | `SSID` | GET | Returns current associated SSID and sets `req_len`; `ENXIO` when down |
| `2` | `AUTH_TYPE` | GET | `{version=1, lower=1 (OPEN), upper=8 (WPA2-PSK) or 0 (OPEN)}` |
| `4` | `CHANNEL` | GET | Current channel + 20 MHz / 2.4 GHz or 5 GHz / ACTIVE flags |
| `9` | `BSSID` | GET | 6-byte associated AP BSSID; `ENXIO` when down |
| `10` | `SCAN_REQ` | SET | Validates 5456B iOS 16.5 `apple80211_scan_request`, invokes `mtk_pro7_wifi_bridge_scan` |
| `11` | `SCAN_RESULT` | GET | Prunes stale BSS entries, packs 1164B iOS 16.5 TLV/IE + rates + noise/SNR; `EIO` at end |
| `12` | `CARD_CAPABILITIES` | GET | 13-byte iOS 16.5 capability bitmask (AES, AES-CCM, PM, ShortSlot/Pre, WPA2, WME, SGI20) |
| `13` | `STATE` | GET | `0=INIT`, `1=SCAN`, `2=AUTH`, `3=ASSOC`, `4=RUN` (fail-CLOSED `0` on loss) |
| `14` | `PHY_MODE` | GET | `11a | 11b | 11g | 11n | 11ac` |
| `15` | `OP_MODE` | GET | `1` (`APPLE80211_M_STA`) |
| `16` | `RSSI` | GET | Per-radio + aggregate dBm RSSI; `ENXIO` when down |
| `17` | `NOISE` | GET | `-95 dBm` noise floor (matching `hakios.apple80211.h`) |
| `19` | `POWER` | GET / SET | Radio power state; turning power OFF triggers clean fail-CLOSED teardown + `EVENT_POWER_CHANGED` |
| `20` | `ASSOCIATE` | SET | Validates 592B iOS 16.5 struct; supports Open, Passphrase (`cipher=10` -> PBKDF2-SHA1), PMK (`cipher=6`) |
| `21` | `ASSOCIATE_RESULT` | GET | `0=pending`, `1=success`, `2=failed`, `9=timeout`, `21=invalid PMK` |
| `22` | `DISASSOCIATE` | SET | Voluntary teardown, key wipe, `en0` DOWN + `IFF_RUNNING` clear |
| `27` / `254` | `SUPPORTED_CHANNELS` / `HW_SUPPORTED_CHANNELS` | GET | 4824B dual-band MT6625L list (`26` channels: 2.4 GHz `1..13` + 5 GHz `36..64`, `149..165`) |
| `43` / `44` | `DRIVER_VERSION` / `HARDWARE_VERSION` | GET | `"meizu-pro7: MT6625L wlan/gen2 (CONSYS_6757)"` |
| `50` | `ASSOCIATION_STATUS` | GET | Association status code |
| `51` | `COUNTRY_CODE` | GET / SET | 2-letter ISO country code (`"US"` default, validated `[A-Z][A-Z]`) |
| `57` | `MCS` | GET | Current MCS index when associated |
| `90` | `SCANCACHE_CLEAR` | SET | Immediately clears BSS scan cache |
| `103` | `CURRENT_NETWORK` | GET | Current network formatted as 1164B `apple80211_scan_result` |
| `106` | `RSSI_BOUNDS` | GET | Forks order `{version=1, min=-90, max=-20, threshold=-80}` |

---

## 3. Verified Stock PRO 7S Firmware Metadata (`pro7_fw_stage_tool.py`, Zero Blobs Embedded)

Verified read-only on `n8n:/srv/forge/android/pro7s-stock-dump-20261130` with `pro7_fw_stage_tool.py --verify-only --strict-sha256 --json` (`ok: true`, 4/4 exact match):

| Staged Name (`/private/var/meizu-fw/`) | Stock Dump Source Path | Size (B) | Verified Header Rule | Stock SHA-256 |
| --- | --- | ---: | --- | --- |
| `WIFI_RAM_CODE_6757` | `system/vendor/firmware/WIFI_RAM_CODE_6755` | `429,872` | `FIRMWARE_DIVIDED_DOWNLOAD_T` (`'MTKW'`, CRC32 `0x2a0cac4e`, 4 sections `0x0006a000`/`0x0209f800`/`0xf0003800`/`0xf0054400`) | `8937b1994ce42f2a4ad1696bfd96b2eb93c437ec68e0834872b5d1b41bb7e3af` |
| `ROMv2_lm_patch_1_0_hdr.bin` | `system/vendor/firmware/ROMv2_lm_patch_1_0_hdr.bin` | `170,171` | 28B `WMT_PATCH` (`20170721102603a`, plat `1712`, `hw/sw=0x8a00`, `patch_ver=0x22000600`) | `3542d7e806a089dbec84781ca2b9194f2190d4a1e02eb8481d92884a3f2bc308` |
| `ROMv2_lm_patch_1_1_hdr.bin` | `system/vendor/firmware/ROMv2_lm_patch_1_1_hdr.bin` | `304,384` | 28B `WMT_PATCH` (`20170721102603a`, plat `1712`, `hw/sw=0x8a00`, `patch_ver=0x21000af0`) | `9ebe9cf306227a583ea9e719beabf63e513d01eb1d6aa0ca2f83641734b7f914` |
| `WMT_SOC.cfg` | `system/vendor/firmware/WMT_SOC.cfg` | `80` | ASCII `key=value` (`coex_wmt_ant_mode`, `wmt_gps_lna_pin`, `wmt_gps_lna_enable`, `co_clock_flag`) | `cea0a94b8a88e9c24e6835446ebc3106d7b100c3709ea98e8bb7368689c8a2b5` |

---

## 4. Verification Results

All builds and tests ran inside isolated `mktemp -d /mnt/rb3/hakios-spill/p7w3_03.XXXXXX` sandboxes (`trap "rm -rf $TD" EXIT`) on `build` VM with zero live tree mutations, zero phone access, zero secrets, and zero binaries left in workspace:

| Check | Toolchain & Flags | Result |
| --- | --- | --- |
| Host C11 Suite (GCC + ASan/UBSan) | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **157 passed, 0 failed** (0 ASan/UBSan findings) |
| Host C11 Suite (Clang + ASan/UBSan) | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **157 passed, 0 failed** (0 ASan/UBSan findings) |
| Clean-Room FW Stager Unit Tests | `python3 -m unittest discover -p test_p7w3_03_fw_stage.py -v` | **14 passed, 0 failed** (`0.036s`) |
| Real Stock Dump Dry-Run (`n8n`) | `pro7_fw_stage_tool.py --source .../pro7s-stock-dump-20261130 --verify-only --strict-sha256 --json` | **PASS** — 4/4 artifacts valid & exact stock SHA-256 match |
| Real XNU-8796 ARM64 Kernel Compile | `xnu-clang` + `i16-f12/tree` `bsd/DEVELOPMENT/.CFLAGS` (`+pan` stripped) + `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror` | **PASS** — `mtk_pro7_wifi_en0_bridge.o` (`258,416` bytes, `Mach-O 64-bit arm64 object`, 0 warnings, 0 errors) |
| ARMv8.0-A Cortex-A53 ISA Audit | `llvm-objdump -d mtk_pro7_wifi_en0_bridge.o` | **PASS** — **`7,976` instructions, `0` PAN, `0` LSE** |
| Symbol Hygiene Audit | `llvm-nm -u mtk_pro7_wifi_en0_bridge.o` | **PASS** — `_delay` only (`0` `clock_delay_usec`), exact `_mtk_pro7_wifi_bridge_{scan,install_key,tx_eth}` & `_sysctl__kern_meizu_children` linkage |

# F46-04 — Root Cause & Fix for macOS 13.4 Long-Run Wi-Fi `en0` & `awdl0` Disappearance

**Deliverable directory:** `/home/vlad/brawl2/f46-work/f46_04_mac13_wifi_persist/`  
**Opt-in gate:** `vayu_wifi_persist=1` (default `0` = exact legacy behavior; also honors `vayu_modem_keep=1` and `vayu_modem_fw_wait=S`)  
**Live-tree & hardware safety:** Zero edits made to `build` live trees; zero phone/adb/fastboot commands; zero secrets; zero DualSense/gamepad code.

---

## 1. Exact Root Cause (Verified on `build:/mnt/rb3/hakios-spill/mac-f12/tree/`)

Live observation on `mac13-f44b` (`11cc4e72`):
- At boot (`+90s`, `gunwest:/home/gun/vayu-claude/part4/f44-probe/mac13-f44b-run/mac13_f44b_5140.log`): `vayu-modem` booted MPSS (`L12335`), `vayu-wifi` attached `en0` (`L13261`), `vayu-wifi-up` set `en0 IFF_UP` (`L13398`), `vayu-wifi` attached `awdl0` (`L13682`, `AirDrop presence heartbeat started`, `L13683`), `configd[34]` attached `awdl0` (`L13692–L13697`), and `vayu-wifi-up` logged `done (en0 ready)` (`L13729`).
- After **6 hours 51 minutes** (`24,660 s`) of continuous uptime (`en2` working, `gpu=1909/1909`), `ifconfig -a` showed ONLY `lo0` and `en2` — both `en0` and `awdl0` were gone.

Full source audit of `build:/mnt/rb3/hakios-spill/mac-f12/tree/` (including an exhaustive tree-wide grep of every `ifnet_detach(` call in XNU and a direct diff against `i16-f12/tree/bsd/dev/vayu_modem.c`) identified **five interacting defects**:

### Defect 1 (P0 — Deterministic 1-Hour / `3600 s` Wi-Fi + Modem Kill Switch)
- **Cmdline:** `f44-work/f44_08_mac13_pack_and_harvest/mac13_f44_cmdline.txt` passes:
  `vayu_modem=3 vayu_modem_listen=3600 vayu_modem_chan=1 vayu_modem_keep_wifi=1 vayu_modem_fw_wait=30 ... vayu_wifi_recover=1 ... vayu_wifi_awdl=1 vayu_mac_airdrop=1`
- **Exact kernel path (`mac-f12/tree/bsd/dev/vayu_modem.c`):**
  - Unlike `i16-f12/tree/bsd/dev/vayu_modem.c` (which added `vayu_modem_keep=1`, `vayu_modem_fw_wait`, `vayu_modem_ssr`, and `quiesced` on Dec 8), `mac-f12/tree/bsd/dev/vayu_modem.c` (Nov 24) has **no persistent listen mode**.
  - `step_link()` (`vayu_modem.c:327–347`) starts `vayu_wifi_start(&qrtr, listen_s)` and executes a **finite** loop `for (s = 1; s <= listen_s; s++)` (`:328`), sleeping 1 s/iteration. Even if raised, `vayu_modem_init()` (`:431–433`) hard-clamps `listen_s <= 86400` ("the 24-hour timer").
  - When MPSS stays healthy for `listen_s = 3600 s` (**1 hour**), the loop exits with `modem_fatal == false`.
  - At `vayu_modem.c:359–370`:
    ```c
    if (modem_fatal && keep_wifi != 0) { ... }
    else { vayu_wifi_stop(); }          /* :364 — UNCONDITIONALLY CALLED AT T=3600s! */
    ...
    if (!(modem_fatal && keep_wifi != 0)) {
        vayu_qrtr_detach(&qrtr);        /* :369 — DETACHES QRTR AT T=3600s! */
    }
    ```
    Because `keep_wifi` (`vayu_modem_keep_wifi=1`) is gated on `modem_fatal == true`, a **healthy** 1-hour expiry falls into `else` and kills Wi-Fi and QRTR!
  - `modem_thread()` (`vayu_modem.c:401–409`) then executes `vayu_glink_down(&glink)` (`:402`), TrustZone PAS shutdown `vayu_pas_stop(&mpss, "the probe is over")` (`:405`), and terminates `modem_thread` (`:409`).
- **Cascade inside `vayu_wifi_stop()` (`vayu_wifi.c:5300–5419`):**
  - Sets `wifi_started = false; wifi_stopping = true; wlfw.stop = true;` (`:5311–5321`).
  - `vayu_wifi_ce_abort()` (`vayu_wifi.c:4271`) returns `VAYU_CE_ABORT_STOP` → `htcc_scan_wait()` (`vayu_wifi_htc_connect.c:634–643`) returns `-1` → `vayu_sta_run()` (`vayu_wifi_sta.c:2386–2411`) breaks out of its service loop, sets `req.service = false` (subsequent Apple80211 requests return `ENODEV`), calls `vayu_net_stop()` (`:2402`), `vayu_ap_stop()` (`:2407` → `vayu_net_ap_detach()` → `ifnet_detach(apnet.ifp)` at `vayu_wifi_net.c:1565`), and `vayu_awdl_stop()` (`:2408` → `awdl_hb_stop()`, `awdl.up = false; awdl.ops = NULL;` at `vayu_wifi_awdl.c:1143–1155`).
  - `vayu_wifi_ce_teardown()` (`vayu_wifi.c:5357` → `vayu_wifi_ce.c:1037–1065`) zeroes every CE ring base/size (`ce_quiesce("teardown")`) and sets `ce.quarantined = true`, permanently killing WCN3990 for the rest of the boot.

### Defect 2 (P0 — Missing `vayu_modem_fw_wait` Boot Race & Exact `ifnet_detach()` Forensic Audit)
- Full-tree grep of every `ifnet_detach(` in `mac-f12/tree` confirms:
  - `bsd/dev/hakios.net.c` (`en0`) **never** calls `ifnet_detach()` anywhere in the kernel (`en0` is created via `ifnet_allocate_extended()` + `ifnet_attach()` at `hakios.net.c:389–402`, not `if_clone`, so neither userspace `SIOCIFDESTROY` nor any BSD path detaches `en0` once attached).
  - The ONLY Wi-Fi `ifnet_detach()` calls in `bsd/dev/` are `bsd/dev/vayu_wifi_awdl.c:1077` (`vayu_awdl_iface_delete()`, invoked via `bsd/dev/hakios.apple80211.c:1040` `SIOCSA80211` `VIRTUAL_IF_DELETE` type `95`) and `bsd/dev/vayu_wifi_net.c:1565` (`vayu_net_ap_detach()` for `ap1`).
- Consequently, seeing **both `en0` AND `awdl0` completely absent** from `ifconfig -a` during the separate 6h51m harvest boot (`probe_mac13_f44b_harvest.py`, booted at `05:41` after the `+245s` `mac13_f44b_5140.log` run at `05:35`) also exposes a **boot-time non-attach race**:
  - `mac13_f44_cmdline.txt` passes `fw_part=1 vayu_modem_fw_wait=30`, expecting `vayu_modem.c` to wait up to 30 s for `fw/modem.mdt`.
  - **`mac-f12/tree/bsd/dev/vayu_modem.c` does NOT parse or implement `vayu_modem_fw_wait` at all!** `modem_thread()` (`vayu_modem.c:376–387`) waits only for `rootvnode != NULLVP` (ramdisk `md0`), then immediately invokes `step_up()` → `vayu_pas_load(&mpss)` (`:281`) → `image_check()` (`vayu_pas.c:2041`) → `hakios_image_file("fw", "modem.mdt")`. If `fw_part=1` storage is not yet ready, `vayu_pas_load()` fails immediately, `step_link()` / `vayu_wifi_start()` never run, and **neither `en0` nor `awdl0` ever attaches** (leaving only `lo0` and `en2` in `ifconfig -a`).
  - Similarly, `wifi_reattach` defaults to `0` (`vayu_wifi.c:5104`), so a single transient boot-time WLFW/FW_READY failure exits `wlfw_thread` permanently before `vayu_net_sta_attach()` (`vayu_wifi_htc_connect.c:738`) and `vayu_awdl_set_scan_ops()` (`vayu_wifi_htc_connect.c:687`) ever attach `en0` or `awdl0`.

### Defect 3 (P1 — `modem_thread()` Tears Down GLINK/MPSS Underneath `vayu_modem_keep_wifi=1`)
- Even on a modem FATAL where `step_link()` (`vayu_modem.c:359–370`) honors `vayu_modem_keep_wifi=1` and skips `vayu_wifi_stop()` and `vayu_qrtr_detach()`, returning to `modem_thread()` (`vayu_modem.c:401–406`) **unconditionally** calls `vayu_glink_down(&glink)` (`:402`) and `vayu_pas_stop(&mpss, "the probe is over")` (`:405`), collapsing MPSS/GLINK underneath the running WLAN driver.
- Additionally, `vayu_modem_quiesce()` (`vayu_modem.c:413–418`) did not set a `quiesced` flag to break out of a persistent listen loop cleanly on reboot/shutdown.

### Defect 4 (P1 — Fixed `wifi_recover=1` Cap Exhausts Over Multi-Hour Uptime)
- `vayu_wifi.c:294, 5050–5069, 5138–5146` hard-caps `wifi_recover` at `1` (max `3`) with no healthy-uptime budget reset and no backoff. Over 6–24h+ runs, more than 1 WCN3990 PFR / SMP2P early-crash permanently exhausts recovery and terminates `wlfw_thread`.

### Defect 5 (P1 — `awdl0` Spurious `ifnet_detach()` + Dead Post-Recovery Re-Arm)
- `bsd/dev/hakios.apple80211.c:1030–1042` (`VIRTUAL_IF_DELETE` type `95`) unconditionally calls `vayu_awdl_iface_delete()` (`vayu_wifi_awdl.c:1058–1080`) → `HakiosWLANAWDLStop()` + `(void)ifnet_detach(ifp)` (`:1077`), removing `awdl0` from `ifconfig -a` whenever userspace (`airportd`/idle sweep) deletes it after a transient radio stop/reset.
- On K29 PFR recovery, `vayu_awdl_reset()` (`vayu_wifi_awdl.c:271–293`) stops the AirDrop heartbeat and sets `awdl.up = false` while leaving `awdl.attached = true`. When recovery calls `vayu_awdl_set_scan_ops()` → `vayu_awdl_iface_create()` (`:1008–1011`), it hits `if (awdl.attached && awdl.ifp != NULL) return 0;` and returns early **without** restoring `awdl.up = true`, `IFF_UP | IFF_RUNNING`, or restarting `awdl_hb_start()`.

---

## 2. Deliverables & Design (`vayu_wifi_persist=1`, Default `0`)

| File | Purpose |
|---|---|
| [`vayu_mac13_wifi_persist_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_04_mac13_wifi_persist/vayu_mac13_wifi_persist_f46_logic.h) | Pure C11 freestanding logic header (`-DKERNEL` + host `-Wpedantic -Werror` clean): persistent listen predicate, hourly heartbeat, `fw_wait` clamp/default (30 s), `keep_wifi` + MPSS teardown guard, rolling PFR recovery window (resets after 5 min healthy uptime, max 8 consecutive fast crashes with 1s→15s backoff), boot `reattach` floor (3), and `awdl0` delete-guard + post-recovery re-arm. |
| [`apply_f46_04_mac13_wifi_persist.py`](file:///home/vlad/brawl2/f46-work/f46_04_mac13_wifi_persist/apply_f46_04_mac13_wifi_persist.py) | Brace-checked, 2-pass idempotent opt-in patcher (`/* F46_04_MAC13_WIFI_PERSIST */`) installing the logic header into `bsd/sys/` and patching `bsd/dev/vayu_modem.c`, `bsd/dev/vayu_wifi.c`, and `bsd/dev/vayu_wifi_awdl.c` under `--kernel-tree`. Default `vayu_wifi_persist=0` preserves exact legacy behavior across every path. |
| [`test_f46_04.c`](file:///home/vlad/brawl2/f46-work/f46_04_mac13_wifi_persist/test_f46_04.c) | Host C11 ASan+UBSan unit test suite (147 assertions) covering legacy parity, 6h51m (`24,660 s`) & multi-day simulation, `quiesced` shutdown safety, `fw_wait`, MPSS teardown guard, 20× sporadic PFR recovery across 10 h, 8-crash loop bounding + backoff, and `awdl0` delete/re-arm logic. |
| [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_04_mac13_wifi_persist/REPORT.md) | This root-cause and verification report. |

---

## 3. Verification Results

All checks executed without modifying any live tree on `build` (patcher verified on a temporary `/tmp` copy of `mac-f12/tree/bsd/dev/{vayu_modem,vayu_wifi,vayu_wifi_awdl}.c` that was cleaned up immediately on exit):

| Check | Result |
|---|---|
| `apply_f46_04_mac13_wifi_persist.py --check` (dry-run against live `mac-f12/tree` files) | **PASS** (`vayu_modem.c` +3209 B, `vayu_wifi.c` +1446 B, `vayu_wifi_awdl.c` +1000 B, brace/paren balanced) |
| Patcher Pass 1 + Pass 2 idempotency (`sha256sum` diff across all 4 files) | **PASS** (`IDEMPOTENT_SHA256_EXACT_MATCH`) |
| `test_f46_04.c` — GCC 11.4 `-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` | **PASS: 147 / 147 (0 failed)** |
| `test_f46_04.c` — Clang 14.0 `-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` (`setarch -R` for Ubuntu 22.04 Clang 14 + Linux 6.x ASLR) | **PASS: 147 / 147 (0 failed)** |
| `test_f46_04.c` — Clang 14.0 `-fsanitize=undefined` (native ASLR) | **PASS: 147 / 147 (0 failed)** |
| `vayu_mac13_wifi_persist_f46_logic.h` `-DKERNEL -Wall -Wextra -Werror -Wpedantic` include check (GCC 11.4 + Clang 14.0) | **PASS** |

---

## 4. Integration Note (Next macOS 13.4 Build)

1. Apply `apply_f46_04_mac13_wifi_persist.py --kernel-tree <staging-mac-f12-tree>` during the kernel build.
2. Add **`vayu_wifi_persist=1`** to the macOS 13.4 boot-args (keeping existing `vayu_modem=3 vayu_modem_listen=3600 vayu_modem_keep_wifi=1 vayu_modem_fw_wait=30 vayu_wifi_recover=1 vayu_wifi_awdl=1 vayu_mac_airdrop=1`).
   - With `vayu_wifi_persist=0` (or omitted), every modified path retains exact legacy behavior.
   - With `vayu_wifi_persist=1`, `vayu_modem` waits for `fw/modem.mdt`, stays up past 1h/6h51m/24h (logging hourly heartbeats and exiting cleanly on `vayu_modem_quiesce()`), `vayu_wifi` recovers across long-run PFRs with bounded backoff, and `awdl0` survives both spurious `VIRTUAL_IF_DELETE` and post-PFR re-arming.

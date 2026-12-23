# Track F47-09 Report — `i27-f46` `2.0 KB` Screenshot Forensics, `f47` Cmdline Budget, and `verify_f47_artifacts.py --strict-f47`

**Status:** COMPLETE (100% read-only against live `build`, `macbuild`, and `gunwest` trees; zero phone/adb/fastboot commands; zero DualSense/gamepad code; zero secrets).

Deliverables in `/home/vlad/brawl2/f47-work/f47_09_cmdline_verify_i27shot/`:
- [F47_CMDLINE_BUDGET.md](file:///home/vlad/brawl2/f47-work/f47_09_cmdline_verify_i27shot/F47_CMDLINE_BUDGET.md) — exact byte-by-byte before/after cmdline tables with C `file:line` citations for all 3 OSes.
- [verify_f47_artifacts.py](file:///home/vlad/brawl2/f47-work/f47_09_cmdline_verify_i27shot/verify_f47_artifacts.py) — upgraded validator & SHA-256 manifest gate with `--strict-f47` (`--self-test` PASS: 27/27 local, 32/32 with read-only `gunwest:/home/gun/vayu-claude/part4/f46-probe`).
- [REPORT.md](file:///home/vlad/brawl2/f47-work/f47_09_cmdline_verify_i27shot/REPORT.md) — this report.

---

## 1. Root Cause: Why `i27_f46_lock_upright.png` Was `1,965 B` (`2.0 KB`)

### Forensic Evidence
1. **PNG payload inspection** (`gunwest:/home/gun/vayu-claude/part4/f46-probe/i27-f46-final-run/i27_f46_lock_upright.png` AND `i27-f46-bisect-A-run/i27_f46_lock_upright.png`):
   - Size: `1,965 B`, `540x1200`, 8-bit RGB, decompressed IDAT: `1,945,200 B`.
   - **`nonzero bytes: 0`, `unique byte values: 1 ([0])`** — literally 100% solid `#000000` black.
   - By comparison, `f45`'s `i27_f45_lock_upright.png` (`70,520 B`, 18.5% nonzero) was **not** the Lock Screen either — visual inspection shows it was the **UEFI/loader boot console text** (`nvt-qup`, `vayu-bt`, `cmdline`, `jumping to XNU`) because `f45` had **`0 swaps, 0 presents`**!
2. **Exact kernel timeline** (`i27_f46_final_5140.log`, `14,320` lines):
   - `L1891`: `VAYU EYES: listening on TCP 5142 of en2 alone...` (note: `vayu_eyes.c` never prints on `snap`, only on `tap`/`swipe`/`button`/`home`/`stream` — `eyes_grab()` reads `hakios_fb_scanned()` directly).
   - `L8253-8260`: `backboardd asks for the display on` -> `vayu-wled: backlight on`.
   - `L11223-11514`: **`backboardd` DID present live frames** onto `surface 1` (`0x9c000000`, `1080x2400` BGRA): `71 swaps, 69 presents`, then `30 swaps, 27 presents` (`surface 47` repeatedly dropped with `GPU is not done with it (fence 125..141) after 12 ms: not shown`).
   - `L11571-11584`: `SWEET FB: backboardd asks for the display off` -> `vayu-wled: backlight off (0x46 0x80 -> 0)` -> `display-power: off: INTF1 stopped (frame 16725)` -> `VAYU FB120: the ticks now come from the 60 Hz timer`.
   - `L11961`: `VAYU EYES: ok tap 540 1200 80 ms: 2 digitizer events, 81 ms` — a bare `tap` was sent while display was OFF (`wake_on_touch` is NOT enabled!), which does **not** wake iOS 27.
   - `L12292`: 43 more swaps / 40 presents while fading out; `L12538-14263`: `0 swaps, 0 presents`; `L13793`: `INTF1 timing engine OFF, 0 frames in 1001081 us`.
   - Same exact pattern in `i27-f46-bisect-A-run/i27_f46_bisect_A_5140.log` (`L11845: display off`, `1,965 B` all-zero PNG).
3. **Why the pixels became strictly `0x00` (not the last frame or boot text):**
   - In `macbuild:vayu-shared/iokit/Kernel/arm/SweetFramebuffer.cpp:1066-1091`, when `RequestPowerChange(0)` (`display off`) fires **without** `sweet_fb_idle_dark` (`vayu_sleep_wake27=1`), `vsyncFired()` explicitly **fades the boot framebuffer `0x9c000000` to pure zeros in 7 vsync steps**:
     ```cpp
     row[x] = step < 6 ? (row[x] >> 1) & 0x7f7f7f7f : 0;
     ```
   - `vayu_eyes.c:472` (`eyes_grab()`) reads `hakios_fb_scanned()` (`0x9c000000`) verbatim — so `eyes.py shot` succeeded over TCP 5142, faithfully returning the zeroed framebuffer (`1,965 B` zlib-compressed RGB PNG)!
   - Furthermore, `i27_f46_lock_upright.png` was captured with bare `eyes.py shot ... --div 2` without first calling `eyes.py look` or `eyes.py wake` (and `i27_f46_final_run` log birth was `09:40:17`, PNG birth `09:40:34` — only 17 s after the drain attached).

### Exact `eyes.py` Capture Sequence for `i27-f47` (Lock Screen + Home + `Settings -> General -> About`)

Always check `display on/off` via `eyes.py look` (never guess from `lit` pixels — per `eyes.py:362`, a black wallpaper Lock Screen only lights ~0.5% of pixels, so pressing `power` blindly turns a lit display OFF!). Wait until `5140` shows `SWEET FB: swap` > 0 (or `VAYU FB120: ... presents` > 0), then:

```bash
EYES=/home/gun/vayu-claude/eyes/eyes.py

# 1. Check display power & lit pixels cheaply (1/8 RGB565 + /info "display on|off")
python3 "$EYES" --os ios27 look

# 2. If output says "display off", press side button via `wake`?
#    NOTE: `eyes.py wake` ALSO performs the `home` swipe (unlocks to Home Screen!).
#    So to capture the LOCK SCREEN FIRST, do NOT run `wake` yet:
#    If "display off": send `power` once (safe SOS-guarded) and wait for SpringBoard to paint:
python3 "$EYES" --os ios27 power && sleep 3
python3 "$EYES" --os ios27 settle 8
python3 "$EYES" --os ios27 look   # verify: "display on" AND lit > 0 (reject if all-zero!)
python3 "$EYES" --os ios27 shot i27_f47_lock.png --div 2

# 3. Unlock Lock Screen -> Home Screen (no passcode):
python3 "$EYES" --os ios27 wake   # sees "display on", skips power, sends `home` gesture
sleep 2 && python3 "$EYES" --os ios27 settle 8
python3 "$EYES" --os ios27 shot i27_f47_home.png --div 2

# 4. Open Settings -> General -> About (no `open URL` agent on iOS 27 — inspect home shot
#    first to confirm exact icon grid coordinates, then tap Settings -> scroll/tap General -> About):
python3 "$EYES" --os ios27 tap <SETTINGS_X> <SETTINGS_Y> && sleep 2 && python3 "$EYES" --os ios27 settle 8
python3 "$EYES" --os ios27 shot i27_f47_settings.png --div 2
# Repeat tap for General and About after confirming coordinates in the previous PNG.
```

> **Note:** Reject any captured PNG if `file size <= 4096 B` or `nonzero_pixels == 0` and immediately check `eyes.py look` + `VAYU FB120: ... presents` in `5140.log`.

---

## 2. `f47` 3-OS Cmdline Budget Summary

Full byte-by-byte tables with C `file:line` citations are in [F47_CMDLINE_BUDGET.md](file:///home/vlad/brawl2/f47-work/f47_09_cmdline_verify_i27shot/F47_CMDLINE_BUDGET.md).

| OS | `f46` Live Worst | Reclaimed (Verified) | `f47` Recommended Tier 1 | Worst / `4,095` | Margin to `3,950` | Tier 2 Option |
| --- | ---: | ---: | --- | ---: | ---: | --- |
| `i16` | `3,939 B` (`+11`) | **`-111 B`** (6 toks) | `vayu_airdrop_f47=1 vayu_cam_flash_settle=1` (`+43 B`) | **`3,871 B`** | **`+79 B`** | `vayu_f47=1` umbrella -> **`3,839 B` (`+111 B`)** |
| `i27` | `3,950 B` (`+0`) | **`-80 B`** (5 toks) | `vayu_airdrop_f47=1 vayu_ir_pins=1 vayu_ir=1` (+ `vayu_cam27_05x=1`) | **`3,914 B`** (`+36`) / **`3,931 B`** (`+19`) | **`+19..+36 B`** (no `cam27`: **`3,776 B`, `+174 B`**) | Offload `sweetinject=` (`-556 B`) -> **`3,375 B` (`+575 B`)** |
| `mac13` | `3,932 B` (`+18`) | **`-125 B`** (7 toks) | `vayu_airdrop_f47=1 macos_f47_polish=1` (`+38 B`) | **`3,845 B`** | **`+105 B`** | Offload `macos_metal_clients=` (`-229 B`) -> **`3,616 B` (`+334 B`)** |

**Key findings:**
- Umbrella'ing `vayu_bt_adv_bridge=2` under `vayu_airdrop_f47=1` saves **21 B** on all 3 OSes and is **mandatory on `i27`** (explicit `vayu_bt_adv_bridge=2` + `vayu_cam27_05x=1` hits `3,952 B`, failing the `<= 3,950 B` gate by `2 B`!).
- `i27` live `f46` used `vayu_venus27=2 vayu_venus_vt=2 vayu_venus_pwr=4 vayu_venus_hfi=1` (there is no `vayu_venus=1` on `i27`) and was **missing `vayu_ir_pins=1`** (`loader.c:6521`).

---

## 3. `verify_f47_artifacts.py --strict-f47` Verification

Preserves all `f46` safety invariants (`sda35@3686399` layout guard, `vayu_ruca_scoped=2` on both iOSes, `vayu_usb_stable=1` on all 3, zero cross-OS contamination, zero DualSense/gamepad tokens, zero secret leaks, `<= 3,950 B` worst-case cmdline, CRC-32/SHA-1/SHA-256/XNUP checks) and adds:
- `vayu_en2_isolate=1` required on **all 3 OSes** (upgraded from `i16`-only in `f46`).
- `metal_cc=3` required on `i27`, `metal_cc=220` required on `mac13`.
- `--strict-f47` enforces `vayu_airdrop_f47=1` + `vayu_cam_flash_settle=1` (or `vayu_f47=1`) on `i16`; `vayu_airdrop_f47=1` + `vayu_ir_clk=1` + `vayu_ir_pins=1` + `vayu_ir=1|vayu_ir27=1` + `vayu_venus_vt=1|2` (`vayu_venus_pwr=4` explicit or implied) + `vayu_cam27=1` when `vayu_cam27_05x=1` on `i27`; `vayu_airdrop_f47=1` + `macos_f47_polish=1` on `mac13`.
- Context-aware `REDUNDANT_BY_OS` reporting matching our source-verified reclaims.
- Accepts both `hakios-vayu-f47-manifest-v1` (written) and legacy `hakios-vayu-f46-manifest-v1` (verified).

**Test results:**
```
[verify_f47_artifacts --self-test] checks=27 fails=0
[REAL F46 READ-ONLY] triboot-f46-i16-daily-flash.img  os=i16   size= 27553792 B cmd=3559 (+typ=3834, +worst=3939/4095) reclaim=92 B errs=0 warns=0
[REAL F46 READ-ONLY] hkboot-ios27-f46-daily.slot      os=i27   size= 52506624 B cmd=3614 (+typ=3845, +worst=3950/4095) reclaim=49 B errs=0 warns=0
[REAL F46 READ-ONLY] i27-f46-daily-probe.img          os=i27   size= 22153216 B cmd=3614 (+typ=3845, +worst=3950/4095) reclaim=49 B errs=0 warns=0
[REAL F46 READ-ONLY] hkboot-macos-f46.slot            os=mac13 size= 61681664 B cmd=3367 (+typ=3827, +worst=3932/4095) reclaim=106 B errs=0 warns=0
[REAL F46 READ-ONLY] mac13-f46-probe.img              os=mac13 size= 28176384 B cmd=3367 (+typ=3827, +worst=3932/4095) reclaim=106 B errs=0 warns=0
[verify_f47_artifacts --self-test] checks=32 fails=0
```

# P7W4-03 Report — Meizu PRO 7 XNU-8796 SpringBoard Runtime Wiring Patcher

## Deliverables

All deliverables live exclusively inside `/home/vlad/brawl2/meizu-pro7-wave4/p7w4_03_sb_kernel_wiring/`:

1. `apply_pro7_sb_wiring.py` — Standalone, 2-pass SHA-256 idempotent, lexical-brace-checked patcher (`--tree`, `--check`, `--apply`, `--verify-applied`, `--print-hashes`) designed to run immediately after `apply_pro7_full_kernel.py --apply` on an `i16-f12/tree` shadow copy.
2. `test_p7w4_03_wiring.py` — Automated verification suite testing anchor uniqueness, C/C++ lexical balance, synthetic fixture end-to-end patching, optional real shadow-tree 2-pass SHA-256 idempotency, `--verify-applied`, preservation of upstream `P7_01_*` markers, and absence of any global `meizu_pro7_all` switch.
3. `REPORT.md` — This report.

---

## Wired Runtime Call-Sites (All Opt-In, Default `0` -> Zero Overhead / Zero Behavior Change on `vayu` & QEMU)

| # | Target File | Patch Marker(s) | Opt-In Boot-Arg Gate (Default `0`) | Runtime Wiring Behavior | Default (`0`) Impact |
|---|---|---|---|---|---|
| 1 | `iokit/Kernel/MiniIOMobileFramebuffer.cpp` | `P7W4_03_FB_VSYNC_DECL`, `P7W4_03_FB_VSYNC_START`, `P7W4_03_FB_VSYNC_PRESENT` | `meizu_fb_vsync=1`, `meizu_fb_pm=1`, `meizu_touch_boost=1`, `meizu_flip_wake=1` | Calls weak `meizu_pro7_display_vsync_pm_init(fbPa, fPanelWidth, fPanelHeight, fRowBytes, vramEst)` in `IOMobileFramebuffer::start()`, marks `MTK_PRO7_SUBSYS_VSYNC_PM` (`1u << 26`), aligns `gModeHz = 60` before `publishModes()` when `meizu_fb_vsync=1` (arming `hakios_vsync_{next,frame,line}` 60 Hz pacing + Samsung d53g AMOLED DCS `hakios_display_{power,brightness}` hooks), and routes `IOMobileFramebuffer::show()` present to weak `meizu_pro7_display_present()` (preserving `P7_01_MEIZU_FB_PRESENT` fallback to `mtk_meizu_fb_present(0u)` when only `meizu_fb=1\|2` is set). | `0` calls, `0` MMIO, `gModeHz` unchanged. |
| 2 | `bsd/dev/hakios.input.c` | `P7W4_03_INPUT_TOUCH_BOOST_DECL`, `P7W4_03_INPUT_TOUCH_BOOST_CALL`, `P7W4_03_INPUT_TOUCH_BOOST_INIT` | `meizu_touch_boost=1` | Caches `meizu_touch_boost` once in `hakios_input_init()`. Outside `touch_lock` after `wakeup(&touch_queue)` in `touch_post()`, invokes weak `meizu_pro7_display_on_touch(type == HAKIOS_TOUCH_DOWN, false)` on `HAKIOS_TOUCH_DOWN`/`HAKIOS_TOUCH_MOVE` (exact 2-arg signature matching `mtk_pro7_display_vsync_pm.c`). | Single predicted-not-taken branch (`g_meizu_touch_boost == 0`), `0` calls. |
| 3 | `bsd/dev/hakios.audio.c` | `P7W4_03_AUDIO_DECL`, `P7W4_03_AUDIO_SINK_GUARD`, `P7W4_03_AUDIO_PCM_HOOK`, `P7W4_03_AUDIO_VOL_HOOK`, `P7W4_03_AUDIO_INIT_GATE`, `P7W4_03_AUDIO_DISPATCH`, `P7W4_03_AUDIO_BRIDGE_FALLBACK` | `meizu_audio=1\|2` | Parses `meizu_audio=1\|2` in `hakios_audio_init()`, bypasses Qualcomm `hakios_speaker_init()` & `vayu_audio_init()` so `/dev/hakios-audio` and `/dev/hakios-mic` belong exclusively to `mtk_pro7_audio_hal_bridge`, protects `"mtk-pro7-audio-bridge"` sink ownership in `hakios_audio_set_sink()`, accounts PCM frames in `audio_play()` and CoreAudio HAL volume updates in `audio_ioctl(HAKIOS_AUDIO_SET_VOLUME)` (preserving the bridge's 10 ms anti-pop ramp, `-6 dB` HP cap, and `-18 dB` TFA98xx clamp), and guarantees weak `mtk_pro7_audio_hal_bridge_init()` fallback if sink is not yet armed. | Stock `hakios_speaker_init()` & `vayu_audio_init()` run unchanged; `0` overhead. |
| 4 | `bsd/dev/vayu_bt.c` | `P7W4_03_BT_INCL`, `P7W4_03_BT_DECL`, `P7W4_03_BT_INIT_HOOK` | `meizu_connsys_bt=2` | In `vayu_bt_init()`, when `meizu_connsys_bt == 2u`, registers `/dev/vayu-bt` (`0660`, `cdevsw_setkqueueok`, skipped if `meizu_bt_vayu_alias != 0` to prevent devfs collision) backed by `vayu_bt_meizu_cdevsw` (`open`, `close`, `read`, `write`, `ioctl`, `select`) dispatching directly to weak `mtk_pro7_bt_vayu_{hook_active,dispatch_tx,dispatch_rx,poll_flags}`, and returns before touching any Qualcomm WCN3990/QUP/TLMM/RPMh state. | `0` devfs nodes, `0` interference on Qualcomm `WCN3990`. |
| 5 | `bsd/dev/vayu_usbnet.c` | `P7W4_03_USBNET_SSUSB_CLK` | `meizu_usb=1 && meizu_clks_fix=1` | Right before `if (mtk_usbnet_init())` in `vayu_usbnet_init()`, invokes weak `mtk_pro7_clk_enable_ssusb()` so MT6757CD SSUSB clocks/TOPAXI are ungated before `mtk_mtu3.c` touches `0x11270000`. | `0` calls, `0` MMIO. |
| 6 | `bsd/dev/mtk_mali_t880.c` | `P7W4_03_MALI_REDWOOD_START` | `meizu_mali=1\|2` | Aligns `meizu_mali_thread()` with Wave-3 `RedwoodMali.cpp` (`mtk_mali_iokit_hw_enabled()`), invoking strong `RedwoodMaliStart()` when `g_dev.ready && meizu_mali_hw_allowed(&g_dev.boot)` (`meizu_mali=1\|2`) so `"RedwoodMali"` is published in IORegistry whenever Mali-T880 bringup reaches step 6/6. | `meizu_mali=0` returns immediately in `meizu_mali_init()` (`0` MMIO, `0` thread). |

---

## 2-Pass SHA-256 Idempotency Proof (`i16-f12/tree` Shadow Copy, Post `apply_pro7_full_kernel.py --apply`)

Verified inside ephemeral shadow `TD=$(mktemp -d /mnt/rb3/hakios-spill/p7w4_03.XXXXXX)` (auto-cleaned via `trap "rm -rf $TD" EXIT`):
- `apply_pro7_full_kernel.py --apply`: `OK: 74 targets processed in --apply mode.`
- `test_p7w4_03_wiring.py --tree "$TD/tree"`:
  - Negative guards (duplicate anchor + unbalanced brace): **PASS**
  - Synthetic fixture (unpatched `--verify-applied` fail, `--check`, Pass 1 == Pass 2 SHA-256, `--verify-applied` pass): **PASS**
  - Real `i16-f12/tree` shadow copy (unpatched `--verify-applied` fail, `--check` non-mutating, Pass 1 `6/6 patched`, Pass 2 `6/6 already` with identical SHA-256, `--verify-applied` `6/6 already`, lexical balance OK): **PASS**

| Target File | Pass 1 == Pass 2 SHA-256 | Pass 1 | Pass 2 | `--verify-applied` |
|---|---|---|---|---|
| `iokit/Kernel/MiniIOMobileFramebuffer.cpp` | `4b1d92f217e285f01a73d5dbb12ce13a4612d7ce16159ad5c4ab1ad54bd3b992` | `patched` | `already` | `already` |
| `bsd/dev/hakios.input.c` | `1eb2e4d200c5bffb919c9f2f170d92eb1d3d7ddeb3111ed0b8709c628d195a2f` | `patched` | `already` | `already` |
| `bsd/dev/hakios.audio.c` | `45e66c5af2a5dfe1b5f8154bfedccdc73d12d820dcc21991535648577de92487` | `patched` | `already` | `already` |
| `bsd/dev/vayu_bt.c` | `40c47e407d032d475ac7e250467e18b0f2e54ff6ac4297513f082fee929690e2` | `patched` | `already` | `already` |
| `bsd/dev/vayu_usbnet.c` | `2b5f1183e5ab1439996e25838af33f878e137267340548c62dbfbf1ec4db3b30` | `patched` | `already` | `already` |
| `bsd/dev/mtk_mali_t880.c` | `8b6d76b6b2a70ffc3b9aa8b1e65d375c152901dc71b73b0422cb9313485e3643` | `patched` | `already` | `already` |

---

## Real `xnu-clang++` / `xnu-clang` Compilation & ARMv8.0 (`0 PAN` / `0 LSE`) Audit

Compiled all 6 patched XNU translation units on `build` VM using the exact `i16-f12` `DEVELOPMENT_ARM64_BCM2837` `.CFLAGS` / `.CXXFLAGS` with `-Xclang -target-feature -Xclang +pan` stripped and `-mcpu=cortex-a53 -mno-outline-atomics -DMEIZU_MTK_ARMV80_PRO7=1 -DMEIZU_MTK_BOARD_PRO7=1` added, then audited every Mach-O `.o` via `llvm-objdump -d` and `nm`:

| Object | Compiler | Mach-O Size | Warnings | PAN Insns | LSE Insns | Key Wired Symbols (`nm`) |
|---|---|---|---|---|---|---|
| `MiniIOMobileFramebuffer.o` | `xnu-clang++` | `503,168 B` | `0` | **`0`** | **`0`** | `U _meizu_pro7_display_vsync_pm_init`, `U _meizu_pro7_display_present` |
| `hakios.input.o` | `xnu-clang` | `43,168 B` | `0` | **`0`** | **`0`** | `b _g_meizu_touch_boost`, `U _meizu_pro7_display_on_touch` |
| `hakios.audio.o` | `xnu-clang` | `40,176 B` | `0` | **`0`** | **`0`** | `b _g_meizu_audio_mode`, `U _mtk_pro7_audio_hal_bridge_init` |
| `vayu_bt.o` | `xnu-clang` | `516,456 B` | `0` | **`0`** | **`0`** | `t _vayu_bt_meizu_{open,close,read,write,ioctl,select}`, `s _vayu_bt_meizu_cdevsw`, `U _mtk_pro7_bt_vayu_{hook_active,dispatch_tx,dispatch_rx,poll_flags}` |
| `vayu_usbnet.o` | `xnu-clang` | `106,088 B` | `0` | **`0`** | **`0`** | `U _mtk_pro7_clk_enable_ssusb` |
| `mtk_mali_t880.o` | `xnu-clang` | `125,976 B` | `0` | **`0`** | **`0`** | `U _RedwoodMaliStart` |

All ephemeral build objects and shadow directories were automatically deleted on exit (`0` binaries left in workspace or VM).

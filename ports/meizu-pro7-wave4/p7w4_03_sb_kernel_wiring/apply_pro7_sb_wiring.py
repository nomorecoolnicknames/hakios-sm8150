#!/usr/bin/env python3
"""
apply_pro7_sb_wiring.py — P7W4-03 Standalone, 2-Pass SHA-256 Idempotent,
Lexical-Brace-Checked XNU-8796 SpringBoard Runtime Wiring Patcher for Meizu PRO 7
(MT6757CD / Helio P25).

Designed to run cleanly right AFTER `apply_pro7_full_kernel.py --apply` on an
`i16-f12/tree` shadow copy. Wires ALL runtime call-sites strictly behind opt-in
Meizu PRO 7 boot-arguments (ALL default=0 -> ZERO MMIO, ZERO overhead, and
ZERO behavior change on Qualcomm `vayu` or QEMU `-cpu cortex-a53`!):

  1. iokit/Kernel/MiniIOMobileFramebuffer.cpp
     - Calls weak `meizu_pro7_display_vsync_pm_init(...)` when any of
       `meizu_fb_vsync=1`, `meizu_fb_pm=1`, `meizu_touch_boost=1`, or
       `meizu_flip_wake=1` is set; aligns `gModeHz = 60` before `publishModes()`
       when `meizu_fb_vsync=1` (arming 60 Hz RDMA0/TE VSYNC pacing and Samsung
       d53g AMOLED DCS sleep/wake & perceptual brightness hooks).
     - Routes frame present in `IOMobileFramebuffer::show()` through weak
       `meizu_pro7_display_present(...)` when `meizu_fb_vsync=1 || meizu_fb_pm=1`
       (preserving `mtk_meizu_fb_present(0u)` fallback for `meizu_fb=1|2` alone).
  2. bsd/dev/hakios.input.c
     - Caches `meizu_touch_boost` in `hakios_input_init()` and invokes weak
       `meizu_pro7_display_on_touch(type == HAKIOS_TOUCH_DOWN, false)` outside
       `touch_lock` on `HAKIOS_TOUCH_DOWN`/`HAKIOS_TOUCH_MOVE` events.
  3. bsd/dev/hakios.audio.c
     - Gates `meizu_audio=1|2` in `hakios_audio_init()` so Qualcomm `vayu`
       speaker/ADSP drivers are bypassed, locks `"mtk-pro7-audio-bridge"` sink
       ownership in `hakios_audio_set_sink()`, tracks CoreAudio HAL PCM frames
       and volume ioctl updates without bypassing CS43130/TFA98xx safety ramps,
       and guarantees weak `mtk_pro7_audio_hal_bridge_init()` fallback.
  4. bsd/dev/vayu_bt.c
     - Strictly behind `meizu_connsys_bt=2`, registers `/dev/vayu-bt` (when
       `meizu_bt_vayu_alias=0`) with kqueue support and dispatches
       open/read/write/ioctl/select directly to weak `mtk_pro7_bt_vayu_*`
       (ZERO interference on Qualcomm `WCN3990` when `meizu_connsys_bt!=2`).
  5. bsd/dev/vayu_usbnet.c
     - Invokes weak `mtk_pro7_clk_enable_ssusb()` BEFORE `mtk_usbnet_init()`
       when `meizu_usb=1 && meizu_clks_fix=1`.
  6. bsd/dev/mtk_mali_t880.c
     - Ensures `RedwoodMaliStart()` is invoked when `g_dev.ready` for BOTH
       `meizu_mali=1` and `meizu_mali=2` (`meizu_mali_hw_allowed(&g_dev.boot)`),
       matching `RedwoodMali.cpp` (`mtk_mali_iokit_hw_enabled()`).

SAFETY:
  - ZERO `meizu_pro7_all` switch (strict one-variable-per-run gating).
  - Pass 1 and Pass 2 of `--apply` produce byte-for-byte identical SHA-256 hashes.
  - Every patched file is verified for exact C/C++ {}, (), [] lexical balance.
"""

import argparse
import hashlib
import sys
from pathlib import Path
from typing import Dict, List, Tuple


TARGET_FILES = (
    "iokit/Kernel/MiniIOMobileFramebuffer.cpp",
    "bsd/dev/hakios.input.c",
    "bsd/dev/hakios.audio.c",
    "bsd/dev/vayu_bt.c",
    "bsd/dev/vayu_usbnet.c",
    "bsd/dev/mtk_mali_t880.c",
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def check_c_lexical_balance(text: str, label: str) -> Tuple[bool, str]:
    """Verify exact {}, (), [] lexical balance ignoring C/C++ comments and literals."""
    n = len(text)
    i = 0
    line = 1
    stack: List[Tuple[str, int]] = []
    pairs = {"{": "}", "(": ")", "[": "]"}
    closers = {"}": "{", ")": "(", "]": "["}

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if ch == "\n":
            line += 1
            i += 1
            continue

        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue

        if ch == "/" and nxt == "*":
            start_line = line
            i += 2
            closed = False
            while i + 1 < n:
                if text[i] == "\n":
                    line += 1
                if text[i] == "*" and text[i + 1] == "/":
                    i += 2
                    closed = True
                    break
                i += 1
            if not closed:
                return False, f"{label}:{start_line}: unterminated block comment"
            continue

        if ch in ('"', "'"):
            quote = ch
            start_line = line
            i += 1
            closed = False
            while i < n:
                c = text[i]
                if c == "\\":
                    if i + 1 < n and text[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if c == "\n":
                    break
                if c == quote:
                    i += 1
                    closed = True
                    break
                i += 1
            if not closed:
                return False, f"{label}:{start_line}: unterminated {quote} literal"
            continue

        if ch in pairs:
            stack.append((ch, line))
        elif ch in closers:
            if not stack or stack[-1][0] != closers[ch]:
                top = f"{stack[-1][0]}@{stack[-1][1]}" if stack else "EMPTY"
                return False, f"{label}:{line}: mismatched '{ch}' (stack top: {top})"
            stack.pop()
        i += 1

    if stack:
        top_ch, top_line = stack[-1]
        return False, f"{label}:{top_line}: unclosed '{top_ch}' ({len(stack)} open)"
    return True, "OK"


def apply_replace_once(
    text: str, marker: str, target: str, replacement: str, label: str
) -> Tuple[str, str]:
    if marker in text:
        return text, "already"
    count = text.count(target)
    if count == 0:
        raise RuntimeError(f"{label}: anchor not found for {marker}")
    if count > 1:
        raise RuntimeError(f"{label}: anchor matched {count} times (expected 1) for {marker}")
    return text.replace(target, replacement, 1), "patched"


def finalize_patch(
    path: Path, orig: str, cur: str, statuses: List[str], label: str, mode: str
) -> str:
    ok, msg = check_c_lexical_balance(cur, label)
    if not ok:
        raise RuntimeError(f"Lexical balance failed for {label}: {msg}")
    if mode == "verify":
        if any(s != "already" for s in statuses):
            raise RuntimeError(f"{label}: not fully applied ({statuses})")
        return "already"
    if mode == "apply" and cur != orig:
        path.write_text(cur, encoding="utf-8")
    return "already" if all(s == "already" for s in statuses) else "patched"


# ===========================================================================
# 1. iokit/Kernel/MiniIOMobileFramebuffer.cpp
# ===========================================================================

def patch_mini_iomobilefb(tree_root: Path, mode: str) -> str:
    rel = "iokit/Kernel/MiniIOMobileFramebuffer.cpp"
    p = tree_root / rel
    orig = p.read_text(encoding="utf-8")
    cur = orig
    statuses: List[str] = []

    decl_anchor = (
        "static bool\n"
        "meizuFbBrightnessHook(uint32_t permille)\n"
        "{\n"
        "\tuint32_t clamped = permille > 1000u ? 1000u : permille;\n"
        "\tuint8_t level = (uint8_t)((clamped * 255u + 500u) / 1000u);\n"
        "\treturn mtk_meizu_fb_set_backlight(level) == 0;\n"
        "}"
    )
    decl_repl = (
        decl_anchor
        + "\n/* P7W4_03_FB_VSYNC_DECL */\n"
        + 'extern "C" {\n'
        + "int  meizu_pro7_display_vsync_pm_init(uint64_t fb_phys, uint32_t width, uint32_t height,\n"
        + "                                      uint32_t row_bytes, uint64_t vram_size) __attribute__((weak));\n"
        + "int  meizu_pro7_display_present(uint32_t phys_addr, uint64_t frame_seq) __attribute__((weak));\n"
        + "}\n"
        + "static bool     gMeizuVsyncPmActive = false;\n"
        + "static bool     gMeizuVsyncPmHw     = false;\n"
        + "static uint64_t gMeizuFbPhys        = 0ULL;"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_FB_VSYNC_DECL */", decl_anchor, decl_repl, rel)
    statuses.append(st)

    start_anchor = '\tsetProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");'
    start_repl = (
        "\t/* P7W4_03_FB_VSYNC_START */\n"
        "\t{\n"
        "\t\tuint32_t mvsync = 0, mpm = 0, mtboost = 0, mflip = 0;\n"
        '\t\t(void)PE_parse_boot_argn("meizu_fb_vsync", &mvsync, sizeof(mvsync));\n'
        '\t\t(void)PE_parse_boot_argn("meizu_fb_pm", &mpm, sizeof(mpm));\n'
        '\t\t(void)PE_parse_boot_argn("meizu_touch_boost", &mtboost, sizeof(mtboost));\n'
        '\t\t(void)PE_parse_boot_argn("meizu_flip_wake", &mflip, sizeof(mflip));\n'
        "\t\tif ((mvsync != 0u || mpm != 0u || mtboost != 0u || mflip != 0u) &&\n"
        "\t\t    meizu_pro7_display_vsync_pm_init != NULL) {\n"
        "\t\t\tuint64_t fbPa = kvtophys((vm_offset_t)fBase);\n"
        "\t\t\tuint64_t vramEst = (uint64_t)fRowBytes * (uint64_t)fPanelHeight * 2ULL;\n"
        "\t\t\tif (meizu_pro7_display_vsync_pm_init(fbPa, fPanelWidth, fPanelHeight, fRowBytes, vramEst) == 0) {\n"
        "\t\t\t\tgMeizuFbPhys = fbPa;\n"
        "\t\t\t\tgMeizuVsyncPmActive = true;\n"
        "\t\t\t\tgMeizuVsyncPmHw = (mvsync != 0u || mpm != 0u);\n"
        "\t\t\t\tmtk_pro7_registry_mark_active(1u << 26);\n"
        "\t\t\t\tif (mvsync != 0u) {\n"
        "\t\t\t\t\tgModeHz = 60u;\n"
        "\t\t\t\t}\n"
        '\t\t\t\tIOLog("MiniIOMobileFramebuffer: meizu_pro7_display_vsync_pm armed "\n'
        '\t\t\t\t    "(vsync=%u pm=%u tboost=%u flip=%u pa=%#llx mode=%uHz)\\n",\n'
        "\t\t\t\t    mvsync, mpm, mtboost, mflip, (unsigned long long)fbPa, refreshHz());\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        + start_anchor
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_FB_VSYNC_START */", start_anchor, start_repl, rel)
    statuses.append(st)

    present_anchor = (
        "\t/* P7_01_MEIZU_FB_PRESENT */\n"
        "\tif (gMeizuFbActive) {\n"
        "\t\t(void)mtk_meizu_fb_present(0u);\n"
        "\t}"
    )
    present_repl = (
        "\t/* P7_01_MEIZU_FB_PRESENT */\n"
        "\t/* P7W4_03_FB_VSYNC_PRESENT */\n"
        "\tif (gMeizuVsyncPmHw && meizu_pro7_display_present != NULL) {\n"
        "\t\t(void)meizu_pro7_display_present((uint32_t)gMeizuFbPhys, (uint64_t)fSwapsShown + 1ULL);\n"
        "\t} else if (gMeizuFbActive) {\n"
        "\t\t(void)mtk_meizu_fb_present(0u);\n"
        "\t}"
    )
    cur, st = apply_replace_once(
        cur, "/* P7W4_03_FB_VSYNC_PRESENT */", present_anchor, present_repl, rel
    )
    statuses.append(st)

    return finalize_patch(p, orig, cur, statuses, rel, mode)


# ===========================================================================
# 2. bsd/dev/hakios.input.c
# ===========================================================================

def patch_hakios_input(tree_root: Path, mode: str) -> str:
    rel = "bsd/dev/hakios.input.c"
    p = tree_root / rel
    orig = p.read_text(encoding="utf-8")
    cur = orig
    statuses: List[str] = []

    decl_anchor = '/* P7_01_INPUT_INCL */\n#include "mtk_pro7_glue_shims.h"'
    decl_repl = (
        decl_anchor
        + "\n/* P7W4_03_INPUT_TOUCH_BOOST_DECL */\n"
        + "extern void meizu_pro7_display_on_touch(bool is_down, bool is_wake) __attribute__((weak));\n"
        + "static uint32_t g_meizu_touch_boost;"
    )
    cur, st = apply_replace_once(
        cur, "/* P7W4_03_INPUT_TOUCH_BOOST_DECL */", decl_anchor, decl_repl, rel
    )
    statuses.append(st)

    call_anchor = "\tlck_mtx_unlock(&touch_lock);\n\twakeup(&touch_queue);\n}"
    call_repl = (
        "\tlck_mtx_unlock(&touch_lock);\n"
        "\twakeup(&touch_queue);\n"
        "\t/* P7W4_03_INPUT_TOUCH_BOOST_CALL */\n"
        "\tif (__builtin_expect(g_meizu_touch_boost != 0u, 0) &&\n"
        "\t    meizu_pro7_display_on_touch != NULL &&\n"
        "\t    (type == HAKIOS_TOUCH_DOWN || type == HAKIOS_TOUCH_MOVE)) {\n"
        "\t\tmeizu_pro7_display_on_touch(type == HAKIOS_TOUCH_DOWN, false);\n"
        "\t}\n"
        "}"
    )
    cur, st = apply_replace_once(
        cur, "/* P7W4_03_INPUT_TOUCH_BOOST_CALL */", call_anchor, call_repl, rel
    )
    statuses.append(st)

    init_anchor = "\t/* P7_01_INPUT_HOOK */\n\tmtk_pro7_registry_bsd_input_hook();"
    init_repl = (
        "\t/* P7W4_03_INPUT_TOUCH_BOOST_INIT */\n"
        '\t(void)PE_parse_boot_argn("meizu_touch_boost", &g_meizu_touch_boost, sizeof(g_meizu_touch_boost));\n'
        + init_anchor
    )
    cur, st = apply_replace_once(
        cur, "/* P7W4_03_INPUT_TOUCH_BOOST_INIT */", init_anchor, init_repl, rel
    )
    statuses.append(st)

    return finalize_patch(p, orig, cur, statuses, rel, mode)


# ===========================================================================
# 3. bsd/dev/hakios.audio.c
# ===========================================================================

def patch_hakios_audio(tree_root: Path, mode: str) -> str:
    rel = "bsd/dev/hakios.audio.c"
    p = tree_root / rel
    orig = p.read_text(encoding="utf-8")
    cur = orig
    statuses: List[str] = []

    decl_anchor = '/* P7_01_AUDIO_INCL */\n#include "mtk_pro7_glue_shims.h"'
    decl_repl = (
        decl_anchor
        + "\n/* P7W4_03_AUDIO_DECL */\n"
        + "extern void mtk_pro7_audio_hal_bridge_set_call_active(bool active) __attribute__((weak));\n"
        + "static uint32_t g_meizu_audio_mode;\n"
        + "static bool     g_meizu_audio_bridge_sink;\n"
        + "static uint64_t g_meizu_audio_pcm_frames;\n"
        + "static uint32_t g_meizu_audio_vol_updates;"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_AUDIO_DECL */", decl_anchor, decl_repl, rel)
    statuses.append(st)

    pcm_anchor = (
        "\tif (audio_sink != NULL) {\n"
        "\t\ttaken = audio_sink(frames, count);\n"
        "\t\tstretch_lost += count - taken;\n"
        "\t}"
    )
    pcm_repl = (
        pcm_anchor
        + "\n\t/* P7W4_03_AUDIO_PCM_HOOK */\n"
        + "\tif (__builtin_expect(g_meizu_audio_bridge_sink, 0)) {\n"
        + "\t\tg_meizu_audio_pcm_frames += taken;\n"
        + "\t}"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_AUDIO_PCM_HOOK */", pcm_anchor, pcm_repl, rel)
    statuses.append(st)

    sink_anchor = (
        "void\n"
        "hakios_audio_set_sink(const char *name, hakios_audio_sink_t sink)\n"
        "{\n"
        "\tlck_mtx_lock(&audio_lock);\n"
        "\taudio_sink = sink;"
    )
    sink_repl = (
        "void\n"
        "hakios_audio_set_sink(const char *name, hakios_audio_sink_t sink)\n"
        "{\n"
        "\tlck_mtx_lock(&audio_lock);\n"
        "\t/* P7W4_03_AUDIO_SINK_GUARD */\n"
        "\tif (g_meizu_audio_mode != 0u) {\n"
        '\t\tbool is_pro7_bridge = (name != NULL && strcmp(name, "mtk-pro7-audio-bridge") == 0);\n'
        "\t\tif (is_pro7_bridge) {\n"
        "\t\t\tg_meizu_audio_bridge_sink = (sink != NULL);\n"
        "\t\t} else if (g_meizu_audio_bridge_sink && sink != NULL) {\n"
        "\t\t\tlck_mtx_unlock(&audio_lock);\n"
        '\t\t\tprintf("hakios-audio: keeping mtk-pro7-audio-bridge sink (ignoring %s while meizu_audio=%u)\\n",\n'
        '\t\t\t    name ? name : "?", g_meizu_audio_mode);\n'
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t}\n"
        "\taudio_sink = sink;"
    )
    cur, st = apply_replace_once(
        cur, "/* P7W4_03_AUDIO_SINK_GUARD */", sink_anchor, sink_repl, rel
    )
    statuses.append(st)

    vol_anchor = (
        "\tvolume_below = volume->below;\n"
        "\tvolume_muted = volume->muted != 0;\n"
        "\tvolume_generation++;"
    )
    vol_repl = (
        vol_anchor
        + "\n\t/* P7W4_03_AUDIO_VOL_HOOK */\n"
        + "\tif (__builtin_expect(g_meizu_audio_mode != 0u, 0)) {\n"
        + "\t\tg_meizu_audio_vol_updates++;\n"
        + "\t}"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_AUDIO_VOL_HOOK */", vol_anchor, vol_repl, rel)
    statuses.append(st)

    init_dispatch_anchor = (
        "\thakios_virtio_sound_init();\n"
        "\thakios_speaker_init();\n"
        "\tvayu_audio_init();"
    )
    init_dispatch_repl = (
        "\t/* P7W4_03_AUDIO_INIT_GATE */\n"
        "\t{\n"
        "\t\tuint32_t maud = 0u;\n"
        '\t\tif (PE_parse_boot_argn("meizu_audio", &maud, sizeof(maud)) &&\n'
        "\t\t    (maud == 1u || maud == 2u)) {\n"
        "\t\t\tg_meizu_audio_mode = maud;\n"
        "\t\t}\n"
        "\t}\n"
        "\thakios_virtio_sound_init();\n"
        "\t/* P7W4_03_AUDIO_DISPATCH */\n"
        "\tif (g_meizu_audio_mode == 0u) {\n"
        "\t\thakios_speaker_init();\n"
        "\t\tvayu_audio_init();\n"
        "\t}"
    )
    cur, st = apply_replace_once(
        cur, "/* P7W4_03_AUDIO_INIT_GATE */", init_dispatch_anchor, init_dispatch_repl, rel
    )
    statuses.append(st)

    fallback_anchor = "\t/* P7_01_AUDIO_HOOK */\n\tmtk_pro7_registry_bsd_audio_hook();\n}"
    fallback_repl = (
        "\t/* P7_01_AUDIO_HOOK */\n"
        "\tmtk_pro7_registry_bsd_audio_hook();\n"
        "\t/* P7W4_03_AUDIO_BRIDGE_FALLBACK */\n"
        "\tif (g_meizu_audio_mode != 0u && !g_meizu_audio_bridge_sink &&\n"
        "\t    mtk_pro7_audio_hal_bridge_init != NULL) {\n"
        "\t\tmtk_pro7_audio_hal_bridge_init();\n"
        "\t}\n"
        "}"
    )
    cur, st = apply_replace_once(
        cur, "/* P7W4_03_AUDIO_BRIDGE_FALLBACK */", fallback_anchor, fallback_repl, rel
    )
    statuses.append(st)

    return finalize_patch(p, orig, cur, statuses, rel, mode)


# ===========================================================================
# 4. bsd/dev/vayu_bt.c
# ===========================================================================

VAYU_BT_MEIZU_DISPATCH_BLOCK = """/* P7W4_03_BT_DECL */
extern bool     mtk_pro7_bt_vayu_hook_active(void) __attribute__((weak));
extern int      mtk_pro7_bt_vayu_dispatch_tx(const uint8_t *bytes, size_t len) __attribute__((weak));
extern size_t   mtk_pro7_bt_vayu_dispatch_rx(uint8_t *dst, size_t max_len) __attribute__((weak));
extern uint32_t mtk_pro7_bt_vayu_poll_flags(void) __attribute__((weak));

#define P7W4_BT_POLL_READABLE   (1u << 0)
#define P7W4_BT_POLL_WRITABLE   (1u << 1)
#define P7W4_BT_POLL_HUP        (1u << 2)
#define P7W4_BT_HCI_MAX_PKT     1032u

static struct selinfo g_meizu_bt_sel_rd;
static struct selinfo g_meizu_bt_sel_wr;
static int            g_meizu_bt_major = -1;
static void          *g_meizu_bt_node;

static int
vayu_bt_meizu_open(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused proc_t p)
{
	if (mtk_pro7_bt_vayu_hook_active == NULL || !mtk_pro7_bt_vayu_hook_active()) {
		return ENXIO;
	}
	return 0;
}

static int
vayu_bt_meizu_close(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused proc_t p)
{
	return 0;
}

static int
vayu_bt_meizu_read(__unused dev_t dev, struct uio *uio, int ioflag)
{
	uint8_t buf[P7W4_BT_HCI_MAX_PKT];
	user_ssize_t resid = uio_resid(uio);
	size_t want, got;

	if (resid <= 0) {
		return 0;
	}
	if (mtk_pro7_bt_vayu_dispatch_rx == NULL) {
		return ENXIO;
	}
	want = (size_t)resid;
	if (want > sizeof(buf)) {
		want = sizeof(buf);
	}
	got = mtk_pro7_bt_vayu_dispatch_rx(buf, want);
	if (got == 0u) {
		return (ioflag & IO_NDELAY) ? EAGAIN : 0;
	}
	return uiomove((caddr_t)buf, (int)got, uio);
}

static int
vayu_bt_meizu_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uint8_t buf[P7W4_BT_HCI_MAX_PKT];
	user_ssize_t resid = uio_resid(uio);
	size_t chunk;
	int err, rc;

	if (resid <= 0) {
		return 0;
	}
	if (mtk_pro7_bt_vayu_dispatch_tx == NULL) {
		return ENXIO;
	}
	chunk = (size_t)resid;
	if (chunk > sizeof(buf)) {
		chunk = sizeof(buf);
	}
	err = uiomove((caddr_t)buf, (int)chunk, uio);
	if (err != 0) {
		return err;
	}
	rc = mtk_pro7_bt_vayu_dispatch_tx(buf, chunk);
	if (rc == 0 && mtk_pro7_bt_vayu_poll_flags != NULL) {
		uint32_t mask = mtk_pro7_bt_vayu_poll_flags();
		if ((mask & P7W4_BT_POLL_READABLE) != 0u) {
			selwakeup(&g_meizu_bt_sel_rd);
		}
		if ((mask & P7W4_BT_POLL_WRITABLE) != 0u) {
			selwakeup(&g_meizu_bt_sel_wr);
		}
	}
	return rc;
}

static int
vayu_bt_meizu_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag,
    __unused struct proc *p)
{
	switch (cmd) {
	case TIOCGETA: {
		struct termios *t = (struct termios *)(void *)data;
		bzero(t, sizeof(*t));
		t->c_cflag = CS8 | CREAD | CLOCAL | HUPCL;
		t->c_ispeed = t->c_ospeed = 3000000;
		return 0;
	}
	case TIOCMGET:
		*(int *)(void *)data = TIOCM_CTS | TIOCM_DSR | TIOCM_CAR | TIOCM_RTS | TIOCM_DTR;
		return 0;
	case FIONREAD: {
		uint32_t mask = (mtk_pro7_bt_vayu_poll_flags != NULL) ?
		    mtk_pro7_bt_vayu_poll_flags() : 0u;
		*(int *)(void *)data = ((mask & P7W4_BT_POLL_READABLE) != 0u) ? 1 : 0;
		return 0;
	}
	case TIOCSETA:
	case TIOCSETAW:
	case TIOCSETAF:
	case TIOCEXCL:
	case TIOCNXCL:
	case TIOCSDTR:
	case TIOCCDTR:
	case TIOCMBIS:
	case TIOCMBIC:
	case TIOCMSET:
	case TIOCFLUSH:
	case FIONBIO:
	case FIOASYNC:
		return 0;
	default:
		return ENOTTY;
	}
}

static int
vayu_bt_meizu_select(__unused dev_t dev, int which, void *wql, proc_t p)
{
	uint32_t mask = (mtk_pro7_bt_vayu_poll_flags != NULL) ?
	    mtk_pro7_bt_vayu_poll_flags() : P7W4_BT_POLL_HUP;

	if (which == FREAD) {
		if ((mask & (P7W4_BT_POLL_READABLE | P7W4_BT_POLL_HUP)) != 0u) {
			return 1;
		}
		selrecord(p, &g_meizu_bt_sel_rd, wql);
		return 0;
	}
	if (which == FWRITE) {
		if ((mask & (P7W4_BT_POLL_WRITABLE | P7W4_BT_POLL_HUP)) != 0u) {
			return 1;
		}
		selrecord(p, &g_meizu_bt_sel_wr, wql);
		return 0;
	}
	return 0;
}

static const struct cdevsw vayu_bt_meizu_cdevsw = {
	.d_open     = vayu_bt_meizu_open,
	.d_close    = vayu_bt_meizu_close,
	.d_read     = vayu_bt_meizu_read,
	.d_write    = vayu_bt_meizu_write,
	.d_ioctl    = vayu_bt_meizu_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = vayu_bt_meizu_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};
"""


def patch_vayu_bt(tree_root: Path, mode: str) -> str:
    rel = "bsd/dev/vayu_bt.c"
    p = tree_root / rel
    orig = p.read_text(encoding="utf-8")
    cur = orig
    statuses: List[str] = []

    incl_anchor = "#include <sys/vayu_bt.h>"
    incl_repl = (
        incl_anchor
        + "\n/* P7W4_03_BT_INCL */\n"
        + "#include <sys/ioctl.h>\n"
        + "#include <sys/select.h>\n"
        + "#include <sys/vnode.h>"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_BT_INCL */", incl_anchor, incl_repl, rel)
    statuses.append(st)

    init_anchor = (
        "void\n"
        "vayu_bt_init(void)\n"
        "{\n"
        "\tthread_t thread;\n"
        "\tuint32_t level = 0, value;"
    )
    init_repl = (
        VAYU_BT_MEIZU_DISPATCH_BLOCK
        + "\nvoid\n"
        + "vayu_bt_init(void)\n"
        + "{\n"
        + "\tthread_t thread;\n"
        + "\tuint32_t level = 0, value;\n"
        + "\t/* P7W4_03_BT_INIT_HOOK */\n"
        + "\t{\n"
        + "\t\tuint32_t meizu_bt = 0u, vayu_alias = 0u;\n"
        + '\t\tif (PE_parse_boot_argn("meizu_connsys_bt", &meizu_bt, sizeof(meizu_bt)) &&\n'
        + "\t\t    meizu_bt == 2u) {\n"
        + '\t\t\t(void)PE_parse_boot_argn("meizu_bt_vayu_alias", &vayu_alias, sizeof(vayu_alias));\n'
        + "\t\t\tif (vayu_alias == 0u && g_meizu_bt_node == NULL) {\n"
        + "\t\t\t\tint major = cdevsw_add(-1, &vayu_bt_meizu_cdevsw);\n"
        + "\t\t\t\tif (major >= 0) {\n"
        + "\t\t\t\t\tg_meizu_bt_major = major;\n"
        + "\t\t\t\t\t(void)cdevsw_setkqueueok(major, &vayu_bt_meizu_cdevsw, 0);\n"
        + "\t\t\t\t\tg_meizu_bt_node = devfs_make_node(makedev(major, 0), DEVFS_CHAR,\n"
        + '\t\t\t\t\t    UID_ROOT, GID_WHEEL, 0660, "vayu-bt");\n'
        + "\t\t\t\t}\n"
        + "\t\t\t}\n"
        + '\t\t\tprintf("vayu-bt: meizu_connsys_bt=2 -> /dev/vayu-bt wired to mtk_pro7_bt_vayu_* "\n'
        + '\t\t\t    "(node=%u alias_opt=%u; Qualcomm WCN3990 bypassed)\\n",\n'
        + "\t\t\t    g_meizu_bt_node != NULL ? 1u : 0u, vayu_alias != 0u ? 1u : 0u);\n"
        + "\t\t\treturn;\n"
        + "\t\t}\n"
        + "\t}"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_BT_INIT_HOOK */", init_anchor, init_repl, rel)
    statuses.append(st)

    return finalize_patch(p, orig, cur, statuses, rel, mode)


# ===========================================================================
# 5. bsd/dev/vayu_usbnet.c
# ===========================================================================

def patch_vayu_usbnet(tree_root: Path, mode: str) -> str:
    rel = "bsd/dev/vayu_usbnet.c"
    p = tree_root / rel
    orig = p.read_text(encoding="utf-8")
    cur = orig
    statuses: List[str] = []

    anchor = (
        "\t/* P7_01_USBNET_INIT */\n"
        "\tif (mtk_usbnet_init()) {"
    )
    repl = (
        "\t/* P7_01_USBNET_INIT */\n"
        "\t/* P7W4_03_USBNET_SSUSB_CLK */\n"
        "\t{\n"
        "\t\tuint32_t meizu_usb_arg = 0u, meizu_clks_arg = 0u;\n"
        '\t\tif (PE_parse_boot_argn("meizu_usb", &meizu_usb_arg, sizeof(meizu_usb_arg)) &&\n'
        "\t\t    meizu_usb_arg == 1u &&\n"
        '\t\t    PE_parse_boot_argn("meizu_clks_fix", &meizu_clks_arg, sizeof(meizu_clks_arg)) &&\n'
        "\t\t    meizu_clks_arg != 0u &&\n"
        "\t\t    mtk_pro7_clk_enable_ssusb != NULL) {\n"
        "\t\t\t(void)mtk_pro7_clk_enable_ssusb();\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (mtk_usbnet_init()) {"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_USBNET_SSUSB_CLK */", anchor, repl, rel)
    statuses.append(st)

    return finalize_patch(p, orig, cur, statuses, rel, mode)


# ===========================================================================
# 6. bsd/dev/mtk_mali_t880.c
# ===========================================================================

def patch_mtk_mali_t880(tree_root: Path, mode: str) -> str:
    rel = "bsd/dev/mtk_mali_t880.c"
    p = tree_root / rel
    orig = p.read_text(encoding="utf-8")
    cur = orig
    statuses: List[str] = []

    anchor = "\tif (g_dev.ready && g_dev.boot.mode == MEIZU_MALI_MODE_FULL) {\n\t\tRedwoodMaliStart();\n\t}"
    repl = (
        "\t/* P7W4_03_MALI_REDWOOD_START */\n"
        "\tif (g_dev.ready && meizu_mali_hw_allowed(&g_dev.boot)) {\n"
        "\t\tRedwoodMaliStart();\n"
        "\t}"
    )
    cur, st = apply_replace_once(cur, "/* P7W4_03_MALI_REDWOOD_START */", anchor, repl, rel)
    statuses.append(st)

    return finalize_patch(p, orig, cur, statuses, rel, mode)


# ===========================================================================
# Orchestrator & CLI
# ===========================================================================

PATCHERS = (
    ("iokit/Kernel/MiniIOMobileFramebuffer.cpp", patch_mini_iomobilefb),
    ("bsd/dev/hakios.input.c", patch_hakios_input),
    ("bsd/dev/hakios.audio.c", patch_hakios_audio),
    ("bsd/dev/vayu_bt.c", patch_vayu_bt),
    ("bsd/dev/vayu_usbnet.c", patch_vayu_usbnet),
    ("bsd/dev/mtk_mali_t880.c", patch_mtk_mali_t880),
)


def patch_sb_wiring(tree_root: Path, mode: str) -> Dict[str, str]:
    results: Dict[str, str] = {}
    for rel, fn in PATCHERS:
        fp = tree_root / rel
        if not fp.is_file():
            raise RuntimeError(f"Missing target file (run apply_pro7_full_kernel.py first?): {fp}")
        results[rel] = fn(tree_root, mode)
    return results


def main() -> int:
    ap = argparse.ArgumentParser(
        description="P7W4-03 Meizu PRO 7 XNU-8796 SpringBoard Runtime Wiring Patcher"
    )
    ap.add_argument("--tree", required=True, help="Path to post-P7_01 XNU-8796 shadow tree root")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--check", action="store_true", help="Dry-run anchor & lexical balance check")
    g.add_argument("--apply", action="store_true", help="Apply all wiring hooks idempotently")
    g.add_argument("--verify-applied", action="store_true", help="Verify all hooks & markers applied")
    ap.add_argument("--print-hashes", action="store_true", help="Print SHA-256 of every target file")
    args = ap.parse_args()

    tree_root = Path(args.tree).resolve()
    if not tree_root.is_dir():
        print(f"ERROR: tree not found: {tree_root}", file=sys.stderr)
        return 2

    mode = "check" if args.check else ("apply" if args.apply else "verify")
    try:
        res = patch_sb_wiring(tree_root, mode)
    except Exception as exc:
        print(f"ERROR ({mode}): {exc}", file=sys.stderr)
        return 1

    for rel, st in res.items():
        line = f"[{mode.upper()}] {rel}: {st}"
        if args.print_hashes:
            fp = tree_root / rel
            if fp.exists():
                line += f"  sha256={sha256_file(fp)}"
        print(line)
    print(f"OK: {len(res)} targets processed in --{mode.replace('_', '-')} mode.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""
test_p7w4_03_wiring.py — Automated verification suite for P7W4-03
`apply_pro7_sb_wiring.py`.

Tests:
  1. Synthetic post-P7_01 fixture tree (always runs locally):
     - --verify-applied fails before patching
     - --check succeeds with 6/6 "patched"
     - Pass 1 --apply succeeds with 6/6 "patched" and 100% C/C++ lexical balance
     - Pass 2 --apply succeeds with 6/6 "already" and EXACT Pass 1 == Pass 2 SHA-256
     - --verify-applied succeeds with 6/6 "already"
     - Anchor uniqueness enforcement (duplicate anchor triggers explicit error)
     - Lexical imbalance detection rejects malformed C/C++ snippets
     - Zero forbidden global switch (`meizu_pro7_all`) anywhere in patched files
     - Preserves all upstream P7_01 markers (`P7_01_MEIZU_FB_PRESENT`, `P7_01_INPUT_HOOK`,
       `P7_01_AUDIO_HOOK`, `P7_01_USBNET_INIT`)
  2. Optional real shadow tree (`--tree <path>`):
     - Runs full --check -> Pass 1 --apply -> Pass 2 --apply -> SHA-256 equality
       -> --verify-applied on the supplied post-P7_01 XNU-8796 shadow tree.
"""

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
PATCHER = SCRIPT_DIR / "apply_pro7_sb_wiring.py"

sys.path.insert(0, str(SCRIPT_DIR))
import apply_pro7_sb_wiring as mod  # noqa: E402


SYNTHETIC_FILES = {
    "iokit/Kernel/MiniIOMobileFramebuffer.cpp": """\
extern "C" { bool (*hakios_display_brightness)(uint32_t permille) = NULL; }
/* P7_01_MEIZU_FB_DECL */
extern "C" {
int  mtk_meizu_fb_init(uint64_t fb_phys, uint32_t width, uint32_t height, uint32_t row_bytes, uint64_t vram_size);
int  mtk_meizu_fb_present(uint32_t next_phys_addr);
int  mtk_meizu_fb_set_backlight(uint8_t level_0_255);
void mtk_pro7_registry_mark_active(uint32_t subsys_bit);
uint64_t kvtophys(vm_offset_t va);
}
static bool gMeizuFbActive = false;
static bool
meizuFbBrightnessHook(uint32_t permille)
{
\tuint32_t clamped = permille > 1000u ? 1000u : permille;
\tuint8_t level = (uint8_t)((clamped * 255u + 500u) / 1000u);
\treturn mtk_meizu_fb_set_backlight(level) == 0;
}
static uint32_t gModeHz;
bool start(void) {
\t/* P7_01_MEIZU_FB_START */
\tsetProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
\treturn true;
}
void show(void) {
\t/* P7_01_MEIZU_FB_PRESENT */
\tif (gMeizuFbActive) {
\t\t(void)mtk_meizu_fb_present(0u);
\t}
\tdrawn = mach_absolute_time();
}
""",
    "bsd/dev/hakios.input.c": """\
#include <sys/hakios.input.h>
/* P7_01_INPUT_INCL */
#include "mtk_pro7_glue_shims.h"
static void touch_post(uint32_t type) {
\tlck_mtx_lock(&touch_lock);
\tlck_mtx_unlock(&touch_lock);
\twakeup(&touch_queue);
}
void hakios_input_init(void) {
\thakios_adsp_init();
\thakios_mpss_init();
\t/* P7_01_INPUT_HOOK */
\tmtk_pro7_registry_bsd_input_hook();
}
""",
    "bsd/dev/hakios.audio.c": """\
#include <sys/hakios.audio.h>
/* P7_01_AUDIO_INCL */
#include "mtk_pro7_glue_shims.h"
static void audio_play(const int16_t *frames, uint32_t count) {
\tif (audio_sink != NULL) {
\t\ttaken = audio_sink(frames, count);
\t\tstretch_lost += count - taken;
\t}
}
void
hakios_audio_set_sink(const char *name, hakios_audio_sink_t sink)
{
\tlck_mtx_lock(&audio_lock);
\taudio_sink = sink;
\tlck_mtx_unlock(&audio_lock);
}
static int audio_ioctl(void) {
\tvolume_below = volume->below;
\tvolume_muted = volume->muted != 0;
\tvolume_generation++;
\treturn 0;
}
void hakios_audio_init(void) {
\thakios_virtio_sound_init();
\thakios_speaker_init();
\tvayu_audio_init();
\thakios_torch_init();
\thakios_camera_init();
\t/* P7_01_AUDIO_HOOK */
\tmtk_pro7_registry_bsd_audio_hook();
}
""",
    "bsd/dev/vayu_bt.c": """\
#include <sys/vayu_bt.h>
void
vayu_bt_init(void)
{
\tthread_t thread;
\tuint32_t level = 0, value;
\t(void)thread; (void)level; (void)value;
}
""",
    "bsd/dev/vayu_usbnet.c": """\
#include <sys/vayu_usbnet.h>
/* P7_01_USBNET_INCL */
#include "mtk_pro7_glue_shims.h"
void
vayu_usbnet_init(void)
{
\t/* P7_01_USBNET_INIT */
\tif (mtk_usbnet_init()) {
\t\tmtk_pro7_registry_mark_active(MTK_PRO7_SUBSYS_USB);
\t\treturn;
\t}
}
""",
    "bsd/dev/mtk_mali_t880.c": """\
static void meizu_mali_thread(void) {
\tif (g_dev.ready && g_dev.boot.mode == MEIZU_MALI_MODE_FULL) {
\t\tRedwoodMaliStart();
\t}
}
""",
}

REQUIRED_MARKERS = {
    "iokit/Kernel/MiniIOMobileFramebuffer.cpp": [
        "/* P7_01_MEIZU_FB_PRESENT */",
        "/* P7W4_03_FB_VSYNC_DECL */",
        "/* P7W4_03_FB_VSYNC_START */",
        "/* P7W4_03_FB_VSYNC_PRESENT */",
    ],
    "bsd/dev/hakios.input.c": [
        "/* P7_01_INPUT_HOOK */",
        "/* P7W4_03_INPUT_TOUCH_BOOST_DECL */",
        "/* P7W4_03_INPUT_TOUCH_BOOST_CALL */",
        "/* P7W4_03_INPUT_TOUCH_BOOST_INIT */",
    ],
    "bsd/dev/hakios.audio.c": [
        "/* P7_01_AUDIO_HOOK */",
        "/* P7W4_03_AUDIO_DECL */",
        "/* P7W4_03_AUDIO_PCM_HOOK */",
        "/* P7W4_03_AUDIO_SINK_GUARD */",
        "/* P7W4_03_AUDIO_VOL_HOOK */",
        "/* P7W4_03_AUDIO_INIT_GATE */",
        "/* P7W4_03_AUDIO_DISPATCH */",
        "/* P7W4_03_AUDIO_BRIDGE_FALLBACK */",
    ],
    "bsd/dev/vayu_bt.c": [
        "/* P7W4_03_BT_INCL */",
        "/* P7W4_03_BT_DECL */",
        "/* P7W4_03_BT_INIT_HOOK */",
    ],
    "bsd/dev/vayu_usbnet.c": [
        "/* P7_01_USBNET_INIT */",
        "/* P7W4_03_USBNET_SSUSB_CLK */",
    ],
    "bsd/dev/mtk_mali_t880.c": [
        "/* P7W4_03_MALI_REDWOOD_START */",
    ],
}


def run_cli(*cli_args: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, str(PATCHER), *cli_args],
        capture_output=True,
        text=True,
        check=False,
    )


def verify_tree_end_to_end(tree_root: Path, label: str) -> None:
    print(f"=== Testing {label}: {tree_root} ===")

    # 1. --verify-applied must FAIL on unpatched tree
    r = run_cli("--tree", str(tree_root), "--verify-applied")
    assert r.returncode != 0, f"{label}: --verify-applied unexpectedly passed on unpatched tree"

    # 2. --check must PASS without mutating files
    before_hashes = {rel: mod.sha256_file(tree_root / rel) for rel in mod.TARGET_FILES}
    r = run_cli("--tree", str(tree_root), "--check")
    assert r.returncode == 0, f"{label}: --check failed:\n{r.stdout}\n{r.stderr}"
    after_check_hashes = {rel: mod.sha256_file(tree_root / rel) for rel in mod.TARGET_FILES}
    assert before_hashes == after_check_hashes, f"{label}: --check mutated tree!"

    # 3. Pass 1 --apply
    r1 = run_cli("--tree", str(tree_root), "--apply", "--print-hashes")
    assert r1.returncode == 0, f"{label}: Pass 1 --apply failed:\n{r1.stdout}\n{r1.stderr}"
    for rel in mod.TARGET_FILES:
        assert f"[APPLY] {rel}: patched" in r1.stdout, f"{label}: expected patched for {rel}\n{r1.stdout}"
    pass1_hashes = {rel: mod.sha256_file(tree_root / rel) for rel in mod.TARGET_FILES}
    for rel in mod.TARGET_FILES:
        assert pass1_hashes[rel] != before_hashes[rel], f"{label}: Pass 1 did not change {rel}"

    # 4. Pass 2 --apply (2-pass SHA-256 idempotency!)
    r2 = run_cli("--tree", str(tree_root), "--apply", "--print-hashes")
    assert r2.returncode == 0, f"{label}: Pass 2 --apply failed:\n{r2.stdout}\n{r2.stderr}"
    for rel in mod.TARGET_FILES:
        assert f"[APPLY] {rel}: already" in r2.stdout, f"{label}: expected already on Pass 2 for {rel}\n{r2.stdout}"
    pass2_hashes = {rel: mod.sha256_file(tree_root / rel) for rel in mod.TARGET_FILES}
    assert pass1_hashes == pass2_hashes, f"{label}: Pass 1 != Pass 2 SHA-256 mismatch!"

    # 5. --verify-applied must PASS
    rv = run_cli("--tree", str(tree_root), "--verify-applied", "--print-hashes")
    assert rv.returncode == 0, f"{label}: --verify-applied failed:\n{rv.stdout}\n{rv.stderr}"
    for rel in mod.TARGET_FILES:
        assert f"[VERIFY] {rel}: already" in rv.stdout, f"{label}: missing already in verify for {rel}"

    # 6. Lexical balance, required markers, and zero forbidden global switch
    for rel in mod.TARGET_FILES:
        text = (tree_root / rel).read_text(encoding="utf-8")
        ok, msg = mod.check_c_lexical_balance(text, rel)
        assert ok, f"{label}: lexical balance failed on {rel}: {msg}"
        assert "meizu_pro7_all" not in text, f"{label}: forbidden meizu_pro7_all found in {rel}"
        for mk in REQUIRED_MARKERS[rel]:
            assert mk in text, f"{label}: missing marker {mk} in {rel}"

    print(f"PASS ({label}): 6/6 files patched, 2-pass SHA-256 identical, lexical balance OK, --verify-applied OK.")
    for rel in mod.TARGET_FILES:
        print(f"  {rel}: {pass2_hashes[rel]}")


def test_negative_guards() -> None:
    print("=== Testing negative guards (anchor uniqueness + lexical checker) ===")
    ok, _ = mod.check_c_lexical_balance("void f(void) { /* { */ const char *s = \"(\"; }", "ok.c")
    assert ok, "Valid C snippet falsely rejected"
    ok, msg = mod.check_c_lexical_balance("void f(void) { if (1) { }", "bad.c")
    assert not ok and "unclosed" in msg, f"Unclosed brace not detected: {msg}"

    try:
        mod.apply_replace_once("A\nA\n", "/* M */", "A", "/* M */B", "dup.c")
        raise AssertionError("Duplicate anchor should have raised RuntimeError")
    except RuntimeError as exc:
        assert "matched 2 times" in str(exc), f"Unexpected error: {exc}"
    print("PASS (negative guards): duplicate anchor & lexical imbalance properly rejected.")


def main() -> int:
    ap = argparse.ArgumentParser(description="P7W4-03 SpringBoard kernel wiring verification suite")
    ap.add_argument("--tree", help="Optional post-P7_01 XNU-8796 shadow tree to verify")
    args = ap.parse_args()

    test_negative_guards()

    tmp = Path(tempfile.mkdtemp(prefix="p7w4_03_synth."))
    try:
        for rel, content in SYNTHETIC_FILES.items():
            fp = tmp / rel
            fp.parent.mkdir(parents=True, exist_ok=True)
            fp.write_text(content, encoding="utf-8")
        verify_tree_end_to_end(tmp, "synthetic-fixture")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if args.tree:
        verify_tree_end_to_end(Path(args.tree).resolve(), "shadow-xnu-tree")

    print("ALL P7W4-03 WIRING TESTS PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

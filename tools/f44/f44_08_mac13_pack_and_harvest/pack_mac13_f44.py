#!/usr/bin/env python3
"""pack_mac13_f44.py — Build & verify macOS 13.4 (f44) boot image and HKBOOT slot.

Cleanly based on build:/mnt/rb3/hakios-spill/f43-work/pack_mac13_f43.py with F44 upgrades:
  1. Fixes the R44-04 off-by-one slot bound: enforces HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS = 16382
     so the macOS slot payload ALWAYS ends strictly before HKLAYOUT at sda35@3686399.
  2. Rebuilds the `resident` (md0) APFS `Boot` volume with `mkapfs.py -z --plain fw`
     (in-kernel zlib DECMPFS natively supported by mac-f12/tree/bsd/miscfs/apfs/apfs_lib.c)
     while preserving the exact 4 MiB `apfs_isc` container tail (`NXSB` verified).
  3. Stages inside `resident` (md0):
       - redwood/lib/HakiosMetal.bundle/         (F44-03 + F43-09 bundle; ~8.41 MiB -> ~1.64 MiB zlib)
       - redwood/bin/sweetd
       - redwood/bin/mac13_cam_photo
       - redwood/bin/vayu-wifi-up
       - fw/camera-imx582.tab                    (kept uncompressed by `--plain fw`)
       - fw/camera-s5k3t2.tab                    (kept uncompressed by `--plain fw`)
       - fw/camera-ov8856.tab                    (kept uncompressed by `--plain fw`)
       - redwood/share/HakiosCamera.plugin/      (F43-10 CMIO DAL bundle)
       - redwood/share/macos-jobs/com.hakios.sweetd.plist
       - redwood/share/macos-jobs/com.hakios.wifi-native.plist
       - share/macos-jobs/sweetd/LaunchDaemons/com.hakios.sweetd.plist
       - share/macos-jobs/wifi/LaunchDaemons/com.hakios.wifi-native.plist
       - Optional redwood/share/hakios-metal-cache/*.{stage,kernel} via --shader-cache-dir
       - Optional redwood/etc/sweetd.token (mode 0600) via --sweetd-token-file (NEVER in git!)
  4. Builds & validates `mac13_f44_cmdline.txt` (<= 3950 B including +355 B loader margin,
     zero duplicate keys, zero secrets, zero forbidden gamepad tokens).
  5. Verifies output with `pack_probe_verify.py verify` (10/10 PASS) AND
     `mkboot_slot.py verify --part-name macos --max-payload-blocks 16382`.
"""

import argparse
import hashlib
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

# ---------------------------------------------------------------------------
# Constants (verified against f12-xnuloader29/hkboot.h & mkboot_slot.py)
# ---------------------------------------------------------------------------

HKBOOT_SLOT_BLOCK_BYTES = 4096
HKBOOT_SLOT_MACOS_LBA = 3670016
HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS = 16382  # hkboot.h:49-50 (strictly < HKLAYOUT @ 3686399)
HKBOOT_SLOT_MACOS_MAX_TOTAL_BLOCKS = 1 + HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS  # 16383
HKLAYOUT_LBA = 3686399

APFS_ISC_TAIL_BYTES = 4 * 1024 * 1024  # 4,194,304 B exact apfs_isc tail in resident
APFS_NX_MAGIC = b"NXSB"
APFS_NX_MAGIC_OFFSET = 32

CMDLINE_LOADER_MARGIN = 355
CMDLINE_HARD_LIMIT = 4095
CMDLINE_SAFE_MAX_WITH_MARGIN = 3950

SHADER_STAGE_MAGIC = b"HMCS"   # 0x53434d48 LE (compiler.cpp:1463)
SHADER_KERNEL_MAGIC = b"HMCK"  # 0x4b434d48 LE (compiler.cpp:1720)
SHADER_EXTENSIONS = (".stage", ".kernel")

CAMERA_TAB_FILES = (
    "camera-imx582.tab",
    "camera-s5k3t2.tab",
    "camera-ov8856.tab",
)

# Default paths on the `build` VM
DEFAULT_SPILL_DIR = "/mnt/rb3/hakios-spill"
DEFAULT_APFS_TOOLS = "/mnt/rb3/hakios-spill/ref-upstream/oosex-kernel/tools/apfs"
DEFAULT_SRC_IMG = "/mnt/rb3/hakios-spill/f43-probe/mac13-f43-probe.img"
DEFAULT_KERNEL = "/mnt/rb3/hakios-spill/mac-f44/mach.development.bcm2837.mac13.f44"
DEFAULT_BASE_CMDLINE = "/mnt/rb3/hakios-spill/f43-work/f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt"
DEFAULT_OUT_DIR = "/mnt/rb3/hakios-spill/f44-probe"
DEFAULT_MKBOOT_SLOT = "/mnt/rb3/hakios-spill/f12-xnuloader29/mkboot_slot.py"
DEFAULT_PACK_PROBE_VERIFY = "/mnt/rb3/hakios-spill/pack_probe_verify.py"
DEFAULT_FW_SOURCE_IMG = "/mnt/rb3/hakios-spill/f43-probe/triboot-f43b-i16-daily-flash.img"

DEFAULT_METAL_BUNDLE = "/mnt/rb3/hakios-spill/f10-mac/ul/userland/obj-macos/HakiosMetal.bundle"
DEFAULT_CAMERA_PLUGIN = "/mnt/rb3/hakios-spill/f43-work/f43_10_mac_cmio_and_bench/out/HakiosCamera.plugin"
DEFAULT_CAM_PHOTO = "/mnt/rb3/hakios-spill/f43-work/f43_10_mac_cmio_and_bench/out/mac13_cam_photo"
DEFAULT_SWEETD_BIN = "/mnt/rb3/hakios-spill/f44-work/out/mac13/sweetd"
DEFAULT_WIFI_UP_BIN = "/mnt/rb3/hakios-spill/f44-work/out/mac13/vayu-wifi-up"
DEFAULT_SWEETD_PLIST = "/mnt/rb3/hakios-spill/f10-mac/ul/userland/com.hakios.sweetd.plist"
DEFAULT_WIFI_PLIST = "/mnt/rb3/hakios-spill/f44-work/out/mac13/com.hakios.wifi-native.plist"

# Core F43 camera/torch/CMIO flags carried forward from pack_mac13_f43.py
F43_CARRY_ARGS = (
    "torch=3",
    "vayu_torch_fix=1",
    "vayu_camera=6",
    "vayu_camera_xnu_tlmm=1",
    "vayu_cam_uw=1",
    "vayu_cam_idle_fix=1",
    "vayu_mac_cmio=1",
)

# Exact F44 boot-arg additions/overrides
F44_REQUIRED_ARGS = (
    "macos_gpu_plugin=../../../redwood/lib/HakiosMetal",
    "macos_fb_fetch_null=1",
    "vayu_sdp_below=10",
    "vayu_bt_hb_fix=1",
    "vayu_battery_health=1",
    "macos_thermal=1",
    "macos_pwr_btn=1",
    "macos_hid_rot=90",
    "macos_hidpi=1",
    "vayu_mac_trackpad_pinch_keys=1",
    "macos_btn_chords=1",
    "vayu_wled_level=1600",
    "vayu_cam_pins=1",
    "vayu_cam_uw_pin=1",
    "sweetd=1",
    "vayu_mac_airdrop=1",
    "vayu_ir=1",
)

F44_ADDED_METAL_CLIENTS = ("SecurityAgent", "iconservicesagent")

# Keys removed in F44:
# - vayu_audio_dvc / vayu_audio_ear_dvc / vayu_audio_dvc_max: remove 52/46 imbalance and 52 cap
#   so macos_audio_full=1 uses balanced 55/52 (vayu_audio.c:6890-6922).
# - cpu_suspend, macos_audio_diag, macos_audio_test, macos_audio_login, macos_task_policy_diag:
#   verified 0 hits across mac-f12 kernel, f12-xnuloader29, and f10-mac userland.
F44_REMOVED_KEYS = frozenset({
    "vayu_audio_dvc",
    "vayu_audio_ear_dvc",
    "vayu_audio_dvc_max",
    "cpu_suspend",
    "macos_audio_diag",
    "macos_audio_test",
    "macos_audio_login",
    "macos_task_policy_diag",
})

# Forbidden tokens (project hygiene: zero forbidden gamepad tokens, zero secrets)
FORBIDDEN_CMDLINE_PATTERNS = (
    re.compile(r"dualsense|ds4|dualshock|054c|0ce6", re.IGNORECASE),
    re.compile(r"(?:wifi_pass|wifi_psk|wifi_pmk|pmk|passphrase|sweetd_token|iccid|imsi)=", re.IGNORECASE),
)

DEFAULT_REQUIRED_KERNEL_TOKENS = (
    b"cpufreq_busy_floor",
    b"vayu_union_eof_fix",
    b"vayu_gpu_idle",
    b"vayu_bt_adv_bridge",
)


class PackError(RuntimeError):
    """Raised on any validation or packing failure."""


# ---------------------------------------------------------------------------
# Command-line builder & strict validator
# ---------------------------------------------------------------------------

def build_f44_cmdline(base_cmdline_text, extra_adds=(), extra_removes=()):
    """Build a clean, deduplicated, length-checked mac13-f44 command line."""
    raw_words = base_cmdline_text.strip().split()
    remove_set = set(F44_REMOVED_KEYS) | set(extra_removes)

    words = []
    seen = set()
    for w in raw_words:
        key = w.split("=", 1)[0]
        if key in remove_set:
            continue
        if key in seen:
            # Replace earlier duplicate in-place to guarantee uniqueness
            words = [x for x in words if x.split("=", 1)[0] != key]
        seen.add(key)
        words.append(w)

    # Update macos_metal_clients= to include SecurityAgent and iconservicesagent
    metal_idx = None
    for i, w in enumerate(words):
        if w.startswith("macos_metal_clients="):
            metal_idx = i
            break
    if metal_idx is None:
        raise PackError("base cmdline is missing macos_metal_clients=")

    clients = [c for c in words[metal_idx].split("=", 1)[1].split(",") if c]
    for client in F44_ADDED_METAL_CLIENTS:
        if client not in clients:
            clients.append(client)
    words[metal_idx] = "macos_metal_clients=" + ",".join(clients)

    # Apply carried F43 camera/torch/CMIO flags + all F44 flags (in-place override if key exists)
    for item in list(F43_CARRY_ARGS) + list(F44_REQUIRED_ARGS) + list(extra_adds):
        key = item.split("=", 1)[0]
        replaced = False
        for i, w in enumerate(words):
            if w.split("=", 1)[0] == key:
                words[i] = item
                replaced = True
                break
        if not replaced:
            words.append(item)

    line = " ".join(words)
    validate_f44_cmdline(line)
    return line


def validate_f44_cmdline(cmdline):
    """Strictly verify mac13-f44 cmdline length, uniqueness, required flags, and hygiene."""
    if not cmdline or "\n" in cmdline or "\r" in cmdline:
        raise PackError("cmdline must be a single non-empty line")
    try:
        cmdline.encode("ascii")
    except UnicodeEncodeError as exc:
        raise PackError(f"cmdline contains non-ASCII characters: {exc}") from exc

    total_with_margin = len(cmdline) + CMDLINE_LOADER_MARGIN
    if total_with_margin > CMDLINE_SAFE_MAX_WITH_MARGIN:
        raise PackError(
            f"cmdline exceeds safe cap: len={len(cmdline)} + {CMDLINE_LOADER_MARGIN} = "
            f"{total_with_margin} > {CMDLINE_SAFE_MAX_WITH_MARGIN} (hard max {CMDLINE_HARD_LIMIT})"
        )

    for pat in FORBIDDEN_CMDLINE_PATTERNS:
        m = pat.search(cmdline)
        if m:
            raise PackError(f"cmdline contains forbidden token {m.group(0)!r}")

    words = cmdline.split()
    kv = {}
    dups = []
    for w in words:
        key = w.split("=", 1)[0]
        if key in kv:
            dups.append(key)
        kv[key] = w
    if dups:
        raise PackError(f"cmdline contains duplicate keys: {sorted(set(dups))}")

    for removed in ("vayu_audio_dvc", "vayu_audio_ear_dvc", "vayu_audio_dvc_max"):
        if removed in kv:
            raise PackError(f"imbalanced/capped audio key {removed} must be removed in f44")

    for req in F44_REQUIRED_ARGS:
        rk = req.split("=", 1)[0]
        if kv.get(rk) != req:
            raise PackError(f"cmdline missing or mismatched required arg: want {req!r}, got {kv.get(rk)!r}")

    mc = kv.get("macos_metal_clients", "")
    clients = mc.split("=", 1)[1].split(",") if "=" in mc else []
    if len(clients) != len(set(clients)):
        raise PackError("macos_metal_clients contains duplicate entries")
    for req_client in F44_ADDED_METAL_CLIENTS:
        if req_client not in clients:
            raise PackError(f"macos_metal_clients missing required client {req_client!r}")

    return {
        "length": len(cmdline),
        "with_margin": total_with_margin,
        "margin_to_safe": CMDLINE_SAFE_MAX_WITH_MARGIN - total_with_margin,
        "margin_to_hard": CMDLINE_HARD_LIMIT - total_with_margin,
        "word_count": len(words),
    }


# ---------------------------------------------------------------------------
# Slot & APFS safety guards
# ---------------------------------------------------------------------------

def validate_slot_bounds(slot_size_bytes, payload_blocks=None):
    """Enforce HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS = 16382 (ends strictly before HKLAYOUT @ 3686399)."""
    if slot_size_bytes <= HKBOOT_SLOT_BLOCK_BYTES:
        raise PackError(f"slot too small: {slot_size_bytes} B")
    if slot_size_bytes % HKBOOT_SLOT_BLOCK_BYTES != 0:
        raise PackError(f"slot size {slot_size_bytes} is not 4096-byte aligned")

    total_blocks = slot_size_bytes // HKBOOT_SLOT_BLOCK_BYTES
    derived_payload = total_blocks - 1
    if payload_blocks is not None and payload_blocks != derived_payload:
        raise PackError(
            f"slot payload_blocks mismatch: header={payload_blocks} vs file={derived_payload}"
        )

    if derived_payload <= 0 or derived_payload > HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS:
        raise PackError(
            f"macOS slot payload {derived_payload} blocks exceeds HKBOOT_SLOT_MACOS_MAX="
            f"{HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS} (would collide with HKLAYOUT @ {HKLAYOUT_LBA})"
        )

    end_lba_exclusive = HKBOOT_SLOT_MACOS_LBA + 1 + derived_payload
    if end_lba_exclusive > HKLAYOUT_LBA:
        raise PackError(
            f"macOS slot end LBA {end_lba_exclusive} overlaps HKLAYOUT @ {HKLAYOUT_LBA}"
        )

    return {
        "total_blocks": total_blocks,
        "payload_blocks": derived_payload,
        "free_payload_blocks": HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS - derived_payload,
        "free_bytes": (HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS - derived_payload) * HKBOOT_SLOT_BLOCK_BYTES,
        "last_lba": end_lba_exclusive - 1,
    }


def mkboot_slot_verify_cmd(mkboot_slot_path, slot_path):
    """Return the exact mkboot_slot.py verify command enforcing --max-payload-blocks 16382."""
    return [
        sys.executable,
        mkboot_slot_path,
        "verify",
        "--part-name",
        "macos",
        "--max-payload-blocks",
        str(HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS),
        slot_path,
    ]


def build_mkapfs_cmd(mkapfs_path, volume_name, tree_dir, manifest_path, out_apfs, compress=True):
    """Build exact mkapfs.py invocation: `-z --plain fw` keeps firmware raw & compresses bundles."""
    cmd = [sys.executable, "-I", mkapfs_path]
    if compress:
        cmd += ["-z", "--plain", "fw"]
    cmd += ["-o", out_apfs, f"{volume_name}={tree_dir},manifest={manifest_path}"]
    return cmd


def validate_apfs_isc_tail(tail_bytes):
    """Verify the 4 MiB apfs_isc container tail is intact before re-attaching it to `resident`."""
    if len(tail_bytes) != APFS_ISC_TAIL_BYTES:
        raise PackError(
            f"resident apfs_isc tail length mismatch: got {len(tail_bytes)} B, expected {APFS_ISC_TAIL_BYTES} B"
        )
    magic = tail_bytes[APFS_NX_MAGIC_OFFSET:APFS_NX_MAGIC_OFFSET + 4]
    if magic != APFS_NX_MAGIC:
        raise PackError(
            f"resident apfs_isc tail missing APFS NXSB magic at offset {APFS_NX_MAGIC_OFFSET}: got {magic!r}"
        )
    return True


# ---------------------------------------------------------------------------
# Staging helpers for `resident` (md0)
# ---------------------------------------------------------------------------

def validate_shader_cache_file(path):
    """Validate a single `.stage` (HMCS) or `.kernel` (HMCK) shader cache file."""
    name = os.path.basename(path)
    if not name.endswith(SHADER_EXTENSIONS):
        raise PackError(f"unsupported shader cache filename: {name}")
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 4:
        raise PackError(f"shader cache file {name} is empty/truncated ({len(data)} B)")
    want_magic = SHADER_STAGE_MAGIC if name.endswith(".stage") else SHADER_KERNEL_MAGIC
    if data[:4] != want_magic:
        raise PackError(f"shader cache file {name} bad magic {data[:4]!r} (expected {want_magic!r})")
    return data


def _copy_file_mode(src, dst, mode):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)
    os.chmod(dst, mode)


def _copy_bundle_tree(src_dir, dst_dir):
    """Copy a macOS .bundle / .plugin directory preserving executable bits on Contents/MacOS/*."""
    if not os.path.isdir(src_dir):
        raise PackError(f"missing bundle directory: {src_dir}")
    copied = []
    for root, dirs, files in os.walk(src_dir):
        dirs.sort()
        rel_dir = os.path.relpath(root, src_dir)
        for fname in sorted(files):
            if fname.startswith(".") or fname.endswith((".c", ".h", ".m", ".mm", ".o")):
                continue
            sp = os.path.join(root, fname)
            rel_file = fname if rel_dir == "." else os.path.join(rel_dir, fname)
            dp = os.path.join(dst_dir, rel_file)
            is_macos_bin = os.path.basename(root) == "MacOS"
            with open(sp, "rb") as f:
                raw_head = f.read(4)
            is_macho = raw_head in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca")
            mode = 0o755 if (is_macos_bin or is_macho) else 0o644
            _copy_file_mode(sp, dp, mode)
            copied.append(rel_file)
    if not copied:
        raise PackError(f"bundle directory is empty: {src_dir}")
    return copied


def stage_resident_overlay(
    stage_root,
    *,
    metal_bundle,
    sweetd_bin,
    cam_photo_bin,
    wifi_up_bin,
    fw_tabs,
    camera_plugin,
    sweetd_plist,
    wifi_plist,
    shader_cache_dir=None,
    sweetd_token_file=None,
    expected_cache_build=None,
):
    """Populate a clean staging directory ready to overlay onto `resident` (md0) APFS.

    Paths inside `resident` (`Boot` APFS volume):
      - `fw/camera-*.tab`                   -> kernel `ram_file("fw", ...)`, kept `--plain fw`
      - `redwood/lib/HakiosMetal.bundle/`   -> live `/redwood/lib/HakiosMetal.bundle/`
      - `redwood/bin/{sweetd,mac13_cam_photo,vayu-wifi-up}` -> live `/redwood/bin/...`
      - `redwood/share/HakiosCamera.plugin/` -> live `/redwood/share/HakiosCamera.plugin/`
      - `redwood/share/macos-jobs/com.hakios.{sweetd,wifi-native}.plist`
      - `share/macos-jobs/{sweetd,wifi}/LaunchDaemons/com.hakios.{sweetd,wifi-native}.plist`
        (for pre-switch-root `macos_root.h` `in_image("/share/macos-jobs/<subsys>/LaunchDaemons")`)
      - `redwood/share/hakios-metal-cache/*.{stage,kernel}` (optional, `--shader-cache-dir`)
      - `redwood/etc/sweetd.token` (optional, mode 0600, `--sweetd-token-file`, never in git)
    """
    os.makedirs(stage_root, exist_ok=True)
    summary = {"files": 0, "bytes": 0, "shaders": 0, "fw_tabs": []}

    # 1. HakiosMetal.bundle -> redwood/lib/HakiosMetal.bundle/
    _copy_bundle_tree(metal_bundle, os.path.join(stage_root, "redwood", "lib", "HakiosMetal.bundle"))

    # 2. Binaries -> redwood/bin/
    for name, src in (
        ("sweetd", sweetd_bin),
        ("mac13_cam_photo", cam_photo_bin),
        ("vayu-wifi-up", wifi_up_bin),
    ):
        if not os.path.isfile(src):
            raise PackError(f"missing binary {name}: {src}")
        _copy_file_mode(src, os.path.join(stage_root, "redwood", "bin", name), 0o755)

    # 3. Camera calibration tables -> fw/ (kept uncompressed via mkapfs.py -z --plain fw)
    for tab_name in CAMERA_TAB_FILES:
        src = fw_tabs.get(tab_name)
        if not src or not os.path.isfile(src):
            raise PackError(f"missing camera firmware table {tab_name}: {src}")
        _copy_file_mode(src, os.path.join(stage_root, "fw", tab_name), 0o644)
        summary["fw_tabs"].append(tab_name)

    # 4. HakiosCamera.plugin -> redwood/share/HakiosCamera.plugin/
    _copy_bundle_tree(camera_plugin, os.path.join(stage_root, "redwood", "share", "HakiosCamera.plugin"))

    # 5. LaunchDaemon plists -> both redwood/share/macos-jobs/ and share/macos-jobs/<subsys>/LaunchDaemons/
    for subsys, plist_name, src in (
        ("sweetd", "com.hakios.sweetd.plist", sweetd_plist),
        ("wifi", "com.hakios.wifi-native.plist", wifi_plist),
    ):
        if not os.path.isfile(src):
            raise PackError(f"missing LaunchDaemon plist {plist_name}: {src}")
        _copy_file_mode(src, os.path.join(stage_root, "redwood", "share", "macos-jobs", plist_name), 0o644)
        _copy_file_mode(
            src,
            os.path.join(stage_root, "share", "macos-jobs", subsys, "LaunchDaemons", plist_name),
            0o644,
        )

    # 6. Optional harvested shader cache -> redwood/share/hakios-metal-cache/
    if shader_cache_dir:
        if not os.path.isdir(shader_cache_dir):
            raise PackError(f"--shader-cache-dir does not exist: {shader_cache_dir}")
        cache_dst = os.path.join(stage_root, "redwood", "share", "hakios-metal-cache")
        os.makedirs(cache_dst, exist_ok=True)
        for fname in sorted(os.listdir(shader_cache_dir)):
            if not fname.endswith(SHADER_EXTENSIONS):
                continue
            sp = os.path.join(shader_cache_dir, fname)
            if not os.path.isfile(sp):
                continue
            if expected_cache_build and expected_cache_build not in fname:
                raise PackError(
                    f"shader cache file {fname!r} does not match --expected-cache-build {expected_cache_build!r}"
                )
            validate_shader_cache_file(sp)
            _copy_file_mode(sp, os.path.join(cache_dst, fname), 0o644)
            summary["shaders"] += 1
        if summary["shaders"] == 0:
            raise PackError(f"--shader-cache-dir {shader_cache_dir} contained 0 valid .stage/.kernel files")

    # 7. Optional sweetd.token (out-of-band host file only; NEVER committed to git)
    if sweetd_token_file:
        if not os.path.isfile(sweetd_token_file):
            raise PackError(f"--sweetd-token-file does not exist: {sweetd_token_file}")
        with open(sweetd_token_file, "rb") as f:
            token_raw = f.read().strip()
        if len(token_raw) < 16:
            raise PackError(f"sweetd token in {sweetd_token_file} is shorter than 16 bytes")
        _copy_file_mode(sweetd_token_file, os.path.join(stage_root, "redwood", "etc", "sweetd.token"), 0o600)

    for root, _dirs, files in os.walk(stage_root):
        for fname in files:
            fp = os.path.join(root, fname)
            summary["files"] += 1
            summary["bytes"] += os.path.getsize(fp)

    return summary


def resolve_camera_tabs(fw_dir, fw_source_img, tmp_dir, piu_mod=None):
    """Locate camera-{imx582,s5k3t2,ov8856}.tab from --fw-dir or extract missing ones from --fw-source-img."""
    found = {}
    if fw_dir and os.path.isdir(fw_dir):
        for name in CAMERA_TAB_FILES:
            p = os.path.join(fw_dir, name)
            if os.path.isfile(p):
                found[name] = p

    missing = [n for n in CAMERA_TAB_FILES if n not in found]
    if missing and fw_source_img and os.path.isfile(fw_source_img) and piu_mod is not None:
        _ppv, _img, pl, _raw = piu_mod.open_boot_image(fw_source_img)
        for ename in ("ramdisk", "resident"):
            cur = piu_mod.entry_of(pl, ename)
            if cur is None:
                continue
            ext_tmp = os.path.join(tmp_dir, f"fw_src_{ename}")
            os.makedirs(ext_tmp, exist_ok=True)
            _first, _tail, apfs = piu_mod.apfs_open_first(cur, ext_tmp)
            piu_mod.apfs_extract(
                apfs,
                os.path.join(ext_tmp, "entry.apfs"),
                os.path.join(ext_tmp, "tree"),
                os.path.join(ext_tmp, "manifest"),
                ename,
            )
            for name in list(missing):
                cand = os.path.join(ext_tmp, "tree", "fw", name)
                if os.path.isfile(cand):
                    found[name] = cand
                    missing.remove(name)
            if not missing:
                break

    if missing:
        raise PackError(f"could not locate required camera .tab files: {', '.join(missing)}")
    return found


# ---------------------------------------------------------------------------
# Full build / repack / verify pipeline (runs on `build` VM)
# ---------------------------------------------------------------------------

def rebuild_resident_apfs(piu_mod, resident_bytes, stage_dir, apfs_tools_dir, tmp_dir):
    """Extract `resident` (md0) Boot APFS, overlay `stage_dir`, repack with `mkapfs.py -z --plain fw`,
    verify read-back, and re-attach the exact 4 MiB `apfs_isc` tail."""
    os.environ["HAKIOS_APFS_TOOLS"] = apfs_tools_dir
    mkapfs_path = os.path.join(apfs_tools_dir, "mkapfs.py")
    if not os.path.isfile(mkapfs_path):
        raise PackError(f"mkapfs.py not found at {mkapfs_path}")

    work = os.path.join(tmp_dir, "resident_repack")
    os.makedirs(work, exist_ok=True)
    first, tail, apfs = piu_mod.apfs_open_first(resident_bytes, work)
    validate_apfs_isc_tail(tail)

    tree_dir = os.path.join(work, "tree")
    manifest_path = os.path.join(work, "manifest")
    vol_name, counts = piu_mod.apfs_extract(
        apfs, os.path.join(work, "entry.apfs"), tree_dir, manifest_path, "resident"
    )
    print(
        f"  [RESIDENT] extracted vol={vol_name!r} first={len(first)} B tail={len(tail)} B (4 MiB NXSB OK) "
        f"files={counts['files']} bytes={counts['bytes']}"
    )

    # Validate staged Mach-O binaries against PLATFORM_MACOS
    piu_mod.require_artifacts([stage_dir], piu_mod.PLATFORM_MACOS)

    staged = piu_mod.stage_walk(stage_dir)
    piu_mod.place_staged(tree_dir, staged, 0, 0, manifest_path)

    out_apfs = os.path.join(work, "resident_new.apfs")
    cmd = build_mkapfs_cmd(mkapfs_path, vol_name, tree_dir, manifest_path, out_apfs, compress=True)
    done = subprocess.run(cmd, capture_output=True, text=True, cwd=work)
    if done.returncode != 0:
        raise PackError(f"mkapfs.py -z --plain fw failed (rc={done.returncode}):\n{done.stderr or done.stdout}")
    summary_line = (done.stdout.strip().splitlines() or [""])[-1]
    print(f"  [MKAPFS] {summary_line}")

    problems = piu_mod.apfs_verify(apfs, out_apfs, [(rel, mode, body) for rel, mode, body in staged])
    if problems:
        raise PackError("new resident APFS failed read-back:\n  " + "\n  ".join(problems[:10]))

    with open(out_apfs, "rb") as f:
        new_apfs_bytes = f.read()
    new_resident = new_apfs_bytes + tail
    print(
        f"  [RESIDENT] rebuilt {len(resident_bytes)} B -> {len(new_resident)} B "
        f"(Boot={len(new_apfs_bytes)} B + apfs_isc tail={len(tail)} B, {len(staged)} staged paths verified)"
    )
    return new_resident


def run_checked(cmd, desc):
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.stdout:
        print(res.stdout, end="")
    if res.stderr:
        print(res.stderr, end="", file=sys.stderr)
    if res.returncode != 0:
        raise PackError(f"{desc} failed with rc={res.returncode}")
    return res


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description="Pack & verify macOS 13.4 (f44) boot image + HKBOOT slot")
    ap.add_argument("--src-img", default=DEFAULT_SRC_IMG, help="Base macOS 13.4 boot image")
    ap.add_argument("--kernel", default=DEFAULT_KERNEL, help="Newly built mac13-f44 kernel binary")
    ap.add_argument("--base-cmdline", default=DEFAULT_BASE_CMDLINE, help="Base f43 cmdline file")
    ap.add_argument("--cmdline-file", default=None, help="Pre-built mac13_f44_cmdline.txt (validated as-is)")
    ap.add_argument("--write-cmdline", default=None, help="Write validated f44 cmdline to this path")
    ap.add_argument("--out-dir", default=DEFAULT_OUT_DIR, help="Output directory for .img and .slot")
    ap.add_argument("--out-img-name", default="mac13-f44-probe.img", help="Output boot image filename")
    ap.add_argument("--out-slot-name", default="hkboot-macos-f44.slot", help="Output HKBOOT slot filename")
    ap.add_argument("--label", default="macOS 13.4 (f44 Aqua)", help="HKBOOT slot display label")
    ap.add_argument("--metal-bundle", default=DEFAULT_METAL_BUNDLE, help="Path to F44-03+F43-09 HakiosMetal.bundle")
    ap.add_argument("--camera-plugin", default=DEFAULT_CAMERA_PLUGIN, help="Path to HakiosCamera.plugin")
    ap.add_argument("--cam-photo", default=DEFAULT_CAM_PHOTO, help="Path to mac13_cam_photo binary")
    ap.add_argument("--sweetd", default=DEFAULT_SWEETD_BIN, help="Path to macOS arm64 sweetd binary")
    ap.add_argument("--wifi-up", default=DEFAULT_WIFI_UP_BIN, help="Path to vayu-wifi-up binary")
    ap.add_argument("--sweetd-plist", default=DEFAULT_SWEETD_PLIST, help="Path to com.hakios.sweetd.plist")
    ap.add_argument("--wifi-plist", default=DEFAULT_WIFI_PLIST, help="Path to com.hakios.wifi-native.plist")
    ap.add_argument("--fw-dir", default=None, help="Directory holding camera-{imx582,s5k3t2,ov8856}.tab")
    ap.add_argument("--fw-source-img", default=DEFAULT_FW_SOURCE_IMG, help="Fallback image to extract camera-*.tab from")
    ap.add_argument("--shader-cache-dir", default=None, help="Optional harvested .stage/.kernel directory")
    ap.add_argument("--expected-cache-build", default=None, help="Optional 24-hex kCacheBuild guard for shaders")
    ap.add_argument("--sweetd-token-file", default=None, help="Optional host sweetd.token file (mode 0600, never in git)")
    ap.add_argument("--spill-dir", default=DEFAULT_SPILL_DIR, help="Directory containing pack_probe_verify.py & pack_ios_userland.py")
    ap.add_argument("--apfs-tools", default=DEFAULT_APFS_TOOLS, help="Directory containing apfs.py & mkapfs.py")
    ap.add_argument("--mkboot-slot", default=DEFAULT_MKBOOT_SLOT, help="Path to mkboot_slot.py")
    ap.add_argument("--pack-probe-verify", default=DEFAULT_PACK_PROBE_VERIFY, help="Path to pack_probe_verify.py")
    ap.add_argument("--skip-kernel-token-check", action="store_true", help="Skip default kernel symbol checks")
    ap.add_argument("--stage-only", default=None, help="Only build staging tree in DIR + validate cmdline, then exit")
    return ap.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)

    # 1. Build or validate cmdline
    if args.cmdline_file:
        with open(args.cmdline_file, "r", encoding="ascii") as f:
            cmdline = f.read().strip()
        cmd_info = validate_f44_cmdline(cmdline)
    else:
        with open(args.base_cmdline, "r", encoding="ascii") as f:
            base_txt = f.read()
        cmdline = build_f44_cmdline(base_txt)
        cmd_info = validate_f44_cmdline(cmdline)

    print(
        f"  [CMDLINE] mac13-f44 len={cmd_info['length']} "
        f"(+{CMDLINE_LOADER_MARGIN}={cmd_info['with_margin']}/{CMDLINE_HARD_LIMIT}, "
        f"safe_margin={cmd_info['margin_to_safe']} B, words={cmd_info['word_count']})"
    )
    if args.write_cmdline:
        os.makedirs(os.path.dirname(os.path.abspath(args.write_cmdline)), exist_ok=True)
        with open(args.write_cmdline, "w", encoding="ascii") as f:
            f.write(cmdline + "\n")

    # 2. Import HakiOS packer modules from spill-dir
    sys.path.insert(0, args.spill_dir)
    os.environ["HAKIOS_APFS_TOOLS"] = args.apfs_tools
    import pack_probe_verify as ppv
    import pack_ios_userland as piu

    with tempfile.TemporaryDirectory(prefix="mac13_f44_pack_") as tmp:
        fw_tabs = resolve_camera_tabs(args.fw_dir, args.fw_source_img, tmp, piu_mod=piu)
        stage_dir = args.stage_only or os.path.join(tmp, "resident_stage")
        stage_summary = stage_resident_overlay(
            stage_dir,
            metal_bundle=args.metal_bundle,
            sweetd_bin=args.sweetd,
            cam_photo_bin=args.cam_photo,
            wifi_up_bin=args.wifi_up,
            fw_tabs=fw_tabs,
            camera_plugin=args.camera_plugin,
            sweetd_plist=args.sweetd_plist,
            wifi_plist=args.wifi_plist,
            shader_cache_dir=args.shader_cache_dir,
            sweetd_token_file=args.sweetd_token_file,
            expected_cache_build=args.expected_cache_build,
        )
        print(
            f"  [STAGE] {stage_summary['files']} files, {stage_summary['bytes']} B raw "
            f"(fw_tabs={len(stage_summary['fw_tabs'])}, shaders={stage_summary['shaders']})"
        )
        if args.stage_only:
            print(f"[STAGE-ONLY OK] {stage_dir}")
            return 0

        # 3. Verify kernel
        with open(args.kernel, "rb") as f:
            k_bytes = f.read()
        if not args.skip_kernel_token_check:
            for tok in DEFAULT_REQUIRED_KERNEL_TOKENS:
                if tok not in k_bytes:
                    raise PackError(f"mac13-f44 kernel missing required symbol token {tok!r}")
        print(f"  [KERNEL] mac13-f44 verified {len(k_bytes)} B")

        # 4. Open base boot image and rebuild `resident` (md0) with mkapfs.py -z --plain fw
        _ppv, image, payload, _raw = piu.open_boot_image(args.src_img)
        old_resident = piu.entry_of(payload, "resident")
        if old_resident is None:
            raise PackError(f"{args.src_img}: missing 'resident' entry")
        new_resident = rebuild_resident_apfs(piu, old_resident, stage_dir, args.apfs_tools, tmp)

        entries = []
        for name, data, off in payload.entries:
            if name == "kernel":
                data = k_bytes
            elif name == "resident":
                data = new_resident
            entries.append((name, data, off))

        rebuilt_payload = ppv.Payload(payload.blob, payload.dtb, payload.at, payload.size, entries)
        out_bytes = ppv.rebuild(image, rebuilt_payload, cmdline)

        os.makedirs(args.out_dir, exist_ok=True)
        dst_img = os.path.join(args.out_dir, args.out_img_name)
        dst_slot = os.path.join(args.out_dir, args.out_slot_name)
        piu.write_atomic(dst_img, out_bytes)

        # 5. Verify boot image (pack_probe_verify.py 10/10 PASS)
        run_checked([sys.executable, args.pack_probe_verify, "verify", dst_img], "pack_probe_verify")

        # 6. Pack HKBOOT slot & verify with --max-payload-blocks 16382
        run_checked(
            [
                sys.executable,
                args.mkboot_slot,
                "pack",
                "-o",
                dst_slot,
                "--os",
                "macos",
                "--label",
                args.label,
                "--part-name",
                "macos",
                dst_img,
            ],
            "mkboot_slot pack",
        )
        run_checked(mkboot_slot_verify_cmd(args.mkboot_slot, dst_slot), "mkboot_slot verify (max 16382)")

        slot_sz = os.path.getsize(dst_slot)
        bounds = validate_slot_bounds(slot_sz)
        sha_img = hashlib.sha256(out_bytes).hexdigest()
        with open(dst_slot, "rb") as f:
            sha_slot = hashlib.sha256(f.read()).hexdigest()
        print(f"[PASS mac13-f44 IMG ] {dst_img}  {len(out_bytes)} B  sha256={sha_img}")
        print(
            f"[PASS mac13-f44 SLOT] {dst_slot}  {slot_sz} B "
            f"(payload {bounds['payload_blocks']}/{HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS} blks, "
            f"free={bounds['free_bytes'] / (1024 * 1024):.3f} MiB, last_lba={bounds['last_lba']} < {HKLAYOUT_LBA}) "
            f"sha256={sha_slot}"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())

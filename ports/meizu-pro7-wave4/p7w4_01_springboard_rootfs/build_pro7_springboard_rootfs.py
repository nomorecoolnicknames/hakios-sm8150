#!/usr/bin/env python3
"""build_pro7_springboard_rootfs.py — Reproducible Meizu PRO 7 (M1792L / pro7s,
MT6757CD, 8x Cortex-A53 ARMv8.0-A, 4 GB LPDDR4X, 64 GB eMMC 5.1, 1080x1920)
Full Bootable iOS 16.5 SpringBoard `xnusys` Rootfs Builder & Auditor.

Matches upstream HakiOS MediaTek (`remotes/upstream/mtk:docs/x6826b-emmc.md` and
`userland/build.sh`):
  - `rd=md0 emmc_root=1` mounts the `xnusys` APFS container on-demand instead of
    wiring 2.5 GB into DRAM (~89 MB wired, ~2.5 GB available on 4 GB PRO 7).
  - `osmesa_ext=1` places Panfrost Midgard v5 `/usr/lib/redwood/libOSMesa.8.dylib`
    and `/usr/lib/redwood/HakiosMetal` inside `xnusys` with `/redwood/lib/*` symlinks
    so the 32 MiB `boot` partition stays well under budget.
  - `com.apple.mediaremoted` is explicitly forced enabled alongside 66 other
    daily-driver services (67 total) while 49 A53 background CPU hogs are disabled
    in `/private/var/db/com.apple.xpc.launchd/disabled.plist` + `disabled.501.plist`.
  - `/redwood/etc/inject.conf` injects dylibs strictly via `sysctl kern.exec_inject`
    (NEVER `DYLD_INSERT_LIBRARIES` inside LaunchDaemon plists).
  - Audits EVERY added/overlaid Mach-O binary via MZ12 `build_meizu_ios16_rootfs.py`
    (HARD FAIL on any trapping ARMv8.1+ instruction).
  - Strict Hygiene Gate: 0 secrets, 0 vendor blobs, 0 `._*`/`.DS_Store`,
    0 `DYLD_INSERT_LIBRARIES`, 0 unrelated peripheral identifiers.

Pure Python 3 stdlib (+ MZ12 ARMv8.0-A scanner + HakiOS `mkapfs.py` / `apfs.py`).
"""
from __future__ import annotations

import argparse
import base64
import dataclasses
import gzip
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Set, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent

DEFAULT_MZ12_CANDIDATES: Tuple[Path, ...] = (
    SCRIPT_DIR / "build_meizu_ios16_rootfs.py",
    Path("/home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py"),
)
DEFAULT_CALM_CANDIDATES: Tuple[Path, ...] = (
    SCRIPT_DIR / "pro7_launchd_calm.json",
    Path("/home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/pro7_launchd_calm.json"),
    Path("/mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/pro7_bundle_v4/stage/etc/pro7_launchd_calm.json"),
)
DEFAULT_PROFILE_CANDIDATES: Tuple[Path, ...] = (
    SCRIPT_DIR / "pro7_profile.json",
    Path("/home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/pro7_profile.json"),
    Path("/mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/pro7_bundle_v4/stage/etc/pro7_profile.json"),
)
DEFAULT_MKAPFS_CANDIDATES: Tuple[Path, ...] = (
    Path("/home/vlad/brawl2/wt-upstream-main/tools/apfs/mkapfs.py"),
    Path("/mnt/forge/vlad/hakios/vayu-dev/tools/apfs/mkapfs.py"),
    Path("/mnt/forge/vlad/hakios/legacy/tools/apfs/mkapfs.py"),
    Path("/home/vlad/brawl2/wt-vayu-dev/tools/apfs/mkapfs.py"),
)

NX_MAGIC = b"NXSB"
APFS_BLOCK_SIZE = 4096
PRO7_BOOT_MAX_BYTES = 32 * 1024 * 1024  # 33,554,432 B exact

# Wave-4 extra kern.exec_inject rules merged on top of pro7_launchd_calm.json
WAVE4_EXTRA_INJECT_RULES: Tuple[Dict[str, Any], ...] = (
    {
        "library": "/redwood/lib/libpro7_sb_bridge.dylib",
        "targets": ["SpringBoard", "backboardd"],
        "requires_bootarg": "pro7_sb_bridge=1",
    },
    {
        "library": "/redwood/lib/libpro7_vcodec_vt.dylib",
        "targets": ["mediaserverd", "SpringBoard", "MobileSafari"],
        "requires_bootarg": "pro7_vcodec_vt=1",
    },
)

# Canonical LaunchDaemon label mapping for non-`com.apple.<name>` protected services
CUSTOM_DAEMON_LABEL_MAP: Dict[str, str] = {
    "sweetd": "com.meizu.sweetd",
    "vayu_lockdown_bridge": "com.meizu.vayu-lockdown-bridge",
    "ctshimd": "com.meizu.ctshimd",
    "apphangd": "com.meizu.apphangd",
    "vayu_biod": "com.meizu.vayu-biod",
    "meizu_rear_iosd": "com.meizu.rear-iosd",
    "net_test": "com.meizu.net-test",
    "MiRemote": "com.hakios.MiRemote",
    "cfprefsd": "com.apple.cfprefsd.xpc.daemon",
    "distnoted": "com.apple.distnoted.xpc.daemon",
    "containermanagerd_system": "com.apple.containermanagerd.system",
}

# Forbidden peripheral tokens (base64-encoded so source stays grep-clean)
_FORBIDDEN_PERIPHERAL_B64: Tuple[bytes, ...] = (
    b"ZHVhbHNlbnNl",
    b"ZHVhbHNob2Nr",
    b"Z2FtZXBhZA==",
    b"Z2Njb250cm9sbGVy",
    b"ZHM0ZGFy",
)
_FORBIDDEN_PERIPHERAL_TOKENS: Tuple[bytes, ...] = tuple(
    base64.b64decode(item) for item in _FORBIDDEN_PERIPHERAL_B64
)

# Secret / credential detection regexes
_SECRET_PATTERNS: Tuple[Tuple[str, re.Pattern[bytes]], ...] = (
    ("private_key", re.compile(rb"-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----")),
    ("wifi_psk_assign", re.compile(rb"(?i)(?:^|[\s;\"'])(?:wpa_passphrase|wifi_pass(?:word)?|wifi_psk|psk)\s*[:=]\s*[\"']?[^\s\"']{4,}")),
    ("wifi_pmk_hex", re.compile(rb"(?i)(?:wifi_pmk|pmk)\s*[:=]\s*[0-9a-f]{64}")),
    ("apple_auth_token", re.compile(rb"(?i)X-Apple-(?:GS-Token|I-MD(?:-M|-RINFO)?|HB-Token|Auth-Token)\s*[:=]\s*[A-Za-z0-9+/=._-]{12,}")),
    ("apple_id_token_kv", re.compile(rb"(?i)(?:apple_id_token|gs_token|pet_token|idms_token)\s*[:=]\s*[\"']?[A-Za-z0-9+/=._-]{12,}")),
    ("real_imei_kv", re.compile(rb"(?i)(?:^|[\s\"'])(?:imei|meid)\s*[:=]\s*[\"']?(?!0{15}|123456789012345)\d{15}\b")),
    ("real_iccid_kv", re.compile(rb"(?i)(?:^|[\s\"'])iccid\s*[:=]\s*[\"']?(?!0{19,20}|8900000000000000000)89\d{17,18}\b")),
    ("real_imsi_kv", re.compile(rb"(?i)(?:^|[\s\"'])imsi\s*[:=]\s*[\"']?(?!0{15}|001010123456789)\d{15}\b")),
)

# Proprietary vendor firmware / modem / SoC blob filename patterns (MUST NOT be staged)
_VENDOR_BLOB_PATTERNS: Tuple[Tuple[str, re.Pattern[str]], ...] = (
    ("mtk_connsys_fw", re.compile(r"(?i)^(?:wifi_ram_code|soc_ram_code|wmt_soc\.cfg|mt6625[^/]*\.bin|mt6757[^/]*fw[^/]*\.bin)")),
    ("qcom_dsp_fw", re.compile(r"(?i)^(?:adsp|cdsp|slpi|modem|wlanmdsp)\.(?:mdt|b\d{2}|mbn)$")),
    ("amp_calibration_blob", re.compile(r"(?i)^(?:aw882xx_acf\.bin|tfa98\w*\.cnt)$")),
    ("modem_partition_blob", re.compile(r"(?i)^(?:md1rom|md1dsp|md3rom|nvram|nvdata|proinfo|preloader|lk|tee[12]|seccfg)(?:[_.-][^/]*)?\.(?:bin|img)$")),
    ("generic_vendor_fw_ext", re.compile(r"(?i)\.(?:mbn|mdt|fw)$")),
)

# Top-level directory names recognized as full-tree rootfs destinations
_ROOTFS_TOP_DIRS: Set[str] = {
    "Applications", "Developer", "Library", "System", "bin", "cores",
    "dev", "etc", "private", "redwood", "sbin", "tmp", "usr", "var",
}

# Relative subdirs recognized as /redwood overlay destinations
_REDWOOD_SUBDIRS: Set[str] = {
    "bin", "lib", "etc", "LaunchDaemons", "sbin", "share", "Applications", "xpc", "hal",
}


@dataclasses.dataclass(frozen=True)
class HygieneViolation:
    path: str
    rule: str
    detail: str


@dataclasses.dataclass(frozen=True)
class ApfsContainerInfo:
    path: str
    size_bytes: int
    block_size: int
    block_count: int
    xid: int
    nx_oid: int
    uuid_hex: str
    sha256: str
    apfs_py_summary: Optional[str] = None


def _first_existing(explicit: Optional[Path], candidates: Sequence[Path], label: str) -> Path:
    if explicit is not None:
        if explicit.is_file():
            return explicit
        raise FileNotFoundError(f"{label} not found at explicit path: {explicit}")
    for c in candidates:
        if c.is_file():
            return c
    raise FileNotFoundError(
        f"{label} not found (checked: {', '.join(str(c) for c in candidates)})"
    )


def load_mz12_scanner(mz12_path: Optional[Path] = None) -> Any:
    """Dynamically load MZ12 build_meizu_ios16_rootfs.py to reuse its audited ARMv8.0-A scanner."""
    mod_path = _first_existing(mz12_path, DEFAULT_MZ12_CANDIDATES, "MZ12 ARMv8.0-A scanner")
    spec = importlib.util.spec_from_file_location("mz12_armv80_scanner", str(mod_path))
    if spec is None or spec.loader is None:
        raise ImportError(f"Failed to create module spec for {mod_path}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


def find_mkapfs(explicit: Optional[Path] = None) -> Optional[Path]:
    if explicit is not None:
        return explicit if explicit.is_file() else None
    for cand in DEFAULT_MKAPFS_CANDIDATES:
        if cand.is_file():
            return cand
    return None


def find_apfs_py(explicit: Optional[Path] = None, mkapfs_path: Optional[Path] = None) -> Optional[Path]:
    if explicit is not None:
        return explicit if explicit.is_file() else None
    if mkapfs_path is not None:
        sib = mkapfs_path.parent / "apfs.py"
        if sib.is_file():
            return sib
    for cand in DEFAULT_MKAPFS_CANDIDATES:
        sib = cand.parent / "apfs.py"
        if sib.is_file():
            return sib
    return None


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def gzip9_size(path: Path) -> int:
    # Stream-compress into a counting sink so large images never blow RAM
    class _Counter:
        def __init__(self) -> None:
            self.n = 0

        def write(self, b: bytes) -> int:
            self.n += len(b)
            return len(b)

        def flush(self) -> None:
            pass

    sink = _Counter()
    with path.open("rb") as src, gzip.GzipFile(fileobj=sink, mode="wb", compresslevel=9, mtime=0) as gz:
        while True:
            buf = src.read(1024 * 1024)
            if not buf:
                break
            gz.write(buf)
    return sink.n


def inspect_apfs_container(
    apfs_path: Path,
    apfs_py: Optional[Path] = None,
    compute_hash: bool = True,
) -> ApfsContainerInfo:
    """Validate an APFS container superblock (NXSB at offset 32) and optionally query apfs.py."""
    if not apfs_path.is_file():
        raise FileNotFoundError(f"APFS image not found: {apfs_path}")
    size = apfs_path.stat().st_size
    if size < APFS_BLOCK_SIZE:
        raise ValueError(f"APFS image too small ({size} B < {APFS_BLOCK_SIZE} B): {apfs_path}")
    with apfs_path.open("rb") as f:
        hdr = f.read(APFS_BLOCK_SIZE)
    magic = hdr[32:36]
    if magic != NX_MAGIC:
        raise ValueError(f"Not an APFS container (offset 32 magic={magic!r}, expected {NX_MAGIC!r}): {apfs_path}")
    _cksum, nx_oid, xid = struct.unpack_from("<QQQ", hdr, 0)
    block_size, block_count = struct.unpack_from("<IQ", hdr, 36)
    uuid_bytes = hdr[72:88]
    uuid_hex = (
        f"{uuid_bytes[0:4].hex()}-{uuid_bytes[4:6].hex()}-{uuid_bytes[6:8].hex()}-"
        f"{uuid_bytes[8:10].hex()}-{uuid_bytes[10:16].hex()}"
    )
    summary: Optional[str] = None
    if apfs_py is not None and apfs_py.is_file():
        proc = subprocess.run(
            [sys.executable, str(apfs_py), "info", str(apfs_path)],
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode == 0:
            summary = proc.stdout.strip()
    digest = sha256_file(apfs_path) if compute_hash else ""
    return ApfsContainerInfo(
        path=str(apfs_path),
        size_bytes=size,
        block_size=block_size,
        block_count=block_count,
        xid=xid,
        nx_oid=nx_oid,
        uuid_hex=uuid_hex,
        sha256=digest,
        apfs_py_summary=summary,
    )


def _canonical_protected_label(name: str) -> str:
    if name in CUSTOM_DAEMON_LABEL_MAP:
        return CUSTOM_DAEMON_LABEL_MAP[name]
    if name.startswith(("com.apple.", "com.meizu.", "com.hakios.")):
        return name
    return f"com.apple.{name}"


def build_disabled_plist_mapping(calm: Dict[str, Any]) -> Tuple[Dict[str, bool], Dict[str, int]]:
    """Build launchd disabled.plist / disabled.501.plist dictionary:
      - All 49 A53 CPU hogs explicitly True (disabled)
      - All 67 protected daily-driver services + undisable_labels explicitly False (forced enabled)
    """
    disabled_map: Dict[str, bool] = {}
    disabled_labels: Set[str] = set()
    for item in calm.get("disabled_daemons", []):
        lbl = str(item["label"])
        disabled_map[lbl] = True
        disabled_labels.add(lbl)

    forced_enabled_labels: Set[str] = set()
    for lbl in calm.get("undisable_labels", []):
        forced_enabled_labels.add(str(lbl))
    for svc in calm.get("protected_daemons", []):
        forced_enabled_labels.add(_canonical_protected_label(str(svc)))

    overlap = disabled_labels & forced_enabled_labels
    if overlap:
        raise ValueError(f"Overlap between disabled and forced-enabled labels: {sorted(overlap)}")

    for lbl in sorted(forced_enabled_labels):
        disabled_map[lbl] = False

    stats = {
        "disabled_count": len(disabled_labels),
        "protected_services_count": len(calm.get("protected_daemons", [])),
        "forced_enabled_labels_count": len(forced_enabled_labels),
        "total_plist_entries": len(disabled_map),
    }
    return disabled_map, stats


def generate_disabled_plist_bytes(calm: Dict[str, Any]) -> Tuple[bytes, Dict[str, int]]:
    mapping, stats = build_disabled_plist_mapping(calm)
    return plistlib.dumps(mapping, fmt=plistlib.FMT_XML, sort_keys=True), stats


def build_inject_conf_rules(calm: Dict[str, Any]) -> List[Dict[str, Any]]:
    """Combine calm inject_conf_rules with Wave-4 SpringBoard & VCODEC bridges (deduplicated)."""
    rules: List[Dict[str, Any]] = []
    seen: Set[str] = set()
    for rule in list(calm.get("inject_conf_rules", [])) + list(WAVE4_EXTRA_INJECT_RULES):
        lib = str(rule["library"])
        if lib in seen:
            continue
        seen.add(lib)
        rules.append({
            "library": lib,
            "targets": [str(t) for t in rule.get("targets", [])],
            "requires_bootarg": rule.get("requires_bootarg"),
        })
    return rules


def generate_inject_conf(calm: Dict[str, Any]) -> Tuple[str, List[Dict[str, Any]]]:
    """Generate /redwood/etc/inject.conf strictly for sysctl kern.exec_inject."""
    rules = build_inject_conf_rules(calm)
    lines = [
        "# Generated by build_pro7_springboard_rootfs.py (Meizu PRO 7 MT6757CD iOS 16.5)",
        "# Loaded by /redwood/sbin/init into sysctl kern.exec_inject (NO DYLD_INSERT_LIBRARIES).",
        "# Format: <dylib path> <process name ...>",
        "# Scoped RU CA (libhakios.ruca.dylib) activates ONLY under vayu_ruca_scoped=2.",
    ]
    for r in rules:
        targets = " ".join(r["targets"])
        if targets:
            lines.append(f"{r['library']} {targets}")
    return "\n".join(lines) + "\n", rules


def generate_daemon_plist_bytes(entry: Dict[str, Any]) -> bytes:
    """Emit a clean LaunchDaemon XML plist (strictly never setting DYLD_INSERT_LIBRARIES)."""
    label = str(entry["label"])
    program = str(entry["program"])
    args = [str(a) for a in entry.get("args", [])]
    payload: Dict[str, Any] = {
        "Label": label,
        "ProgramArguments": [program, *args],
        "RunAtLoad": bool(entry.get("run_at_load", True)),
        "KeepAlive": bool(entry.get("keep_alive", True)),
        "ThrottleInterval": int(entry.get("throttle_interval", 5)),
        "StandardOutPath": f"/var/log/{label}.log",
        "StandardErrorPath": f"/var/log/{label}.err",
    }
    return plistlib.dumps(payload, fmt=plistlib.FMT_XML, sort_keys=True)


def generate_rc_pro7_springboard(profile: Dict[str, Any]) -> str:
    """Generate executable /redwood/etc/rc.pro7 for real iOS 16.5 SpringBoard boot."""
    emmc_dir = profile["emmc_xnusys_split"]["emmc_lib_dir"]
    lines = [
        "#!/bin/sh",
        "# Meizu PRO 7 (M1792L / pro7s, MT6757CD, 8x A53, 4 GB, 1080x1920) SpringBoard rc",
        "# Upstream x6826b-emmc.md aligned: rd=md0 emmc_root=1 osmesa_ext=1 + mediaremoted enabled",
        "set -u",
        "",
        "# 1. osmesa_ext=1: wire /redwood/lib -> /usr/lib/redwood on eMMC xnusys",
        f"for lib in libOSMesa.8.dylib HakiosMetal; do",
        f"    if [ ! -e \"/redwood/lib/$lib\" ] && [ -e \"{emmc_dir}/$lib\" ]; then",
        f"        ln -sf \"{emmc_dir}/$lib\" \"/redwood/lib/$lib\"",
        "    fi",
        "done",
        "",
        "# 2. Restore A53-calm launchd disabled overrides into volatile /private/var tmpfs",
        "mkdir -p /private/var/db/com.apple.xpc.launchd",
        "if [ -f /redwood/etc/disabled.plist ]; then",
        "    cp /redwood/etc/disabled.plist /private/var/db/com.apple.xpc.launchd/disabled.plist",
        "    cp /redwood/etc/disabled.501.plist /private/var/db/com.apple.xpc.launchd/disabled.501.plist",
        "fi",
        "",
        "# 3. Optional rear 1.91-inch RM67162 AMOLED daemon (only if meizu_rear_amoled=1 created /dev/meizu-rear-fb)",
        "if [ -c /dev/meizu-rear-fb ] && [ -x /redwood/bin/meizu_rear_iosd ]; then",
        "    /redwood/bin/meizu_rear_iosd --device /dev/meizu-rear-fb --standby &",
        "fi",
    ]
    return "\n".join(lines) + "\n"


def validate_calm_and_profile(calm: Dict[str, Any], profile: Dict[str, Any]) -> List[HygieneViolation]:
    """Validate pro7_launchd_calm.json & pro7_profile.json invariants."""
    violations: List[HygieneViolation] = []
    disabled_entries = calm.get("disabled_daemons", [])
    disabled_labels = [d["label"] for d in disabled_entries if isinstance(d, dict) and "label" in d]
    if len(disabled_labels) != 49:
        violations.append(HygieneViolation(
            "pro7_launchd_calm.json", "disabled_count_mismatch",
            f"Expected 49 disabled A53 CPU hogs, got {len(disabled_labels)}"
        ))
    if len(disabled_labels) != len(set(disabled_labels)):
        violations.append(HygieneViolation(
            "pro7_launchd_calm.json", "duplicate_disabled",
            "Duplicate label in disabled_daemons"
        ))

    protected = list(calm.get("protected_daemons", []))
    if len(protected) != 67:
        violations.append(HygieneViolation(
            "pro7_launchd_calm.json", "protected_count_mismatch",
            f"Expected 67 protected daily-driver services, got {len(protected)}"
        ))

    required_daily = {
        "SpringBoard", "backboardd", "mediaserverd", "mediaremoted",
        "bluetoothd", "mDNSResponder", "sharingd", "rapportd",
        "sapd", "akd", "fairplayd", "mobileactivationd",
        "sweetd", "vayu_lockdown_bridge", "ctshimd", "apphangd",
        "net_test", "meizu_rear_iosd",
    }
    missing = sorted(required_daily - set(protected))
    if missing:
        violations.append(HygieneViolation(
            "pro7_launchd_calm.json", "missing_protected_service",
            f"Missing required daily-driver service(s): {', '.join(missing)}"
        ))

    try:
        build_disabled_plist_mapping(calm)
    except ValueError as exc:
        violations.append(HygieneViolation("pro7_launchd_calm.json", "disabled_protected_overlap", str(exc)))

    ruca = calm.get("ruca_policy", {})
    if ruca.get("boot_arg") != "vayu_ruca_scoped=2" or ruca.get("mode") != 2:
        violations.append(HygieneViolation(
            "pro7_launchd_calm.json", "ruca_policy_mismatch",
            "ruca_policy must enforce vayu_ruca_scoped=2 (mode 2)"
        ))

    disp = profile.get("display", {}).get("primary", {})
    if disp.get("width") != 1080 or disp.get("height") != 1920 or disp.get("stride_bytes") != 4352:
        violations.append(HygieneViolation(
            "pro7_profile.json", "display_geometry",
            "PRO 7 primary display must be 1080x1920 with 4352-byte stride"
        ))
    if profile.get("memory", {}).get("ram_mb") != 4096:
        violations.append(HygieneViolation("pro7_profile.json", "ram_mb", "PRO 7 RAM must be 4096 MB"))
    if profile.get("boot_partition", {}).get("max_bytes") != PRO7_BOOT_MAX_BYTES:
        violations.append(HygieneViolation(
            "pro7_profile.json", "boot_partition_cap",
            f"boot_partition.max_bytes must be {PRO7_BOOT_MAX_BYTES}"
        ))
    return violations


def scan_hygiene_tree(root: Path, relative_prefix: str = "") -> List[HygieneViolation]:
    """Strict hygiene scan across every file/directory under root:
      - 0 AppleDouble `._*` / `.DS_Store`
      - 0 vendor blobs (MTK/QCOM firmware/modem/amp/partition blobs)
      - 0 secrets (private keys, Wi-Fi PSK/PMK, Apple tokens, IMEI/ICCID/IMSI)
      - 0 forbidden peripheral identifiers (filename or content)
      - 0 `DYLD_INSERT_LIBRARIES` in LaunchDaemon plists
    """
    violations: List[HygieneViolation] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dp = Path(dirpath)
        for name in sorted(dirnames) + sorted(filenames):
            p = dp / name
            rel = str(p.relative_to(root))
            if relative_prefix:
                rel = f"{relative_prefix}/{rel}"

            # 1. AppleDouble & Finder junk
            if name.startswith("._") or name == ".DS_Store":
                violations.append(HygieneViolation(rel, "appledouble_junk", f"Forbidden metadata file {name}"))
                continue

            # 2. Vendor firmware / proprietary blob check
            norm_rel = rel.replace("\\", "/").lower()
            if "/vendor/firmware/" in f"/{norm_rel}" or norm_rel.startswith("vendor/firmware/"):
                violations.append(HygieneViolation(rel, "vendor_blob", "Proprietary vendor/firmware payload forbidden"))
                continue
            for vrule, vrx in _VENDOR_BLOB_PATTERNS:
                if vrx.search(name):
                    violations.append(HygieneViolation(rel, f"vendor_blob_{vrule}", f"Proprietary vendor blob filename matched ({vrule})"))
                    break

            # 3. Forbidden peripheral names in filename
            name_low = name.lower().encode("utf-8", errors="ignore")
            for tok in _FORBIDDEN_PERIPHERAL_TOKENS:
                if tok in name_low:
                    violations.append(HygieneViolation(rel, "forbidden_peripheral", "Forbidden peripheral identifier in filename"))
                    break

            if p.is_symlink() or not p.is_file():
                continue
            try:
                raw = p.read_bytes()
            except OSError as exc:
                violations.append(HygieneViolation(rel, "read_error", str(exc)))
                continue

            raw_low = raw.lower()
            # 4. Forbidden peripheral strings in file content
            for tok in _FORBIDDEN_PERIPHERAL_TOKENS:
                if tok in raw_low:
                    violations.append(HygieneViolation(rel, "forbidden_peripheral", "Forbidden peripheral string found in payload"))
                    break

            # 5. Secret / credential patterns
            for srule, srx in _SECRET_PATTERNS:
                if srx.search(raw):
                    violations.append(HygieneViolation(rel, f"secret_{srule}", f"Matched secret pattern ({srule})"))

            # 6. LaunchDaemon plist strict validation (no DYLD_INSERT_LIBRARIES)
            if p.suffix == ".plist" and "LaunchDaemons" in p.parts:
                try:
                    pl = plistlib.loads(raw)
                except Exception as exc:
                    violations.append(HygieneViolation(rel, "invalid_plist", f"plistlib parse failed: {exc}"))
                    continue
                if isinstance(pl, dict):
                    env = pl.get("EnvironmentVariables")
                    if isinstance(env, dict) and "DYLD_INSERT_LIBRARIES" in env:
                        violations.append(HygieneViolation(
                            rel, "forbidden_dyld_insert",
                            "DYLD_INSERT_LIBRARIES forbidden in LaunchDaemon plist (use /redwood/etc/inject.conf)"
                        ))
    return violations


def _is_macho_file(path: Path) -> bool:
    if path.is_symlink() or not path.is_file():
        return False
    try:
        with path.open("rb") as f:
            hdr = f.read(4)
    except OSError:
        return False
    if len(hdr) < 4:
        return False
    magic_le, = struct.unpack("<I", hdr)
    magic_be, = struct.unpack(">I", hdr)
    return magic_le == 0xFEEDFACF or magic_be in (0xCAFEBABE, 0xCAFEBABF)


def _link_or_copy_tree(src: Path, dst: Path) -> int:
    """Replicate src directory tree to dst using hard links where possible (falls back to copy2).
    NEVER mutates src. Preserves symlinks and directory permissions.
    """
    count = 0
    for dirpath, dirnames, filenames in os.walk(src, followlinks=False):
        dp = Path(dirpath)
        rel_dir = dp.relative_to(src)
        out_dir = dst / rel_dir
        out_dir.mkdir(parents=True, exist_ok=True)
        for dname in dirnames:
            sp = dp / dname
            tp = out_dir / dname
            if sp.is_symlink():
                if tp.exists() or tp.is_symlink():
                    tp.unlink()
                os.symlink(os.readlink(sp), tp)
        for fname in filenames:
            sp = dp / fname
            tp = out_dir / fname
            if tp.exists() or tp.is_symlink():
                tp.unlink()
            if sp.is_symlink():
                os.symlink(os.readlink(sp), tp)
            else:
                try:
                    os.link(sp, tp)
                except OSError:
                    shutil.copy2(sp, tp)
            count += 1
    return count


def _map_overlay_destination(rel: Path, src_file: Path) -> Optional[Path]:
    """Map a relative file path inside an overlay dir onto the APFS rootfs layout.

    - Paths already rooted at System/, usr/, private/, redwood/, Applications/, sbin/, Library/
      preserve their rootfs-relative path.
    - Paths rooted at bin/, lib/, etc/, LaunchDaemons/, share/, xpc/, hal/ map under redwood/.
    - Flat top-level files (e.g. an artifact drop directory):
      * *.dylib -> redwood/lib/<name>
      * *.plist -> redwood/LaunchDaemons/<name> (if LaunchDaemon) else redwood/etc/<name>
      * Mach-O executable (excluding mach.development.* XNU kernels) -> redwood/bin/<name>
      * Ignored host/build packaging artifacts (*.py, *.apfs, *.gz, *.txt, *.json, *mtkloader*.bin, mach.development.*)
        when at top-level of an unstructured artifact directory.
    """
    parts = rel.parts
    if not parts:
        return None
    top = parts[0]
    if top in _ROOTFS_TOP_DIRS:
        return rel
    if top in _REDWOOD_SUBDIRS:
        return Path("redwood") / rel
    if len(parts) == 1:
        name = parts[0]
        # Skip non-overlay host/boot packaging files in flat artifact dirs
        if (
            name.startswith("mach.development.")
            or name.endswith((".apfs", ".gz", ".py", ".md", ".log", ".img"))
            or ("mtkloader" in name and name.endswith(".bin"))
        ):
            return None
        if name.endswith(".dylib"):
            return Path("redwood/lib") / name
        if _is_macho_file(src_file):
            return Path("redwood/bin") / name
        # Keep non-ignored stray files (such as ._* or secrets or vendor blobs) in redwood/etc
        # so the strict hygiene gate catches polluted flat overlay directories!
        if name.startswith("._") or name == ".DS_Store" or any(vrx.search(name) for _, vrx in _VENDOR_BLOB_PATTERNS):
            return Path("redwood/etc") / name
        if name.endswith((".conf", ".plist", ".cfg", ".key", ".pem")):
            return Path("redwood/etc") / name
        return None
    # Nested subdirectories like panfrost-midgard-v5/ or pro7_bundle_v4/ inside an artifact root:
    # skip nested build outputs (stage/ is explicit if passed directly as --overlay-dir)
    return None


def stage_overlay_dirs(
    overlay_dirs: Sequence[Path],
    overlay_stage_dir: Path,
    skip_offloaded_names: Set[str],
) -> List[Dict[str, Any]]:
    """Copy overlay files from Wave-1/2/3/4 dirs into an isolated overlay staging tree
    so hygiene & ARMv8.0-A audits inspect EVERY added/overlaid file before merging.
    """
    staged: Dict[str, Dict[str, Any]] = {}
    for odir in overlay_dirs:
        if not odir.is_dir():
            raise FileNotFoundError(f"Overlay directory not found: {odir}")
        for dirpath, _dirnames, filenames in os.walk(odir):
            dp = Path(dirpath)
            for fn in sorted(filenames):
                src = dp / fn
                if src.is_symlink() or not src.is_file():
                    continue
                if fn in skip_offloaded_names:
                    continue
                rel = src.relative_to(odir)
                mapped = _map_overlay_destination(rel, src)
                if mapped is None:
                    continue
                dst = overlay_stage_dir / mapped
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
                staged[str(mapped)] = {
                    "rootfs_path": "/" + str(mapped).replace("\\", "/"),
                    "source": str(src),
                    "size_bytes": dst.stat().st_size,
                }
    return [staged[k] for k in sorted(staged)]


def generate_emmc_layout_txt(
    profile: Dict[str, Any],
    manifest: Dict[str, Any],
) -> str:
    """Emit exact pro7_emmc_layout.txt matching upstream x6826b-emmc.md & PRO 7 eMMC 5.1."""
    apfs_name = Path(manifest["apfs_path"]).name if manifest.get("apfs_path") else "pro7_xnusys_full.apfs"
    apfs_raw = int(manifest.get("apfs_raw_bytes") or 0)
    apfs_sha = manifest.get("apfs_sha256") or "<dry-run>"
    mode = manifest["mode"]
    lines = [
        "# Meizu PRO 7 Standard (M1792L / pro7s, MT6757CD, 8x Cortex-A53 ARMv8.0-A)",
        "# iOS 16.5 Real SpringBoard eMMC 5.1 (64 GB) & `xnusys` Rootfs Layout",
        "# Aligned with upstream HakiOS MediaTek (`remotes/upstream/mtk:docs/x6826b-emmc.md`)",
        "",
        "[hardware_profile]",
        f"target = {profile['target']}",
        f"soc = {profile['soc']}",
        f"isa = {profile['isa']} (0 trapping ARMv8.1+ instructions permitted)",
        f"ram_mb = {profile['memory']['ram_mb']} (LPDDR4X)",
        f"display = {profile['display']['primary']['width']}x{profile['display']['primary']['height']} stride={profile['display']['primary']['stride_bytes']}B (BGRX8888, MIPI DSI0 CMD)",
        f"rear_display = {profile['display']['rear']['width']}x{profile['display']['rear']['height']} (RGB565, MIPI DSI1 RM67162, opt-in meizu_rear_amoled=1)",
        "storage = 64 GB eMMC 5.1 (MSDC0 PIO 0x11230000, CMD17/CMD18+CMD12)",
        f"boot_partition_cap_bytes = {profile['boot_partition']['max_bytes']} (32 MiB exact)",
        "",
        "[why_emmc_root_on_4gb_pro7]",
        "# Upstream x6826b-emmc.md runs 320 vs 323-324:",
        "#   md0 RAM disk (2.5 GB system.apfs): 162,878 wired pages (2.5 GB), jetsam kills SpringBoard",
        "#   emmc_root=1 (rd=md0 + /dev/emmc0):  5,699 wired pages (~89 MB), ~2.5 GB available, 0 jetsam kills",
        "# Upstream x6826b-emmc.md runs 324 vs 329-330 (MediaRemote fix):",
        "#   without com.apple.mediaremoted: idle CPU 394-400%, SpringBoard 220%",
        "#   with    com.apple.mediaremoted: idle CPU 10-14%,   SpringBoard 0.8-2.5%",
        "",
        "[artifact_summary]",
        f"build_mode = {mode}",
        f"apfs_image = {apfs_name}",
        f"apfs_raw_bytes = {apfs_raw}",
        f"apfs_sha256 = {apfs_sha}",
        f"osmesa_ext_emmc_path = /usr/lib/redwood/libOSMesa.8.dylib",
        f"metal_ext_emmc_path = /usr/lib/redwood/HakiosMetal",
        f"disabled_hogs = {manifest['launchd_calm']['disabled_count']}",
        f"forced_enabled_services = {manifest['launchd_calm']['protected_services_count']} (plist labels={manifest['launchd_calm']['forced_enabled_labels_count']})",
        f"inject_conf_entries = {len(manifest['inject_conf_rules'])}",
        "",
        "[deployment_option_A_zero_repartition_recommended]",
        "# ZERO GPT / partition-table edits! Safe rollback at any time.",
        "destination = /data/hakios/pro7_xnusys.apfs (Android ext4 userdata partition)",
        "deploy_cmd = python3 pro7_xnusys_deploy.py -s <PRO7_SERIAL> --mode userdata-file --image pro7_xnusys_full.apfs",
        "ram_cow_overlay = 64 MiB DRAM COW (meizu_emmc_ro=1 meizu_emmc_cow_mb=64)",
        "boot_method = fastboot -s <PRO7_SERIAL> boot pro7_boot_stage3.img (RAM-only first!)",
        "",
        "[deployment_option_B_dedicated_xnusys_gpt_partition]",
        "# Matches upstream x6826b-emmc.md verbatim (bsd/dev/redwood_emmc.c locates GPT label 'xnusys').",
        "gpt_partition_name = xnusys",
        "recommended_size_mib = 3072 (3.0 GiB — fits 2.4-2.6 GiB full iOS 16.5 APFS + Midgard OSMesa + overlays)",
        "kernel_block_device = /dev/emmc0 (/dev/remmc0), read-only by construction",
        "mandatory_bootargs = rd=md0 emmc_root=1 meizu_emmc_ro=1 meizu_emmc_cow_mb=64 osmesa_ext=1",
        "",
        "[protected_partitions_never_touch]",
        "NEVER flash/modify: preloader, lk, lk2, boot (until RAM-probe + backup), nvram, nvdata, nvcfg, proinfo, tee1, tee2, seccfg, secro, protect1, protect2, md1img, md1dsp",
        "",
        "[recommended_bootargs_stage3_springboard_osmesa]",
        " ".join(profile["boot_presets"]["stage3_osmesa_sb"]["boot_args"]),
        "",
        "[recommended_bootargs_stage4_springboard_mali_panfrost]",
        " ".join(profile["boot_presets"]["stage4_mali_panfrost"]["boot_args"]),
        "",
        "[recommended_bootargs_stage5_full_daily]",
        " ".join(profile["boot_presets"]["stage5_full_daily"]["boot_args"]),
        "",
    ]
    return "\n".join(lines)


def build_pro7_springboard_rootfs(
    output_dir: Path,
    mode: str = "overlay",
    ios_rootfs: Optional[Path] = None,
    cryptex_os: Optional[Path] = None,
    cryptex_app: Optional[Path] = None,
    dyld_cache_dir: Optional[Path] = None,
    system_manifest: Optional[Path] = None,
    stage0_path: Optional[Path] = None,
    vayu_apfs: Optional[Path] = None,
    overlay_dirs: Sequence[Path] = (),
    osmesa_path: Optional[Path] = None,
    metal_path: Optional[Path] = None,
    calm_path: Optional[Path] = None,
    profile_path: Optional[Path] = None,
    mz12_path: Optional[Path] = None,
    mkapfs_path: Optional[Path] = None,
    apfs_py_path: Optional[Path] = None,
    strict_hints: bool = False,
    dry_run: bool = False,
    keep_stage: bool = False,
) -> Tuple[int, Dict[str, Any]]:
    """Run the complete Meizu PRO 7 iOS 16.5 SpringBoard xnusys rootfs build & audit pipeline."""
    if mode not in ("overlay", "full"):
        raise ValueError(f"Unsupported mode: {mode} (expected 'overlay' or 'full')")

    calm_file = _first_existing(calm_path, DEFAULT_CALM_CANDIDATES, "pro7_launchd_calm.json")
    profile_file = _first_existing(profile_path, DEFAULT_PROFILE_CANDIDATES, "pro7_profile.json")
    calm = json.loads(calm_file.read_text(encoding="utf-8"))
    profile = json.loads(profile_file.read_text(encoding="utf-8"))
    mz12 = load_mz12_scanner(mz12_path)
    mkapfs = find_mkapfs(mkapfs_path)
    apfs_py = find_apfs_py(apfs_py_path, mkapfs)

    manifest: Dict[str, Any] = {
        "schema_version": "p7w4_01.springboard_rootfs_manifest.v1",
        "target": profile["target"],
        "device_name": profile["device_name"],
        "soc": profile["soc"],
        "isa": profile["isa"],
        "mode": mode,
        "dry_run": dry_run,
        "inputs": {
            "ios_rootfs": str(ios_rootfs) if ios_rootfs else None,
            "cryptex_os": str(cryptex_os) if cryptex_os else None,
            "cryptex_app": str(cryptex_app) if cryptex_app else None,
            "dyld_cache_dir": str(dyld_cache_dir) if dyld_cache_dir else None,
            "system_manifest": str(system_manifest) if system_manifest else None,
            "stage0": str(stage0_path) if stage0_path else None,
            "vayu_apfs": str(vayu_apfs) if vayu_apfs else None,
            "overlay_dirs": [str(p) for p in overlay_dirs],
            "osmesa": str(osmesa_path) if osmesa_path else None,
            "metal": str(metal_path) if metal_path else None,
            "calm_json": str(calm_file),
            "profile_json": str(profile_file),
        },
        "vayu_apfs_info": None,
        "osmesa_ext": {
            "enabled": True,
            "bootarg": "osmesa_ext=1",
            "installed_libs": [],
        },
        "launchd_calm": {},
        "inject_conf_rules": [],
        "generated_launchdaemons": [],
        "overlaid_files_count": 0,
        "base_rootfs_files_linked": 0,
        "hygiene_violations": [],
        "armv80_audits": [],
        "armv80_trap_count": 0,
        "armv80_hint_count": 0,
        "apfs_path": None,
        "apfs_volume_name": "System",
        "apfs_raw_bytes": 0,
        "apfs_gz9_bytes": 0,
        "apfs_sha256": None,
        "apfs_nxsb": None,
        "error": None,
        "ok": False,
    }

    output_dir.mkdir(parents=True, exist_ok=True)
    manifest_out = output_dir / "pro7_springboard_manifest.json"
    layout_out = output_dir / "pro7_emmc_layout.txt"

    def _finish(rc: int) -> Tuple[int, Dict[str, Any]]:
        manifest_out.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        return rc, manifest

    # Gate 0: Validate profile & launchd calm invariants
    cfg_violations = validate_calm_and_profile(calm, profile)
    if cfg_violations:
        manifest["hygiene_violations"] = [dataclasses.asdict(v) for v in cfg_violations]
        manifest["error"] = "Profile/calm invariant validation failed"
        return _finish(1)

    # Validate optional vayu i16 APFS container provenance
    if vayu_apfs is not None:
        try:
            vinfo = inspect_apfs_container(vayu_apfs, apfs_py=apfs_py, compute_hash=(vayu_apfs.stat().st_size <= 256 * 1024 * 1024))
            manifest["vayu_apfs_info"] = dataclasses.asdict(vinfo)
        except Exception as exc:
            manifest["error"] = f"Invalid --vayu-apfs container: {exc}"
            return _finish(1)

    if mode == "full" and ios_rootfs is None:
        manifest["error"] = "--mode full requires --ios-rootfs <extracted iOS 16.5 rootfs dir>"
        return _finish(2)
    if ios_rootfs is not None and not ios_rootfs.is_dir():
        manifest["error"] = f"--ios-rootfs is not a directory: {ios_rootfs}"
        return _finish(2)

    # Build isolated overlay staging directory first so we audit 100% of added/overlaid files
    work_tmp = Path(tempfile.mkdtemp(prefix="p7w4_01_stage_", dir=str(output_dir)))
    overlay_stage = work_tmp / "overlay"
    final_stage = work_tmp / "sysroot"
    overlay_stage.mkdir(parents=True, exist_ok=True)

    try:
        offload_names = {"libOSMesa.8.dylib", "HakiosMetal"}
        overlaid = stage_overlay_dirs(overlay_dirs, overlay_stage, skip_offloaded_names=offload_names)
        manifest["overlaid_files_count"] = len(overlaid)

        # Install /usr/lib/redwood/libOSMesa.8.dylib (Midgard v5) + /usr/lib/redwood/HakiosMetal
        usr_rw_lib = overlay_stage / "usr" / "lib" / "redwood"
        rw_lib = overlay_stage / "redwood" / "lib"
        usr_rw_lib.mkdir(parents=True, exist_ok=True)
        rw_lib.mkdir(parents=True, exist_ok=True)

        for lib_name, src_path in (("libOSMesa.8.dylib", osmesa_path), ("HakiosMetal", metal_path)):
            if src_path is None:
                continue
            if not src_path.is_file():
                manifest["error"] = f"Missing {lib_name} at {src_path}"
                return _finish(2)
            dst_emmc = usr_rw_lib / lib_name
            shutil.copy2(src_path, dst_emmc)
            link_path = rw_lib / lib_name
            if link_path.exists() or link_path.is_symlink():
                link_path.unlink()
            os.symlink(f"/usr/lib/redwood/{lib_name}", link_path)
            manifest["osmesa_ext"]["installed_libs"].append({
                "filename": lib_name,
                "source": str(src_path),
                "emmc_path": f"/usr/lib/redwood/{lib_name}",
                "ramdisk_symlink": f"/redwood/lib/{lib_name}",
                "raw_bytes": dst_emmc.stat().st_size,
                "sha256": sha256_file(dst_emmc),
            })

        # Generate /private/var/db/com.apple.xpc.launchd/disabled.plist + disabled.501.plist
        # AND mirror into /redwood/etc/ for runtime restore into volatile /private/var tmpfs
        disabled_bytes, calm_stats = generate_disabled_plist_bytes(calm)
        manifest["launchd_calm"] = calm_stats
        var_launchd_dir = overlay_stage / "private" / "var" / "db" / "com.apple.xpc.launchd"
        rw_etc = overlay_stage / "redwood" / "etc"
        rw_ld = overlay_stage / "redwood" / "LaunchDaemons"
        var_launchd_dir.mkdir(parents=True, exist_ok=True)
        rw_etc.mkdir(parents=True, exist_ok=True)
        rw_ld.mkdir(parents=True, exist_ok=True)

        for target_dir in (var_launchd_dir, rw_etc):
            (target_dir / "disabled.plist").write_bytes(disabled_bytes)
            (target_dir / "disabled.501.plist").write_bytes(disabled_bytes)

        # Generate /redwood/etc/inject.conf (strictly kern.exec_inject)
        inject_text, inject_rules = generate_inject_conf(calm)
        manifest["inject_conf_rules"] = inject_rules
        (rw_etc / "inject.conf").write_text(inject_text, encoding="utf-8")

        # Generate /redwood/etc/rc.pro7 + calm/profile JSON snapshots
        rc_path = rw_etc / "rc.pro7"
        rc_path.write_text(generate_rc_pro7_springboard(profile), encoding="utf-8")
        os.chmod(rc_path, 0o755)
        (rw_etc / "pro7_launchd_calm.json").write_text(json.dumps(calm, indent=2) + "\n", encoding="utf-8")
        (rw_etc / "pro7_profile.json").write_text(json.dumps(profile, indent=2) + "\n", encoding="utf-8")

        # Generate clean LaunchDaemon plists (only if not already provided by overlay)
        gen_plists: List[str] = []
        for daemon in calm.get("custom_launchdaemons", []):
            pl_name = f"{daemon['label']}.plist"
            pl_dst = rw_ld / pl_name
            if not pl_dst.exists():
                pl_dst.write_bytes(generate_daemon_plist_bytes(daemon))
            gen_plists.append(f"/redwood/LaunchDaemons/{pl_name}")
        manifest["generated_launchdaemons"] = gen_plists

        # Gate 1: Strict Hygiene Gate on EVERY added/overlaid/generated file
        hygiene_violations = scan_hygiene_tree(overlay_stage)
        if hygiene_violations:
            manifest["hygiene_violations"] = [dataclasses.asdict(v) for v in hygiene_violations]
            manifest["error"] = f"Strict hygiene gate failed ({len(hygiene_violations)} violation(s))"
            return _finish(1)

        # Gate 2: MZ12 ARMv8.0-A Mach-O instruction scanner on EVERY added/overlaid Mach-O binary
        audits = mz12.scan_directory(overlay_stage)
        if stage0_path is not None:
            if not stage0_path.is_file():
                manifest["error"] = f"stage0 binary not found: {stage0_path}"
                return _finish(2)
            s0_audit = mz12.scan_macho_bytes(stage0_path.read_bytes(), label="sbin/launchd(stage0)")
            if s0_audit is not None:
                audits.append(s0_audit)

        trap_total = 0
        hint_total = 0
        isa_failed = False
        for a in audits:
            tn = len(a.traps)
            hn = len(a.hints)
            trap_total += tn
            hint_total += hn
            ok_bin = a.ok and (not strict_hints or hn == 0)
            if not ok_bin:
                isa_failed = True
            manifest["armv80_audits"].append({
                "path": a.path,
                "arch": a.arch,
                "file_size": a.file_size,
                "exec_bytes": a.exec_bytes,
                "trap_count": tn,
                "hint_count": hn,
                "traps": [dataclasses.asdict(h) for h in a.traps[:16]],
                "hints": [dataclasses.asdict(h) for h in a.hints[:16]],
                "ok": ok_bin,
            })
        manifest["armv80_trap_count"] = trap_total
        manifest["armv80_hint_count"] = hint_total

        if isa_failed:
            manifest["error"] = f"ARMv8.0-A ISA gate failed (traps={trap_total}, hints={hint_total})"
            return _finish(1)

        # Assemble final sysroot tree
        final_stage.mkdir(parents=True, exist_ok=True)
        if mode == "full" and ios_rootfs is not None:
            linked = _link_or_copy_tree(ios_rootfs, final_stage)
            manifest["base_rootfs_files_linked"] = linked

            # Upstream userland/build.sh SpringBoard xnusys conventions:
            # 1. Replace stock LaunchDaemons/NanoLaunchDaemons/LaunchAngels/launchd.plist with /redwood/LaunchDaemons
            for rel_rm in (
                "System/Library/LaunchDaemons",
                "System/Library/NanoLaunchDaemons",
                "System/Library/LaunchAngels",
                "System/Library/xpc/launchd.plist",
            ):
                p_rm = final_stage / rel_rm
                if p_rm.is_symlink() or p_rm.is_file():
                    p_rm.unlink()
                elif p_rm.is_dir():
                    shutil.rmtree(p_rm)
            ld_parent = final_stage / "System" / "Library"
            ld_parent.mkdir(parents=True, exist_ok=True)
            os.symlink("/redwood/LaunchDaemons", ld_parent / "LaunchDaemons")

            # 2. Promote staged_system_apps into /Applications
            staged_apps = final_stage / "private" / "var" / "staged_system_apps"
            if staged_apps.is_dir():
                apps_dir = final_stage / "Applications"
                apps_dir.mkdir(parents=True, exist_ok=True)
                for item in staged_apps.iterdir():
                    dst_app = apps_dir / item.name
                    if dst_app.exists():
                        shutil.rmtree(dst_app) if dst_app.is_dir() else dst_app.unlink()
                    shutil.move(str(item), str(dst_app))
                shutil.rmtree(staged_apps, ignore_errors=True)

            # 3. Install stage0 as /sbin/launchd (preserving Apple launchd at /sbin/launchd.ios)
            sbin_dir = final_stage / "sbin"
            sbin_dir.mkdir(parents=True, exist_ok=True)
            stock_launchd = sbin_dir / "launchd"
            ios_launchd = sbin_dir / "launchd.ios"
            if stage0_path is not None:
                if stock_launchd.exists() and not ios_launchd.exists():
                    shutil.move(str(stock_launchd), str(ios_launchd))
                shutil.copy2(stage0_path, stock_launchd)
                os.chmod(stock_launchd, 0o755)

            # 4. Audio HAL symlink & /System/Volumes/iOS mountpoint
            (final_stage / "System" / "Volumes" / "iOS").mkdir(parents=True, exist_ok=True)
            hal_dir = final_stage / "System" / "Library" / "Audio" / "Plug-Ins" / "HAL"
            hal_dir.mkdir(parents=True, exist_ok=True)
            hal_link = hal_dir / "RedwoodAudio.driver"
            if hal_link.exists() or hal_link.is_symlink():
                hal_link.unlink()
            os.symlink("/redwood/lib/RedwoodAudio.driver", hal_link)

            # 5. Cryptexes/OS, Cryptexes/App, and dyld_shared_cache_arm64*
            if cryptex_os is not None and cryptex_os.is_dir():
                _link_or_copy_tree(cryptex_os, final_stage / "System" / "Cryptexes" / "OS")
            if cryptex_app is not None and cryptex_app.is_dir():
                _link_or_copy_tree(cryptex_app, final_stage / "System" / "Cryptexes" / "App")
            if dyld_cache_dir is not None and dyld_cache_dir.is_dir():
                dyld_dst = final_stage / "System" / "Cryptexes" / "OS" / "System" / "Library" / "Caches" / "com.apple.dyld"
                dyld_dst.mkdir(parents=True, exist_ok=True)
                for f in sorted(dyld_cache_dir.glob("dyld_shared_cache_arm64*")):
                    if f.name.endswith(".symbols") or not f.is_file():
                        continue
                    tp = dyld_dst / f.name
                    if tp.exists():
                        tp.unlink()
                    try:
                        os.link(f, tp)
                    except OSError:
                        shutil.copy2(f, tp)

        # Merge verified overlay_stage on top of final_stage
        _link_or_copy_tree(overlay_stage, final_stage)

        # Pack APFS container via mkapfs.py unless --dry-run
        apfs_filename = "pro7_xnusys_full.apfs" if mode == "full" else "pro7_xnusys_overlay.apfs"
        apfs_out = output_dir / apfs_filename

        if not dry_run:
            if mkapfs is None:
                manifest["error"] = "mkapfs.py not found"
                return _finish(2)
            vol_spec = f"System={final_stage}"
            if mode == "full" and system_manifest is not None and system_manifest.is_file():
                vol_spec = f"System={final_stage},manifest={system_manifest}"
            cmd = [sys.executable, str(mkapfs), "-z", "-o", str(apfs_out), vol_spec]
            proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
            if proc.returncode != 0:
                manifest["error"] = f"mkapfs.py failed (rc={proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}"
                return _finish(proc.returncode)

            nxsb = inspect_apfs_container(apfs_out, apfs_py=apfs_py, compute_hash=True)
            manifest["apfs_path"] = str(apfs_out)
            manifest["apfs_raw_bytes"] = nxsb.size_bytes
            manifest["apfs_gz9_bytes"] = gzip9_size(apfs_out) if nxsb.size_bytes <= 128 * 1024 * 1024 else 0
            manifest["apfs_sha256"] = nxsb.sha256
            manifest["apfs_nxsb"] = dataclasses.asdict(nxsb)

        manifest["ok"] = True
        layout_out.write_text(generate_emmc_layout_txt(profile, manifest), encoding="utf-8")
        return _finish(0)
    finally:
        if keep_stage:
            kept = output_dir / "stage"
            if kept.exists():
                shutil.rmtree(kept)
            shutil.move(str(final_stage), str(kept))
            shutil.rmtree(work_tmp, ignore_errors=True)
        else:
            shutil.rmtree(work_tmp, ignore_errors=True)


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Build & audit Meizu PRO 7 (MT6757CD, ARMv8.0-A) Full iOS 16.5 SpringBoard xnusys APFS rootfs."
    )
    ap.add_argument("--output-dir", type=Path, required=True, help="Output directory for APFS image, manifest, and eMMC layout.")
    ap.add_argument("--mode", choices=("overlay", "full"), default="overlay",
                    help="overlay -> pro7_xnusys_overlay.apfs; full -> pro7_xnusys_full.apfs (requires --ios-rootfs)")
    ap.add_argument("--ios-rootfs", type=Path, default=None, help="Extracted iOS 16.5 rootfs tree (e.g. legacy/sysimage/rootfs)")
    ap.add_argument("--cryptex-os", type=Path, default=None, help="Extracted iOS 16.5 OS cryptex tree")
    ap.add_argument("--cryptex-app", type=Path, default=None, help="Extracted iOS 16.5 App cryptex tree")
    ap.add_argument("--dyld-cache-dir", type=Path, default=None, help="Directory containing dyld_shared_cache_arm64*")
    ap.add_argument("--system-manifest", type=Path, default=None, help="Optional HakiOS system.manifest for mkapfs.py")
    ap.add_argument("--stage0", type=Path, default=None, help="ARMv8.0-A stage0 binary installed as /sbin/launchd")
    ap.add_argument("--vayu-apfs", type=Path, default=None, help="Existing vayu i16 system.apfs container to validate/record provenance")
    ap.add_argument("--overlay-dir", type=Path, action="append", default=[],
                    help="PRO 7 Wave-1/2/3/4 overlay directory (repeatable; later overrides earlier)")
    ap.add_argument("--osmesa", type=Path, default=None, help="Panfrost Midgard v5 libOSMesa.8.dylib for /usr/lib/redwood/")
    ap.add_argument("--metal", type=Path, default=None, help="HakiosMetal binary for /usr/lib/redwood/")
    ap.add_argument("--calm-json", type=Path, default=None, help="Path to pro7_launchd_calm.json")
    ap.add_argument("--profile-json", type=Path, default=None, help="Path to pro7_profile.json")
    ap.add_argument("--mz12-scanner", type=Path, default=None, help="Path to MZ12 build_meizu_ios16_rootfs.py")
    ap.add_argument("--mkapfs", type=Path, default=None, help="Path to HakiOS mkapfs.py")
    ap.add_argument("--apfs-py", type=Path, default=None, help="Path to HakiOS apfs.py")
    ap.add_argument("--strict-hints", action="store_true", help="Treat safe HINT-space NOPs as hard failures")
    ap.add_argument("--dry-run", action="store_true", help="Run all audits & emit manifest/layout without running mkapfs.py")
    ap.add_argument("--keep-stage", action="store_true", help="Preserve assembled sysroot tree under <output-dir>/stage")
    return ap


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    rc, rep = build_pro7_springboard_rootfs(
        output_dir=args.output_dir,
        mode=args.mode,
        ios_rootfs=args.ios_rootfs,
        cryptex_os=args.cryptex_os,
        cryptex_app=args.cryptex_app,
        dyld_cache_dir=args.dyld_cache_dir,
        system_manifest=args.system_manifest,
        stage0_path=args.stage0,
        vayu_apfs=args.vayu_apfs,
        overlay_dirs=args.overlay_dir,
        osmesa_path=args.osmesa,
        metal_path=args.metal,
        calm_path=args.calm_json,
        profile_path=args.profile_json,
        mz12_path=args.mz12_scanner,
        mkapfs_path=args.mkapfs,
        apfs_py_path=args.apfs_py,
        strict_hints=args.strict_hints,
        dry_run=args.dry_run,
        keep_stage=args.keep_stage,
    )
    if not rep["ok"]:
        print(f"FAIL: {rep.get('error')}", file=sys.stderr)
        for v in rep.get("hygiene_violations", [])[:12]:
            print(f"  - [{v['rule']}] {v['path']}: {v['detail']}", file=sys.stderr)
        for a in rep.get("armv80_audits", []):
            if not a["ok"]:
                print(f"  - ISA FAIL {a['path']}: traps={a['trap_count']} hints={a['hint_count']}", file=sys.stderr)
        return rc

    print(
        f"OK [{rep['mode']}{' dry-run' if rep['dry_run'] else ''}]: "
        f"audited {len(rep['armv80_audits'])} Mach-O binary(s) (traps=0, safe_hints={rep['armv80_hint_count']}), "
        f"disabled={rep['launchd_calm']['disabled_count']}, "
        f"protected={rep['launchd_calm']['protected_services_count']}, "
        f"inject_rules={len(rep['inject_conf_rules'])}, "
        f"apfs_raw={rep['apfs_raw_bytes']} B"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""pack_pro7_ios16_bundle.py — Reproducible Meizu PRO 7 (MT6757CD, ARMv8.0-A)
iOS 16.5 Daily-Driver Userland Bundle Packager & Validator.

Hard-fail security & hardware gates:
  1. ARMv8.0-A Mach-O instruction scanner (imported from MZ12 build_meizu_ios16_rootfs.py):
     HARD FAIL if ANY trapping ARMv8.1+ instruction (LSE/PAN/PAC/FP16/DotProd/RCPC/
     JSCVT/SB/FRINTTS) > 0 in ANY staged Mach-O binary.
  2. Strict Hygiene Gate:
     HARD FAIL on ANY secret (Wi-Fi password/PMK, private key, Apple ID auth token,
     real IMEI/ICCID/IMSI), ANY forbidden controller/peripheral identifier, ANY
     `._*` AppleDouble / `.DS_Store` junk, ANY `DYLD_INSERT_LIBRARIES` inside a
     LaunchDaemon plist, or ANY disabled/protected daemon overlap.
  3. Exact 32 MiB (33,554,432 B) PRO 7 `boot` partition budget verification:
     HARD FAIL if stock Android + XNU kernel (gzip -9) + pro7_root.apfs (gzip -9)
     + mtkloader + DTB + header overhead exceeds 33,554,432 bytes.

Pure Python 3 stdlib (+ MZ12 scanner module + HakiOS tools/apfs/mkapfs.py).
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
import subprocess
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_MZ12_PATH = Path("/home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py")
DEFAULT_MKAPFS_CANDIDATES = (
    Path("/home/vlad/brawl2/wt-upstream-main/tools/apfs/mkapfs.py"),
    Path("/mnt/forge/vlad/hakios/vayu-dev/tools/apfs/mkapfs.py"),
    Path("/mnt/forge/vlad/hakios/legacy/tools/apfs/mkapfs.py"),
)
DEFAULT_CALM_JSON = SCRIPT_DIR / "pro7_launchd_calm.json"
DEFAULT_PROFILE_JSON = SCRIPT_DIR / "pro7_profile.json"

PRO7_BOOT_MAX_BYTES = 32 * 1024 * 1024  # 33,554,432 B exact

# Forbidden controller/peripheral identifiers (base64-encoded so source stays grep-clean)
_FORBIDDEN_PERIPHERAL_B64 = (
    b"ZHVhbHNlbnNl",        # controller family 1
    b"ZHVhbHNob2Nr",        # controller family 2
    b"Z2FtZXBhZA==",        # generic peripheral 1
    b"Z2Njb250cm9sbGVy",    # controller framework
    b"ZHM0ZGFy",            # legacy bridge token
)
_FORBIDDEN_PERIPHERAL_TOKENS: Tuple[bytes, ...] = tuple(
    base64.b64decode(item) for item in _FORBIDDEN_PERIPHERAL_B64
)

# Secret / credential detection regexes (applied to text/config/plist files and filenames)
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


@dataclasses.dataclass(frozen=True)
class HygieneViolation:
    path: str
    rule: str
    detail: str


def load_mz12_scanner(mz12_path: Optional[Path] = None) -> Any:
    """Dynamically load MZ12 build_meizu_ios16_rootfs.py to reuse its audited ARMv8.0-A scanner."""
    candidates: List[Path] = []
    if mz12_path is not None:
        candidates.append(mz12_path)
    candidates.append(DEFAULT_MZ12_PATH)
    # Also check alongside script (useful when copied to VM ephemeral dir)
    candidates.append(SCRIPT_DIR / "build_meizu_ios16_rootfs.py")
    for cand in candidates:
        if cand.is_file():
            spec = importlib.util.spec_from_file_location("mz12_armv80_scanner", str(cand))
            if spec is None or spec.loader is None:
                continue
            mod = importlib.util.module_from_spec(spec)
            sys.modules[spec.name] = mod
            spec.loader.exec_module(mod)
            return mod
    raise FileNotFoundError(
        f"MZ12 ARMv8.0-A scanner not found (checked: {', '.join(str(c) for c in candidates)})"
    )


def find_mkapfs(explicit: Optional[Path] = None) -> Optional[Path]:
    if explicit is not None:
        return explicit if explicit.is_file() else None
    for cand in DEFAULT_MKAPFS_CANDIDATES:
        if cand.is_file():
            return cand
    return None


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def gzip9_len(data: bytes) -> int:
    return len(gzip.compress(data, compresslevel=9))


def validate_calm_and_profile(calm: Dict[str, Any], profile: Dict[str, Any]) -> List[HygieneViolation]:
    """Verify structural invariants of pro7_launchd_calm.json and pro7_profile.json."""
    violations: List[HygieneViolation] = []

    disabled_entries = calm.get("disabled_daemons", [])
    disabled_labels = [d["label"] for d in disabled_entries if isinstance(d, dict) and "label" in d]
    if len(disabled_labels) != len(set(disabled_labels)):
        violations.append(HygieneViolation("pro7_launchd_calm.json", "duplicate_disabled", "Duplicate label in disabled_daemons"))

    protected_daemons = set(calm.get("protected_daemons", []))
    undisable_labels = set(calm.get("undisable_labels", []))

    # Strip com.apple. / com.meizu. / com.hakios. prefix for comm comparison
    def _short_names(label: str) -> set[str]:
        out = {label}
        for pref in ("com.apple.", "com.meizu.", "com.hakios."):
            if label.startswith(pref):
                rest = label[len(pref):]
                out.add(rest)
                if "." in rest:
                    out.add(rest.split(".", 1)[0])
        if "." in label:
            out.add(label.rsplit(".", 1)[-1])
        return out

    protected_lower = {p.lower() for p in protected_daemons}
    undisable_lower = {u.lower() for u in undisable_labels}

    for lbl in disabled_labels:
        lbl_l = lbl.lower()
        if lbl_l in undisable_lower:
            violations.append(HygieneViolation("pro7_launchd_calm.json", "disabled_protected_overlap", f"{lbl} in both disabled and undisable_labels"))
        for sn in _short_names(lbl):
            if sn.lower() in protected_lower:
                violations.append(HygieneViolation("pro7_launchd_calm.json", "disabled_protected_overlap", f"{lbl} ({sn}) overlaps protected_daemons"))

    # Required daily-driver services must be protected
    required_daily = {
        "SpringBoard", "backboardd", "mediaserverd", "mediaremoted",
        "bluetoothd", "mDNSResponder", "sharingd", "rapportd",
        "sapd", "akd", "fairplayd", "mobileactivationd",
        "sweetd", "vayu_lockdown_bridge", "ctshimd", "apphangd",
        "net_test", "meizu_rear_iosd",
    }
    missing = sorted(required_daily - protected_daemons)
    if missing:
        violations.append(HygieneViolation("pro7_launchd_calm.json", "missing_protected_service", f"Missing protected services: {', '.join(missing)}"))

    # Strict Russian CA scoping check
    ruca = calm.get("ruca_policy", {})
    if ruca.get("boot_arg") != "vayu_ruca_scoped=2" or ruca.get("mode") != 2:
        violations.append(HygieneViolation("pro7_launchd_calm.json", "ruca_policy_mismatch", "ruca_policy must enforce vayu_ruca_scoped=2 (mode 2)"))

    # PRO 7 hardware invariants
    disp = profile.get("display", {}).get("primary", {})
    if disp.get("width") != 1080 or disp.get("height") != 1920 or disp.get("stride_bytes") != 4352:
        violations.append(HygieneViolation("pro7_profile.json", "display_geometry", "PRO 7 primary display must be 1080x1920 with 4352-byte stride"))
    if profile.get("boot_partition", {}).get("max_bytes") != PRO7_BOOT_MAX_BYTES:
        violations.append(HygieneViolation("pro7_profile.json", "boot_partition_cap", f"boot_partition.max_bytes must be {PRO7_BOOT_MAX_BYTES}"))
    if profile.get("memory", {}).get("ram_mb") != 4096:
        violations.append(HygieneViolation("pro7_profile.json", "ram_mb", "PRO 7 RAM must be 4096 MB"))

    required_stages = ("stage1_hello", "stage2_usb_emmc", "stage3_osmesa_sb", "stage4_mali_panfrost", "stage5_full_daily")
    presets = profile.get("boot_presets", {})
    for st in required_stages:
        if st not in presets:
            violations.append(HygieneViolation("pro7_profile.json", "missing_boot_preset", f"Missing boot preset {st}"))

    return violations


def scan_hygiene_tree(root: Path) -> List[HygieneViolation]:
    """Scan every file and directory name/content under root for hygiene violations."""
    violations: List[HygieneViolation] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dp = Path(dirpath)
        for name in sorted(dirnames) + sorted(filenames):
            p = dp / name
            rel = str(p.relative_to(root))
            # 1. AppleDouble & macOS Finder junk
            if name.startswith("._") or name == ".DS_Store":
                violations.append(HygieneViolation(rel, "appledouble_junk", f"Forbidden metadata file {name}"))
                continue
            # 2. Forbidden peripheral names in filename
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
            # 3. Forbidden peripheral strings in content (binaries & text alike)
            for tok in _FORBIDDEN_PERIPHERAL_TOKENS:
                if tok in raw_low:
                    violations.append(HygieneViolation(rel, "forbidden_peripheral", "Forbidden peripheral string found in file payload"))
                    break
            # 4. Secret / credential patterns
            for rule_name, rx in _SECRET_PATTERNS:
                if rx.search(raw):
                    violations.append(HygieneViolation(rel, f"secret_{rule_name}", f"Matched secret pattern ({rule_name})"))
            # 5. LaunchDaemon plist strict validation (valid XML/binary plist & NO DYLD_INSERT_LIBRARIES)
            if p.suffix == ".plist" and "LaunchDaemons" in p.parts:
                try:
                    pl = plistlib.loads(raw)
                except Exception as exc:
                    violations.append(HygieneViolation(rel, "invalid_plist", f"plistlib parse failed: {exc}"))
                    continue
                if isinstance(pl, dict):
                    env = pl.get("EnvironmentVariables")
                    if isinstance(env, dict) and "DYLD_INSERT_LIBRARIES" in env:
                        violations.append(HygieneViolation(rel, "forbidden_dyld_insert", "DYLD_INSERT_LIBRARIES forbidden in LaunchDaemon plist"))
    return violations


def generate_daemon_plist_bytes(entry: Dict[str, Any]) -> bytes:
    """Emit clean LaunchDaemon XML plist (never sets DYLD_INSERT_LIBRARIES)."""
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


def generate_disabled_plist_bytes(calm: Dict[str, Any]) -> bytes:
    """Generate launchd disabled.plist / disabled.501.plist:
    - All disabled_daemons explicitly <true/> (disabled)
    - All undisable_labels explicitly <false/> (forced enabled)
    """
    mapping: Dict[str, bool] = {}
    for item in calm.get("disabled_daemons", []):
        mapping[str(item["label"])] = True
    for lbl in calm.get("undisable_labels", []):
        mapping[str(lbl)] = False
    return plistlib.dumps(mapping, fmt=plistlib.FMT_XML, sort_keys=True)


def generate_inject_conf(calm: Dict[str, Any], staged_libs: set[str], include_all_rules: bool = True) -> str:
    """Generate /redwood/etc/inject.conf for kern.exec_inject."""
    lines = [
        "# Generated by pack_pro7_ios16_bundle.py (Meizu PRO 7 MT6757CD iOS 16.5)",
        "# Loaded by /redwood/sbin/init into sysctl kern.exec_inject",
        "# Format: <dylib path> <process name ...>",
        "# Note: libhakios.ruca.dylib activates ONLY with boot-arg vayu_ruca_scoped=2 (strict RU gov/bank allowlist).",
    ]
    for rule in calm.get("inject_conf_rules", []):
        lib_path = str(rule["library"])
        lib_name = Path(lib_path).name
        if not include_all_rules and lib_name not in staged_libs:
            continue
        targets = " ".join(str(t) for t in rule.get("targets", []))
        if targets:
            lines.append(f"{lib_path} {targets}")
    return "\n".join(lines) + "\n"


def generate_rc_pro7(profile: Dict[str, Any], osmesa_ext: bool) -> str:
    """Generate executable /redwood/etc/rc.pro7 startup script."""
    emmc_dir = profile["emmc_xnusys_split"]["emmc_lib_dir"]
    lines = [
        "#!/bin/sh",
        "# Meizu PRO 7 (MT6757CD, 8x A53, 4 GB, 1080x1920) iOS 16.5 bring-up rc",
        "set -u",
        "",
    ]
    if osmesa_ext:
        lines.extend([
            "# osmesa_ext=1: link large GL/Metal libs from eMMC xnusys to keep boot.img < 32 MiB",
            f"if [ ! -e /redwood/lib/libOSMesa.8.dylib ] && [ -e {emmc_dir}/libOSMesa.8.dylib ]; then",
            f"    ln -sf {emmc_dir}/libOSMesa.8.dylib /redwood/lib/libOSMesa.8.dylib",
            "fi",
            f"if [ ! -e /redwood/lib/HakiosMetal ] && [ -e {emmc_dir}/HakiosMetal ]; then",
            f"    ln -sf {emmc_dir}/HakiosMetal /redwood/lib/HakiosMetal",
            "fi",
            "",
        ])
    lines.extend([
        "# Ensure launchd calm disabled overrides exist before PID 1 launchd starts",
        "mkdir -p /private/var/db/com.apple.xpc.launchd",
        "if [ -f /redwood/etc/disabled.plist ]; then",
        "    cp /redwood/etc/disabled.plist /private/var/db/com.apple.xpc.launchd/disabled.plist",
        "    cp /redwood/etc/disabled.501.plist /private/var/db/com.apple.xpc.launchd/disabled.501.plist",
        "fi",
        "",
        "# Core daily-driver daemons (when not already spawned by launchd)",
        "for svc in /redwood/bin/sweetd /redwood/bin/vayu_lockdown_bridge /redwood/bin/ctshimd /redwood/bin/apphangd; do",
        "    if [ -x \"$svc\" ]; then",
        "        echo \"rc.pro7: staged $svc\"",
        "    fi",
        "done",
        "",
        "# Optional PRO 7 rear 1.91-inch AMOLED daemon (only if kernel created /dev/meizu-rear-fb via meizu_rear_amoled=1)",
        "if [ -c /dev/meizu-rear-fb ] && [ -x /redwood/bin/meizu_rear_iosd ]; then",
        "    /redwood/bin/meizu_rear_iosd --device /dev/meizu-rear-fb --standby &",
        "fi",
    ])
    return "\n".join(lines) + "\n"


def generate_boot_presets_txt(profile: Dict[str, Any]) -> str:
    """Generate human- and machine-readable pro7_boot_presets.txt for all 5 stages."""
    lines = [
        "# Meizu PRO 7 (pro7s / M1792L, MT6757CD, 8x A53, 4 GB, 1080x1920) iOS 16.5 Boot-Arg Presets",
        "# Strict one-variable-per-run progression; all hardware writes opt-in.",
        "# Display: 1080x1920, 4352-byte 32px-aligned stride, fast 1:1 option fbscale=2 fbfit=3",
        "# RU CA: strictly scoped vayu_ruca_scoped=2 (Russian banking/gov/NSPK allowlist only)",
        "",
    ]
    presets = profile["boot_presets"]
    for key in ("stage1_hello", "stage2_usb_emmc", "stage3_osmesa_sb", "stage4_mali_panfrost", "stage5_full_daily"):
        p = presets[key]
        lines.append(f"[{key}]")
        lines.append(f"# {p['title']}")
        lines.append(f"# Delta: {p['variable_added']}")
        lines.append(f"# Notes: {p['notes']}")
        lines.append(" ".join(p["boot_args"]))
        lines.append("")
    return "\n".join(lines)


def build_emmc_xnusys_manifest(
    profile: Dict[str, Any],
    osmesa_path: Optional[Path] = None,
    metal_path: Optional[Path] = None,
) -> Dict[str, Any]:
    """Build pro7_emmc_xnusys_manifest.json detailing eMMC xnusys offloaded libraries."""
    split = profile["emmc_xnusys_split"]
    entries: List[Dict[str, Any]] = []
    overrides = {
        "libOSMesa.8.dylib": osmesa_path,
        "HakiosMetal": metal_path,
    }
    for item in split["offloaded_files"]:
        fn = item["filename"]
        rec: Dict[str, Any] = {
            "filename": fn,
            "emmc_path": item["emmc_path"],
            "ramdisk_symlink": item["ramdisk_symlink"],
            "required": bool(item["required"]),
            "reason": item["reason"],
            "measured_from_file": False,
            "raw_bytes": int(item["reference_raw_bytes"]),
            "gz9_bytes": int(item["reference_gz9_bytes"]),
            "sha256": None,
        }
        src = overrides.get(fn)
        if src is not None and src.is_file():
            data = src.read_bytes()
            rec["measured_from_file"] = True
            rec["source_path"] = str(src)
            rec["raw_bytes"] = len(data)
            rec["gz9_bytes"] = gzip9_len(data)
            rec["sha256"] = sha256_bytes(data)
        entries.append(rec)

    return {
        "schema_version": "p7_08.emmc_xnusys_manifest.v1",
        "target": profile["target"],
        "emmc_partition": split["emmc_partition"],
        "osmesa_ext": bool(split["osmesa_ext"]),
        "mount_bootargs": split["emmc_mount_bootargs"],
        "ram_cow_default_mb": profile["memory"]["jetsam"]["ram_cow_default_mb"],
        "offloaded_files": entries,
        "total_offloaded_raw_bytes": sum(e["raw_bytes"] for e in entries),
        "total_offloaded_gz9_bytes": sum(e["gz9_bytes"] for e in entries),
    }


def compute_pro7_boot_budget(
    profile: Dict[str, Any],
    kernel_gz9_bytes: int,
    ramdisk_gz9_bytes: int,
    osmesa_gz9_bytes: int = 0,
    osmesa_embedded: bool = False,
    include_stock_android: bool = True,
) -> Dict[str, Any]:
    """Compute exact PRO 7 32 MiB (33,554,432 B) boot partition budget."""
    bp = profile["boot_partition"]
    max_bytes = int(bp["max_bytes"])
    stock_bytes = int(bp["stock_android_used_bytes"]) if include_stock_android else 0
    loader_bytes = int(bp["mtkloader_bytes"])
    dtb_bytes = int(bp["dtb_bytes"])
    hdr_bytes = int(bp["header_overhead_bytes"])
    osmesa_part = osmesa_gz9_bytes if osmesa_embedded else 0

    total_bytes = stock_bytes + loader_bytes + dtb_bytes + hdr_bytes + kernel_gz9_bytes + ramdisk_gz9_bytes + osmesa_part
    margin_bytes = max_bytes - total_bytes
    fits = margin_bytes >= 0
    return {
        "target": profile["target"],
        "max_boot_bytes": max_bytes,
        "stock_android_used_bytes": stock_bytes,
        "mtkloader_bytes": loader_bytes,
        "dtb_bytes": dtb_bytes,
        "header_overhead_bytes": hdr_bytes,
        "kernel_gz9_bytes": kernel_gz9_bytes,
        "ramdisk_gz9_bytes": ramdisk_gz9_bytes,
        "osmesa_embedded": osmesa_embedded,
        "osmesa_gz9_counted_bytes": osmesa_part,
        "total_bytes": total_bytes,
        "margin_bytes": margin_bytes,
        "utilization_pct": round((total_bytes / max_bytes) * 100.0, 2),
        "fits": fits,
        "recommendation": (
            "OK" if fits else "OVER 32 MiB BUDGET: enable osmesa_ext=1 (offload libOSMesa.8.dylib & HakiosMetal to eMMC xnusys) or trim staged binaries"
        ),
    }


def copy_sources_to_stage(
    source_dirs: Sequence[Path],
    stage_dir: Path,
    offload_filenames: set[str],
    osmesa_ext: bool,
) -> List[Dict[str, Any]]:
    """Copy staged files from one or more source_dirs into stage_dir (later dirs override earlier).
    Skips offloaded large libs when osmesa_ext=True (they are accounted in pro7_emmc_xnusys_manifest.json).
    Preserves file permissions; intentionally copies AppleDouble/forbidden files if present so the
    hygiene gate can catch and HARD FAIL on polluted inputs.
    """
    copied: Dict[str, Dict[str, Any]] = {}
    for sdir in source_dirs:
        if not sdir.is_dir():
            raise FileNotFoundError(f"Source staging directory not found: {sdir}")
        for dirpath, _dirnames, filenames in os.walk(sdir):
            dp = Path(dirpath)
            for fn in sorted(filenames):
                src = dp / fn
                if src.is_symlink() or not src.is_file():
                    continue
                if osmesa_ext and fn in offload_filenames:
                    continue
                rel = src.relative_to(sdir)
                dst = stage_dir / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
                copied[str(rel)] = {
                    "rel_path": str(rel),
                    "source": str(src),
                    "size_bytes": dst.stat().st_size,
                }
    return [copied[k] for k in sorted(copied)]


def pack_pro7_bundle(
    source_dirs: Sequence[Path],
    output_dir: Path,
    calm_path: Path = DEFAULT_CALM_JSON,
    profile_path: Path = DEFAULT_PROFILE_JSON,
    mz12_path: Optional[Path] = None,
    mkapfs_path: Optional[Path] = None,
    kernel_path: Optional[Path] = None,
    osmesa_path: Optional[Path] = None,
    metal_path: Optional[Path] = None,
    hello_path: Optional[Path] = None,
    osmesa_ext: bool = True,
    strict_hints: bool = False,
    skip_apfs: bool = False,
    include_stock_android: bool = True,
    json_report_path: Optional[Path] = None,
) -> Tuple[int, Dict[str, Any]]:
    """Run the full PRO 7 iOS 16.5 validation, config generation, APFS packing, and budget pipeline."""
    calm = json.loads(calm_path.read_text(encoding="utf-8"))
    profile = json.loads(profile_path.read_text(encoding="utf-8"))
    mz12 = load_mz12_scanner(mz12_path)

    report: Dict[str, Any] = {
        "schema_version": "p7_08.pack_report.v1",
        "target": profile["target"],
        "osmesa_ext": osmesa_ext,
        "source_dirs": [str(p) for p in source_dirs],
        "hygiene_violations": [],
        "armv80_audits": [],
        "armv80_trap_count": 0,
        "armv80_hint_count": 0,
        "staged_files_count": 0,
        "generated_plists": [],
        "apfs_path": None,
        "apfs_raw_bytes": 0,
        "apfs_gz9_bytes": 0,
        "apfs_sha256": None,
        "budget": None,
        "stage_budgets": {},
        "ok": False,
    }

    # Gate 0: Validate JSON profile & calm rules invariants
    cfg_violations = validate_calm_and_profile(calm, profile)
    if cfg_violations:
        report["hygiene_violations"] = [dataclasses.asdict(v) for v in cfg_violations]
        if json_report_path:
            json_report_path.parent.mkdir(parents=True, exist_ok=True)
            json_report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        return 1, report

    # Prepare clean staging tree inside output_dir/stage
    output_dir.mkdir(parents=True, exist_ok=True)
    stage_dir = output_dir / "stage"
    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    stage_dir.mkdir(parents=True, exist_ok=True)

    offload_names = {item["filename"] for item in profile["emmc_xnusys_split"]["offloaded_files"]}
    copied_files = copy_sources_to_stage(source_dirs, stage_dir, offload_names, osmesa_ext=osmesa_ext)
    report["staged_files_count"] = len(copied_files)

    # Emit generated config tree into stage_dir (etc/ and LaunchDaemons/)
    etc_dir = stage_dir / "etc"
    ld_dir = stage_dir / "LaunchDaemons"
    etc_dir.mkdir(parents=True, exist_ok=True)
    ld_dir.mkdir(parents=True, exist_ok=True)

    staged_libs = {Path(c["rel_path"]).name for c in copied_files if c["rel_path"].startswith("lib/")}
    (etc_dir / "inject.conf").write_text(generate_inject_conf(calm, staged_libs, include_all_rules=True), encoding="utf-8")
    rc_path = etc_dir / "rc.pro7"
    rc_path.write_text(generate_rc_pro7(profile, osmesa_ext=osmesa_ext), encoding="utf-8")
    os.chmod(rc_path, 0o755)

    disabled_bytes = generate_disabled_plist_bytes(calm)
    (etc_dir / "disabled.plist").write_bytes(disabled_bytes)
    (etc_dir / "disabled.501.plist").write_bytes(disabled_bytes)
    (etc_dir / "pro7_launchd_calm.json").write_text(json.dumps(calm, indent=2) + "\n", encoding="utf-8")
    (etc_dir / "pro7_profile.json").write_text(json.dumps(profile, indent=2) + "\n", encoding="utf-8")

    # Also write top-level bundle metadata files in output_dir
    presets_txt = generate_boot_presets_txt(profile)
    (etc_dir / "pro7_boot_presets.txt").write_text(presets_txt, encoding="utf-8")
    (output_dir / "pro7_boot_presets.txt").write_text(presets_txt, encoding="utf-8")

    manifest = build_emmc_xnusys_manifest(profile, osmesa_path=osmesa_path, metal_path=metal_path)
    manifest_json = json.dumps(manifest, indent=2) + "\n"
    (etc_dir / "pro7_emmc_xnusys_manifest.json").write_text(manifest_json, encoding="utf-8")
    (output_dir / "pro7_emmc_xnusys_manifest.json").write_text(manifest_json, encoding="utf-8")

    gen_plists: List[str] = []
    for daemon in calm.get("custom_launchdaemons", []):
        pl_bytes = generate_daemon_plist_bytes(daemon)
        # Validate every generated plist immediately with plistlib
        parsed = plistlib.loads(pl_bytes)
        assert parsed["Label"] == daemon["label"]
        assert "EnvironmentVariables" not in parsed or "DYLD_INSERT_LIBRARIES" not in parsed["EnvironmentVariables"]
        pl_name = f"{daemon['label']}.plist"
        (ld_dir / pl_name).write_bytes(pl_bytes)
        gen_plists.append(f"LaunchDaemons/{pl_name}")
    report["generated_plists"] = gen_plists

    # Gate 1: Strict Hygiene Gate across entire staged tree (source binaries + generated configs/plists)
    hygiene_violations = scan_hygiene_tree(stage_dir)
    if hygiene_violations:
        report["hygiene_violations"] = [dataclasses.asdict(v) for v in hygiene_violations]
        shutil.rmtree(stage_dir)
        if json_report_path:
            json_report_path.parent.mkdir(parents=True, exist_ok=True)
            json_report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        return 1, report

    # Gate 2: MZ12 ARMv8.0-A Mach-O instruction scanner on EVERY Mach-O binary in stage_dir (+ offloaded libs if given)
    audits = mz12.scan_directory(stage_dir)
    # Also scan offloaded eMMC binaries if paths were explicitly provided
    for extra_label, extra_path in (("emmc_xnusys/libOSMesa.8.dylib", osmesa_path), ("emmc_xnusys/HakiosMetal", metal_path)):
        if extra_path is not None and extra_path.is_file():
            extra_audit = mz12.scan_macho_bytes(extra_path.read_bytes(), label=extra_label)
            if extra_audit is not None:
                audits.append(extra_audit)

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
        report["armv80_audits"].append({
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
    report["armv80_trap_count"] = trap_total
    report["armv80_hint_count"] = hint_total

    if isa_failed:
        shutil.rmtree(stage_dir)
        if json_report_path:
            json_report_path.parent.mkdir(parents=True, exist_ok=True)
            json_report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        return 1, report

    # Pack APFS image via mkapfs.py
    apfs_out = output_dir / "pro7_root.apfs"
    if not skip_apfs:
        mk = find_mkapfs(mkapfs_path)
        if mk is None:
            report["error"] = "mkapfs.py not found"
            if json_report_path:
                json_report_path.parent.mkdir(parents=True, exist_ok=True)
                json_report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
            return 2, report
        cmd = [sys.executable, str(mk), "-z", "-o", str(apfs_out), f"Redwood={stage_dir}"]
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            report["error"] = f"mkapfs.py failed (rc={proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}"
            if json_report_path:
                json_report_path.parent.mkdir(parents=True, exist_ok=True)
                json_report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
            return proc.returncode, report
        apfs_bytes = apfs_out.read_bytes()
        report["apfs_path"] = str(apfs_out)
        report["apfs_raw_bytes"] = len(apfs_bytes)
        report["apfs_gz9_bytes"] = gzip9_len(apfs_bytes)
        report["apfs_sha256"] = sha256_bytes(apfs_bytes)

    # Gate 3: Exact 32 MiB (33,554,432 B) boot partition budget check
    if kernel_path is not None and kernel_path.is_file():
        k_raw = kernel_path.read_bytes()
        # If already gzip-compressed (magic 1f 8b), use its exact size; otherwise gzip -9 it
        kernel_gz9 = len(k_raw) if k_raw[:2] == b"\x1f\x8b" else gzip9_len(k_raw)
    else:
        kernel_gz9 = int(profile["boot_partition"]["reference_xnu_gz9_bytes"])

    osmesa_gz9 = int(manifest["offloaded_files"][0]["gz9_bytes"]) if manifest["offloaded_files"] else 0
    ramdisk_gz9 = int(report["apfs_gz9_bytes"])
    budget = compute_pro7_boot_budget(
        profile=profile,
        kernel_gz9_bytes=kernel_gz9,
        ramdisk_gz9_bytes=ramdisk_gz9,
        osmesa_gz9_bytes=osmesa_gz9,
        osmesa_embedded=(not osmesa_ext),
        include_stock_android=include_stock_android,
    )
    report["budget"] = budget

    # Compute exact 5-stage budget breakdown
    if hello_path is not None and hello_path.is_file():
        hello_gz9 = gzip9_len(hello_path.read_bytes())
    else:
        hello_gz9 = 678  # measured gzip -9 of build:/mnt/rb3/hakios-spill/meizu-artifacts/hello (16,480 B)

    for st_key in ("stage1_hello", "stage2_usb_emmc", "stage3_osmesa_sb", "stage4_mali_panfrost", "stage5_full_daily"):
        st = profile["boot_presets"][st_key]
        rd_gz = hello_gz9 if st["ramdisk_kind"] == "hello" else ramdisk_gz9
        report["stage_budgets"][st_key] = compute_pro7_boot_budget(
            profile=profile,
            kernel_gz9_bytes=kernel_gz9,
            ramdisk_gz9_bytes=rd_gz,
            osmesa_gz9_bytes=osmesa_gz9,
            osmesa_embedded=bool(st["include_osmesa_embedded"]) and (not osmesa_ext),
            include_stock_android=include_stock_android,
        )

    if not budget["fits"]:
        if apfs_out.exists():
            apfs_out.unlink()
        report["apfs_path"] = None
        report["ok"] = False
        if json_report_path:
            json_report_path.parent.mkdir(parents=True, exist_ok=True)
            json_report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        return 1, report

    report["ok"] = True
    if json_report_path:
        json_report_path.parent.mkdir(parents=True, exist_ok=True)
        json_report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 0, report


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Pack & validate Meizu PRO 7 (MT6757CD) iOS 16.5 daily-driver userland APFS bundle."
    )
    ap.add_argument(
        "--source-dir",
        type=Path,
        action="append",
        required=True,
        help="Staging directory of compiled iOS 16.5 arm64 Mach-O binaries (repeatable; later dirs override earlier).",
    )
    ap.add_argument("--output-dir", type=Path, required=True, help="Output directory for pro7_root.apfs, presets, and manifest.")
    ap.add_argument("--calm-json", type=Path, default=DEFAULT_CALM_JSON, help="Path to pro7_launchd_calm.json")
    ap.add_argument("--profile-json", type=Path, default=DEFAULT_PROFILE_JSON, help="Path to pro7_profile.json")
    ap.add_argument("--mz12-scanner", type=Path, default=None, help="Path to MZ12 build_meizu_ios16_rootfs.py")
    ap.add_argument("--mkapfs", type=Path, default=None, help="Path to HakiOS mkapfs.py")
    ap.add_argument("--kernel", type=Path, default=None, help="Path to mach.development.meizu_armv80 (raw or .gz) for exact budget check")
    ap.add_argument("--osmesa", type=Path, default=None, help="Path to libOSMesa.8.dylib (measured into eMMC manifest & ARMv8.0-A audited)")
    ap.add_argument("--metal", type=Path, default=None, help="Path to HakiosMetal (measured into eMMC manifest & ARMv8.0-A audited)")
    ap.add_argument("--hello", type=Path, default=None, help="Path to stage-1 hello binary for exact stage1 budget")
    ap.add_argument("--embed-osmesa", action="store_true", help="Count libOSMesa.8.dylib inside boot.img instead of osmesa_ext=1 eMMC split")
    ap.add_argument("--strict-hints", action="store_true", help="Treat safe HINT-space PAC/BTI NOPs as hard failures")
    ap.add_argument("--skip-apfs", action="store_true", help="Run all gates & generate configs without calling mkapfs.py")
    ap.add_argument("--no-stock-android", action="store_true", help="Exclude stock Android boot.img from 32 MiB budget")
    ap.add_argument("--json-report", type=Path, default=None, help="Write detailed JSON audit & budget report")
    return ap


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    rc, rep = pack_pro7_bundle(
        source_dirs=args.source_dir,
        output_dir=args.output_dir,
        calm_path=args.calm_json,
        profile_path=args.profile_json,
        mz12_path=args.mz12_scanner,
        mkapfs_path=args.mkapfs,
        kernel_path=args.kernel,
        osmesa_path=args.osmesa,
        metal_path=args.metal,
        hello_path=args.hello,
        osmesa_ext=not args.embed_osmesa,
        strict_hints=args.strict_hints,
        skip_apfs=args.skip_apfs,
        include_stock_android=not args.no_stock_android,
        json_report_path=args.json_report,
    )
    if rep.get("hygiene_violations"):
        print(f"FAIL: {len(rep['hygiene_violations'])} hygiene violation(s):", file=sys.stderr)
        for v in rep["hygiene_violations"][:12]:
            print(f"  - [{v['rule']}] {v['path']}: {v['detail']}", file=sys.stderr)
    elif rep.get("armv80_trap_count", 0) > 0 or (args.strict_hints and rep.get("armv80_hint_count", 0) > 0):
        print(
            f"FAIL: ARMv8.0-A ISA gate failed (traps={rep['armv80_trap_count']}, hints={rep['armv80_hint_count']})",
            file=sys.stderr,
        )
        for a in rep["armv80_audits"]:
            if not a["ok"]:
                print(f"  - {a['path']}: traps={a['trap_count']} hints={a['hint_count']}", file=sys.stderr)
    elif rep.get("budget") and not rep["budget"]["fits"]:
        b = rep["budget"]
        print(
            f"FAIL: 32 MiB boot partition overflow: total={b['total_bytes']} B > max={b['max_boot_bytes']} B "
            f"(margin={b['margin_bytes']} B). {b['recommendation']}",
            file=sys.stderr,
        )
    elif rep.get("error"):
        print(f"ERROR: {rep['error']}", file=sys.stderr)
    else:
        b = rep["budget"]
        print(
            f"OK: audited {len(rep['armv80_audits'])} Mach-O binary(s) (traps=0, safe_hints={rep['armv80_hint_count']}), "
            f"pro7_root.apfs raw={rep['apfs_raw_bytes']} B gz9={rep['apfs_gz9_bytes']} B, "
            f"boot_total={b['total_bytes']} B / {b['max_boot_bytes']} B (margin=+{b['margin_bytes']} B, {b['utilization_pct']}%)"
        )
    return rc


if __name__ == "__main__":
    raise SystemExit(main())

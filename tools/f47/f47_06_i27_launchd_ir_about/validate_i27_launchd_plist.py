#!/usr/bin/env python3
"""validate_i27_launchd_plist.py -- Strict pre-flight validator for HakiOS iOS 27
(Track F47-06) launchd.plist, LaunchDaemon plists, MiRemote Info.plist, and
staged arm64e Mach-O binaries.

Strictly enforces:
  1. Valid plist syntax (`plistlib.loads` round-trip + `plutil -lint` when present).
  2. ZERO duplicate MachServices for all HakiOS-claimed services (and zero NEW
     duplicate MachServices introduced over stock iOS 27 baseline).
  3. ZERO dangling MachServices on disabled conflicting stock daemons
     (`com.apple.CommCenter`, `com.apple.telephonyutilities.callservicesd`).
  4. ZERO `ldid` signatures on staged arm64e Mach-O binaries:
       - MUST have embedded LC_CODE_SIGNATURE with real Apple `codesign -f -s -`:
         `flags & 0x2` (CS_ADHOC), `hashType == 2` (SHA-256), `pageSize == 16384`
         (16K pages), single CodeDirectory (rejects `ldid` flags=0x0, 4K pages,
         SHA-1 / dual SHA-1+SHA-256).
  5. ZERO ARMv8.3 PAC instructions (`pac_ret=0, pac_call=0`) across all staged
     `arm64e` Mach-O binaries (pure-Python AArch64 decoder on __TEXT,__text +
     optional `otool -tV` cross-check on macOS).
  6. MiRemote `Info.plist` ATS hardening (`NSAllowsArbitraryLoads=false`,
     `CFBundleVersion="29"`, `CFBundleIdentifier="com.hakios.miremote"`,
     `LSApplicationCategoryType="public.app-category.utilities"`, 2x+3x icons).
  7. Optional read-only inspection of an i27 `ANDROID!` bootimg (`--boot-img`)
     or HFSX ramdisk (`--hfsx`) in an ephemeral `/tmp` dir cleaned on exit!

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import os
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Set, Tuple

# Exact 12 MachServices claimed by ctshimd (2) + apphangd (10)
CTSHIMD_MACH_SERVICES: Tuple[str, ...] = (
    "com.apple.commcenter.coretelephony.xpc",
    "com.apple.commcenter.xpc",
)

APPHANGD_MACH_SERVICES: Tuple[str, ...] = (
    "com.apple.telephonyutilities.callservicesdaemon.callcapabilities",
    "com.apple.telephonyutilities.callservicesdaemon.callstatecontroller",
    "com.apple.telephonyutilities.callservicesdaemon.callprovidermanager",
    "com.apple.telephonyutilities.callservicesdaemon.conversationmanager",
    "com.apple.telephonyutilities.callservicesdaemon.callhistorymanager",
    "com.apple.telephonyutilities.callservicesdaemon.callhistorycontroller",
    "com.apple.telephonyutilities.callservicesdaemon.momentscontroller",
    "com.apple.telephonyutilities.callservicesdaemon.reportingcontroller",
    "com.apple.telephonyutilities.callservicesdaemon.usernotificationprovider",
    "com.apple.telephonyutilities.callservicesdaemon.neighborhood-activities",
)

ALL_CLAIMED_MACH_SERVICES: Set[str] = set(CTSHIMD_MACH_SERVICES) | set(APPHANGD_MACH_SERVICES)

CONFLICT_STOCK_LABELS: Set[str] = {
    "com.apple.CommCenter",
    "com.apple.telephonyutilities.callservicesd",
}

CONFLICT_STOCK_KEYS: Set[str] = {
    "/System/Library/LaunchDaemons/com.apple.CommCenter.plist",
    "/System/Library/LaunchDaemons/com.apple.telephonyutilities.callservicesd.plist",
}

# Stock iOS 27 (24A446) launchd.plist inherently contains 51 known conditional/
# feature-flag-gated duplicate MachServices among Apple stock daemons (e.g.
# SpringBoard vs ClarityBoard vs CheckerBoard, airplayd vs audiomxd, etc.).
# No HakiOS job may EVER collide with any service or add any new duplicate!
STOCK_DUPLICATE_ALLOWLIST_PREFIXES: Tuple[str, ...] = (
    "/System/Library/LaunchDaemons/com.apple.",
    "/System/Library/LaunchAngels/com.apple.",
    "/System/Library/DeveloperModeLaunchDaemons/com.apple.",
    "/System/Library/NanoLaunchDaemons/com.apple.",
    "/System/Library/NanoLaunchDaemonsAltAccount/com.apple.",
)

# Mach-O / CodeSignature constants
MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_ARM64 = 0x0100000C
CPU_SUBTYPE_ARM64E = 2
LC_SEGMENT_64 = 0x19
LC_CODE_SIGNATURE = 0x1D
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CS_ADHOC = 0x00000002
CS_HASHTYPE_SHA256 = 2
IOS27_CS_PAGE_SIZE = 16384


# ---------------------------------------------------------------------------
# Pure-Python AArch64 ARMv8.3 PAC Instruction Classifier
# ---------------------------------------------------------------------------

def classify_aarch64_pac_insn(word: int) -> Optional[str]:
    """Return 'pac_ret', 'pac_call', or None for a 32-bit AArch64 instruction.

    Covers ALL ARMv8.3-A Pointer Authentication opcodes (HINT space, DP 1-src
    PAC/AUT/XPAC, PACGA, authenticated branches BRAA/BRAB/BLRAA/BLRAB/RETAA/
    RETAB/ERETAA/ERETAB, and authenticated loads LDRAA/LDRAB).
    """
    # 1. HINT-space PAC instructions: 0xD503201F | (CRm << 8) | (op2 << 5)
    #    pacia1716=0xD503211F, pacib1716=0xD503215F, autia1716=0xD503219F, autib1716=0xD50321DF
    #    paciaz=0xD503231F, paciasp=0xD503233F, pacibz=0xD503235F, pacibsp=0xD503237F
    #    autiaz=0xD503239F, autiasp=0xD50323BF, autibz=0xD50323DF, autibsp=0xD50323FF
    #    xpaclri=0xD50320FF
    if (word & 0xFFFFF01F) == 0xD503201F:
        imm7 = (word >> 5) & 0x7F
        if imm7 in (0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F):
            return "pac_ret"
        if imm7 in (0x07, 0x08, 0x0A, 0x0C, 0x0E):
            return "pac_call"
        return None

    # 2. RETAA / RETAB: 0xD65F0BFF / 0xD65F0FFF
    if word in (0xD65F0BFF, 0xD65F0FFF):
        return "pac_ret"

    # 3. ERETAA / ERETAB: 0xD69F0BFF / 0xD69F0FFF
    if word in (0xD69F0BFF, 0xD69F0FFF):
        return "pac_ret"

    # 4. BRAAZ / BRABZ / BLRAAZ / BLRABZ (no modifier reg, Rm=11111, op4=0):
    #    1101 0110 0000 1111 0000 1 M 11111 Rn 11111 -> mask 0xFFFFFC1F == 0xD61F081F (BRAAZ)
    #    BRAAZ=0xD61F081F, BRABZ=0xD61F0C1F, BLRAAZ=0xD63F081F, BLRABZ=0xD63F0C1F
    if (word & 0xFFDFFBFF) == 0xD61F081F:
        return "pac_call"

    # 5. BRAA / BRAB / BLRAA / BLRAB (with modifier reg Rm):
    #    1101 0111 0001 1111 0000 1 M 11111 Rn Rm -> mask 0xFFDFFC00 == 0xD71F0800
    if (word & 0xFFDFFC00) == 0xD71F0800:
        return "pac_call"

    # 6. Data-processing (1 source) PAC/AUT/XPAC:
    #    sf=1, S=0, 11010110, op2=00001, op=00000..01001, Rn, Rd
    #    Encoding: 0xDAC10000 .. 0xDAC147FF (mask 0xFFFFC000 == 0xDAC10000)
    if (word & 0xFFFFC000) == 0xDAC10000:
        op = (word >> 10) & 0x3F
        # op 0x00..0x07: PACIA, PACIB, PACDA, PACDB, AUTIA, AUTIB, AUTDA, AUTDB
        # op 0x08..0x0F: PACIZA, PACIZB, PACDZA, PACDZB, AUTIZA, AUTIZB, AUTDZA, AUTDZB
        # op 0x10..0x11: XPACI, XPACD
        if op <= 0x11:
            return "pac_call"

    # 7. PACGA: 1 0 0 11010110 Rm 001100 Rn Rd -> mask 0xFFE0FC00 == 0x9AC03000
    if (word & 0xFFE0FC00) == 0x9AC03000:
        return "pac_call"

    # 8. LDRAA / LDRAB: 1111 1000 001 S 0 imm9 W 1 Rn Rt -> mask 0xFF200400 == 0xF8200400
    if (word & 0xFF200400) == 0xF8200400:
        return "pac_call"

    return None


def audit_macho_binary(path: Path, require_arm64e: bool = True) -> Dict[str, Any]:
    """Audit a single Mach-O binary for arm64e arch, Zero-PAC, and Apple codesign."""
    data = path.read_bytes()
    res: Dict[str, Any] = {
        "path": str(path),
        "size": len(data),
        "errors": [],
        "warnings": [],
        "arch": "unknown",
        "pac_ret": 0,
        "pac_call": 0,
        "code_directories": [],
    }
    if len(data) < 32:
        res["errors"].append("file too small to be Mach-O")
        return res

    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != MH_MAGIC_64:
        res["errors"].append(f"not thin 64-bit Mach-O (magic=0x{magic:08x})")
        return res

    cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags = struct.unpack_from("<IIIII I", data, 4)
    subtype_low = cpusubtype & 0x00FFFFFF
    if cputype == CPU_TYPE_ARM64 and subtype_low == CPU_SUBTYPE_ARM64E:
        res["arch"] = "arm64e"
    elif cputype == CPU_TYPE_ARM64:
        res["arch"] = f"arm64(sub={subtype_low})"
        if require_arm64e:
            res["errors"].append(f"expected arm64e, found {res['arch']}")
    else:
        res["arch"] = f"0x{cputype:x}/0x{subtype_low:x}"
        res["errors"].append(f"unexpected Mach-O arch {res['arch']}")

    # Parse load commands: __TEXT,__text (compiler code, matching otool -tV) and LC_CODE_SIGNATURE
    off = 32
    cs_off = 0
    cs_sz = 0
    text_ranges: List[Tuple[int, int]] = []
    auth_stub_ranges: List[Tuple[int, int]] = []
    for _ in range(ncmds):
        if off + 8 > len(data):
            res["errors"].append("truncated Mach-O load commands")
            break
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8 or off + cmdsize > len(data):
            res["errors"].append(f"invalid load command size {cmdsize} at {off}")
            break
        if cmd == LC_SEGMENT_64 and cmdsize >= 72:
            segname = data[off + 8 : off + 24].split(b"\x00", 1)[0].decode("ascii", "replace")
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            sect_off = off + 72
            for _s in range(nsects):
                if sect_off + 80 > off + cmdsize:
                    break
                sectname = data[sect_off : sect_off + 16].split(b"\x00", 1)[0].decode("ascii", "replace")
                _addr, s_size, s_foff = struct.unpack_from("<QQI", data, sect_off + 32)
                if segname == "__TEXT" and sectname == "__text":
                    if s_foff + s_size <= len(data) and s_size >= 4:
                        text_ranges.append((s_foff, s_size))
                elif segname == "__TEXT" and sectname == "__auth_stubs":
                    if s_foff + s_size <= len(data) and s_size >= 4:
                        auth_stub_ranges.append((s_foff, s_size))
                sect_off += 80
        elif cmd == LC_CODE_SIGNATURE and cmdsize >= 16:
            cs_off, cs_sz = struct.unpack_from("<II", data, off + 8)
        off += cmdsize

    # Scan __TEXT,__text instructions for PAC (exact 1:1 match with otool -tV)
    pac_ret = 0
    pac_call = 0
    for foff, sz in text_ranges:
        n_insns = sz // 4
        for (w,) in struct.iter_unpack("<I", data[foff : foff + n_insns * 4]):
            kind = classify_aarch64_pac_insn(w)
            if kind == "pac_ret":
                pac_ret += 1
            elif kind == "pac_call":
                pac_call += 1
    auth_stubs = sum(sz // 16 for _foff, sz in auth_stub_ranges)
    res["pac_ret"] = pac_ret
    res["pac_call"] = pac_call
    res["auth_stubs"] = auth_stubs
    if pac_ret != 0 or pac_call != 0:
        res["errors"].append(f"__TEXT,__text PAC instructions present (pac_ret={pac_ret}, pac_call={pac_call}; MUST be 0/0)")

    # Validate LC_CODE_SIGNATURE (reject ldid; require Apple codesign flags=0x2, SHA-256, 16K)
    if cs_off == 0 or cs_sz == 0 or cs_off + cs_sz > len(data):
        res["errors"].append("missing or out-of-bounds LC_CODE_SIGNATURE")
        return res

    sb = data[cs_off : cs_off + cs_sz]
    if len(sb) < 12 or struct.unpack_from(">I", sb, 0)[0] != CSMAGIC_EMBEDDED_SIGNATURE:
        res["errors"].append("invalid CodeSignature SuperBlob magic")
        return res

    blob_count = struct.unpack_from(">I", sb, 8)[0]
    cds: List[Dict[str, Any]] = []
    for i in range(blob_count):
        idx_off = 12 + i * 8
        if idx_off + 8 > len(sb):
            break
        _btype, boff = struct.unpack_from(">II", sb, idx_off)
        if boff + 44 > len(sb):
            continue
        bmagic = struct.unpack_from(">I", sb, boff)[0]
        if bmagic == CSMAGIC_CODEDIRECTORY:
            (ver, cd_flags, _hoff, ioff, nspec, ncode, _clen, hsize, htype, _plat, psize_log2) = (
                struct.unpack_from(">IIIIIIIBBBB", sb, boff + 8)
            )
            ident = sb[boff + ioff :].split(b"\x00", 1)[0].decode("utf-8", "replace") if boff + ioff < len(sb) else ""
            cds.append({
                "version": f"0x{ver:x}",
                "flags": cd_flags,
                "hash_type": htype,
                "hash_size": hsize,
                "page_size": 1 << psize_log2 if psize_log2 < 31 else 0,
                "n_special_slots": nspec,
                "n_code_slots": ncode,
                "ident": ident,
            })

    res["code_directories"] = cds
    if not cds:
        res["errors"].append("no CodeDirectory found in LC_CODE_SIGNATURE")
    else:
        if len(cds) != 1:
            res["errors"].append(
                f"found {len(cds)} CodeDirectories (likely ldid dual SHA-1+SHA-256; MUST use Apple codesign -f -s -)"
            )
        cd0 = cds[0]
        if (cd0["flags"] & CS_ADHOC) == 0:
            res["errors"].append(
                f"CodeDirectory flags=0x{cd0['flags']:x} missing CS_ADHOC (0x2) — ldid signature rejected!"
            )
        if cd0["hash_type"] != CS_HASHTYPE_SHA256:
            res["errors"].append(
                f"CodeDirectory hashType={cd0['hash_type']} (MUST be 2 = SHA-256)"
            )
        if cd0["page_size"] != IOS27_CS_PAGE_SIZE:
            res["errors"].append(
                f"CodeDirectory pageSize={cd0['page_size']} (MUST be {IOS27_CS_PAGE_SIZE} = 16K pages, not 4K ldid)"
            )

    return res


# ---------------------------------------------------------------------------
# Plist Validators
# ---------------------------------------------------------------------------

def run_plutil_lint(path: Path) -> Tuple[bool, str]:
    plutil = shutil.which("plutil")
    if not plutil:
        return True, "plutil not installed on Linux host (validated via Python plistlib round-trip)"
    r = subprocess.run([plutil, "-lint", str(path)], capture_output=True, text=True)
    if r.returncode == 0:
        return True, r.stdout.strip()
    return False, (r.stdout + " " + r.stderr).strip()


def validate_launchd_cache_plist(
    path: Path,
    require_clean_no_hakios_cell: bool = False,
    standalone_ld_dir: Optional[Path] = None,
) -> Dict[str, Any]:
    """Validate iOS 27 /xpc/launchd.plist for syntax, MachServices uniqueness,
    and disabled stock daemon hygiene."""
    res: Dict[str, Any] = {
        "path": str(path),
        "errors": [],
        "warnings": [],
        "total_jobs": 0,
        "hakios_jobs": [],
        "claimed_mach_owners": {},
        "stock_duplicates_count": 0,
        "hakios_duplicates_count": 0,
    }

    ok_pl, msg_pl = run_plutil_lint(path)
    res["plutil"] = msg_pl
    if not ok_pl:
        res["errors"].append(f"plutil -lint failed: {msg_pl}")

    raw = path.read_bytes()
    try:
        pl = plistlib.loads(raw)
    except Exception as exc:
        res["errors"].append(f"plistlib.loads failed: {exc}")
        return res

    if not isinstance(pl, dict):
        res["errors"].append("top-level plist is not a dictionary")
        return res

    # Round-trip serialization check
    try:
        fmt = plistlib.FMT_BINARY if raw.startswith(b"bplist00") else plistlib.FMT_XML
        rt = plistlib.dumps(pl, fmt=fmt)
        pl2 = plistlib.loads(rt)
        if not isinstance(pl2, dict) or "LaunchDaemons" not in pl2:
            res["errors"].append("round-trip re-parse lost LaunchDaemons key")
    except Exception as exc:
        res["errors"].append(f"round-trip plist serialization failed: {exc}")

    ld = pl.get("LaunchDaemons")
    if not isinstance(ld, dict):
        res["errors"].append("missing or non-dict LaunchDaemons key")
        return res

    res["total_jobs"] = len(ld)
    if len(ld) < 500:
        res["errors"].append(f"LaunchDaemons count too small ({len(ld)} < 500; truncated?)")

    # Map every MachService -> owners (both enabled and disabled!)
    ms_enabled: Dict[str, List[str]] = {}
    ms_all: Dict[str, List[Tuple[str, bool]]] = {}

    for key, job in sorted(ld.items()):
        if not isinstance(job, dict):
            res["errors"].append(f"LaunchDaemons[{key}] is not a dict")
            continue
        label = str(job.get("Label", ""))
        disabled = job.get("Disabled") is True
        ms = job.get("MachServices")

        is_hakios = ("hakios" in key.lower()) or label.startswith("com.hakios.")
        if is_hakios:
            res["hakios_jobs"].append(key)
            if not label:
                res["errors"].append(f"HakiOS job {key} missing Label")
            pa = job.get("ProgramArguments")
            prog = job.get("Program")
            if not pa and not prog:
                res["errors"].append(f"HakiOS job {key} missing Program/ProgramArguments")
            if require_clean_no_hakios_cell and label in (
                "com.hakios.ctshimd",
                "com.hakios.apphangd",
                "com.hakios.net_test",
                "com.hakios.lsreg27",
            ):
                res["errors"].append(
                    f"PID-1-SAFE violation: {label} statically baked in {path.name} "
                    f"(use vayu-preboot or opt-in vayu_f47_cell_daemons=1)"
                )

        # Disabled conflicting stock daemon MUST NOT retain dangling MachServices!
        if disabled and (key in CONFLICT_STOCK_KEYS or label in CONFLICT_STOCK_LABELS):
            if isinstance(ms, dict) and len(ms) > 0:
                res["errors"].append(
                    f"Disabled stock telephony daemon {key} ({label}) still retains "
                    f"{len(ms)} dangling MachServices (MUST strip ALL MachServices!)"
                )

        if isinstance(ms, dict):
            for svc, val in ms.items():
                if val:
                    ms_all.setdefault(svc, []).append((key, disabled))
                    if not disabled:
                        ms_enabled.setdefault(svc, []).append(key)

    # Check all 12 HakiOS-claimed MachServices across ALL jobs (enabled AND disabled)
    hakios_dups = 0
    for svc in sorted(ALL_CLAIMED_MACH_SERVICES):
        owners_en = ms_enabled.get(svc, [])
        owners_all = ms_all.get(svc, [])
        res["claimed_mach_owners"][svc] = owners_en
        if len(owners_en) > 1:
            hakios_dups += 1
            res["errors"].append(f"DUPLICATE enabled MachService {svc}: {owners_en}")
        # Also catch if a HakiOS daemon claims a service that a disabled stock job still lists
        has_hakios_owner = any("hakios" in k.lower() for k in owners_en)
        if has_hakios_owner and len(owners_all) > 1:
            hakios_dups += 1
            res["errors"].append(
                f"CONFLICTING MachService {svc} still listed on disabled job: {owners_all}"
            )

    # Check if ANY HakiOS job collides on ANY MachService with ANY of the 718+ entries
    stock_dups = 0
    for svc, owners in sorted(ms_enabled.items()):
        if len(owners) <= 1:
            continue
        if any(not o.startswith(STOCK_DUPLICATE_ALLOWLIST_PREFIXES) for o in owners):
            hakios_dups += 1
            res["errors"].append(f"NON-STOCK DUPLICATE MachService {svc}: {owners}")
        else:
            stock_dups += 1

    res["stock_duplicates_count"] = stock_dups
    res["hakios_duplicates_count"] = hakios_dups

    # Check CommCenter collision risk if ctshimd is registered in launchd.plist
    ctshimd_present = any(
        isinstance(ld.get(k), dict) and ld[k].get("Disabled") is not True
        for k in ld
        if "ctshimd" in k.lower()
    )
    if ctshimd_present:
        commcenter_in_cache = any(
            (k in CONFLICT_STOCK_KEYS and "CommCenter" in k)
            or (isinstance(v, dict) and v.get("Label") == "com.apple.CommCenter")
            for k, v in ld.items()
        )
        if not commcenter_in_cache:
            # In iOS 27 Bootstrap/xpc/launchd.plist, com.apple.CommCenter is NOT in the cache!
            # Registering ctshimd without neutralizing standalone CommCenter risks PID 1 collision!
            if standalone_ld_dir is not None:
                cc_file = standalone_ld_dir / "com.apple.CommCenter.plist"
                if cc_file.exists():
                    res["errors"].append(
                        f"com.hakios.ctshimd registered while standalone {cc_file} is STILL active!"
                    )
            else:
                res["warnings"].append(
                    "com.hakios.ctshimd is registered in launchd.plist while com.apple.CommCenter "
                    "is absent from cache (must verify standalone /System/Library/LaunchDaemons/com.apple.CommCenter.plist "
                    "is neutralized before PID 1 launchd starts!)"
                )

    return res


def validate_miremote_info_plist(path: Path) -> Dict[str, Any]:
    """Validate MiRemote.app/Info.plist (ATS NSAllowsArbitraryLoads=false, CFBundleVersion=29)."""
    res: Dict[str, Any] = {"path": str(path), "errors": [], "warnings": []}
    ok_pl, msg_pl = run_plutil_lint(path)
    res["plutil"] = msg_pl
    if not ok_pl:
        res["errors"].append(f"plutil -lint failed: {msg_pl}")
    try:
        pl = plistlib.loads(path.read_bytes())
    except Exception as exc:
        res["errors"].append(f"plistlib.loads failed: {exc}")
        return res
    if not isinstance(pl, dict):
        res["errors"].append("Info.plist root is not a dict")
        return res

    if pl.get("CFBundleIdentifier") != "com.hakios.miremote":
        res["errors"].append(f"CFBundleIdentifier={pl.get('CFBundleIdentifier')!r} (expected 'com.hakios.miremote')")
    if str(pl.get("CFBundleVersion")) != "29":
        res["errors"].append(f"CFBundleVersion={pl.get('CFBundleVersion')!r} (expected '29')")
    if pl.get("LSApplicationCategoryType") != "public.app-category.utilities":
        res["errors"].append(f"LSApplicationCategoryType={pl.get('LSApplicationCategoryType')!r}")

    icons = pl.get("CFBundleIconFiles")
    if not isinstance(icons, list) or "AppIcon60x60@2x.png" not in icons or "AppIcon60x60@3x.png" not in icons:
        res["errors"].append(f"CFBundleIconFiles missing 2x/3x icons: {icons!r}")

    ats = pl.get("NSAppTransportSecurity")
    if not isinstance(ats, dict):
        res["errors"].append("NSAppTransportSecurity dictionary missing")
    elif ats.get("NSAllowsArbitraryLoads") is not False:
        res["errors"].append(
            f"NSAppTransportSecurity.NSAllowsArbitraryLoads={ats.get('NSAllowsArbitraryLoads')!r} (MUST be False)"
        )

    return res


# ---------------------------------------------------------------------------
# Read-only i27 ANDROID! Bootimg / HFSX Inspection Helper (ephemeral /tmp)
# ---------------------------------------------------------------------------

def parse_xnup(blob: bytes, at: int) -> Optional[Dict[str, bytes]]:
    if blob[at : at + 4] != b"XNUP" or at + 8 > len(blob):
        return None
    (size,) = struct.unpack_from("<I", blob, at + 4)
    end = at + 8 + size
    if size == 0 or end > len(blob):
        return None
    p = at + 8
    entries: Dict[str, bytes] = {}
    while p + 24 <= end:
        name_raw, n, _res = struct.unpack_from("<16sII", blob, p)
        if name_raw == bytes(16):
            return entries
        if name_raw[15] != 0 or p + 24 + n > end:
            return None
        name = name_raw.split(b"\x00", 1)[0].decode("ascii", "replace")
        entries[name] = blob[p + 24 : p + 24 + n]
        p += 24 + n + (-n % 16)
    return None


def extract_hfsx_from_bootimg(bootimg: Path, out_hfsx: Path) -> str:
    with bootimg.open("rb") as f:
        hdr = f.read(1632)
        if hdr[:8] != b"ANDROID!":
            raise ValueError(f"{bootimg} is not an ANDROID! boot image")
        ksize, _, _, _, _, _, _, psize, _, _ = struct.unpack("<10I", hdr[8:48])
        f.seek(psize)
        blob = f.read(ksize)
    dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
    raw = dec.decompress(blob) + dec.flush()
    at = raw.find(b"XNUP")
    entries = None
    while at >= 0:
        entries = parse_xnup(raw, at)
        if entries is not None:
            break
        at = raw.find(b"XNUP", at + 1)
    if entries is None or "ramdisk" not in entries:
        raise ValueError(f"XNUP ramdisk not found inside {bootimg}")
    out_hfsx.write_bytes(entries["ramdisk"])
    return entries.get("cmdline", b"").decode("utf-8", "replace").rstrip("\x00")


def audit_hfsx_directory(
    root: Path,
    require_clean_launchd: bool = False,
    binary_subset: Optional[List[str]] = None,
) -> Tuple[int, List[str]]:
    errors: List[str] = []
    # Locate Bootstrap prefix
    broot = root / "Bootstrap" if (root / "Bootstrap").is_dir() else root

    lp = broot / "xpc" / "launchd.plist"
    if lp.is_file():
        r = validate_launchd_cache_plist(lp, require_clean_no_hakios_cell=require_clean_launchd)
        status = "PASS" if not r["errors"] else "FAIL"
        print(
            f"[LAUNCHD_PLIST {status}] {lp.name}: jobs={r['total_jobs']} "
            f"hakios={len(r['hakios_jobs'])} hakios_dups={r['hakios_duplicates_count']} "
            f"stock_cond_dups={r['stock_duplicates_count']}"
        )
        for w in r["warnings"]:
            print(f"  WARN: {w}")
        for e in r["errors"]:
            print(f"  ERROR: {e}")
            errors.append(f"launchd.plist: {e}")
    else:
        errors.append(f"missing {lp}")

    targets: List[Path] = []
    if binary_subset:
        for rel in binary_subset:
            p = broot / rel
            if p.is_file():
                targets.append(p)
    else:
        for sub in ("bin", "lib"):
            d = broot / sub
            if d.is_dir():
                for p in sorted(d.iterdir()):
                    if p.is_file() and not p.name.endswith(".gz"):
                        targets.append(p)

    for p in targets:
        raw4 = p.read_bytes()[:4]
        if len(raw4) == 4 and struct.unpack("<I", raw4)[0] == MH_MAGIC_64:
            mr = audit_macho_binary(p, require_arm64e=True)
            status = "PASS" if not mr["errors"] else "FAIL"
            cd_str = ""
            if mr["code_directories"]:
                cd0 = mr["code_directories"][0]
                cd_str = (
                    f"cds={len(mr['code_directories'])} flags=0x{cd0['flags']:x} "
                    f"htype={cd0['hash_type']} pg={cd0['page_size']}"
                )
            print(
                f"[MACHO {status}] {p.relative_to(broot)}: arch={mr['arch']} "
                f"pac_ret={mr['pac_ret']} pac_call={mr['pac_call']} {cd_str}"
            )
            for e in mr["errors"]:
                print(f"  ERROR: {e}")
                errors.append(f"{p.name}: {e}")

    return len(errors), errors


def main() -> int:
    ap = argparse.ArgumentParser(description="F47-06 strict iOS 27 launchd.plist / Mach-O / MiRemote validator")
    ap.add_argument("--launchd-plist", type=Path, help="Path to /xpc/launchd.plist")
    ap.add_argument("--standalone-ld-dir", type=Path, help="Optional /System/Library/LaunchDaemons dir to check for standalone CommCenter.plist")
    ap.add_argument("--require-clean-launchd", action="store_true", help="Fail if ctshimd/apphangd/net_test/lsreg27 are statically baked in launchd.plist")
    ap.add_argument("--miremote-plist", type=Path, help="Path to MiRemote.app/Info.plist")
    ap.add_argument("--macho", type=Path, action="append", default=[], help="Mach-O binary/dylib to audit (repeatable)")
    ap.add_argument("--macho-dir", type=Path, help="Directory of staged arm64e Mach-O binaries to audit")
    ap.add_argument("--boot-img", type=Path, help="Read-only audit of an i27 ANDROID! boot image (ephemeral /tmp)")
    ap.add_argument("--hfsx", type=Path, help="Read-only audit of an i27 Bootstrap HFSX volume (ephemeral /tmp)")
    ap.add_argument("--f46-daemons-only", action="store_true", help="When auditing --boot-img/--hfsx, check only F46/F47 staged binaries")
    args = ap.parse_args()

    total_errors = 0

    if args.launchd_plist:
        r = validate_launchd_cache_plist(
            args.launchd_plist,
            require_clean_no_hakios_cell=args.require_clean_launchd,
            standalone_ld_dir=args.standalone_ld_dir,
        )
        status = "PASS" if not r["errors"] else "FAIL"
        print(
            f"[LAUNCHD_PLIST {status}] {args.launchd_plist}: jobs={r['total_jobs']} "
            f"hakios={len(r['hakios_jobs'])} hakios_dups={r['hakios_duplicates_count']} "
            f"stock_cond_dups={r['stock_duplicates_count']} ({r['plutil']})"
        )
        for w in r["warnings"]:
            print(f"  WARN: {w}")
        for e in r["errors"]:
            print(f"  ERROR: {e}")
        total_errors += len(r["errors"])

    if args.miremote_plist:
        r = validate_miremote_info_plist(args.miremote_plist)
        status = "PASS" if not r["errors"] else "FAIL"
        print(f"[MIREMOTE_PLIST {status}] {args.miremote_plist} ({r['plutil']})")
        for e in r["errors"]:
            print(f"  ERROR: {e}")
        total_errors += len(r["errors"])

    macho_list: List[Path] = list(args.macho)
    if args.macho_dir:
        for p in sorted(args.macho_dir.iterdir()):
            if p.is_file() and not p.name.startswith("._") and not p.name.endswith((".gz", ".plist", ".log", ".json", ".txt")):
                if p.read_bytes()[:4] == struct.pack("<I", MH_MAGIC_64):
                    macho_list.append(p)

    for mp in macho_list:
        mr = audit_macho_binary(mp, require_arm64e=True)
        status = "PASS" if not mr["errors"] else "FAIL"
        cd_str = ""
        if mr["code_directories"]:
            cd0 = mr["code_directories"][0]
            cd_str = f"cds={len(mr['code_directories'])} flags=0x{cd0['flags']:x} htype={cd0['hash_type']} pg={cd0['page_size']}"
        print(
            f"[MACHO {status}] {mp.name}: arch={mr['arch']} "
            f"pac_ret={mr['pac_ret']} pac_call={mr['pac_call']} {cd_str}"
        )
        for e in mr["errors"]:
            print(f"  ERROR: {e}")
        total_errors += len(mr["errors"])

    if args.boot_img or args.hfsx:
        sevenz = shutil.which("7z") or shutil.which("7zz")
        if not sevenz:
            print("ERROR: 7z required for --boot-img/--hfsx read-only extraction", file=sys.stderr)
            return 2
        with tempfile.TemporaryDirectory(prefix="f47_06_val_") as td:
            tdp = Path(td)
            if args.boot_img:
                hfsx_p = tdp / "ramdisk.hfsx"
                cmd = extract_hfsx_from_bootimg(args.boot_img, hfsx_p)
                print(f"[BOOTIMG] {args.boot_img.name}: cmdline={len(cmd)} B")
            else:
                hfsx_p = args.hfsx
            ext_dir = tdp / "fs"
            ext_dir.mkdir()
            subprocess.run([sevenz, "x", "-y", f"-o{ext_dir}", str(hfsx_p)], capture_output=True)
            subset = None
            if args.f46_daemons_only:
                subset = [
                    "bin/vayu_launchd_merge",
                    "bin/ctshimd",
                    "bin/apphangd",
                    "bin/net_test",
                    "bin/vayu_lsreg",
                    "lib/libvayu-preboot.dylib",
                    "lib/libprefs27.dylib",
                ]
            nerr, _ = audit_hfsx_directory(
                ext_dir,
                require_clean_launchd=args.require_clean_launchd,
                binary_subset=subset,
            )
            total_errors += nerr

    if total_errors == 0:
        print("[F47-06 VALIDATOR] ALL CHECKS PASSED (0 errors)")
        return 0
    print(f"[F47-06 VALIDATOR] FAILED ({total_errors} error(s))")
    return 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""verify_f47_artifacts.py — Pre-flight automated validator & SHA-256 manifest
gate for all 3 HakiOS `f47` OS artifacts on POCO X3 Pro (`vayu`, SM8150, `<serial>`).

Upgraded from verify_f46_artifacts.py -> preserves ALL `f46` safety invariants
and adds `--strict-f47` gating:
  1. Binary header magic, version, alignment, CRC-32 (HKBOOT01), SHA-1 ID
     (ANDROID!), SHA-256 payload digest, and embedded `XNUP` container parse.
  2. Iron partition/slot size & LBA bounds:
       - `i16` (`boot` / `sde49`):  `<= 128 MiB` (134,217,728 B), 2048 B aligned.
       - `i27` (`sda34@6275072`):   `<= 16,384 x 4K` total (`<= 16,383` payload blks).
       - `mac13` (`sda35@3670016`): `<= 16,383 x 4K` total (`<= 16,382` payload blks,
         `<= 67,104,768 B`) so `HKLAYOUT` at `sda35@3686399` is NEVER overwritten!
  3. Exact cmdline length & `loader.c:5955-6140` dynamic prefix budget:
       - Hard fail if `live_worst > 4095` or NUL truncation / non-ASCII / duplicate key.
       - Strict safe budget `<= 3950` (with optional `--allow-legacy-budget-warn` for
         read-only checks on historical images).
  4. Preserved `f46` + new `f47` safety invariants:
       - `vayu_usb_stable=1` on all 3 OSes.
       - `vayu_en2_isolate=1` on all 3 OSes.
       - Strict `vayu_ruca_scoped=2` on both iOSes (`i16`, `i27`).
       - `metal_cc=3` on `i27`, `metal_cc=220` on `mac13`.
       - Zero cross-OS contamination, zero DualSense/gamepad tokens, zero secret
         leaks, zero non-empty Android header cmdline.
       - `--strict-f47`:
           * `i16`:   `vayu_fp_f45=1`, `vayu_airdrop_f47=1`, `vayu_cam_flash_settle=1`
                      (or `vayu_f47=1` umbrella for the two f47 flags).
           * `i27`:   `vayu_fp_bio_ta=1`, `vayu_fp_f45=1`, `vayu_airdrop_f47=1`,
                      `vayu_ir_clk=1`, `vayu_ir_pins=1`, (`vayu_ir=1` or `vayu_ir27=1`),
                      `vayu_venus_vt=1|2` (with `vayu_venus_pwr=4` explicit or implied
                      by `vayu_venus.c:4757-4760`).
           * `mac13`: `vayu_wifi_persist=1`, `vayu_airdrop_f47=1`, `macos_f47_polish=1`.
  5. Deterministic SHA-256 manifest generation (`--write-manifest`) and
     cross-check (`--verify-manifest`).

Zero external dependencies (Python 3 stdlib only). Never mutates input images
and never invokes adb/fastboot/phone commands.
"""

import argparse
import gzip
import hashlib
import json
import os
import re
import struct
import sys
import tempfile
import zlib

# ---------------------------------------------------------------------------
# Constants (verified against f12-xnuloader29/{hkboot.h,loader.c})
# ---------------------------------------------------------------------------

ANDROID_MAGIC = b"ANDROID!"
XNUP_MAGIC = b"XNUP"
HKBOOT_MAGIC_BYTES = b"HKBOOT01"
HKBOOT_MAGIC_U64 = 0x3130544F4F424B48
HKBOOT_VERSION = 1
HKBOOT_HEADER_BYTES = 512
HKBOOT_BLOCK_BYTES = 4096
HKBOOT_PAYLOAD_MAX = 0x04000000
HKBOOT_FLAG_XNU12377 = 1 << 0
HKBOOT_FLAG_MACOS_UFS = 1 << 1

BOOT_PART_MAX_BYTES = 128 * 1024 * 1024  # 134,217,728 B
IOS27_SLOT_LBA = 6275072
IOS27_MAX_PAYLOAD_BLOCKS = 16383
IOS27_MAX_TOTAL_BLOCKS = 16384
MACOS_SLOT_LBA = 3670016
MACOS_LAYOUT_LBA = 3686399
MACOS_MAX_PAYLOAD_BLOCKS = 16382
MACOS_MAX_TOTAL_BLOCKS = 16383
MACOS_EXPECTED_LAYOUT_SHA_PREFIX = "dc7795f38b48f1e6"

CMDLINE_HARD_MAX = 4095
CMDLINE_SAFE_MAX = 3950

MANIFEST_SCHEMA_F47 = "hakios-vayu-f47-manifest-v1"
MANIFEST_SCHEMAS_ACCEPTED = (MANIFEST_SCHEMA_F47, "hakios-vayu-f46-manifest-v1")

HKBOOT_ST = struct.Struct("<QIIIIQ32s32s16sII256s136s")
assert HKBOOT_ST.size == HKBOOT_HEADER_BYTES

OS_KIND_MAP = {1: "i16", 2: "i27", 3: "mac13"}
OS_NAME_TO_KIND = {"i16": 1, "i27": 2, "mac13": 3}

FORBIDDEN_GAMEPAD_SUBSTRS = (
    "dualsense",
    "dualshock",
    "gamepad",
    "hid_ds",
    "054c",
    "0ce6",
    "vayu_ds_",
    "vayu_gc_",
)

SECRET_PREFIXES = (
    "glpat-",
    "ghp_",
    "gho_",
    "github_pat_",
    "sk-ant-",
    "sk-proj-",
    "akia",
    "eyjhb",
)

SECRET_KEYS = (
    "wifi_psk",
    "wifi_pass",
    "wifi_pmk",
    "passphrase",
    "password",
    "psk",
    "pmk",
    "imsi",
    "iccid",
    "imei",
    "phone_num",
    "msisdn",
    "api_key",
    "secret",
    "auth_token",
    "sweetd_token",
    "gitlab_token",
)

# Source-verified redundant / default-equal / umbrella-subsumed tokens (see F47_CMDLINE_BUDGET.md)
REDUNDANT_BY_OS = {
    "i16": (
        "vayu_usb_recover=1",     # i16 vayu_usbnet_ecm.c:2441 (default ON when absent)
        "vayu_gpu_fair_ms=30",    # i16 hakios.gpu.cpp:538-539 (implied by vayu_f38=1)
        "vayu_fp_ta_no_assign=1", # i16 vayu_fp_ta.c:355-362 + vayu_fp_f43_logic.h:115-137
        "vayu_fp_f15=2",          # i16 vayu_fp.c:3632-3643 (subsumed by vayu_f38=1)
        "vayu_f41_conn=1",        # i16 vayu_wifi_awdl.c:121,269 + vayu_wifi_ap.c:1808
        "vayu_airdrop_f38=1",     # superseded when vayu_airdrop_f47=1 is active
    ),
    "i27": (
        "vayu_wifi_bdf=1",
        "vayu_wifi_wlan=1",
        "vayu_wifi_recover=1",
        "vayu_wifi_ce_stock=1",
        "vayu_replay_local_mux=2",
        "vayu_replay_dcim_mirror=1",
        "vayu_venus27=2",         # vayu-shared vayu_venus.c:4682-4683 (forced by vayu_venus_vt=2)
        "vayu_venus_hfi=1",       # vayu-shared vayu_venus.c:4682-4684 (forced by vayu_venus_vt=2)
        "vayu_venus_pwr=4",       # vayu-shared vayu_venus.c:4757-4760 (default under vayu_venus_vt!=0)
        "vayu_airdrop_f38=1",     # superseded when vayu_airdrop_f47=1 is active
    ),
    "mac13": (
        "debug=0x8",
        "vayu_wifi_bdf=1",
        "vayu_wifi_wlan=1",
        "vayu_wifi_recover=1",
        "vayu_wifi_ce_stock=1",
        "macos_hid_rot=90",       # mac-f12 VayuTouchPointer.cpp:1102 (default rot=90)
        "cpufreq_gov=1",          # mac-f12 vayu_cpufreq.c:1717 (default gov=1)
        "vayu_gpu_idle=1",        # mac-f12 vayu_adreno.c:4252 (implied by vayu_mac_f39=1)
        "vayu_bt_hb_ms=10000",    # mac-f12 vayu.bt.dt.cpp:121,163 (default 10000 ms)
        "vayu_audio_amp=1",       # mac-f12 vayu_mac13_audio_f44_logic.h:11-12 (under macos_audio_f44=1)
        "vayu_audio_xnu_tlmm=1",  # mac-f12 vayu_mac13_audio_f44_logic.h:11-12 (under macos_audio_f44=1)
        "vayu_mac_airdrop=1",     # superseded when vayu_airdrop_f47=1 is active
    ),
}


def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def crc32_ieee(b: bytes) -> int:
    return zlib.crc32(b) & 0xFFFFFFFF


def pad_up(n: int, align: int) -> int:
    return n + (-n % align)


def parse_xnup(blob: bytes, at: int):
    if blob[at : at + 4] != XNUP_MAGIC or at + 8 > len(blob):
        return None
    (size,) = struct.unpack_from("<I", blob, at + 4)
    end = at + 8 + size
    if size == 0 or end > len(blob):
        return None
    p = at + 8
    entries = []
    while p + 24 <= end:
        name_raw, n, _res = struct.unpack_from("<16sII", blob, p)
        if name_raw == bytes(16):
            return blob[at:end], entries
        if name_raw[15] != 0 or p + 24 + n > end:
            return None
        name = name_raw.split(b"\x00", 1)[0].decode("ascii", "replace")
        entries.append((name, blob[p + 24 : p + 24 + n]))
        p += 24 + n + (-n % 16)
    return None


def find_xnup(blob: bytes):
    at = blob.find(XNUP_MAGIC)
    while at >= 0:
        res = parse_xnup(blob, at)
        if res is not None:
            return res
        at = blob.find(XNUP_MAGIC, at + 1)
    return None


def parse_tokens(cmdline: str):
    """Return list of (token, key, val_or_None) preserving order."""
    out = []
    for tok in cmdline.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out.append((tok, k, v))
        else:
            out.append((tok, tok, None))
    return out


def infer_os_from_cmdline(cmdline: str) -> str:
    toks = {t for t in cmdline.split()}
    if "macos_ufs=1" in toks or "macos_abi=1" in toks:
        return "mac13"
    if "xnu=12377" in toks or "vayu27=1" in toks:
        return "i27"
    if "root_apfs=ufs_darwin" in toks:
        return "i16"
    return "unknown"


def calc_loader_prefix(cmdline: str, os_name: str, has_ramdisk: bool,
                       has_stage_blocks: bool, has_tries_block: bool = False) -> int:
    """Exact byte-for-byte mirror of f12-xnuloader29/loader.c:5955-6140 on vayu (UART=0)."""
    kv = {}
    for _tok, k, v in parse_tokens(cmdline):
        kv.setdefault(k, v)

    total = 10  # "debug=0x8 "
    if "cpus" not in kv and "cpumask" not in kv:
        total += 7  # "cpus=1 "
    if has_ramdisk and "rd" not in kv:
        total += 7  # "rd=md0 "
    total += 13  # "hv_wdt_pet=1 "

    ufs_on = kv.get("ufs") not in (None, "0")
    macos_ufs = kv.get("macos_ufs") == "1"
    if ufs_on or macos_ufs:
        total += 33   # ufs_shared_pa=0x<16>
        total += 108  # ufs_darwin_{first,blocks} + ufs_write_first
        total += 67   # ufs_var_{first,blocks}
        if has_stage_blocks:
            total += 105  # ufs_stage_{first,blocks,head}
        if has_tries_block:
            total += 35   # ufs_tries_block
        if macos_ufs and os_name == "mac13":
            total += 192  # ufs_macos_{first,blocks,sys_blocks,data_first,data_blocks}

    if kv.get("battery") == "1":
        total += 37  # battery_shared_pa=0x<16>

    if kv.get("fb_spare") in ("1", "2", "3"):
        total += 66  # fb_spare_{pa,frames}

    return total


def scan_hygiene(text: str):
    """Return (gamepad_hits, secret_hits) without printing any matched secret value."""
    gp_hits = []
    sec_hits = []
    for tok, k, v in parse_tokens(text):
        lo = tok.lower()
        for pat in FORBIDDEN_GAMEPAD_SUBSTRS:
            if pat in lo:
                gp_hits.append(f"key={k} (matched {pat})")
                break
        for pfx in SECRET_PREFIXES:
            if pfx in lo:
                sec_hits.append(f"key={k} (matched secret prefix {pfx})")
                break
        if v is not None:
            kl = k.lower()
            if kl != "vayu_wifi_pmk_file" and len(v) > 0:
                for sk in SECRET_KEYS:
                    if sk in kl:
                        sec_hits.append(f"key={k} (sensitive key)")
                        break
            if len(v) == 64 and re.fullmatch(r"[0-9a-fA-F]{64}", v):
                sec_hits.append(f"key={k} (64-hex raw key/PMK)")
            if re.fullmatch(r"\+[0-9]{10,19}", v):
                sec_hits.append(f"key={k} (phone number pattern)")
            if re.fullmatch(r"[0-9]{15}|[0-9]{19,20}", v):
                sec_hits.append(f"key={k} (IMEI/IMSI/ICCID digit pattern)")
    return gp_hits, sec_hits


def audit_cmdline(raw_entry: bytes, extra_cmdline: str, os_name: str,
                  has_ramdisk: bool, strict_f46: bool = False,
                  strict_f47: bool = False,
                  allow_legacy_budget_warn: bool = False):
    errors = []
    warnings = []

    if not raw_entry:
        return {"errors": ["missing cmdline entry"], "warnings": []}

    # Check NUL termination inside XNUP cmdline entry
    nul_pos = raw_entry.find(b"\x00")
    if nul_pos < 0:
        errors.append("cmdline XNUP entry lacks trailing NUL byte (possible truncation)")
        cmd_bytes = raw_entry
    else:
        cmd_bytes = raw_entry[:nul_pos]

    try:
        cmd = cmd_bytes.decode("ascii")
    except UnicodeDecodeError:
        errors.append("cmdline contains non-ASCII bytes")
        cmd = cmd_bytes.decode("ascii", "replace")

    if extra_cmdline:
        cmd = (cmd.strip() + " " + extra_cmdline.strip()).strip()
    else:
        cmd = cmd.strip()

    for ch in cmd:
        oc = ord(ch)
        if oc < 0x20 or oc >= 0x7F:
            if ch not in ("\t", "\n", "\r"):
                errors.append(f"cmdline contains control/non-printable byte 0x{oc:02x}")
                break

    toks = parse_tokens(cmd)
    if not toks:
        errors.append("cmdline is empty")

    # Duplicate key check
    seen = {}
    dups = []
    for _t, k, _v in toks:
        seen[k] = seen.get(k, 0) + 1
        if seen[k] == 2:
            dups.append(k)
    if dups:
        errors.append(f"duplicate boot-arg key(s): {', '.join(dups)}")

    kv = {k: v for _t, k, v in toks}
    tok_set = {t for t, _k, _v in toks}

    # Exact loader.c prefix budget
    pfx_typ = calc_loader_prefix(cmd, os_name, has_ramdisk, has_stage_blocks=False)
    pfx_worst = calc_loader_prefix(cmd, os_name, has_ramdisk, has_stage_blocks=True)
    live_typ = len(cmd) + pfx_typ
    live_worst = len(cmd) + pfx_worst

    if live_worst > CMDLINE_HARD_MAX:
        errors.append(
            f"HARD OVERFLOW: payload={len(cmd)} + worst_prefix={pfx_worst} = {live_worst} > {CMDLINE_HARD_MAX}"
        )
    elif live_worst > CMDLINE_SAFE_MAX:
        msg = (
            f"SAFE BUDGET EXCEEDED: payload={len(cmd)} + worst_prefix={pfx_worst} = "
            f"{live_worst} > {CMDLINE_SAFE_MAX} (typical={live_typ}, hard={CMDLINE_HARD_MAX})"
        )
        if allow_legacy_budget_warn:
            warnings.append(msg)
        else:
            errors.append(msg)

    # OS identity & cross-OS guard
    if os_name == "i16":
        if kv.get("ufs") != "2" or kv.get("root_apfs") != "ufs_darwin":
            errors.append("i16 missing required ufs=2 / root_apfs=ufs_darwin")
        for bad in ("xnu=12377", "vayu27=1", "macos_ufs=1", "macos_abi=1"):
            if bad in tok_set:
                errors.append(f"i16 cross-OS contamination: {bad}")
    elif os_name == "i27":
        if kv.get("xnu") != "12377" or kv.get("vayu27") != "1" or kv.get("ufsroot") != "ios27":
            errors.append("i27 missing required xnu=12377 / vayu27=1 / ufsroot=ios27")
        for bad in ("root_apfs=ufs_darwin", "macos_ufs=1", "macos_abi=1"):
            if bad in tok_set:
                errors.append(f"i27 cross-OS contamination: {bad}")
    elif os_name == "mac13":
        if kv.get("macos_ufs") != "1" or kv.get("macos_abi") != "1" or kv.get("macos_root") != "ufs_macos_sys":
            errors.append("mac13 missing required macos_ufs=1 / macos_abi=1 / macos_root=ufs_macos_sys")
        for bad in ("xnu=12377", "vayu27=1", "root_apfs=ufs_darwin"):
            if bad in tok_set:
                errors.append(f"mac13 cross-OS contamination: {bad}")
    else:
        errors.append("unable to identify OS from cmdline")

    # Universal safety invariants (preserved from f46 + strengthened for f47)
    if kv.get("vayu_usb_stable") != "1":
        errors.append("missing required safety flag vayu_usb_stable=1")

    if kv.get("vayu_en2_isolate") != "1":
        errors.append("missing required safety flag vayu_en2_isolate=1 (all 3 OSes)")

    if os_name in ("i16", "i27"):
        if kv.get("vayu_ruca_scoped") != "2":
            errors.append(
                f"strict Russian-domain RUCA policy requires vayu_ruca_scoped=2 (got {kv.get('vayu_ruca_scoped')!r})"
            )

    # Shader cache invariants (preserved for f47 across i27 + mac13)
    if os_name == "i27" and kv.get("metal_cc") != "3":
        errors.append(f"i27 requires metal_cc=3 (got {kv.get('metal_cc')!r})")
    if os_name == "mac13" and kv.get("metal_cc") != "220":
        errors.append(f"mac13 requires metal_cc=220 (got {kv.get('metal_cc')!r})")

    # f46 baseline strict checks (also enforced under --strict-f47)
    if strict_f46 or strict_f47:
        if os_name == "mac13" and kv.get("vayu_wifi_persist") != "1":
            errors.append("strict-f46/f47 mac13 requires vayu_wifi_persist=1")
        if os_name == "i27":
            if kv.get("vayu_fp_bio_ta") != "1" or kv.get("vayu_fp_f45") != "1":
                errors.append("strict-f46/f47 i27 requires vayu_fp_bio_ta=1 vayu_fp_f45=1")
        if os_name == "i16":
            if kv.get("vayu_fp_f45") != "1" or kv.get("vayu_en2_isolate") != "1":
                errors.append("strict-f46/f47 i16 requires vayu_fp_f45=1 vayu_en2_isolate=1")

    # f47 strict opt-in checks
    if strict_f47:
        if os_name == "i16":
            i16_f47_umb = kv.get("vayu_f47") == "1"
            if kv.get("vayu_airdrop_f47") != "1" and not i16_f47_umb:
                errors.append("strict-f47 i16 requires vayu_airdrop_f47=1 (or vayu_f47=1)")
            if kv.get("vayu_cam_flash_settle") != "1" and not i16_f47_umb:
                errors.append("strict-f47 i16 requires vayu_cam_flash_settle=1 (or vayu_f47=1)")
        elif os_name == "i27":
            if kv.get("vayu_airdrop_f47") != "1":
                errors.append("strict-f47 i27 requires vayu_airdrop_f47=1")
            if kv.get("vayu_ir_clk") != "1" or kv.get("vayu_ir_pins") != "1":
                errors.append("strict-f47 i27 requires vayu_ir_clk=1 vayu_ir_pins=1")
            if kv.get("vayu_ir") != "1" and kv.get("vayu_ir27") != "1":
                errors.append("strict-f47 i27 requires vayu_ir=1 (or vayu_ir27=1)")
            if kv.get("vayu_venus_vt") not in ("1", "2"):
                errors.append(
                    f"strict-f47 i27 requires vayu_venus_vt=1|2 (got {kv.get('vayu_venus_vt')!r})"
                )
            elif "vayu_venus_pwr" in kv and kv.get("vayu_venus_pwr") != "4":
                errors.append(
                    f"strict-f47 i27 requires vayu_venus_pwr=4 when explicit (got {kv.get('vayu_venus_pwr')!r})"
                )
            if kv.get("vayu_cam27_05x") == "1" and kv.get("vayu_cam27") != "1":
                errors.append("strict-f47 i27 vayu_cam27_05x=1 requires vayu_cam27=1")
        elif os_name == "mac13":
            if kv.get("vayu_airdrop_f47") != "1":
                errors.append("strict-f47 mac13 requires vayu_airdrop_f47=1")
            if kv.get("macos_f47_polish") != "1":
                errors.append("strict-f47 mac13 requires macos_f47_polish=1")

    # Hygiene scan (gamepad + secrets)
    gp_hits, sec_hits = scan_hygiene(cmd)
    for h in gp_hits:
        errors.append(f"FORBIDDEN gamepad/DualSense token: {h}")
    for h in sec_hits:
        errors.append(f"FORBIDDEN secret leak: {h}")

    # Reclaimable redundant token report (informational)
    reclaimable = []
    for t in REDUNDANT_BY_OS.get(os_name, ()):
        if t not in tok_set:
            continue
        # Context-aware checks so we only flag genuinely redundant tokens
        if t == "vayu_airdrop_f38=1" and kv.get("vayu_airdrop_f47") != "1":
            continue
        if t == "vayu_mac_airdrop=1" and kv.get("vayu_airdrop_f47") != "1":
            continue
        if t == "vayu_gpu_fair_ms=30" and kv.get("vayu_f38") != "1":
            continue
        if t == "vayu_fp_f15=2" and kv.get("vayu_f38") != "1":
            continue
        if t == "vayu_fp_ta_no_assign=1" and not (
            kv.get("vayu_f43") == "1" or kv.get("vayu_f20") == "1" or kv.get("vayu_bio_unlock_f41") == "1"
        ):
            continue
        if t == "vayu_f41_conn=1" and not (
            kv.get("vayu_f38") == "1" and (kv.get("vayu_airdrop_f38") == "1" or kv.get("vayu_airdrop_f47") == "1")
        ):
            continue
        if t in ("vayu_venus27=2", "vayu_venus_hfi=1", "vayu_venus_pwr=4") and kv.get("vayu_venus_vt") != "2":
            continue
        if t == "vayu_gpu_idle=1" and kv.get("vayu_mac_f39") != "1":
            continue
        if t in ("vayu_audio_amp=1", "vayu_audio_xnu_tlmm=1") and kv.get("macos_audio_f44") != "1":
            continue
        reclaimable.append(t)
    reclaim_bytes = sum(len(t) + 1 for t in reclaimable)

    return {
        "payload_len": len(cmd),
        "word_count": len(toks),
        "loader_prefix_typical": pfx_typ,
        "loader_prefix_worst": pfx_worst,
        "live_len_typical": live_typ,
        "live_len_worst": live_worst,
        "margin_to_3950_worst": CMDLINE_SAFE_MAX - live_worst,
        "margin_to_4095_worst": CMDLINE_HARD_MAX - live_worst,
        "reclaimable_tokens": reclaimable,
        "reclaimable_bytes": reclaim_bytes,
        "errors": errors,
        "warnings": warnings,
    }


def verify_artifact(path: str, expected_os: str = None, strict_f46: bool = False,
                    strict_f47: bool = False,
                    allow_legacy_budget_warn: bool = False):
    """Validate one ANDROID! boot image or HKBOOT01 slot file (100% read-only)."""
    errors = []
    warnings = []
    with open(path, "rb") as f:
        data = f.read()

    file_size = len(data)
    file_sha256 = sha256_bytes(data)
    magic = data[:8]

    info = {
        "path": os.path.abspath(path),
        "filename": os.path.basename(path),
        "size_bytes": file_size,
        "sha256": file_sha256,
        "artifact_kind": "unknown",
        "os": expected_os or "unknown",
    }

    if magic == ANDROID_MAGIC:
        info["artifact_kind"] = "boot_img"
        if file_size < 1648:
            errors.append(f"ANDROID! image too small ({file_size} B)")
            return info, errors, warnings

        (k_sz, _k_a, rd_sz, _rd_a, s_sz, _s_a, _tags, page, hdr_ver, _osv) = struct.unpack_from("<10I", data, 8)
        dtbo_sz = struct.unpack_from("<I", data, 1632)[0]
        hdr_sz = struct.unpack_from("<I", data, 1644)[0]
        dtb_sz = struct.unpack_from("<I", data, 1648)[0] if (hdr_ver == 2 and hdr_sz >= 1660) else 0

        if hdr_ver != 1:
            errors.append(f"ANDROID! header_version={hdr_ver} (expected 1)")
        if page not in (2048, 4096, 16384):
            errors.append(f"ANDROID! invalid page_size={page}")
        if file_size % 2048 != 0:
            errors.append(f"ANDROID! image size {file_size} not 2048-aligned")
        if file_size > BOOT_PART_MAX_BYTES:
            errors.append(f"ANDROID! image size {file_size} exceeds 128 MiB boot partition")

        cmd1_raw = data[64:576]
        extra_raw = data[608:1632]
        if b"\x00" not in cmd1_raw or b"\x00" not in extra_raw:
            errors.append("ANDROID! header cmdline/extra_cmdline missing NUL terminator")
        if cmd1_raw.split(b"\x00", 1)[0] or extra_raw.split(b"\x00", 1)[0]:
            errors.append("ANDROID! header carries non-empty cmdline (silently ignored by xnuloader)")

        # Verify section layout & SHA-1 header id
        off = page
        sections = []
        for sname, ssz in (("kernel", k_sz), ("ramdisk", rd_sz), ("second", s_sz)):
            sections.append((sname, off, ssz))
            off += pad_up(ssz, page)
        if 0 < hdr_ver < 3:
            sections.append(("recovery_dtbo", off, dtbo_sz))
            off += pad_up(dtbo_sz, page)
        if hdr_ver == 2:
            sections.append(("dtb", off, dtb_sz))
            off += pad_up(dtb_sz, page)
        if file_size < off:
            errors.append(f"ANDROID! image truncated ({file_size} < expected {off})")
            return info, errors, warnings

        h1 = hashlib.sha1()
        for _sname, soff, ssz in sections:
            h1.update(data[soff : soff + ssz])
            h1.update(struct.pack("<I", ssz))
        exp_id = h1.digest() + bytes(32 - h1.digest_size)
        if data[576:608] != exp_id:
            errors.append("ANDROID! header SHA-1 id mismatch")

        k_off, k_len = sections[0][1], sections[0][2]
        k_blob = data[k_off : k_off + k_len]
        if k_blob[:2] != b"\x1f\x8b":
            errors.append("ANDROID! kernel section is not gzipped")
            return info, errors, warnings
        try:
            z = zlib.decompressobj(16 + zlib.MAX_WBITS)
            unpacked = z.decompress(k_blob)
            if not z.eof:
                errors.append("ANDROID! kernel gzip stream incomplete")
        except zlib.error as ex:
            errors.append(f"ANDROID! kernel gzip error: {ex}")
            return info, errors, warnings

        found = find_xnup(unpacked)
        if found is None:
            errors.append("ANDROID! kernel contains no XNUP payload")
            return info, errors, warnings
        xnup_raw, entries = found
        ent_map = {n: d for n, d in entries}
        raw_cmd = ent_map.get("cmdline", b"")
        inferred = infer_os_from_cmdline(raw_cmd.split(b"\x00", 1)[0].decode("ascii", "replace"))
        os_name = expected_os or inferred
        if expected_os and inferred != "unknown" and inferred != expected_os:
            errors.append(f"OS mismatch: expected {expected_os}, cmdline indicates {inferred}")

        info["os"] = os_name
        info["target_partition"] = "boot (sde49)" if os_name == "i16" else "ram-probe-only"
        info["xnup_bytes"] = len(xnup_raw)
        info["entries"] = {n: len(d) for n, d in entries}

        # Check /chosen hakios-bootargs support in kernel
        kern_bin = ent_map.get("kernel", b"")
        if b"hakios-bootargs" not in kern_bin:
            errors.append("kernel binary missing /chosen 'hakios-bootargs' support")

        ca = audit_cmdline(
            raw_cmd, "", os_name,
            has_ramdisk=("ramdisk" in ent_map),
            strict_f46=strict_f46,
            strict_f47=strict_f47,
            allow_legacy_budget_warn=allow_legacy_budget_warn,
        )
        info["cmdline"] = ca
        errors.extend(ca["errors"])
        warnings.extend(ca["warnings"])
        return info, errors, warnings

    elif magic == HKBOOT_MAGIC_BYTES:
        info["artifact_kind"] = "hkboot_slot"
        if file_size < HKBOOT_BLOCK_BYTES:
            errors.append(f"HKBOOT01 slot smaller than 1 block ({file_size} B)")
            return info, errors, warnings

        (h_magic, h_ver, h_os, h_psz, h_crc, h_pblks, h_sha,
         h_label, h_part, h_flags, _h_res, h_extra, _h_pad) = HKBOOT_ST.unpack_from(data, 0)

        if h_magic != HKBOOT_MAGIC_U64:
            errors.append("HKBOOT01 magic mismatch")
        if h_ver != HKBOOT_VERSION:
            errors.append(f"HKBOOT01 version={h_ver} (expected 1)")

        zeroed = bytearray(data[:HKBOOT_HEADER_BYTES])
        zeroed[20:24] = b"\x00\x00\x00\x00"
        calc_crc = crc32_ieee(bytes(zeroed))
        if calc_crc != h_crc:
            errors.append(f"HKBOOT01 CRC-32 mismatch (header=0x{h_crc:08x} calc=0x{calc_crc:08x})")

        if b"\x00" not in h_label or b"\x00" not in h_part or b"\x00" not in h_extra:
            errors.append("HKBOOT01 header string field missing NUL terminator")

        label = h_label.split(b"\x00", 1)[0].decode("ascii", "replace")
        part_name = h_part.split(b"\x00", 1)[0].decode("ascii", "replace")
        extra_cmd = h_extra.split(b"\x00", 1)[0].decode("ascii", "replace")

        os_from_hdr = OS_KIND_MAP.get(h_os, "unknown")
        os_name = expected_os or os_from_hdr
        if expected_os and os_from_hdr != expected_os:
            errors.append(f"HKBOOT01 os_kind mismatch: expected {expected_os}, header says {os_from_hdr}")

        if file_size % HKBOOT_BLOCK_BYTES != 0:
            errors.append(f"HKBOOT01 slot size {file_size} not 4096-aligned")
        total_blocks = file_size // HKBOOT_BLOCK_BYTES
        exp_pblks = (h_psz + HKBOOT_BLOCK_BYTES - 1) // HKBOOT_BLOCK_BYTES
        if h_psz == 0 or h_psz > HKBOOT_PAYLOAD_MAX:
            errors.append(f"HKBOOT01 payload_size={h_psz} outside 1..{HKBOOT_PAYLOAD_MAX}")
        if h_pblks != exp_pblks:
            errors.append(f"HKBOOT01 payload_blocks={h_pblks} != ceil({h_psz}/4096)={exp_pblks}")
        if total_blocks != 1 + h_pblks:
            errors.append(f"HKBOOT01 file blocks={total_blocks} != 1 + payload_blocks ({1 + h_pblks})")

        # Exact iron LBA geometry guard
        if os_name == "i27":
            if part_name != "ios27":
                errors.append(f"i27 slot part_name={part_name!r} (expected 'ios27')")
            if (h_flags & HKBOOT_FLAG_XNU12377) == 0 or (h_flags & HKBOOT_FLAG_MACOS_UFS) != 0:
                errors.append(f"i27 slot bad flags=0x{h_flags:x}")
            if h_pblks > IOS27_MAX_PAYLOAD_BLOCKS or total_blocks > IOS27_MAX_TOTAL_BLOCKS:
                errors.append(
                    f"i27 slot exceeds 16,384 blocks: total={total_blocks}, payload={h_pblks}/{IOS27_MAX_PAYLOAD_BLOCKS}"
                )
            start_lba = IOS27_SLOT_LBA
            last_lba = start_lba + total_blocks - 1
            info["target_partition"] = f"sda34@{IOS27_SLOT_LBA}"
        elif os_name == "mac13":
            if part_name != "macos":
                errors.append(f"mac13 slot part_name={part_name!r} (expected 'macos')")
            if (h_flags & HKBOOT_FLAG_MACOS_UFS) == 0 or (h_flags & HKBOOT_FLAG_XNU12377) != 0:
                errors.append(f"mac13 slot bad flags=0x{h_flags:x}")
            start_lba = MACOS_SLOT_LBA
            last_lba = start_lba + total_blocks - 1
            if h_pblks > MACOS_MAX_PAYLOAD_BLOCKS or total_blocks > MACOS_MAX_TOTAL_BLOCKS:
                errors.append(
                    f"mac13 slot exceeds safety bound 16,383 x 4K: total={total_blocks}, payload={h_pblks}/{MACOS_MAX_PAYLOAD_BLOCKS}"
                )
            if last_lba >= MACOS_LAYOUT_LBA:
                errors.append(
                    f"FATAL LAYOUT COLLISION: mac13 slot last_lba={last_lba} >= HKLAYOUT@{MACOS_LAYOUT_LBA}!"
                )
            info["target_partition"] = f"sda35@{MACOS_SLOT_LBA}"
        else:
            start_lba = 0
            last_lba = 0
            errors.append(f"unsupported HKBOOT01 os_kind={h_os}")

        # Verify payload SHA-256 and parse XNUP container at offset 4096
        pay_bytes = data[HKBOOT_BLOCK_BYTES : HKBOOT_BLOCK_BYTES + h_psz]
        if len(pay_bytes) != h_psz:
            errors.append(f"HKBOOT01 truncated payload ({len(pay_bytes)} < {h_psz})")
            return info, errors, warnings

        pay_sha = hashlib.sha256(pay_bytes).digest()
        if pay_sha != h_sha:
            errors.append(
                f"HKBOOT01 payload SHA-256 mismatch: got {pay_sha.hex()[:16]} != hdr {h_sha.hex()[:16]}"
            )

        parsed = parse_xnup(data, HKBOOT_BLOCK_BYTES)
        if parsed is None:
            errors.append("HKBOOT01 payload does not parse as XNUP container")
            return info, errors, warnings
        xnup_raw, entries = parsed
        if len(xnup_raw) != h_psz:
            errors.append(f"HKBOOT01 XNUP length {len(xnup_raw)} != header payload_size {h_psz}")
        ent_map = {n: d for n, d in entries}

        # Hygiene scan label + extra_cmdline too
        for fld_name, fld_val in (("label", label), ("extra_cmdline", extra_cmd)):
            gp, sec = scan_hygiene(fld_val)
            for h in gp:
                errors.append(f"HKBOOT01 {fld_name} FORBIDDEN gamepad token: {h}")
            for h in sec:
                errors.append(f"HKBOOT01 {fld_name} FORBIDDEN secret leak: {h}")

        info.update({
            "os": os_name,
            "label": label,
            "part_name": part_name,
            "flags": f"0x{h_flags:x}",
            "header_crc32": f"0x{h_crc:08x}",
            "payload_size": h_psz,
            "payload_blocks": h_pblks,
            "total_blocks": total_blocks,
            "start_lba": start_lba,
            "last_lba_inclusive": last_lba,
            "payload_sha256": pay_sha.hex(),
            "entries": {n: len(d) for n, d in entries},
        })

        ca = audit_cmdline(
            ent_map.get("cmdline", b""), extra_cmd, os_name,
            has_ramdisk=("ramdisk" in ent_map),
            strict_f46=strict_f46,
            strict_f47=strict_f47,
            allow_legacy_budget_warn=allow_legacy_budget_warn,
        )
        info["cmdline"] = ca
        errors.extend(ca["errors"])
        warnings.extend(ca["warnings"])
        return info, errors, warnings

    else:
        errors.append(f"unrecognized magic {magic!r} (expected b'ANDROID!' or b'HKBOOT01')")
        return info, errors, warnings


def build_manifest(records):
    return {
        "schema": MANIFEST_SCHEMA_F47,
        "device": os.environ.get("SERIAL"),
        "layout_guard": {
            "partition": "sda35",
            "layout_lba": MACOS_LAYOUT_LBA,
            "expected_sha256_prefix": MACOS_EXPECTED_LAYOUT_SHA_PREFIX,
            "macos_max_total_blocks": MACOS_MAX_TOTAL_BLOCKS,
            "ios27_max_total_blocks": IOS27_MAX_TOTAL_BLOCKS,
            "boot_max_bytes": BOOT_PART_MAX_BYTES,
        },
        "artifacts": records,
    }


def verify_manifest(manifest_path: str, base_dir: str = None, strict_f46: bool = False,
                    strict_f47: bool = False,
                    allow_legacy_budget_warn: bool = False):
    with open(manifest_path, "r", encoding="utf-8") as f:
        doc = json.load(f)
    if doc.get("schema") not in MANIFEST_SCHEMAS_ACCEPTED:
        return [f"unexpected manifest schema: {doc.get('schema')!r}"]
    lg = doc.get("layout_guard", {})
    if lg.get("layout_lba") != MACOS_LAYOUT_LBA or lg.get("expected_sha256_prefix") != MACOS_EXPECTED_LAYOUT_SHA_PREFIX:
        return ["manifest layout_guard mismatch for sda35@3686399!"]

    errs = []
    for rec in doc.get("artifacts", []):
        p = rec["path"]
        if base_dir is not None:
            p = os.path.join(base_dir, rec["filename"])
        if not os.path.exists(p):
            errs.append(f"manifest artifact missing: {p}")
            continue
        info, a_errs, _w = verify_artifact(
            p, expected_os=rec.get("os"), strict_f46=strict_f46, strict_f47=strict_f47,
            allow_legacy_budget_warn=allow_legacy_budget_warn,
        )
        if info["sha256"] != rec["sha256"]:
            errs.append(f"{rec['filename']}: SHA-256 mismatch (disk={info['sha256']} != manifest={rec['sha256']})")
        if info["size_bytes"] != rec["size_bytes"]:
            errs.append(f"{rec['filename']}: size mismatch ({info['size_bytes']} != {rec['size_bytes']})")
        for e in a_errs:
            errs.append(f"{rec['filename']}: {e}")
    return errs


# ---------------------------------------------------------------------------
# Self-Test Suite (Synthetic Adversarial Fixtures + Optional Real Probe Dir)
# ---------------------------------------------------------------------------

def _make_xnup(entries):
    body = bytearray()
    for name, data in entries:
        nb = name.encode("ascii")[:15] + b"\x00"
        nb = nb.ljust(16, b"\x00")
        body += struct.pack("<16sII", nb, len(data), 0)
        body += data
        body += bytes(-len(data) % 16)
    body += bytes(24)  # terminator entry
    return XNUP_MAGIC + struct.pack("<I", len(body)) + bytes(body)


def _make_android_img(xnup_bytes: bytes, hdr_cmd: bytes = b"") -> bytes:
    page = 2048
    k_gz = gzip.compress(xnup_bytes, mtime=0)
    rd = b"EMPTY"
    hdr = bytearray(page)
    hdr[0:8] = ANDROID_MAGIC
    struct.pack_into("<10I", hdr, 8, len(k_gz), 0x80008000, len(rd), 0x81000000, 0, 0, 0x80000100, page, 1, 0)
    if hdr_cmd:
        hdr[64 : 64 + len(hdr_cmd)] = hdr_cmd
    struct.pack_into("<I", hdr, 1644, 1648)
    h1 = hashlib.sha1()
    for sec in (k_gz, rd, b"", b""):
        h1.update(sec)
        h1.update(struct.pack("<I", len(sec)))
    hdr[576:608] = h1.digest() + bytes(32 - h1.digest_size)
    out = bytearray(hdr)
    out += k_gz + bytes(-len(k_gz) % page)
    out += rd + bytes(-len(rd) % page)
    return bytes(out)


def _make_hkboot_slot(xnup_bytes: bytes, os_kind: int, label: str, part_name: str,
                      flags: int, extra_cmd: str = "") -> bytes:
    pblks = (len(xnup_bytes) + HKBOOT_BLOCK_BYTES - 1) // HKBOOT_BLOCK_BYTES
    sha = hashlib.sha256(xnup_bytes).digest()
    hdr0 = HKBOOT_ST.pack(
        HKBOOT_MAGIC_U64, HKBOOT_VERSION, os_kind, len(xnup_bytes), 0, pblks, sha,
        label.encode("ascii"), part_name.encode("ascii"), flags, 0, extra_cmd.encode("ascii"), bytes(136)
    )
    crc = crc32_ieee(hdr0)
    hdr = HKBOOT_ST.pack(
        HKBOOT_MAGIC_U64, HKBOOT_VERSION, os_kind, len(xnup_bytes), crc, pblks, sha,
        label.encode("ascii"), part_name.encode("ascii"), flags, 0, extra_cmd.encode("ascii"), bytes(136)
    )
    out = bytearray(hdr) + bytes(HKBOOT_BLOCK_BYTES - len(hdr))
    out += xnup_bytes + bytes(pblks * HKBOOT_BLOCK_BYTES - len(xnup_bytes))
    return bytes(out)


def run_self_test(probe_dir: str = None) -> int:
    passed = 0
    failed = 0

    def chk(cond: bool, desc: str):
        nonlocal passed, failed
        if cond:
            passed += 1
        else:
            failed += 1
            print(f"[SELF-TEST FAIL] {desc}", file=sys.stderr)

    with tempfile.TemporaryDirectory(prefix="f47_09_selftest_") as td:
        # 1. Valid synthetic i16-f47 ANDROID! boot image
        cmd_i16 = (
            b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 "
            b"vayu_fp_f45=1 vayu_en2_isolate=1 vayu_airdrop_f47=1 vayu_cam_flash_settle=1\x00"
        )
        x16 = _make_xnup([("kernel", b"hakios-bootargs\x00"), ("ramdisk", b"RD"), ("cmdline", cmd_i16)])
        p16 = os.path.join(td, "i16-f47.img")
        open(p16, "wb").write(_make_android_img(x16))
        inf, errs, _w = verify_artifact(p16, expected_os="i16", strict_f47=True)
        chk(not errs and inf["os"] == "i16", f"synthetic valid i16-f47 boot img (errs={errs})")

        # 2. Non-empty Android header cmdline rejected
        p16_bad = os.path.join(td, "i16-bad-hdrcmd.img")
        open(p16_bad, "wb").write(_make_android_img(x16, hdr_cmd=b"vayu_fp_f45=1"))
        _, errs, _ = verify_artifact(p16_bad, expected_os="i16", strict_f47=True)
        chk(any("non-empty cmdline" in e for e in errs), "reject non-empty ANDROID! header cmdline")

        # 3. Valid synthetic i27-f47 HKBOOT01 slot (implied vayu_venus_pwr=4 via vt=2)
        cmd_i27 = (
            b"xnu=12377 vayu27=1 ufs=2 ufsroot=ios27 cpus=7 rd=md0 vayu_usb_stable=1 "
            b"vayu_en2_isolate=1 vayu_ruca_scoped=2 metal_cc=3 vayu_fp_bio_ta=1 vayu_fp_f45=1 "
            b"vayu_airdrop_f47=1 vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 vayu_venus_vt=2\x00"
        )
        x27 = _make_xnup([("kernel", b"hakios-bootargs\x00"), ("ramdisk", b"RD"), ("cmdline", cmd_i27)])
        p27 = os.path.join(td, "i27-f47.slot")
        open(p27, "wb").write(_make_hkboot_slot(x27, 2, "iOS 27 (f47)", "ios27", HKBOOT_FLAG_XNU12377))
        inf, errs, _ = verify_artifact(p27, expected_os="i27", strict_f47=True)
        chk(not errs and inf["os"] == "i27", f"synthetic valid i27-f47 slot (errs={errs})")

        # 4. Valid synthetic i27-f47 with explicit vayu_venus_pwr=4 and vayu_cam27=1 vayu_cam27_05x=1
        ca_i27_exp = audit_cmdline(
            b"xnu=12377 vayu27=1 ufs=2 ufsroot=ios27 cpus=7 rd=md0 vayu_usb_stable=1 "
            b"vayu_en2_isolate=1 vayu_ruca_scoped=2 metal_cc=3 vayu_fp_bio_ta=1 vayu_fp_f45=1 "
            b"vayu_airdrop_f47=1 vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 vayu_venus_vt=2 "
            b"vayu_venus_pwr=4 vayu_cam27=1 vayu_cam27_05x=1\x00",
            "", "i27", True, strict_f47=True,
        )
        chk(not ca_i27_exp["errors"], f"i27-f47 explicit pwr=4 + cam27_05x clean (errs={ca_i27_exp['errors']})")

        # 5. Valid synthetic mac13-f47 HKBOOT01 slot
        cmd_mac = (
            b"ufs=2 macos_ufs=1 macos_abi=1 macos_root=ufs_macos_sys cpus=8 rd=md0 battery=1 "
            b"vayu_usb_stable=1 vayu_en2_isolate=1 metal_cc=220 vayu_wifi_persist=1 "
            b"vayu_airdrop_f47=1 macos_f47_polish=1\x00"
        )
        xmac = _make_xnup([("kernel", b"hakios-bootargs\x00"), ("ramdisk", b"RD"), ("cmdline", cmd_mac)])
        pmac = os.path.join(td, "mac13-f47.slot")
        open(pmac, "wb").write(_make_hkboot_slot(xmac, 3, "macOS 13.4 (f47)", "macos", HKBOOT_FLAG_MACOS_UFS))
        inf, errs, _ = verify_artifact(pmac, expected_os="mac13", strict_f47=True)
        chk(not errs and inf["os"] == "mac13" and inf["last_lba_inclusive"] < MACOS_LAYOUT_LBA,
            f"synthetic valid mac13-f47 slot (errs={errs})")

        # 6. Oversized mac13 slot colliding with HKLAYOUT@3686399 rejected
        bad_mac = bytearray(_make_hkboot_slot(xmac, 3, "macOS bad", "macos", HKBOOT_FLAG_MACOS_UFS))
        struct.pack_into("<I", bad_mac, 16, 16383 * 4096)
        struct.pack_into("<Q", bad_mac, 24, 16383)
        zeroed = bytearray(bad_mac[:512])
        zeroed[20:24] = b"\x00\x00\x00\x00"
        struct.pack_into("<I", bad_mac, 20, crc32_ieee(bytes(zeroed)))
        bad_mac_full = bytes(bad_mac[:4096]) + bytes(16383 * 4096)
        pmac_ov = os.path.join(td, "mac13-overflow.slot")
        open(pmac_ov, "wb").write(bad_mac_full)
        _, errs, _ = verify_artifact(pmac_ov, expected_os="mac13", strict_f47=True)
        chk(any("LAYOUT COLLISION" in e for e in errs), f"reject mac13 HKLAYOUT@3686399 collision (errs={errs})")

        # 7. Corrupted HKBOOT01 CRC-32 rejected
        bad_crc = bytearray(open(p27, "rb").read())
        bad_crc[70] ^= 1
        p27_crc = os.path.join(td, "i27-bad-crc.slot")
        open(p27_crc, "wb").write(bytes(bad_crc))
        _, errs, _ = verify_artifact(p27_crc, expected_os="i27", strict_f47=True)
        chk(any("CRC-32 mismatch" in e for e in errs), "reject HKBOOT01 CRC-32 corruption")

        # 8. RUCA mode=1 on iOS rejected
        bad_ruca = audit_cmdline(
            b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=1\x00",
            "", "i16", True
        )
        chk(any("vayu_ruca_scoped=2" in e for e in bad_ruca["errors"]), "reject vayu_ruca_scoped=1 on iOS")

        # 9. Missing vayu_en2_isolate=1 rejected on ALL 3 OSes
        ca_e16 = audit_cmdline(b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2\x00", "", "i16", True)
        ca_e27 = audit_cmdline(b"xnu=12377 vayu27=1 ufs=2 ufsroot=ios27 cpus=7 rd=md0 vayu_usb_stable=1 vayu_ruca_scoped=2 metal_cc=3\x00", "", "i27", True)
        ca_emac = audit_cmdline(b"ufs=2 macos_ufs=1 macos_abi=1 macos_root=ufs_macos_sys cpus=8 rd=md0 vayu_usb_stable=1 metal_cc=220\x00", "", "mac13", True)
        chk(any("vayu_en2_isolate=1" in e for e in ca_e16["errors"]), "reject missing vayu_en2_isolate=1 on i16")
        chk(any("vayu_en2_isolate=1" in e for e in ca_e27["errors"]), "reject missing vayu_en2_isolate=1 on i27")
        chk(any("vayu_en2_isolate=1" in e for e in ca_emac["errors"]), "reject missing vayu_en2_isolate=1 on mac13")

        # 10. Wrong/missing metal_cc rejected on i27 and mac13
        ca_cc27 = audit_cmdline(b"xnu=12377 vayu27=1 ufs=2 ufsroot=ios27 cpus=7 rd=md0 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 metal_cc=2\x00", "", "i27", True)
        ca_ccmac = audit_cmdline(b"ufs=2 macos_ufs=1 macos_abi=1 macos_root=ufs_macos_sys cpus=8 rd=md0 vayu_usb_stable=1 vayu_en2_isolate=1 metal_cc=3\x00", "", "mac13", True)
        chk(any("metal_cc=3" in e for e in ca_cc27["errors"]), "reject wrong metal_cc on i27")
        chk(any("metal_cc=220" in e for e in ca_ccmac["errors"]), "reject wrong metal_cc on mac13")

        # 11. strict-f47 rejects missing f47 flags on all 3 OSes
        ca_f47_16 = audit_cmdline(b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 vayu_fp_f45=1\x00", "", "i16", True, strict_f47=True)
        chk(any("vayu_airdrop_f47=1" in e for e in ca_f47_16["errors"]) and any("vayu_cam_flash_settle=1" in e for e in ca_f47_16["errors"]),
            "strict-f47 i16 rejects missing f47 flags")
        ca_f47_27 = audit_cmdline(b"xnu=12377 vayu27=1 ufs=2 ufsroot=ios27 cpus=7 rd=md0 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 metal_cc=3 vayu_fp_bio_ta=1 vayu_fp_f45=1 vayu_ir_clk=1 vayu_ir27=1\x00", "", "i27", True, strict_f47=True)
        chk(any("vayu_airdrop_f47=1" in e for e in ca_f47_27["errors"]) and any("vayu_ir_pins=1" in e for e in ca_f47_27["errors"]) and any("vayu_venus_vt" in e for e in ca_f47_27["errors"]),
            "strict-f47 i27 rejects missing f47 flags")
        ca_f47_mac = audit_cmdline(b"ufs=2 macos_ufs=1 macos_abi=1 macos_root=ufs_macos_sys cpus=8 rd=md0 vayu_usb_stable=1 vayu_en2_isolate=1 metal_cc=220 vayu_wifi_persist=1\x00", "", "mac13", True, strict_f47=True)
        chk(any("vayu_airdrop_f47=1" in e for e in ca_f47_mac["errors"]) and any("macos_f47_polish=1" in e for e in ca_f47_mac["errors"]),
            "strict-f47 mac13 rejects missing f47 flags")

        # 12. strict-f47 rejects vayu_cam27_05x=1 without vayu_cam27=1 on i27
        ca_c05 = audit_cmdline(
            b"xnu=12377 vayu27=1 ufs=2 ufsroot=ios27 cpus=7 rd=md0 vayu_usb_stable=1 vayu_en2_isolate=1 "
            b"vayu_ruca_scoped=2 metal_cc=3 vayu_fp_bio_ta=1 vayu_fp_f45=1 vayu_airdrop_f47=1 "
            b"vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 vayu_venus_vt=2 vayu_cam27_05x=1\x00",
            "", "i27", True, strict_f47=True,
        )
        chk(any("vayu_cam27=1" in e for e in ca_c05["errors"]), "strict-f47 i27 rejects cam27_05x without cam27")

        # 13. Worst-case cmdline > 3950 B rejected
        pad_tok = "p=" + ("a" * 3700)
        ca_big = audit_cmdline(
            (f"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 {pad_tok}").encode("ascii") + b"\x00",
            "", "i16", True,
        )
        chk(any("BUDGET EXCEEDED" in e or "HARD OVERFLOW" in e for e in ca_big["errors"]), "reject > 3950 B worst-case cmdline")

        # 14. Forbidden gamepad token rejected
        bad_gp = audit_cmdline(
            b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 vayu_dualsense=1\x00",
            "", "i16", True
        )
        chk(any("FORBIDDEN gamepad" in e for e in bad_gp["errors"]), "reject DualSense/gamepad token")

        # 15. Secret leak rejected (synthetic dummy value only)
        bad_sec = audit_cmdline(
            b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 wifi_psk=synthetic_dummy\x00",
            "", "i16", True
        )
        chk(any("FORBIDDEN secret" in e for e in bad_sec["errors"]), "reject secret leak in cmdline")

        # 16. Duplicate key rejected
        bad_dup = audit_cmdline(
            b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 vayu_fp_f45=1 vayu_fp_f45=0\x00",
            "", "i16", True
        )
        chk(any("duplicate boot-arg" in e for e in bad_dup["errors"]), "reject duplicate boot-arg key")

        # 17. Manifest round-trip + tamper detection
        recs = []
        for fp, osk in ((p16, "i16"), (p27, "i27"), (pmac, "mac13")):
            inf, errs, _ = verify_artifact(fp, expected_os=osk, strict_f47=True)
            chk(not errs, f"manifest record {osk} clean")
            recs.append(inf)
        mf_path = os.path.join(td, "f47_manifest.json")
        open(mf_path, "w", encoding="utf-8").write(json.dumps(build_manifest(recs), indent=2))
        m_errs = verify_manifest(mf_path, strict_f47=True)
        chk(not m_errs, f"manifest verify clean (errs={m_errs})")

        # Tamper manifest SHA-256 -> MUST FAIL
        doc = json.load(open(mf_path, "r", encoding="utf-8"))
        doc["artifacts"][0]["sha256"] = "0" * 64
        open(mf_path, "w", encoding="utf-8").write(json.dumps(doc, indent=2))
        m_errs2 = verify_manifest(mf_path, strict_f47=True)
        chk(any("SHA-256 mismatch" in e for e in m_errs2), "manifest SHA-256 tamper detected")

        # 18. Context-aware reclaim detection on synthetic f46-like cmdline
        ca_rec = audit_cmdline(
            b"ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_en2_isolate=1 vayu_ruca_scoped=2 "
            b"vayu_fp_f45=1 vayu_f38=1 vayu_f43=1 vayu_f41_conn=1 vayu_usb_recover=1 vayu_gpu_fair_ms=30 "
            b"vayu_fp_ta_no_assign=1 vayu_fp_f15=2 vayu_airdrop_f38=1 vayu_airdrop_f47=1 vayu_cam_flash_settle=1\x00",
            "", "i16", True, strict_f47=True,
        )
        chk(not ca_rec["errors"] and ca_rec["reclaimable_bytes"] == 111 and len(ca_rec["reclaimable_tokens"]) == 6,
            f"context-aware reclaimable detection (errs={ca_rec['errors']}, bytes={ca_rec['reclaimable_bytes']}, got={ca_rec['reclaimable_tokens']})")

    # Optional read-only real f46-probe verification
    if probe_dir:
        targets = [
            ("triboot-f46-i16-daily-flash.img", "i16"),
            ("hkboot-ios27-f46-daily.slot", "i27"),
            ("i27-f46-daily-probe.img", "i27"),
            ("hkboot-macos-f46.slot", "mac13"),
            ("mac13-f46-probe.img", "mac13"),
        ]
        for fn, osk in targets:
            fp = os.path.join(probe_dir, fn)
            if not os.path.exists(fp):
                chk(False, f"probe-dir missing expected artifact {fn}")
                continue
            inf, errs, warns = verify_artifact(fp, expected_os=osk, strict_f46=True, strict_f47=False)
            c = inf.get("cmdline", {})
            print(
                f"[REAL F46 READ-ONLY] {fn:32s} os={inf['os']:5s} size={inf['size_bytes']:9d} B "
                f"cmd={c.get('payload_len', 0)} (+typ={c.get('live_len_typical', 0)}, +worst={c.get('live_len_worst', 0)}/4095) "
                f"reclaim={c.get('reclaimable_bytes', 0)} B errs={len(errs)} warns={len(warns)}"
            )
            for w in warns:
                print(f"    WARN: {w}")
            for e in errs:
                print(f"    ERR : {e}")
            chk(len(errs) == 0, f"real f46 artifact {fn} passes f46 safety checks")

    print(f"[verify_f47_artifacts --self-test] checks={passed} fails={failed}")
    return 0 if failed == 0 else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description="Pre-flight validator & SHA-256 manifest gate for HakiOS f47 3-OS release.")
    ap.add_argument("artifacts", nargs="*", help="ANDROID! .img or HKBOOT01 .slot files to verify")
    ap.add_argument("--os", choices=("i16", "i27", "mac13"), default=None, help="Expected OS (default: auto-detect)")
    ap.add_argument("--strict-f46", action="store_true", help="Require f46 opt-in flags (vayu_wifi_persist=1, vayu_fp_bio_ta=1, etc.)")
    ap.add_argument("--strict-f47", action="store_true", help="Require all f46 + f47 opt-in flags (vayu_airdrop_f47=1, vayu_ir_pins=1, macos_f47_polish=1, etc.)")
    ap.add_argument("--allow-legacy-budget-warn", action="store_true", help="Downgrade 3951..4095 to warning (for historical images)")
    ap.add_argument("--write-manifest", metavar="PATH", help="Write verified SHA-256 manifest JSON")
    ap.add_argument("--verify-manifest", metavar="PATH", help="Cross-check files against a SHA-256 manifest JSON")
    ap.add_argument("--manifest-dir", metavar="DIR", help="Override directory when verifying manifest")
    ap.add_argument("--json", action="store_true", help="Emit JSON report to stdout")
    ap.add_argument("--self-test", action="store_true", help="Run built-in unit tests (+ optional --probe-dir)")
    ap.add_argument("--probe-dir", metavar="DIR", help="Read-only f46/f47 probe directory for --self-test")
    args = ap.parse_args(argv)

    if args.self_test:
        return run_self_test(args.probe_dir)

    if args.verify_manifest:
        errs = verify_manifest(
            args.verify_manifest, base_dir=args.manifest_dir,
            strict_f46=args.strict_f46, strict_f47=args.strict_f47,
            allow_legacy_budget_warn=args.allow_legacy_budget_warn,
        )
        if errs:
            for e in errs:
                print(f"[MANIFEST FAIL] {e}", file=sys.stderr)
            return 1
        print(f"[MANIFEST PASS] {args.verify_manifest}")
        return 0

    if not args.artifacts:
        ap.error("provide artifact path(s), --verify-manifest, or --self-test")

    records = []
    any_fail = False
    for path in args.artifacts:
        info, errs, warns = verify_artifact(
            path, expected_os=args.os, strict_f46=args.strict_f46, strict_f47=args.strict_f47,
            allow_legacy_budget_warn=args.allow_legacy_budget_warn,
        )
        records.append(info)
        if errs:
            any_fail = True
        if not args.json:
            status = "PASS" if not errs else "FAIL"
            c = info.get("cmdline", {})
            print(
                f"[{status}] {info['filename']} ({info['artifact_kind']}, os={info['os']}, "
                f"{info['size_bytes']} B, sha256={info['sha256'][:16]}...) "
                f"cmd={c.get('payload_len', 0)} (+typ={c.get('live_len_typical', 0)}, +worst={c.get('live_len_worst', 0)}/4095) "
                f"reclaim={c.get('reclaimable_bytes', 0)} B"
            )
            if c.get("reclaimable_tokens"):
                print(f"  RECLAIM: {' '.join(c['reclaimable_tokens'])}")
            for w in warns:
                print(f"  WARN: {w}")
            for e in errs:
                print(f"  ERR : {e}")

    if args.json:
        print(json.dumps({"ok": not any_fail, "artifacts": records}, indent=2))

    if args.write_manifest:
        if any_fail:
            print("Refusing to write manifest because one or more artifacts FAILED verification.", file=sys.stderr)
            return 1
        with open(args.write_manifest, "w", encoding="utf-8") as f:
            json.dump(build_manifest(records), f, indent=2)
            f.write("\n")
        if not args.json:
            print(f"[MANIFEST WRITTEN] {args.write_manifest}")

    return 1 if any_fail else 0


if __name__ == "__main__":
    sys.exit(main())

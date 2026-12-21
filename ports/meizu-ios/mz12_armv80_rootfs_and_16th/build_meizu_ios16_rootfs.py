#!/usr/bin/env python3
"""build_meizu_ios16_rootfs.py — ARMv8.0-A Mach-O instruction safety auditor
and reproducible Meizu iOS 16.5 root.apfs / XNUP budget builder.

Strictly refuses to pack any Mach-O binary containing unguarded ARMv8.1+/v8.2+/
v8.3+/v8.4+/v8.5+ instructions that would SIGILL on ARMv8.0-A Cortex-A53/A72
(Meizu PRO 7 / MX6).  Architectural NOPs in HINT space (XPACLRI, PACIASP/AUTIBSP,
BTI) are reported as SAFE_HINT (and optionally rejected with --strict-hints).

Pure Python 3 stdlib; invokes external mkapfs.py only when --pack is supplied.
"""
from __future__ import annotations

import argparse
import dataclasses
import gzip
import json
import os
import plistlib
import shutil
import struct
import subprocess
import sys
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Tuple

# Mach-O constants
MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGIC = 0xCAFEBABE
FAT_CIGAM = 0xBEBAFECA
FAT_MAGIC_64 = 0xCAFEBABF
FAT_CIGAM_64 = 0xBFBAFECA
CPU_TYPE_ARM64 = 0x0100000C
LC_SEGMENT_64 = 0x19
S_ATTR_PURE_INSTRUCTIONS = 0x80000000
S_ATTR_SOME_INSTRUCTIONS = 0x00000400

MIB = 1024 * 1024

# Safe architectural HINT encodings (execute as NOP on ARMv8.0-A A53/A72)
PAC_HINT_NOPS = {
    0xD50320FF: "XPACLRI",
    0xD503231F: "PACIAZ",
    0xD503233F: "PACIASP",
    0xD503235F: "PACIBZ",
    0xD503237F: "PACIBSP",
    0xD503239F: "AUTIAZ",
    0xD50323BF: "AUTIASP",
    0xD50323DF: "AUTIBZ",
    0xD50323FF: "AUTIBSP",
}


@dataclasses.dataclass(frozen=True)
class TargetProfile:
    name: str
    soc: str
    isa: str
    cpu_topology: str
    ram_mb: int
    width: int
    height: int
    max_boot_bytes: int
    stock_boot_used_bytes: int
    default_osmesa_ext: bool
    extra_bootargs: Tuple[str, ...]
    notes: str


TARGETS: Dict[str, TargetProfile] = {
    "pro7s": TargetProfile(
        name="pro7s",
        soc="MT6757CD (Helio P25)",
        isa="ARMv8.0-A",
        cpu_topology="4xA53+4xA53",
        ram_mb=4096,
        width=1080,
        height=1920,
        max_boot_bytes=32 * MIB,
        stock_boot_used_bytes=10_532_864,  # measured from pro7s stock boot.img
        default_osmesa_ext=True,
        extra_bootargs=("cpus=8", "vtimer_intid=27"),
        notes="PRO 7 Std unlocked; 32 MiB boot.img partition; stock kernel+ramdisk=10.04 MiB.",
    ),
    "pro7p": TargetProfile(
        name="pro7p",
        soc="MT6799 (Helio X30)",
        isa="ARMv8.0-A",
        cpu_topology="2xA73+4xA53+4xA35",
        ram_mb=4096,
        width=1440,
        height=2560,
        max_boot_bytes=32 * MIB,
        stock_boot_used_bytes=10_532_864,  # conservative estimate until live GPT dump
        default_osmesa_ext=True,
        extra_bootargs=("cpus=10", "vtimer_intid=27"),
        notes="PRO 7 Plus; verify live GPT boot partition size before flashing.",
    ),
    "mx6": TargetProfile(
        name="mx6",
        soc="MT6797 (Helio X20)",
        isa="ARMv8.0-A",
        cpu_topology="2xA72+4xA53+4xA53",
        ram_mb=4096,
        width=1080,
        height=1920,
        max_boot_bytes=32 * MIB,
        stock_boot_used_bytes=10_414_080,  # measured from boot-m95-los16.img (9.93 MiB)
        default_osmesa_ext=True,
        extra_bootargs=("cpus=10", "vtimer_intid=27"),
        notes="MX6 m95; Kaeru LK; Lineage 16 boot.img=9.93 MiB; verify live GPT cap.",
    ),
    "m1882": TargetProfile(
        name="m1882",
        soc="SDM845 (Snapdragon 845)",
        isa="ARMv8.2-A (no HW PAC)",
        cpu_topology="4xA75+4xA55",
        ram_mb=6144,
        width=1080,
        height=2160,
        max_boot_bytes=64 * MIB,
        stock_boot_used_bytes=0,  # UEFI/edk2-sdm845 boot path (no stock Image packed)
        default_osmesa_ext=False,
        extra_bootargs=("cpus=8", "bootcpu=7", "soc_vtimer=19"),
        notes="Meizu 16th; gated on bootloader unlock; edk2-sdm845 --device m1882.",
    ),
}


@dataclasses.dataclass(frozen=True)
class InsnHit:
    section: str
    va: int
    file_off: int
    word: int
    category: str
    severity: str  # "TRAP" or "SAFE_HINT"
    detail: str


@dataclasses.dataclass
class BinaryAudit:
    path: str
    file_size: int
    exec_bytes: int
    arch: str
    traps: List[InsnHit] = dataclasses.field(default_factory=list)
    hints: List[InsnHit] = dataclasses.field(default_factory=list)

    @property
    def ok(self) -> bool:
        return len(self.traps) == 0


def classify_arm64_insn(insn: int) -> Optional[Tuple[str, str, str]]:
    """Classify a single 32-bit AArch64 instruction for ARMv8.0-A safety.

    Returns (category, severity, detail) or None if standard ARMv8.0-A.
    All trapping masks are verified against ARM DDI 0487 and avoid overlap
    with ARMv8.0 baseline NEON (e.g. BIC/CMGT).
    """
    # --- FEAT_LSE (ARMv8.1-A): TRAPPING on ARMv8.0-A ---
    # CAS / CASA / CASAL / CASL (8/16/32/64-bit)
    # Encoding: size[31:30] 001000 1 L[22] 1 Rs[20:16] o0[15] 11111 Rn[9:5] Rt[4:0]
    if (insn & 0x3FA07C00) == 0x08A07C00:
        return ("FEAT_LSE", "TRAP", "CAS*")
    # CASP / CASPA / CASPAL / CASPL (32/64-bit pair)
    # Encoding: 0 sz[30] 001000 0 L[22] 1 Rs[20:16] o0[15] 11111 Rn[9:5] Rt[4:0]
    if (insn & 0xBFA07C00) == 0x08207C00:
        return ("FEAT_LSE", "TRAP", "CASP*")
    # Atomic memory operations: LDADD/LDCLR/LDEOR/LDSET/LDSMAX/LDSMIN/LDUMAX/
    # LDUMIN, ST* aliases (Rt=XZR), and SWP*
    # Encoding: size[31:30] 111000 A[23] R[22] 1 Rs[20:16] o3[15] opc[14:12] 00 Rn[9:5] Rt[4:0]
    if (insn & 0x3F200C00) == 0x38200000:
        o3_opc = (insn >> 12) & 0xF
        if o3_opc == 0x8:
            return ("FEAT_LSE", "TRAP", "SWP*")
        if o3_opc <= 0x7:
            op_names = ("LDADD/STADD", "LDCLR/STCLR", "LDEOR/STEOR", "LDSET/STSET",
                        "LDSMAX/STSMAX", "LDSMIN/STSMIN", "LDUMAX/STUMAX", "LDUMIN/STUMIN")
            return ("FEAT_LSE", "TRAP", op_names[o3_opc])

    # --- FEAT_PAN (ARMv8.1-A): TRAPPING on ARMv8.0-A ---
    # MSR PAN, #imm (PSTATE op1=0, CRn=4, CRm=imm, op2=4)
    if (insn & 0xFFFFF0FF) == 0xD500409F:
        return ("FEAT_PAN", "TRAP", "MSR PAN, #imm")
    # MSR/MRS PAN, Xt (S3_0_C4_C2_3 -> op0=3, op1=0, CRn=4, CRm=2, op2=3)
    if (insn & 0xFFDFFFE0) == 0xD5184260:
        return ("FEAT_PAN", "TRAP", "MRS/MSR PAN, Xt")

    # --- FEAT_PAuth (ARMv8.3-A): HINT NOPs (SAFE) vs TRAPPING ---
    hint_name = PAC_HINT_NOPS.get(insn)
    if hint_name is not None:
        return ("FEAT_PAuth_HINT", "SAFE_HINT", hint_name)
    # RETAA / RETAB
    if insn in (0xD65F0BFF, 0xD65F0FFF):
        return ("FEAT_PAuth", "TRAP", "RETAA" if insn == 0xD65F0BFF else "RETAB")
    # ERETAA / ERETAB
    if insn in (0xD69F0BFF, 0xD69F0FFF):
        return ("FEAT_PAuth", "TRAP", "ERETAA" if insn == 0xD69F0BFF else "ERETAB")
    # BRAA/BRAB/BLRAA/BLRAB/BRAAZ/BRABZ/BLRAAZ/BLRABZ
    if (insn & 0xFEBFF800) in (0xD61F0800, 0xD71F0800):
        return ("FEAT_PAuth", "TRAP", "BRAA*/BLRAA*")
    # LDRAA / LDRAB (indexed)
    # Encoding: 11111000 M[23] 01 S[21] imm9[20:12] W[11] 1 Rn[9:5] Rt[4:0]
    if (insn & 0xFF200400) == 0xF8200400:
        return ("FEAT_PAuth", "TRAP", "LDRAA/LDRAB")
    # PACGA Xd, Xn, Xm|SP
    if (insn & 0xFFE0FC00) == 0x9AC03000:
        return ("FEAT_PAuth", "TRAP", "PACGA")
    # PACIA/PACIB/PACDA/PACDB/AUTIA/AUTIB/AUTDA/AUTDB/XPACI/XPACD (DP 1-src)
    # Encodings: 0xDAC10000..0xDAC13FFF (Z=0/1, op=0..7) and 0xDAC14000..0xDAC147FF (XPAC)
    if (insn & 0xFFFFC000) == 0xDAC10000 or (insn & 0xFFFFF800) == 0xDAC14000:
        return ("FEAT_PAuth", "TRAP", "PAC*/AUT*/XPAC*")

    # --- FEAT_DotProd (ARMv8.2-A opt / v8.4-A): TRAPPING on ARMv8.0-A ---
    # SDOT/UDOT (vector): 0 Q U 01110 10 0 Rm 100101 Rn Rd
    if (insn & 0x9FE0FC00) == 0x0E809400:
        return ("FEAT_DotProd", "TRAP", "UDOT" if (insn & 0x20000000) else "SDOT")
    # SDOT/UDOT (by element): 0 Q U 01111 10 L M Rm 1110 H 0 Rn Rd
    if (insn & 0x9F00F400) == 0x0F00E000:
        return ("FEAT_DotProd", "TRAP", "UDOT/SDOT (elem)")

    # --- FEAT_FP16 (ARMv8.2-A): TRAPPING on ARMv8.0-A ---
    # Scalar FP16 (type=11, bits[23:22]=11 in 0x1eC0xxxx..0x1eFFxxxx).
    # Exclude baseline ARMv8.0 FCVT/FMOV encodings that use ftype=11:
    #   FMOV Hn, Wm/Xm (0x1ee60000/0x9ee60000) and FCVT Sd/Dd, Hn (type=11 opc=00/01)
    if (insn & 0x5FE00000) == 0x1EE00000:
        # Scalar 1-src (0x1ee04000..0x1ee07fff = FCVT, 0x1ee00000 = FMOV): check bit 10..11
        is_fcvt_to_sd = (insn & 0x5FFFFC00) in (0x1EE24000, 0x1EE2C000)
        is_fmov_gpr = (insn & 0x5F3C0000) == 0x1E260000 or (insn & 0x5F3E0000) == 0x1E260000
        if not is_fcvt_to_sd and not is_fmov_gpr:
            # FP16 scalar 2-src (bit21=1, bit10=0/1), cmp (0x1ee02000), 1-src arith
            if (insn & 0xFFE00C00) in (0x1EE00800, 0x1EE01800, 0x1EE02800, 0x1EE03800,
                                       0x1EE04800, 0x1EE05800, 0x1EE06800, 0x1EE07800):
                return ("FEAT_FP16", "TRAP", "scalar FP16 2-src")
            if (insn & 0xFFE00010) == 0x1EE02000 and ((insn >> 11) & 1) == 0:
                return ("FEAT_FP16", "TRAP", "scalar FCMP Hn")
            if (insn & 0xFFFC7C00) == 0x1EE04000 and ((insn >> 15) & 0x1F) not in (0, 4, 5, 7):
                return ("FEAT_FP16", "TRAP", "scalar FP16 1-src")

    # AdvSIMD FP16 3-same (ARM DDI 0487 C4.1.96.26 — bit 23 = 0, bit 22 = 1/0,
    # bit 21 = 0, bit 10 = 1, bit 11 = 0 for fp16 three-same FP ops? Actually exact
    # FP16 three-same has top-bits: 0 Q U 01110 0 sz 0 Rm opcode 1 Rn Rd where
    # FADD.8H = 0x4e401400, FSUB.8H = 0x4ec01400, FMUL.8H = 0x6e401c00,
    # FDIV.8H = 0x6e40fc00, FMLA.8H = 0x4e400c00, FMLS.8H = 0x4ec00c00).
    # Note: integer BIC.8B/16B is 0x0e601c00 / 0x4e601c00 (bit22=1, bit21=1, opc=000111).
    # ARMv8.2-A FP16 three-same always has bit 22 = 1 and bit 21 = 0:
    #   FADD.4H/8H = 0x0e401400/0x4e401400, FSUB.4H/8H = 0x0ec01400/0x4ec01400
    #   FMLA.4H/8H = 0x0e400c00/0x4e400c00, FMLS.4H/8H = 0x0ec00c00/0x4ec00c00
    #   FMUL.4H/8H = 0x2e401c00/0x6e401c00, FDIV.4H/8H = 0x2e40fc00/0x6e40fc00
    if (insn & 0xBF60FC00) == 0x0E401400:
        return ("FEAT_FP16", "TRAP", "AdvSIMD FADD/FSUB .4H/.8H")
    if (insn & 0xBFE0FC00) == 0x2E401C00:
        return ("FEAT_FP16", "TRAP", "AdvSIMD FMUL .4H/.8H")
    if (insn & 0xBF60FC00) == 0x0E400C00:
        return ("FEAT_FP16", "TRAP", "AdvSIMD FMLA/FMLS .4H/.8H")
    if (insn & 0xBFE0FC00) == 0x2E40FC00:
        return ("FEAT_FP16", "TRAP", "AdvSIMD FDIV .4H/.8H")

    # --- FEAT_RCPC (ARMv8.3-A) LDAPR / LDAPRB / LDAPRH ---
    # Encoding: size[31:30] 111000 101 11111 00 Rn[9:5] Rt[4:0]
    if (insn & 0x3FFFFC00) == 0x38BFC000:
        return ("FEAT_RCPC", "TRAP", "LDAPR*")

    # --- FEAT_JSCVT (ARMv8.3-A) FJCVTZS ---
    if (insn & 0xFFFFFC00) == 0x1E7E0000:
        return ("FEAT_JSCVT", "TRAP", "FJCVTZS")

    # --- FEAT_SB (ARMv8.5-A) SB ---
    if insn == 0xD50330FF:
        return ("FEAT_SB", "TRAP", "SB")

    # --- FEAT_FRINTTS (ARMv8.5-A) FRINT32Z/X, FRINT64Z/X ---
    if (insn & 0xFFBF7C00) in (0x1E284000, 0x1E294000):
        return ("FEAT_FRINTTS", "TRAP", "FRINT32*/FRINT64*")

    # --- FEAT_BTI (ARMv8.5-A): architectural NOP on ARMv8.0-A ---
    if (insn & 0xFFFFFF3F) == 0xD503241F:
        return ("FEAT_BTI_HINT", "SAFE_HINT", "BTI")

    return None


def _extract_arm64_macho_slice(data: bytes) -> Optional[Tuple[bytes, str]]:
    """Return (thin_macho_bytes, arch_desc) for arm64 thin or fat Mach-O, else None."""
    if len(data) < 32:
        return None
    magic_le, = struct.unpack_from("<I", data, 0)
    if magic_le == MH_MAGIC_64:
        cputype, = struct.unpack_from("<I", data, 4)
        if cputype == CPU_TYPE_ARM64:
            return data, "arm64"
        return None
    # Fat universal header (always big-endian)
    magic_be, = struct.unpack_from(">I", data, 0)
    if magic_be in (FAT_MAGIC, FAT_MAGIC_64):
        nfat, = struct.unpack_from(">I", data, 4)
        pos = 8
        for _ in range(nfat):
            if magic_be == FAT_MAGIC:
                if pos + 20 > len(data):
                    break
                cputype, _cpusub, offset, size, _align = struct.unpack_from(">IIIII", data, pos)
                pos += 20
            else:
                if pos + 32 > len(data):
                    break
                cputype, _cpusub, offset, size, _align, _res = struct.unpack_from(">IIQQII", data, pos)
                pos += 32
            if cputype == CPU_TYPE_ARM64 and offset + size <= len(data):
                return data[offset:offset + size], "fat-arm64"
    return None


def scan_macho_bytes(data: bytes, label: str = "<mem>") -> Optional[BinaryAudit]:
    """Scan executable sections of an arm64 Mach-O buffer for ARMv8.1+ instructions."""
    sliced = _extract_arm64_macho_slice(data)
    if sliced is None:
        return None
    buf, arch = sliced
    ncmds, sizeofcmds = struct.unpack_from("<II", buf, 16)
    if 32 + sizeofcmds > len(buf):
        raise ValueError(f"{label}: truncated Mach-O load commands")
    audit = BinaryAudit(path=label, file_size=len(data), exec_bytes=0, arch=arch)
    off = 32
    for _ in range(ncmds):
        if off + 8 > len(buf):
            raise ValueError(f"{label}: truncated load command at 0x{off:x}")
        cmd, cmdsize = struct.unpack_from("<II", buf, off)
        if cmdsize < 8 or off + cmdsize > len(buf):
            raise ValueError(f"{label}: invalid cmdsize {cmdsize} at 0x{off:x}")
        if cmd == LC_SEGMENT_64 and cmdsize >= 72:
            segname = buf[off + 8:off + 24].rstrip(b"\x00").decode(errors="replace")
            nsects, = struct.unpack_from("<I", buf, off + 64)
            soff = off + 72
            for _ in range(nsects):
                if soff + 80 > off + cmdsize:
                    break
                sectname = buf[soff:soff + 16].rstrip(b"\x00").decode(errors="replace")
                addr, size, foff, _align, _reloff, _nreloc, flags = struct.unpack_from(
                    "<QQIIIII", buf, soff + 32
                )
                is_exec = bool(flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) or (
                    segname == "__TEXT" and sectname in ("__text", "__stubs", "__stub_helper")
                )
                if is_exec and size > 0 and foff < len(buf):
                    end = min(foff + size, len(buf))
                    chunk = buf[foff:end]
                    audit.exec_bytes += len(chunk)
                    nwords = len(chunk) // 4
                    full_sect = f"{segname},{sectname}"
                    for i in range(nwords):
                        word, = struct.unpack_from("<I", chunk, i * 4)
                        hit = classify_arm64_insn(word)
                        if hit is not None:
                            cat, sev, detail = hit
                            rec = InsnHit(
                                section=full_sect,
                                va=addr + i * 4,
                                file_off=foff + i * 4,
                                word=word,
                                category=cat,
                                severity=sev,
                                detail=detail,
                            )
                            if sev == "TRAP":
                                audit.traps.append(rec)
                            else:
                                audit.hints.append(rec)
                soff += 80
        off += cmdsize
    return audit


def scan_directory(root: Path) -> List[BinaryAudit]:
    """Recursively scan every arm64 Mach-O file under root."""
    results: List[BinaryAudit] = []
    for dirpath, _dirnames, filenames in os.walk(root):
        for fn in sorted(filenames):
            p = Path(dirpath) / fn
            if p.is_symlink() or not p.is_file():
                continue
            try:
                raw = p.read_bytes()
            except OSError:
                continue
            audit = scan_macho_bytes(raw, label=str(p.relative_to(root)))
            if audit is not None:
                results.append(audit)
    return results


def cross_check_objdump(binary_path: Path, hits: List[InsnHit], objdump: str = "llvm-objdump") -> List[str]:
    """Return disassembly snippets for flagged instructions (when objdump exists)."""
    if not shutil.which(objdump):
        return []
    notes: List[str] = []
    for h in hits[:16]:
        proc = subprocess.run(
            [objdump, "-d", f"--start-address=0x{h.va:x}", f"--stop-address=0x{h.va + 4:x}", str(binary_path)],
            capture_output=True, text=True, check=False,
        )
        line = next((l.strip() for l in proc.stdout.splitlines() if f"{h.va:x}:" in l), "")
        notes.append(f"0x{h.va:x} ({h.category}/{h.detail}): {line or proc.stderr.strip()}")
    return notes


def generate_boot_args(profile: TargetProfile, osmesa_ext: bool, ruca_scoped: int = 2) -> str:
    """Generate Meizu-tailored iOS 16.5 boot-args."""
    parts = [
        "serial=3",
        "-v",
        "gpu=1",
        "gl=1",
        f"fb_w={profile.width}",
        f"fb_h={profile.height}",
        f"jetsam_mem_mb={profile.ram_mb}",
        f"vayu_ruca_scoped={ruca_scoped}",
        "sweetd=1",
        "fbshot=1",
    ]
    if osmesa_ext:
        parts.append("osmesa_ext=1")
    parts.extend(profile.extra_bootargs)
    return " ".join(parts)


def generate_inject_conf(has_ruca: bool = True, has_gl: bool = True) -> str:
    """Generate HakiOS /redwood/etc/inject.conf (kern.exec_inject format)."""
    lines = [
        "# Generated by build_meizu_ios16_rootfs.py",
        "# Format: <dylib path> <process name ...>",
    ]
    if has_gl:
        lines.append("/redwood/lib/libhakios.gl.dylib backboardd")
    lines.append("/redwood/lib/libhakios.sb.dylib SpringBoard")
    lines.append("/redwood/lib/libhakios.media.dylib mediaserverd")
    if has_ruca:
        lines.append("/redwood/lib/libhakios.ruca.dylib @apps")
    return "\n".join(lines) + "\n"


def generate_rc_meizu(profile: TargetProfile, osmesa_ext: bool) -> str:
    """Generate /redwood/etc/rc.meizu startup script."""
    lines = [
        "#!/bin/sh",
        f"# Meizu iOS 16.5 bring-up rc for {profile.name} ({profile.soc}, {profile.width}x{profile.height})",
        "set -u",
    ]
    if osmesa_ext:
        lines.extend([
            "if [ ! -e /redwood/lib/libOSMesa.8.dylib ] && [ -e /usr/lib/redwood/libOSMesa.8.dylib ]; then",
            "    ln -sf /usr/lib/redwood/libOSMesa.8.dylib /redwood/lib/libOSMesa.8.dylib",
            "fi",
        ])
    lines.extend([
        "if [ -x /redwood/bin/sweetd ]; then",
        "    /redwood/bin/sweetd &",
        "fi",
        "if [ -x /redwood/bin/fbshot ]; then",
        "    echo 'fbshot ready at /redwood/bin/fbshot'",
        "fi",
    ])
    return "\n".join(lines) + "\n"


def generate_daemon_plist(label: str, program: str, args: Iterable[str] = (), keep_alive: bool = True) -> bytes:
    """Generate clean LaunchDaemon plist XML (no forbidden DYLD_INSERT_LIBRARIES)."""
    payload = {
        "Label": label,
        "ProgramArguments": [program, *list(args)],
        "RunAtLoad": True,
        "KeepAlive": keep_alive,
        "StandardOutPath": f"/var/log/{label}.log",
        "StandardErrorPath": f"/var/log/{label}.err",
    }
    return plistlib.dumps(payload, fmt=plistlib.FMT_XML, sort_keys=True)


def write_meizu_config_tree(out_root: Path, profile: TargetProfile, osmesa_ext: bool,
                            ruca_scoped: int = 2) -> List[Path]:
    """Emit etc/boot-args.txt, etc/inject.conf, etc/rc.meizu, and LaunchDaemons/."""
    written: List[Path] = []
    etc_dir = out_root / "etc"
    ld_dir = out_root / "LaunchDaemons"
    etc_dir.mkdir(parents=True, exist_ok=True)
    ld_dir.mkdir(parents=True, exist_ok=True)

    p_args = etc_dir / "boot-args.txt"
    p_args.write_text(generate_boot_args(profile, osmesa_ext, ruca_scoped=ruca_scoped) + "\n", encoding="utf-8")
    written.append(p_args)

    p_inj = etc_dir / "inject.conf"
    p_inj.write_text(generate_inject_conf(has_ruca=True, has_gl=True), encoding="utf-8")
    written.append(p_inj)

    p_rc = etc_dir / "rc.meizu"
    p_rc.write_text(generate_rc_meizu(profile, osmesa_ext=osmesa_ext), encoding="utf-8")
    os.chmod(p_rc, 0o755)
    written.append(p_rc)

    for label, prog, args, ka in [
        ("com.meizu.sweetd", "/redwood/bin/sweetd", (), True),
        ("com.meizu.fbshot", "/redwood/bin/fbshot", ("--daemon",), False),
    ]:
        plist_path = ld_dir / f"{label}.plist"
        plist_path.write_bytes(generate_daemon_plist(label, prog, args, keep_alive=ka))
        written.append(plist_path)

    return written


def compute_budget(
    profile: TargetProfile,
    kernel_gz_bytes: int,
    root_apfs_gz_bytes: int,
    osmesa_raw_bytes: int = 0,
    osmesa_gz_bytes: int = 0,
    dtb_bytes: int = 131_072,
    header_overhead_bytes: int = 262_144,
    include_stock_android: bool = True,
    osmesa_embedded: bool = False,
) -> Dict[str, object]:
    """Check whether boot.img payload fits inside the target partition limit."""
    stock_bytes = profile.stock_boot_used_bytes if include_stock_android else 0
    osmesa_part = osmesa_gz_bytes if osmesa_embedded else 0
    total_bytes = stock_bytes + kernel_gz_bytes + root_apfs_gz_bytes + osmesa_part + dtb_bytes + header_overhead_bytes
    margin_bytes = profile.max_boot_bytes - total_bytes
    fits = margin_bytes >= 0
    return {
        "target": profile.name,
        "max_boot_bytes": profile.max_boot_bytes,
        "stock_boot_used_bytes": stock_bytes,
        "kernel_gz_bytes": kernel_gz_bytes,
        "root_apfs_gz_bytes": root_apfs_gz_bytes,
        "osmesa_raw_bytes": osmesa_raw_bytes,
        "osmesa_embedded": osmesa_embedded,
        "osmesa_gz_counted_bytes": osmesa_part,
        "dtb_bytes": dtb_bytes,
        "header_overhead_bytes": header_overhead_bytes,
        "total_bytes": total_bytes,
        "margin_bytes": margin_bytes,
        "fits": fits,
        "recommendation": (
            "OK" if fits else "Enable --osmesa-ext (move libOSMesa.8.dylib to eMMC xnusys /usr/lib/redwood/) or slim root.apfs"
        ),
    }


def _gzip_len(path: Path, level: int = 9) -> int:
    return len(gzip.compress(path.read_bytes(), compresslevel=level))


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Audit ARMv8.0-A Mach-O instruction safety & build Meizu iOS 16.5 root.apfs config/budget."
    )
    ap.add_argument("--target", choices=sorted(TARGETS), default="pro7s",
                    help="Target Meizu device profile (default: pro7s)")
    ap.add_argument("--scan-dir", type=Path, help="Directory of staged Mach-O binaries/dylibs to audit")
    ap.add_argument("--emit-config", type=Path, help="Write tailored etc/ and LaunchDaemons/ into this directory")
    ap.add_argument("--osmesa-ext", action="store_true",
                    help="Link libOSMesa.8.dylib from eMMC xnusys /usr/lib/redwood/ instead of embedding in boot.img")
    ap.add_argument("--strict-hints", action="store_true",
                    help="Treat HINT-space PAC/BTI NOPs as errors instead of warnings")
    ap.add_argument("--ruca-scoped", type=int, default=2, choices=(0, 1, 2),
                    help="vayu_ruca_scoped value (default: 2 = strict Russian CA)")
    ap.add_argument("--objdump", action="store_true",
                    help="Cross-check flagged trapping instructions with llvm-objdump when available")
    ap.add_argument("--kernel", type=Path, help="Compressed or raw XNU kernel file for budget check")
    ap.add_argument("--root-apfs", type=Path, help="root.apfs file for budget check")
    ap.add_argument("--osmesa", type=Path, help="libOSMesa.8.dylib for budget accounting")
    ap.add_argument("--no-stock-android", action="store_true",
                    help="Do not count stock Android Image+ramdisk inside boot.img budget")
    ap.add_argument("--pack", type=Path, help="Output APFS image path (invokes mkapfs.py)")
    ap.add_argument("--mkapfs", type=Path, default=Path("/home/vlad/brawl2/wt-upstream-main/tools/apfs/mkapfs.py"),
                    help="Path to HakiOS mkapfs.py")
    ap.add_argument("--json-report", type=Path, help="Write structured JSON audit/budget report")
    return ap


def main(argv: Optional[List[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    profile = TARGETS[args.target]
    osmesa_ext = args.osmesa_ext or profile.default_osmesa_ext

    report: Dict[str, object] = {
        "target": dataclasses.asdict(profile),
        "osmesa_ext": osmesa_ext,
        "binaries": [],
        "trap_count": 0,
        "hint_count": 0,
        "budget": None,
        "ok": True,
    }

    failed = False
    if args.scan_dir is not None:
        if not args.scan_dir.is_dir():
            print(f"ERROR: --scan-dir not a directory: {args.scan_dir}", file=sys.stderr)
            return 2
        audits = scan_directory(args.scan_dir)
        for a in audits:
            trap_n = len(a.traps)
            hint_n = len(a.hints)
            report["trap_count"] = int(report["trap_count"]) + trap_n
            report["hint_count"] = int(report["hint_count"]) + hint_n
            entry: Dict[str, object] = {
                "path": a.path,
                "arch": a.arch,
                "file_size": a.file_size,
                "exec_bytes": a.exec_bytes,
                "traps": [dataclasses.asdict(h) for h in a.traps],
                "hints": [dataclasses.asdict(h) for h in a.hints],
                "ok": a.ok and (not args.strict_hints or hint_n == 0),
            }
            if args.objdump and a.traps:
                entry["objdump_notes"] = cross_check_objdump(args.scan_dir / a.path, a.traps)
            report["binaries"].append(entry)  # type: ignore[union-attr]
            if trap_n > 0:
                failed = True
                print(f"FAIL {a.path}: {trap_n} trapping ARMv8.1+ instruction(s)!")
                for h in a.traps[:8]:
                    print(f"     {h.section} va=0x{h.va:x} word=0x{h.word:08x} {h.category} ({h.detail})")
            elif hint_n > 0:
                if args.strict_hints:
                    failed = True
                    print(f"FAIL {a.path}: {hint_n} HINT-space instruction(s) (--strict-hints)")
                else:
                    print(f"WARN {a.path}: {hint_n} SAFE HINT-space NOP(s) (no SIGILL on ARMv8.0-A)")
            else:
                print(f"OK   {a.path} ({a.exec_bytes} B exec, clean ARMv8.0-A)")

    if args.emit_config is not None:
        if failed:
            print("ABORT: refusing to emit config after ARMv8.0-A audit failure.", file=sys.stderr)
            report["ok"] = False
            if args.json_report:
                args.json_report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
            return 1
        written = write_meizu_config_tree(args.emit_config, profile, osmesa_ext=osmesa_ext,
                                          ruca_scoped=args.ruca_scoped)
        print(f"Wrote {len(written)} config file(s) to {args.emit_config}")

    if args.kernel is not None or args.root_apfs is not None:
        k_gz = _gzip_len(args.kernel) if args.kernel and args.kernel.is_file() else 0
        r_gz = _gzip_len(args.root_apfs) if args.root_apfs and args.root_apfs.is_file() else 0
        m_raw = args.osmesa.stat().st_size if args.osmesa and args.osmesa.is_file() else 0
        m_gz = _gzip_len(args.osmesa) if args.osmesa and args.osmesa.is_file() else 0
        budget = compute_budget(
            profile=profile,
            kernel_gz_bytes=k_gz,
            root_apfs_gz_bytes=r_gz,
            osmesa_raw_bytes=m_raw,
            osmesa_gz_bytes=m_gz,
            include_stock_android=not args.no_stock_android,
            osmesa_embedded=(not osmesa_ext and m_gz > 0),
        )
        report["budget"] = budget
        status = "OK" if budget["fits"] else "OVER_BUDGET"
        print(
            f"BUDGET [{status}] target={profile.name} total={budget['total_bytes']} B "
            f"/ max={budget['max_boot_bytes']} B (margin={budget['margin_bytes']} B)"
        )
        if not budget["fits"]:
            print(f"       {budget['recommendation']}")
            failed = True

    if args.pack is not None:
        if failed:
            print("ABORT: refusing to pack APFS image after validation/budget failure.", file=sys.stderr)
            report["ok"] = False
            if args.json_report:
                args.json_report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
            return 1
        if args.scan_dir is None:
            print("ERROR: --pack requires --scan-dir", file=sys.stderr)
            return 2
        if not args.mkapfs.is_file():
            print(f"ERROR: mkapfs.py not found at {args.mkapfs}", file=sys.stderr)
            return 2
        cmd = [sys.executable, str(args.mkapfs), "-z", "-o", str(args.pack), f"Redwood={args.scan_dir}"]
        proc = subprocess.run(cmd, check=False)
        if proc.returncode != 0:
            print(f"ERROR: mkapfs.py failed with rc={proc.returncode}", file=sys.stderr)
            return proc.returncode
        print(f"Packed {args.pack} ({args.pack.stat().st_size} B)")

    report["ok"] = not failed
    if args.json_report is not None:
        args.json_report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())

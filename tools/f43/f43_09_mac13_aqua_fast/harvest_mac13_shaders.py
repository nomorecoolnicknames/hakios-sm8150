#!/usr/bin/env python3
"""
harvest_mac13_shaders.py -- macOS 13.4 HakiosMetal shader cache inspector, compatibility auditor,
live USB/SSH harvester, and `/redwood/share/hakios-metal-cache` stager (Round F43-09).

Verifies exact binary format of `f10-mac/ul/hakios-metal/src/compiler.cpp` `.stage` (`HMCS` = 0x53434d48)
and `.kernel` (`HMCK` = 0x4b434d48) artifacts (Stage=1448 B, Kernel=848 B, Sampler=24 B) down to the exact
last byte, checks `kCacheBuild` (`e3c879ece65d8b89f3a3623e`) + `metal_cc=220` key compatibility, pulls
`/private/var/db/hakios-metal-cache/*.{stage,kernel}` from a live macOS 13.4 boot (over USB-ECM SSH or
local/mounted directory), and atomically stages validated shaders into `<root>/redwood/share/hakios-metal-cache`
for baking into `hkboot-macos-f43.slot` / UFS `macos_data`.

Subcommands:
  inspect  --dir DIR | --ssh-host HOST --remote-dir DIR [--cache-build-file FILE] [--expected-build HASH] [--expected-cc 220]
  pull     --ssh-host HOST [--remote-dir /private/var/db/hakios-metal-cache] --out-dir DIR [--stage-root ROOT]
           [--proxy-jump JUMP] [--user USER] [--port PORT] [--observed-build HASH] [--observed-cc 220]
  stage    --src-dir DIR --stage-root ROOT [--expected-build HASH] [--expected-cc 220] [--allow-unverified-key]
  selftest (runs built-in synthetic HMCS/HMCK parser, FNV hash, and compatibility unit checks)
"""

from __future__ import annotations

import argparse
import dataclasses
import hashlib
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Sequence, Tuple

MAGIC_STAGE = 0x53434D48   # "HMCS" little-endian
MAGIC_KERNEL = 0x4B434D48  # "HMCK" little-endian

# Exact arm64 LP64 ABI sizes from f10-mac/ul/hakios-metal/include/hakios-metal/*.hpp
STAGE_STRUCT_SIZE = 1448
KERNEL_STRUCT_SIZE = 848
SAMPLER_STRUCT_SIZE = 24
DARWIN_KERNEL_PREFIX_HEX = "00380350"  # sizeof(Kernel)=0x0350 ^ (sizeof(Darwin libc++ Resource)=0x0038 << 16)

TARGET_CACHE_BUILD = "e3c879ece65d8b89f3a3623e"
TARGET_METAL_CC = 220

STAGE_NAME_RE = re.compile(r"^[0-9a-f]{32}\.stage$")
KERNEL_NAME_RE = re.compile(r"^k([0-9a-f]{8})[0-9a-f]{32}\.kernel$")

# Legacy b-aqua/hmcache was compiled 2026-11-20..21 BEFORE metal_cc/compilerSwitches existed (2026-11-25)
LEGACY_BAQUA_SENTINEL_FILES = {
    "00bd96ec26b4701d85a5764e9f7623fc.stage",
    "04993a65a5d42f58b73644f7d4c411d7.stage",
    "cc9d309a04e5b1d2cc5706a30af34a51.stage",
}


@dataclasses.dataclass
class ParsedShader:
    filename: str
    kind: str  # "stage" or "kernel"
    magic: int
    size_bytes: int
    shader_name: str
    num_words: int
    num_immediates: int
    num_resources: int
    num_varyings: int
    num_samplers: int
    ibo_base: int
    writes_memory: bool
    sha256: str


def compute_stage_cache_key(
    cache_build: str,
    bitcode: bytes,
    ibo_base: int = 0,
    constants: Sequence[Tuple[int, int]] = (),
    known: Optional[Tuple[int, bytes]] = None,
    metal_cc: int = TARGET_METAL_CC,
    stage_size: int = STAGE_STRUCT_SIZE,
    kernel_size: int = KERNEL_STRUCT_SIZE,
) -> str:
    """Exact Python replica of f10-mac/ul/hakios-metal/src/compiler.cpp stageCacheName()."""
    h0 = 0xCBF29CE484222325
    h1 = 0x84222325CBF29CE4
    mask = 0xFFFFFFFFFFFFFFFF

    def mix(data: bytes) -> None:
        nonlocal h0, h1
        for b in data:
            h0 = ((h0 ^ b) * 0x100000001B3) & mask
            h1 = (((h1 ^ b) * 0x1000193) + (h1 >> 29)) & mask

    mix(cache_build.encode("ascii"))
    mix(struct.pack("<III", stage_size, kernel_size, ibo_base))
    mix(bitcode)
    for idx, bits in constants:
        mix(struct.pack("<I", idx))
        mix(struct.pack("<Q", bits))
    if known is not None:
        binding, kbytes = known
        mix(struct.pack("<I", binding))
        mix(kbytes)
    if metal_cc != 0:
        mix(b"metal_cc")
        mix(struct.pack("<I", metal_cc))
    return f"{h0:016x}{h1:016x}.stage"


def validate_stage_bytes(data: bytes, filename: str = "") -> ParsedShader:
    """Strictly validates a .stage (`HMCS`) binary blob to the exact last byte."""
    n = len(data)
    off = 0

    def u32() -> int:
        nonlocal off
        if off + 4 > n:
            raise ValueError(f"truncated u32 at offset {off}/{n}")
        val = struct.unpack_from("<I", data, off)[0]
        off += 4
        return val

    def skip(k: int, what: str) -> None:
        nonlocal off
        if k < 0 or off + k > n:
            raise ValueError(f"truncated {what} ({k} B) at offset {off}/{n}")
        off += k

    def read_str(what: str) -> bytes:
        nonlocal off
        slen = u32()
        if off + slen > n:
            raise ValueError(f"truncated string {what} ({slen} B) at offset {off}/{n}")
        s = data[off : off + slen]
        off += slen
        return s

    magic = u32()
    if magic != MAGIC_STAGE:
        raise ValueError(f"bad stage magic 0x{magic:08x} (expected 0x{MAGIC_STAGE:08x} 'HMCS')")
    skip(STAGE_STRUCT_SIZE, "Stage")
    num_words = u32()
    if num_words == 0 or (n - off) // 4 < num_words:
        raise ValueError(f"invalid num_words={num_words}")
    skip(num_words * 4, "words")
    num_imms = u32()
    if (n - off) // 4 < num_imms:
        raise ValueError(f"invalid num_immediates={num_imms}")
    skip(num_imms * 4, "immediates")
    num_res = u32()
    if (n - off) // 32 < num_res:
        raise ValueError(f"invalid num_resources={num_res}")
    for _ in range(num_res):
        u32()  # kind
        u32()  # index
        u32()  # sizeBytes
        skip(8, "resource flags")
        read_str("resource.typeName")
        u32()  # argbufSet
        u32()  # argbufOffset
    num_varyings = u32()
    if (n - off) // 4 < num_varyings:
        raise ValueError(f"invalid num_varyings={num_varyings}")
    for _ in range(num_varyings):
        read_str("varying")
    num_samplers = u32()
    if (n - off) // (4 + SAMPLER_STRUCT_SIZE) < num_samplers:
        raise ValueError(f"invalid num_samplers={num_samplers}")
    for _ in range(num_samplers):
        u32()
        skip(SAMPLER_STRUCT_SIZE, "Sampler")
    ibo_base = u32()
    writes_mem = u32() != 0
    shader_name = read_str("stage.name").decode("utf-8", "replace")
    read_str("stage.listing")
    if off != n:
        raise ValueError(f"trailing {n - off} garbage bytes")
    return ParsedShader(
        filename=filename,
        kind="stage",
        magic=magic,
        size_bytes=n,
        shader_name=shader_name,
        num_words=num_words,
        num_immediates=num_imms,
        num_resources=num_res,
        num_varyings=num_varyings,
        num_samplers=num_samplers,
        ibo_base=ibo_base,
        writes_memory=writes_mem,
        sha256=hashlib.sha256(data).hexdigest(),
    )


def validate_kernel_bytes(data: bytes, filename: str = "") -> ParsedShader:
    """Strictly validates a .kernel (`HMCK`) binary blob to the exact last byte."""
    n = len(data)
    off = 0

    def u32() -> int:
        nonlocal off
        if off + 4 > n:
            raise ValueError(f"truncated u32 at offset {off}/{n}")
        val = struct.unpack_from("<I", data, off)[0]
        off += 4
        return val

    def skip(k: int, what: str) -> None:
        nonlocal off
        if k < 0 or off + k > n:
            raise ValueError(f"truncated {what} ({k} B) at offset {off}/{n}")
        off += k

    def read_str(what: str) -> bytes:
        nonlocal off
        slen = u32()
        if off + slen > n:
            raise ValueError(f"truncated string {what} ({slen} B) at offset {off}/{n}")
        s = data[off : off + slen]
        off += slen
        return s

    magic = u32()
    if magic != MAGIC_KERNEL:
        raise ValueError(f"bad kernel magic 0x{magic:08x} (expected 0x{MAGIC_KERNEL:08x} 'HMCK')")
    skip(KERNEL_STRUCT_SIZE, "Kernel")
    num_words = u32()
    if num_words == 0 or (n - off) // 4 < num_words:
        raise ValueError(f"invalid num_words={num_words}")
    skip(num_words * 4, "words")
    num_imms = u32()
    if (n - off) // 4 < num_imms:
        raise ValueError(f"invalid num_immediates={num_imms}")
    skip(num_imms * 4, "immediates")
    num_res = u32()
    if (n - off) // 32 < num_res:
        raise ValueError(f"invalid num_resources={num_res}")
    for _ in range(num_res):
        u32()
        u32()
        u32()
        skip(8, "resource flags")
        read_str("resource.typeName")
        u32()
        u32()
    num_samplers = u32()
    if (n - off) // (4 + SAMPLER_STRUCT_SIZE) < num_samplers:
        raise ValueError(f"invalid num_samplers={num_samplers}")
    for _ in range(num_samplers):
        u32()
        skip(SAMPLER_STRUCT_SIZE, "Sampler")
    shader_name = read_str("kernel.name").decode("utf-8", "replace")
    read_str("kernel.listing")
    u32()  # threadgroupBytes
    u32()  # hasThreadgroupArg
    u32()  # threadgroupArgBase
    if off != n:
        raise ValueError(f"trailing {n - off} garbage bytes")
    return ParsedShader(
        filename=filename,
        kind="kernel",
        magic=magic,
        size_bytes=n,
        shader_name=shader_name,
        num_words=num_words,
        num_immediates=num_imms,
        num_resources=num_res,
        num_varyings=0,
        num_samplers=num_samplers,
        ibo_base=0xFFFFFFFF,
        writes_memory=False,
        sha256=hashlib.sha256(data).hexdigest(),
    )


def validate_cache_file(path: pathlib.Path) -> ParsedShader:
    name = path.name
    if ".tmp" in name:
        raise ValueError("temporary partial file rejected")
    data = path.read_bytes()
    if STAGE_NAME_RE.match(name):
        return validate_stage_bytes(data, filename=name)
    m = KERNEL_NAME_RE.match(name)
    if m:
        prefix = m.group(1)
        if prefix != DARWIN_KERNEL_PREFIX_HEX:
            raise ValueError(
                f"kernel layout tag {prefix} != Darwin macOS 13.4 tag {DARWIN_KERNEL_PREFIX_HEX}"
            )
        return validate_kernel_bytes(data, filename=name)
    raise ValueError(f"unexpected cache filename format: {name}")


def assess_key_compatibility(
    filenames: Sequence[str],
    observed_build: Optional[str],
    observed_cc: Optional[int],
    expected_build: str = TARGET_CACHE_BUILD,
    expected_cc: int = TARGET_METAL_CC,
) -> Tuple[bool, List[str]]:
    reasons: List[str] = []
    name_set = set(filenames)
    if name_set & LEGACY_BAQUA_SENTINEL_FILES:
        reasons.append(
            "INCOMPATIBLE_LEGACY_BAQUA_KEYS: directory contains Nov 2026 b-aqua/hmcache filenames "
            "(compiled before metal_cc=220 and with pre-f10-mac kCacheBuild); binary HMCS/HMCK layout "
            "matches, but FNV hash filenames will NEVER hit under e3c879ece65d8b89f3a3623e + metal_cc=220!"
        )
    if observed_build is not None and observed_build != expected_build:
        reasons.append(
            f"CACHE_BUILD_MISMATCH: observed kCacheBuild={observed_build!r} != expected {expected_build!r}"
        )
    if observed_cc is not None and observed_cc != expected_cc:
        reasons.append(
            f"METAL_CC_MISMATCH: observed metal_cc={observed_cc} != expected {expected_cc}"
        )
    if observed_build is None and not (name_set & LEGACY_BAQUA_SENTINEL_FILES):
        reasons.append(
            "UNVERIFIED_PROVENANCE: observed kCacheBuild not provided (pass --observed-build / --cache-build-file)"
        )
    ok = not any(
        r.startswith(("INCOMPATIBLE_", "CACHE_BUILD_MISMATCH", "METAL_CC_MISMATCH"))
        for r in reasons
    )
    return ok, reasons


def atomic_install_file(src_bytes: bytes, dst: pathlib.Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.parent / f".{dst.name}.tmp.{os.getpid()}"
    fd = os.open(str(tmp), os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_TRUNC, 0o644)
    try:
        view = memoryview(src_bytes)
        written = 0
        while written < len(src_bytes):
            n = os.write(fd, view[written:])
            if n <= 0:
                raise OSError("short write")
            written += n
        os.fsync(fd)
        os.fchmod(fd, 0o644)
    except Exception:
        os.close(fd)
        try:
            os.unlink(str(tmp))
        except OSError:
            pass
        raise
    os.close(fd)
    os.replace(str(tmp), str(dst))


def inspect_directory(
    directory: pathlib.Path,
    observed_build: Optional[str],
    observed_cc: Optional[int],
    expected_build: str,
    expected_cc: int,
) -> Dict[str, object]:
    parsed: List[ParsedShader] = []
    rejected: List[Tuple[str, str]] = []
    for entry in sorted(directory.iterdir()):
        if not entry.is_file():
            continue
        if entry.name == "MANIFEST.json":
            continue
        try:
            parsed.append(validate_cache_file(entry))
        except Exception as exc:
            rejected.append((entry.name, str(exc)))

    compat_ok, notes = assess_key_compatibility(
        [p.filename for p in parsed],
        observed_build=observed_build,
        observed_cc=observed_cc,
        expected_build=expected_build,
        expected_cc=expected_cc,
    )
    stages = [p for p in parsed if p.kind == "stage"]
    kernels = [p for p in parsed if p.kind == "kernel"]
    total_bytes = sum(p.size_bytes for p in parsed)
    counts_by_shader: Dict[str, int] = {}
    for p in parsed:
        counts_by_shader[p.shader_name] = counts_by_shader.get(p.shader_name, 0) + 1
    top_shaders = sorted(counts_by_shader.items(), key=lambda kv: (-kv[1], kv[0]))[:12]
    return {
        "directory": str(directory),
        "expected_cache_build": expected_build,
        "expected_metal_cc": expected_cc,
        "observed_cache_build": observed_build,
        "observed_metal_cc": observed_cc,
        "key_compatible": compat_ok,
        "compatibility_notes": notes,
        "valid_stages": len(stages),
        "valid_kernels": len(kernels),
        "rejected_count": len(rejected),
        "rejected": rejected[:20],
        "total_bytes": total_bytes,
        "top_shaders": top_shaders,
        "files": [dataclasses.asdict(p) for p in parsed],
    }


def build_ssh_base(host: str, user: Optional[str], port: Optional[int], proxy_jump: Optional[str]) -> List[str]:
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
    if port is not None:
        cmd += ["-p", str(port)]
    if proxy_jump:
        cmd += ["-J", proxy_jump]
    target = f"{user}@{host}" if user else host
    cmd.append(target)
    return cmd


def pull_via_ssh(
    host: str,
    remote_dir: str,
    local_out: pathlib.Path,
    user: Optional[str],
    port: Optional[int],
    proxy_jump: Optional[str],
) -> int:
    local_out.mkdir(parents=True, exist_ok=True)
    ssh_cmd = build_ssh_base(host, user, port, proxy_jump)
    remote_script = (
        f"cd {remote_dir!r} && "
        "find . -maxdepth 1 -type f \\( -name '*.stage' -o -name '*.kernel' \\) ! -name '*.tmp*' -print0 "
        "| tar --null -T - -cf -"
    )
    proc = subprocess.Popen(ssh_cmd + [remote_script], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert proc.stdout is not None and proc.stderr is not None
    with tempfile.NamedTemporaryFile(suffix=".tar", delete=False) as tf:
        tar_path = pathlib.Path(tf.name)
        shutil.copyfileobj(proc.stdout, tf)
    stderr = proc.stderr.read().decode("utf-8", "replace")
    rc = proc.wait()
    if rc != 0:
        tar_path.unlink(missing_ok=True)
        raise RuntimeError(f"SSH pull failed (rc={rc}): {stderr.strip()}")
    try:
        subprocess.run(["tar", "-xf", str(tar_path), "-C", str(local_out)], check=True)
    finally:
        tar_path.unlink(missing_ok=True)
    return sum(1 for p in local_out.iterdir() if p.is_file() and p.suffix in (".stage", ".kernel"))


def stage_validated_shaders(
    src_dir: pathlib.Path,
    stage_root: pathlib.Path,
    observed_build: Optional[str],
    observed_cc: Optional[int],
    expected_build: str,
    expected_cc: int,
    allow_unverified_key: bool,
) -> Dict[str, object]:
    report = inspect_directory(src_dir, observed_build, observed_cc, expected_build, expected_cc)
    if not report["key_compatible"]:
        raise RuntimeError("Refusing to stage incompatible shader cache:\n  " + "\n  ".join(report["compatibility_notes"]))
    if observed_build is None and not allow_unverified_key:
        raise RuntimeError(
            "Refusing to stage shaders without verified kCacheBuild provenance "
            "(pass --observed-build e3c879ece65d8b89f3a3623e or --allow-unverified-key)"
        )
    dst_dir = stage_root / "redwood" / "share" / "hakios-metal-cache"
    dst_dir.mkdir(parents=True, exist_ok=True)
    staged = 0
    for item in report["files"]:
        fname = item["filename"]
        src_file = src_dir / fname
        atomic_install_file(src_file.read_bytes(), dst_dir / fname)
        staged += 1
    manifest = {
        "schema": "hakios-mac13-f43-shader-seed-v1",
        "kCacheBuild": observed_build or expected_build,
        "metal_cc": observed_cc if observed_cc is not None else expected_cc,
        "stage_struct_size": STAGE_STRUCT_SIZE,
        "kernel_struct_size": KERNEL_STRUCT_SIZE,
        "staged_count": staged,
        "valid_stages": report["valid_stages"],
        "valid_kernels": report["valid_kernels"],
        "total_bytes": report["total_bytes"],
        "top_shaders": report["top_shaders"],
    }
    atomic_install_file((json.dumps(manifest, indent=2) + "\n").encode("utf-8"), dst_dir / "MANIFEST.json")
    report["staged_dir"] = str(dst_dir)
    report["staged_count"] = staged
    return report


def run_selftest() -> int:
    def make_synthetic_stage(name: str = "fixed_frag_lpf_cpf", nwords: int = 16) -> bytes:
        buf = bytearray()
        buf += struct.pack("<I", MAGIC_STAGE)
        buf += bytes(STAGE_STRUCT_SIZE)
        buf += struct.pack("<I", nwords) + bytes(nwords * 4)
        buf += struct.pack("<I", 0)  # immediates
        buf += struct.pack("<I", 0)  # resources
        buf += struct.pack("<I", 0)  # varyings
        buf += struct.pack("<I", 0)  # samplers
        buf += struct.pack("<II", 0, 0)  # iboBase, writesMemory
        nb = name.encode("utf-8")
        buf += struct.pack("<I", len(nb)) + nb
        buf += struct.pack("<I", 0)  # listing
        return bytes(buf)

    def make_synthetic_kernel(name: str = "sum_rgba_columns", nwords: int = 12) -> bytes:
        buf = bytearray()
        buf += struct.pack("<I", MAGIC_KERNEL)
        buf += bytes(KERNEL_STRUCT_SIZE)
        buf += struct.pack("<I", nwords) + bytes(nwords * 4)
        buf += struct.pack("<I", 0)  # immediates
        buf += struct.pack("<I", 0)  # resources
        buf += struct.pack("<I", 0)  # samplers
        nb = name.encode("utf-8")
        buf += struct.pack("<I", len(nb)) + nb
        buf += struct.pack("<I", 0)  # listing
        buf += struct.pack("<III", 256, 1, 0)
        return bytes(buf)

    # 1. Stage + kernel valid parse
    s_bytes = make_synthetic_stage()
    ps = validate_stage_bytes(s_bytes, "0123456789abcdef0123456789abcdef.stage")
    assert ps.shader_name == "fixed_frag_lpf_cpf" and ps.num_words == 16

    k_bytes = make_synthetic_kernel()
    pk = validate_kernel_bytes(k_bytes, f"k{DARWIN_KERNEL_PREFIX_HEX}0123456789abcdef0123456789abcdef.kernel")
    assert pk.shader_name == "sum_rgba_columns" and pk.num_words == 12

    # 2. Corruption rejection (bad magic, truncated, trailing bytes)
    for bad in [b"XXXX" + s_bytes[4:], s_bytes[:-1], s_bytes + b"\x00"]:
        try:
            validate_stage_bytes(bad)
            raise AssertionError("expected ValueError for corrupt stage")
        except ValueError:
            pass

    # 3. FNV key sensitivity to kCacheBuild and metal_cc=220 vs 0
    k_f10_220 = compute_stage_cache_key(TARGET_CACHE_BUILD, b"AIR_DEMO", metal_cc=220)
    k_f10_0 = compute_stage_cache_key(TARGET_CACHE_BUILD, b"AIR_DEMO", metal_cc=0)
    k_other = compute_stage_cache_key("000000000000000000000000", b"AIR_DEMO", metal_cc=220)
    assert STAGE_NAME_RE.match(k_f10_220)
    assert k_f10_220 != k_f10_0
    assert k_f10_220 != k_other

    # 4. Legacy b-aqua detection & staging round-trip
    ok_legacy, notes_legacy = assess_key_compatibility(
        ["00bd96ec26b4701d85a5764e9f7623fc.stage"], None, None
    )
    assert not ok_legacy and any("INCOMPATIBLE_LEGACY_BAQUA_KEYS" in n for n in notes_legacy)

    with tempfile.TemporaryDirectory(prefix="f43_09_harvest_test_") as td:
        tdp = pathlib.Path(td)
        src = tdp / "src"
        root = tdp / "root"
        src.mkdir()
        (src / k_f10_220).write_bytes(s_bytes)
        (src / f"k{DARWIN_KERNEL_PREFIX_HEX}{k_f10_220[:-6]}.kernel").write_bytes(k_bytes)
        (src / f"{k_f10_220}.tmp.123.0").write_bytes(s_bytes)  # must be rejected
        res = stage_validated_shaders(
            src, root,
            observed_build=TARGET_CACHE_BUILD,
            observed_cc=TARGET_METAL_CC,
            expected_build=TARGET_CACHE_BUILD,
            expected_cc=TARGET_METAL_CC,
            allow_unverified_key=False,
        )
        assert res["staged_count"] == 2
        assert res["rejected_count"] == 1
        assert (root / "redwood" / "share" / "hakios-metal-cache" / k_f10_220).exists()
        assert (root / "redwood" / "share" / "hakios-metal-cache" / "MANIFEST.json").exists()

    print("[F43-09 HARVEST SELFTEST] PASS (HMCS/HMCK parser, corruption rejection, FNV kCacheBuild+metal_cc=220, legacy b-aqua guard, atomic staging)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="macOS 13.4 HakiosMetal shader cache harvester & validator (F43-09)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="Inspect local or SSH shader cache directory and verify compatibility")
    p_ins.add_argument("--dir", type=pathlib.Path, help="Local shader cache directory")
    p_ins.add_argument("--ssh-host", help="SSH host to pull a read-only inspection copy from (e.g. build)")
    p_ins.add_argument("--remote-dir", default="/mnt/ios27/b-aqua/hmcache", help="Remote cache directory")
    p_ins.add_argument("--user", help="SSH user")
    p_ins.add_argument("--port", type=int, help="SSH port")
    p_ins.add_argument("--proxy-jump", help="SSH ProxyJump host")
    p_ins.add_argument("--cache-build-file", type=pathlib.Path, help="Path to out/macos/cache-build")
    p_ins.add_argument("--observed-build", help="Observed kCacheBuild 24-hex hash")
    p_ins.add_argument("--observed-cc", type=int, help="Observed metal_cc value")
    p_ins.add_argument("--expected-build", default=TARGET_CACHE_BUILD)
    p_ins.add_argument("--expected-cc", type=int, default=TARGET_METAL_CC)

    p_pull = sub.add_parser("pull", help="Pull /private/var/db/hakios-metal-cache from a live macOS 13.4 boot")
    p_pull.add_argument("--ssh-host", required=True, help="Live macOS 13.4 USB-ECM IP/host (e.g. 10.11.0.2)")
    p_pull.add_argument("--remote-dir", default="/private/var/db/hakios-metal-cache")
    p_pull.add_argument("--user", default="root")
    p_pull.add_argument("--port", type=int)
    p_pull.add_argument("--proxy-jump", help="Optional SSH ProxyJump (e.g. phone-host)")
    p_pull.add_argument("--out-dir", required=True, type=pathlib.Path, help="Local harvest output directory")
    p_pull.add_argument("--stage-root", type=pathlib.Path, help="Optional staging root to populate <root>/redwood/share/hakios-metal-cache")
    p_pull.add_argument("--observed-build", default=TARGET_CACHE_BUILD)
    p_pull.add_argument("--observed-cc", type=int, default=TARGET_METAL_CC)
    p_pull.add_argument("--expected-build", default=TARGET_CACHE_BUILD)
    p_pull.add_argument("--expected-cc", type=int, default=TARGET_METAL_CC)

    p_stg = sub.add_parser("stage", help="Validate and stage harvested shaders into <root>/redwood/share/hakios-metal-cache")
    p_stg.add_argument("--src-dir", required=True, type=pathlib.Path)
    p_stg.add_argument("--stage-root", required=True, type=pathlib.Path)
    p_stg.add_argument("--observed-build")
    p_stg.add_argument("--observed-cc", type=int)
    p_stg.add_argument("--expected-build", default=TARGET_CACHE_BUILD)
    p_stg.add_argument("--expected-cc", type=int, default=TARGET_METAL_CC)
    p_stg.add_argument("--allow-unverified-key", action="store_true")

    sub.add_parser("selftest", help="Run built-in validator and staging self-tests")

    args = ap.parse_args()

    if args.cmd == "selftest":
        return run_selftest()

    if args.cmd == "inspect":
        obs_build = args.observed_build
        if obs_build is None and args.cache_build_file and args.cache_build_file.exists():
            obs_build = args.cache_build_file.read_text(encoding="utf-8").strip()
        if args.dir:
            rep = inspect_directory(args.dir, obs_build, args.observed_cc, args.expected_build, args.expected_cc)
        elif args.ssh_host:
            with tempfile.TemporaryDirectory(prefix="f43_09_inspect_") as td:
                pull_via_ssh(args.ssh_host, args.remote_dir, pathlib.Path(td), args.user, args.port, args.proxy_jump)
                rep = inspect_directory(pathlib.Path(td), obs_build, args.observed_cc, args.expected_build, args.expected_cc)
                rep["directory"] = f"{args.ssh_host}:{args.remote_dir}"
        else:
            ap.error("inspect requires --dir or --ssh-host")
        summary = {k: v for k, v in rep.items() if k != "files"}
        print(json.dumps(summary, indent=2))
        return 0 if rep["key_compatible"] else 2

    if args.cmd == "pull":
        pulled = pull_via_ssh(args.ssh_host, args.remote_dir, args.out_dir, args.user, args.port, args.proxy_jump)
        print(f"[F43-09 HARVEST] Pulled {pulled} candidate files from {args.ssh_host}:{args.remote_dir} -> {args.out_dir}")
        if args.stage_root:
            rep = stage_validated_shaders(
                args.out_dir, args.stage_root,
                observed_build=args.observed_build,
                observed_cc=args.observed_cc,
                expected_build=args.expected_build,
                expected_cc=args.expected_cc,
                allow_unverified_key=False,
            )
        else:
            rep = inspect_directory(args.out_dir, args.observed_build, args.observed_cc, args.expected_build, args.expected_cc)
        summary = {k: v for k, v in rep.items() if k != "files"}
        print(json.dumps(summary, indent=2))
        return 0 if rep["key_compatible"] else 2

    if args.cmd == "stage":
        rep = stage_validated_shaders(
            args.src_dir, args.stage_root,
            observed_build=args.observed_build,
            observed_cc=args.observed_cc,
            expected_build=args.expected_build,
            expected_cc=args.expected_cc,
            allow_unverified_key=args.allow_unverified_key,
        )
        summary = {k: v for k, v in rep.items() if k != "files"}
        print(json.dumps(summary, indent=2))
        return 0

    return 1


if __name__ == "__main__":
    sys.exit(main())

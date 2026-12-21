#!/usr/bin/env python3
"""
chainboot_meizu_v2.py — Upgraded AOSP boot.img v0 packer for Meizu PRO 7
(MT6757CD, 32 MiB boot partition) and Meizu MX6 (MT6797, 16 MiB boot partition).

Features:
  1. Exact zlib framing split of stock Image.gz-dtb into (gzip_stream,
     uncompressed ARM64 Linux Image, verbatim trailing DTB blob).
  2. Packs:
       gzip(meizu_mtkloader.bin | zero-pad to 0x40000 | stock Android Image
            [| align16 + XNUP payload (kernel + optional ramdisk)])
       + verbatim stock trailing DTB (bit-for-bit identical!)
  3. Patches loader's 64-byte ARM64 Linux Image header:
       +0x10 (image_size): 1 MiB-aligned span covering loader + Image + XNUP
       +0x28 (res2)      : byte length of stock uncompressed Android Image
       +0x30 (res3)      : byte offset of "XNUP" payload from _start (or 0)
  4. Recomputes AOSP v0 SHA-1 id digest over (kernel, ramdisk, second),
     enforces page alignment and verified per-target partition max size:
       - pro7: 33,554,432 B (32 MiB)
       - mx6 : 16,777,216 B (16 MiB)
  5. Runs a full round-trip self-verification pass on every generated image.
"""

from __future__ import annotations

import argparse
import dataclasses
import gzip
import hashlib
import struct
import sys
import zlib
from pathlib import Path
from typing import Optional, Tuple

ANDROID_BOOT_MAGIC = b"ANDROID!"
ARM64_IMAGE_MAGIC = b"ARM\x64"
FDT_MAGIC_BE = b"\xd0\x0d\xfe\xed"
XNUP_MAGIC = 0x50554E58  # "XNUP"

CHAIN_OFFSET = 0x40000  # 256 KiB loader window before stock Android Image
TARGET_MAX_BOOT_SIZE = {
    "pro7": 32 * 1024 * 1024,  # Verified stock pro7s boot.img = 33,554,432 B
    "mx6":  16 * 1024 * 1024,  # Verified stock m95 boot.img   = 16,777,216 B
}
AOSP_V0_HEADER_FMT = "<8s10I16s512s32s1024s"
AOSP_V0_HEADER_MIN_SIZE = struct.calcsize(AOSP_V0_HEADER_FMT)  # 1632 bytes


class BootImgError(ValueError):
    """Raised when a boot.img, loader binary, or XNUP payload fails validation."""


@dataclasses.dataclass
class BootImgV0:
    header_raw: bytes
    kernel_size: int
    kernel_addr: int
    ramdisk_size: int
    ramdisk_addr: int
    second_size: int
    second_addr: int
    tags_addr: int
    page_size: int
    header_version: int
    os_version: int
    name: bytes
    cmdline: bytes
    id_digest: bytes
    extra_cmdline: bytes
    kernel: bytes
    ramdisk: bytes
    second: bytes
    total_size: int


def pad_to(data: bytes, alignment: int) -> bytes:
    rem = len(data) % alignment
    return data if rem == 0 else data + (b"\x00" * (alignment - rem))


def page_align(size: int, page_size: int) -> int:
    return ((size + page_size - 1) // page_size) * page_size


def compute_aosp_v0_sha1(kernel: bytes, ramdisk: bytes, second: bytes) -> bytes:
    """Compute standard AOSP mkbootimg v0 SHA-1 id digest (20 B + 12 zero bytes)."""
    h = hashlib.sha1()
    for blob in (kernel, ramdisk, second):
        h.update(blob)
        h.update(struct.pack("<I", len(blob)))
    return h.digest() + (b"\x00" * 12)


def validate_fdt_blob(dtb: bytes) -> Tuple[int, int]:
    """Validate one or more concatenated Flattened Device Trees (FDTs)."""
    if len(dtb) < 40:
        raise BootImgError(f"trailing DTB too short ({len(dtb)} B)")

    off = 0
    count = 0
    while off < len(dtb):
        if count > 0 and all(b == 0 for b in dtb[off:]):
            break
        if off + 40 > len(dtb):
            raise BootImgError(f"truncated FDT #{count} header at 0x{off:x}")
        if dtb[off : off + 4] != FDT_MAGIC_BE:
            raise BootImgError(f"invalid FDT magic at 0x{off:x}: {dtb[off:off+4]!r}")
        totalsize = struct.unpack_from(">I", dtb, off + 4)[0]
        if totalsize < 40 or off + totalsize > len(dtb):
            raise BootImgError(f"invalid FDT #{count} totalsize={totalsize} at 0x{off:x}")
        off += totalsize
        count += 1

    if count == 0:
        raise BootImgError("no valid FDT found in trailing DTB blob")
    return count, off


def split_image_gz_dtb(kernel_blob: bytes) -> Tuple[bytes, bytes, bytes]:
    """Split Image.gz-dtb into (gzip_stream, uncompressed_arm64_image, verbatim_dtb)."""
    if len(kernel_blob) < 64 or kernel_blob[:2] != b"\x1f\x8b":
        raise BootImgError("stock kernel must begin with gzip magic (Image.gz-dtb)")

    decomp = zlib.decompressobj(16 + zlib.MAX_WBITS)
    try:
        uncompressed = decomp.decompress(kernel_blob) + decomp.flush()
    except zlib.error as exc:
        raise BootImgError(f"failed to decompress stock gzip kernel: {exc}") from exc

    trailing = decomp.unused_data
    gz_stream = kernel_blob[: len(kernel_blob) - len(trailing)]

    if len(uncompressed) < 64 or uncompressed[0x38:0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError("decompressed kernel missing ARM64 magic 'ARM\\x64' at +0x38")
    if not trailing:
        raise BootImgError("stock kernel has no trailing DTB (expected Image.gz-dtb)")

    fdt_rel = 0
    while fdt_rel < len(trailing) and trailing[fdt_rel] == 0:
        fdt_rel += 1
    if trailing[fdt_rel : fdt_rel + 4] != FDT_MAGIC_BE:
        raise BootImgError(f"trailing bytes do not start with FDT magic (got {trailing[:8]!r})")
    validate_fdt_blob(trailing[fdt_rel:])
    return gz_stream, uncompressed, trailing


def parse_boot_img_v0(data: bytes) -> BootImgV0:
    if len(data) < AOSP_V0_HEADER_MIN_SIZE or data[:8] != ANDROID_BOOT_MAGIC:
        raise BootImgError("not a valid AOSP ANDROID! boot image")

    (
        _magic,
        kernel_size,
        kernel_addr,
        ramdisk_size,
        ramdisk_addr,
        second_size,
        second_addr,
        tags_addr,
        page_size,
        header_version,
        os_version,
        name,
        cmdline,
        id_digest,
        extra_cmdline,
    ) = struct.unpack_from(AOSP_V0_HEADER_FMT, data, 0)

    if header_version != 0:
        raise BootImgError(f"expected boot.img header_version=0, got {header_version}")
    if page_size < 2048 or (page_size & (page_size - 1)) != 0:
        raise BootImgError(f"invalid page_size={page_size}")
    if len(data) < page_size:
        raise BootImgError("truncated boot.img header page")

    off = page_size
    if off + kernel_size > len(data):
        raise BootImgError("truncated kernel section")
    kernel = data[off : off + kernel_size]
    off += page_align(kernel_size, page_size)

    if off + ramdisk_size > len(data):
        raise BootImgError("truncated ramdisk section")
    ramdisk = data[off : off + ramdisk_size]
    off += page_align(ramdisk_size, page_size)

    if off + second_size > len(data):
        raise BootImgError("truncated second stage section")
    second = data[off : off + second_size]

    return BootImgV0(
        header_raw=data[:page_size],
        kernel_size=kernel_size,
        kernel_addr=kernel_addr,
        ramdisk_size=ramdisk_size,
        ramdisk_addr=ramdisk_addr,
        second_size=second_size,
        second_addr=second_addr,
        tags_addr=tags_addr,
        page_size=page_size,
        header_version=header_version,
        os_version=os_version,
        name=name,
        cmdline=cmdline,
        id_digest=id_digest,
        extra_cmdline=extra_cmdline,
        kernel=kernel,
        ramdisk=ramdisk,
        second=second,
        total_size=len(data),
    )


def build_xnup_payload(
    xnu_kernel: Optional[bytes] = None,
    xnu_ramdisk: Optional[bytes] = None,
) -> bytes:
    """Build 16-byte aligned HakiOS 'XNUP' container."""
    items = []
    if xnu_kernel is not None:
        items.append((b"kernel", xnu_kernel))
    if xnu_ramdisk is not None:
        items.append((b"ramdisk", xnu_ramdisk))
    if not items:
        return b""

    entries = bytearray()
    for name_bytes, blob in items:
        name_field = name_bytes + (b"\x00" * (16 - len(name_bytes)))
        entries += struct.pack("<16sII", name_field, len(blob), 0)
        entries += pad_to(blob, 16)
    entries += b"\x00" * 24  # zero terminator
    return struct.pack("<II", XNUP_MAGIC, len(entries)) + bytes(entries)


def validate_xnup_payload(payload: bytes) -> dict:
    if not payload:
        return {"entries": {}}
    if len(payload) < 8:
        raise BootImgError("XNUP payload shorter than 8 bytes")
    magic, psize = struct.unpack_from("<II", payload, 0)
    if magic != XNUP_MAGIC:
        raise BootImgError(f"bad XNUP magic 0x{magic:08x}")
    if 8 + psize > len(payload):
        raise BootImgError("XNUP declared size exceeds buffer")
    off = 8
    end = 8 + psize
    found = {}
    while off + 24 <= end:
        raw_name, esz, _res = struct.unpack_from("<16sII", payload, off)
        if raw_name[0] == 0:
            break
        ename = raw_name.split(b"\x00", 1)[0].decode("ascii", errors="strict")
        aligned = (esz + 15) & ~15
        if off + 24 + aligned > end:
            raise BootImgError(f"XNUP entry '{ename}' truncated")
        found[ename] = esz
        off += 24 + aligned
    return {"entries": found}


def pack_boot_img_v0(
    stock_bytes: bytes,
    loader_bytes: bytes,
    xnup_payload: bytes = b"",
    max_size: int = TARGET_MAX_BOOT_SIZE["pro7"],
    cmdline_append: str = "",
) -> bytes:
    stock = parse_boot_img_v0(stock_bytes)
    _stock_gz, stock_image, stock_dtb = split_image_gz_dtb(stock.kernel)

    if len(loader_bytes) < 64 or loader_bytes[0x38:0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError("loader binary missing ARM64 magic 'ARM\\x64' at +0x38")
    if len(loader_bytes) > CHAIN_OFFSET:
        raise BootImgError(f"loader ({len(loader_bytes)} B) exceeds CHAIN_OFFSET ({CHAIN_OFFSET} B)")

    validate_xnup_payload(xnup_payload)

    linux_image_size = struct.unpack_from("<Q", stock_image, 0x10)[0]
    if linux_image_size < len(stock_image):
        linux_image_size = len(stock_image)

    prog = bytearray(loader_bytes)
    payload_off = CHAIN_OFFSET + len(pad_to(stock_image, 16)) if xnup_payload else 0
    required_span = max(CHAIN_OFFSET + linux_image_size, payload_off + len(xnup_payload))
    rounded_image_size = (required_span + 0xFFFFF) & ~0xFFFFF

    struct.pack_into("<Q", prog, 0x10, rounded_image_size)
    struct.pack_into("<Q", prog, 0x28, len(stock_image))
    struct.pack_into("<Q", prog, 0x30, payload_off)

    uncomp = bytes(prog) + (b"\x00" * (CHAIN_OFFSET - len(prog))) + stock_image
    if xnup_payload:
        uncomp = pad_to(uncomp, 16) + xnup_payload

    new_gz = gzip.compress(uncomp, compresslevel=9, mtime=0)
    new_kernel = new_gz + stock_dtb

    hdr = bytearray(stock.header_raw)
    struct.pack_into("<I", hdr, 8, len(new_kernel))

    if cmdline_append:
        cur_cmd = stock.cmdline.split(b"\x00", 1)[0].decode("ascii", errors="strict")
        merged = (cur_cmd + " " + cmdline_append).strip().encode("ascii")
        if len(merged) >= 512:
            raise BootImgError(f"merged cmdline ({len(merged)} B) exceeds 511 B")
        hdr[64 : 64 + 512] = merged + (b"\x00" * (512 - len(merged)))

    hdr[576:608] = compute_aosp_v0_sha1(new_kernel, stock.ramdisk, stock.second)

    out_img = (
        bytes(hdr)
        + pad_to(new_kernel, stock.page_size)
        + pad_to(stock.ramdisk, stock.page_size)
        + pad_to(stock.second, stock.page_size)
    )

    if len(out_img) > max_size:
        raise BootImgError(
            f"packed boot.img ({len(out_img)} B) exceeds partition limit "
            f"({max_size} B) by {len(out_img) - max_size} B"
        )

    verify_packed_boot_img(
        out_img,
        stock_bytes=stock_bytes,
        expected_xnup_len=len(xnup_payload),
        max_size=max_size,
    )
    return out_img


def verify_packed_boot_img(
    packed_bytes: bytes,
    stock_bytes: Optional[bytes] = None,
    expected_xnup_len: Optional[int] = None,
    max_size: int = TARGET_MAX_BOOT_SIZE["pro7"],
) -> dict:
    img = parse_boot_img_v0(packed_bytes)
    if len(packed_bytes) % img.page_size != 0:
        raise BootImgError("output boot.img size is not page-aligned")
    if len(packed_bytes) > max_size:
        raise BootImgError(f"boot.img ({len(packed_bytes)} B) exceeds max_size ({max_size} B)")

    expected_sha = compute_aosp_v0_sha1(img.kernel, img.ramdisk, img.second)
    if img.id_digest != expected_sha:
        raise BootImgError("AOSP v0 SHA-1 mismatch in packed image")

    gz_stream, uncomp, trailing_dtb = split_image_gz_dtb(img.kernel)
    fdt_rel = 0
    while fdt_rel < len(trailing_dtb) and trailing_dtb[fdt_rel] == 0:
        fdt_rel += 1
    fdt_count, _ = validate_fdt_blob(trailing_dtb[fdt_rel:])

    if len(uncomp) < CHAIN_OFFSET + 64:
        raise BootImgError("decompressed blob too small")
    if uncomp[0x38:0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError("loader ARM64 magic missing at +0x38")
    if uncomp[CHAIN_OFFSET + 0x38 : CHAIN_OFFSET + 0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError("stock Android ARM64 magic missing at CHAIN_OFFSET+0x38")

    hdr_img_sz = struct.unpack_from("<Q", uncomp, 0x10)[0]
    res2_len = struct.unpack_from("<Q", uncomp, 0x28)[0]
    res3_off = struct.unpack_from("<Q", uncomp, 0x30)[0]

    if res2_len == 0 or CHAIN_OFFSET + res2_len > len(uncomp):
        raise BootImgError("invalid res2 Android Image length")

    xnup_len = 0
    xnup_entries = {}
    if res3_off != 0:
        if (res3_off & 15) != 0 or res3_off >= len(uncomp):
            raise BootImgError("invalid res3 XNUP offset")
        xnup_slice = uncomp[res3_off:]
        xnup_entries = validate_xnup_payload(xnup_slice)["entries"]
        xnup_len = len(xnup_slice)

    if expected_xnup_len is not None and xnup_len != expected_xnup_len:
        raise BootImgError(f"XNUP size mismatch: got {xnup_len}, expected {expected_xnup_len}")
    if hdr_img_sz < len(uncomp):
        raise BootImgError("loader header image_size smaller than uncompressed blob")

    if stock_bytes is not None:
        stock = parse_boot_img_v0(stock_bytes)
        _, stock_image, stock_dtb = split_image_gz_dtb(stock.kernel)
        if trailing_dtb != stock_dtb:
            raise BootImgError("trailing DTB does NOT match stock byte-for-byte")
        if uncomp[CHAIN_OFFSET : CHAIN_OFFSET + res2_len] != stock_image:
            raise BootImgError("embedded stock Android Image does NOT match stock byte-for-byte")
        if img.ramdisk != stock.ramdisk or img.second != stock.second:
            raise BootImgError("ramdisk or second stage does NOT match stock byte-for-byte")

    return {
        "total_size": len(packed_bytes),
        "headroom_bytes": max_size - len(packed_bytes),
        "max_size": max_size,
        "page_size": img.page_size,
        "kernel_size": img.kernel_size,
        "gz_size": len(gz_stream),
        "uncompressed_size": len(uncomp),
        "android_image_size": res2_len,
        "xnup_offset": res3_off,
        "xnup_size": xnup_len,
        "xnup_entries": xnup_entries,
        "dtb_size": len(trailing_dtb),
        "dtb_count": fdt_count,
        "dtb_sha256": hashlib.sha256(trailing_dtb).hexdigest(),
        "ramdisk_size": img.ramdisk_size,
        "sha1": img.id_digest[:20].hex(),
    }


def inspect_boot_img(path: Path) -> int:
    data = path.read_bytes()
    img = parse_boot_img_v0(data)
    computed = compute_aosp_v0_sha1(img.kernel, img.ramdisk, img.second)
    sha_ok = img.id_digest == computed
    gz, uncomp, dtb = split_image_gz_dtb(img.kernel)
    fdt_rel = 0
    while fdt_rel < len(dtb) and dtb[fdt_rel] == 0:
        fdt_rel += 1
    fdt_count, _ = validate_fdt_blob(dtb[fdt_rel:])
    cmd = img.cmdline.split(b"\x00", 1)[0].decode("ascii", errors="replace")

    print(f"File          : {path} ({len(data)} B / {len(data) / 1048576:.2f} MiB)")
    print(f"Header        : AOSP v{img.header_version}, page_size={img.page_size}")
    print(f"Addresses     : kernel=0x{img.kernel_addr:08x} ramdisk=0x{img.ramdisk_addr:08x} tags=0x{img.tags_addr:08x}")
    print(f"Kernel blob   : {img.kernel_size} B (gz={len(gz)} B, uncomp={len(uncomp)} B, DTB={len(dtb)} B [{fdt_count} FDT])")
    print(f"Ramdisk/Sec   : ramdisk={img.ramdisk_size} B, second={img.second_size} B")
    print(f"SHA-1 id      : {img.id_digest[:20].hex()} ({'OK' if sha_ok else 'STALE_IN_STOCK'})")
    print(f"DTB SHA-256   : {hashlib.sha256(dtb).hexdigest()}")
    print(f"Cmdline       : {cmd}")
    return 0


def main(argv: Optional[list[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="Meizu PRO 7 / MX6 AOSP boot.img v0 packer (MZ03 v2)"
    )
    ap.add_argument("--target", choices=("pro7", "mx6"), default="pro7",
                    help="Target device for default partition size cap (pro7=32MiB, mx6=16MiB)")
    ap.add_argument("--inspect", type=Path, help="Inspect a stock or packed boot.img v0")
    ap.add_argument("--verify-only", type=Path, help="Verify a packed boot.img v0")
    ap.add_argument("--stock", type=Path, help="Stock Meizu boot.img v0")
    ap.add_argument("--loader", type=Path, help="Flat AArch64 meizu_mtkloader.bin")
    ap.add_argument("--out", type=Path, help="Output packed boot.img path")
    ap.add_argument("--payload", type=Path, help="Pre-packed XNUP payload binary")
    ap.add_argument("--xnu-kernel", type=Path, help="XNU Mach-O64 kernel for XNUP")
    ap.add_argument("--xnu-ramdisk", type=Path, help="Optional ramdisk for XNUP")
    ap.add_argument("--cmdline-append", default="", help="Optional cmdline suffix")
    ap.add_argument("--max-size", type=int, default=None,
                    help="Override max partition size in bytes")

    args = ap.parse_args(argv)
    max_size = args.max_size if args.max_size is not None else TARGET_MAX_BOOT_SIZE[args.target]

    try:
        if args.inspect is not None:
            return inspect_boot_img(args.inspect)

        if args.verify_only is not None:
            packed = args.verify_only.read_bytes()
            stock = args.stock.read_bytes() if args.stock else None
            info = verify_packed_boot_img(packed, stock_bytes=stock, max_size=max_size)
            print(
                f"VERIFY OK [{args.target}]: {info['total_size']} B / {max_size} B "
                f"(headroom={info['headroom_bytes']} B, dtb={info['dtb_size']} B, "
                f"xnup={info['xnup_size']} B {info['xnup_entries']}, sha1={info['sha1']})"
            )
            return 0

        if args.stock is None or args.loader is None or args.out is None:
            ap.error("--stock, --loader, and --out are required for packing")
        if args.payload is not None and (args.xnu_kernel is not None or args.xnu_ramdisk is not None):
            ap.error("cannot combine --payload with --xnu-kernel / --xnu-ramdisk")

        if args.payload is not None:
            xnup = args.payload.read_bytes()
        elif args.xnu_kernel is not None or args.xnu_ramdisk is not None:
            xnup = build_xnup_payload(
                xnu_kernel=args.xnu_kernel.read_bytes() if args.xnu_kernel else None,
                xnu_ramdisk=args.xnu_ramdisk.read_bytes() if args.xnu_ramdisk else None,
            )
        else:
            xnup = b""

        stock_bytes = args.stock.read_bytes()
        loader_bytes = args.loader.read_bytes()
        out_bytes = pack_boot_img_v0(
            stock_bytes=stock_bytes,
            loader_bytes=loader_bytes,
            xnup_payload=xnup,
            max_size=max_size,
            cmdline_append=args.cmdline_append,
        )
        args.out.write_bytes(out_bytes)
        info = verify_packed_boot_img(
            out_bytes,
            stock_bytes=stock_bytes,
            expected_xnup_len=len(xnup),
            max_size=max_size,
        )
        print(
            f"PACKED & VERIFIED OK [{args.target}]: {args.out} "
            f"total={info['total_size']} B / {max_size} B (headroom={info['headroom_bytes']} B) "
            f"loader={len(loader_bytes)} B android_img={info['android_image_size']} B "
            f"xnup={info['xnup_size']} B {info['xnup_entries']} gz={info['gz_size']} B "
            f"dtb={info['dtb_size']} B [sha256={info['dtb_sha256'][:16]}...] sha1={info['sha1']}"
        )
        return 0
    except (BootImgError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

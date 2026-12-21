#!/usr/bin/env python3
"""
chainboot-meizu.py — Android boot.img v0 packer for Meizu PRO 7 (MT6757CD)
and Meizu MX6 (MT6797) HakiOS Stage-1 mtkloader.

Unlike upstream HakiOS chainboot.py (which requires boot header v2), stock
Nougat-era Meizu boot images use AOSP boot_img_hdr_v0 ("ANDROID!", 2048 B or
4096 B page, Image.gz-dtb with trailing stock FDT appended directly after the
gzip stream).

What this tool does:
  1. Parses a stock Meizu boot.img v0 ("ANDROID!") and verifies header layout.
  2. Splits stock Image.gz-dtb into (gzip_stream, trailing_dtb) via exact zlib
     stream framing (no brittle heuristic byte scans), preserving the exact
     trailing stock DTB(s) verbatim (bit-for-bit!).
  3. Decompresses stock gzip_stream -> verifies stock ARM64 Linux Image magic.
  4. Packs:
       gzip(meizu_stage1.bin | zero-pad to 0x40000 | stock Android Image
            [| align16 + XNUP payload])
       + trailing_stock_dtb (verbatim!)
     and patches Stage-1's ARM64 Image header:
       +0x10 (image_size): 1 MiB-aligned span covering Stage-1 + Image + XNUP
       +0x28 (res2)      : byte length of stock uncompressed Android Image
       +0x30 (res3)      : byte offset of "XNUP" payload from _start (or 0)
  5. Rebuilds the AOSP v0 header, recomputes the SHA-1 id digest over
     (kernel, ramdisk, second) with LE uint32 length tags, enforces page
     alignment and max partition size, and runs a complete round-trip
     self-verification pass on the generated boot.img!

Usage examples:
  # Milestone 0 (Stage-1 diagnostic banner + stock Android chain fallback):
  ./chainboot-meizu.py --stock stock_boot.img --stage1 meizu_stage1_pro7.bin \\
                       --out m0_pro7_boot.img

  # Milestone 1 (with XNU kernel + optional ramdisk packed as XNUP payload):
  ./chainboot-meizu.py --stock stock_boot.img --stage1 meizu_stage1_mx6.bin \\
                       --xnu-kernel mach_kernel --xnu-ramdisk ramdisk.dmg \\
                       --out m1_mx6_boot.img

  # Inspect or verify an existing boot.img v0:
  ./chainboot-meizu.py --inspect stock_boot.img
  ./chainboot-meizu.py --verify-only m0_pro7_boot.img --stock stock_boot.img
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

CHAIN_OFFSET = 0x40000  # 256 KiB pad before stock Android Image
DEFAULT_MAX_BOOT_SIZE = 32 * 1024 * 1024  # 32 MiB boot partition safety cap
AOSP_V0_HEADER_FMT = "<8s10I16s512s32s1024s"
AOSP_V0_HEADER_MIN_SIZE = struct.calcsize(AOSP_V0_HEADER_FMT)  # 1632 bytes


class BootImgError(ValueError):
    """Raised when a boot.img, Stage-1 binary, or XNUP payload fails validation."""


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
    if alignment <= 0:
        raise ValueError("alignment must be positive")
    rem = len(data) % alignment
    return data if rem == 0 else data + (b"\x00" * (alignment - rem))


def page_align(size: int, page_size: int) -> int:
    return ((size + page_size - 1) // page_size) * page_size


def compute_aosp_v0_sha1(kernel: bytes, ramdisk: bytes, second: bytes) -> bytes:
    """Compute standard AOSP mkbootimg v0 SHA-1 id digest (padded to 32 B)."""
    h = hashlib.sha1()
    for blob in (kernel, ramdisk, second):
        h.update(blob)
        h.update(struct.pack("<I", len(blob)))
    return h.digest() + (b"\x00" * 12)


def validate_fdt_blob(dtb: bytes) -> Tuple[int, int]:
    """
    Validate one or more concatenated Flattened Device Trees (FDTs).
    Returns (fdt_count, total_consumed_bytes).
    """
    if len(dtb) < 40:
        raise BootImgError(f"trailing DTB too short ({len(dtb)} B)")

    off = 0
    count = 0
    while off < len(dtb):
        # Allow trailing zero padding after at least one valid FDT.
        if count > 0 and all(b == 0 for b in dtb[off:]):
            break
        if off + 40 > len(dtb):
            raise BootImgError(
                f"truncated FDT #{count} header at offset 0x{off:x} (len={len(dtb)})"
            )
        if dtb[off : off + 4] != FDT_MAGIC_BE:
            raise BootImgError(
                f"invalid FDT magic at offset 0x{off:x}: {dtb[off:off+4]!r}"
            )
        totalsize = struct.unpack_from(">I", dtb, off + 4)[0]
        if totalsize < 40 or off + totalsize > len(dtb):
            raise BootImgError(
                f"invalid FDT #{count} totalsize={totalsize} at offset 0x{off:x} "
                f"(remaining={len(dtb) - off})"
            )
        off += totalsize
        count += 1

    if count == 0:
        raise BootImgError("no valid FDT found in trailing DTB blob")
    return count, off


def split_image_gz_dtb(kernel_blob: bytes) -> Tuple[bytes, bytes, bytes]:
    """
    Split a MediaTek/AOSP Image.gz-dtb kernel blob into:
      (gzip_stream_bytes, uncompressed_arm64_image, verbatim_trailing_dtb)

    Uses zlib.decompressobj(16 + MAX_WBITS) so the exact end of the gzip
    member (CRC32 + ISIZE) determines the split boundary with zero false
    positives from compressed bytes.
    """
    if len(kernel_blob) < 64:
        raise BootImgError(f"kernel blob too short ({len(kernel_blob)} B)")
    if kernel_blob[:2] != b"\x1f\x8b":
        raise BootImgError(
            "stock kernel does not begin with gzip magic (0x1f 0x8b); "
            "expected Image.gz-dtb"
        )

    decomp = zlib.decompressobj(16 + zlib.MAX_WBITS)
    try:
        uncompressed = decomp.decompress(kernel_blob) + decomp.flush()
    except zlib.error as exc:
        raise BootImgError(f"failed to decompress stock gzip kernel: {exc}") from exc

    trailing = decomp.unused_data
    gz_len = len(kernel_blob) - len(trailing)
    gz_stream = kernel_blob[:gz_len]

    if len(uncompressed) < 64 or uncompressed[0x38:0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError(
            "decompressed stock kernel is not a valid ARM64 Linux Image "
            "(missing 'ARM\\x64' at +0x38)"
        )

    if not trailing:
        raise BootImgError(
            "stock kernel has no trailing DTB after gzip stream; "
            "Meizu v0 boot.img requires Image.gz-dtb"
        )

    # Some packers insert a small zero-pad between gzip end and FDT magic.
    fdt_rel = 0
    while fdt_rel < len(trailing) and trailing[fdt_rel] == 0:
        fdt_rel += 1
    if trailing[fdt_rel : fdt_rel + 4] != FDT_MAGIC_BE:
        raise BootImgError(
            f"bytes after gzip stream do not start with FDT magic 0xd00dfeed "
            f"(got {trailing[:8]!r})"
        )
    # Validate FDT structure (starting at fdt_rel), while preserving the exact
    # trailing bytes verbatim (including any alignment pad LK may expect).
    validate_fdt_blob(trailing[fdt_rel:])
    return gz_stream, uncompressed, trailing


def parse_boot_img_v0(data: bytes) -> BootImgV0:
    if len(data) < AOSP_V0_HEADER_MIN_SIZE:
        raise BootImgError(f"boot.img too small ({len(data)} B)")

    if data[:8] != ANDROID_BOOT_MAGIC:
        raise BootImgError(f"not an Android boot image (magic={data[:8]!r})")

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
        raise BootImgError(
            f"unsupported boot.img header_version={header_version} (expected 0 "
            f"for Meizu PRO 7 / MX6)"
        )

    if page_size < 2048 or (page_size & (page_size - 1)) != 0:
        raise BootImgError(f"invalid page_size={page_size} (must be power of 2 >= 2048)")

    if len(data) < page_size:
        raise BootImgError(f"boot.img truncated inside header page ({len(data)} < {page_size})")

    off = page_size
    k_end = off + kernel_size
    if k_end > len(data):
        raise BootImgError(f"kernel truncated ({k_end} > {len(data)})")
    kernel = data[off:k_end]
    off += page_align(kernel_size, page_size)

    r_end = off + ramdisk_size
    if r_end > len(data):
        raise BootImgError(f"ramdisk truncated ({r_end} > {len(data)})")
    ramdisk = data[off:r_end]
    off += page_align(ramdisk_size, page_size)

    s_end = off + second_size
    if s_end > len(data):
        raise BootImgError(f"second stage truncated ({s_end} > {len(data)})")
    second = data[off:s_end]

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
    """
    Build a HakiOS-compatible 16-byte aligned "XNUP" payload container:
      struct payload_header { uint32_t magic ("XNUP"); uint32_t size; };
      repeated struct payload_entry { char name[16]; uint32_t size; uint32_t reserved; }
        + entry bytes padded to 16 B
      terminated by a 24-byte zero payload_entry.
    """
    entries = bytearray()
    items = []
    if xnu_kernel is not None:
        items.append((b"kernel", xnu_kernel))
    if xnu_ramdisk is not None:
        items.append((b"ramdisk", xnu_ramdisk))
    if not items:
        return b""

    for name_bytes, blob in items:
        if len(name_bytes) >= 16:
            raise BootImgError(f"XNUP entry name too long: {name_bytes!r}")
        name_field = name_bytes + (b"\x00" * (16 - len(name_bytes)))
        entries += struct.pack("<16sII", name_field, len(blob), 0)
        entries += pad_to(blob, 16)

    # Zero terminator entry
    entries += b"\x00" * 24
    header = struct.pack("<II", XNUP_MAGIC, len(entries))
    return header + bytes(entries)


def validate_xnup_payload(payload: bytes) -> None:
    if not payload:
        return
    if len(payload) < 8:
        raise BootImgError(f"XNUP payload too short ({len(payload)} B)")
    magic, psize = struct.unpack_from("<II", payload, 0)
    if magic != XNUP_MAGIC:
        raise BootImgError(f"invalid XNUP magic 0x{magic:08x} (expected 0x{XNUP_MAGIC:08x})")
    if 8 + psize > len(payload):
        raise BootImgError(
            f"XNUP declared size ({psize}) exceeds payload length ({len(payload) - 8})"
        )


def pack_boot_img_v0(
    stock_bytes: bytes,
    stage1_bytes: bytes,
    xnup_payload: bytes = b"",
    max_size: int = DEFAULT_MAX_BOOT_SIZE,
    cmdline_append: str = "",
) -> bytes:
    """Pack Stage-1 mtkloader + stock Android Image + optional XNUP + verbatim DTB."""
    stock = parse_boot_img_v0(stock_bytes)
    _stock_gz, stock_image, stock_dtb = split_image_gz_dtb(stock.kernel)

    if len(stage1_bytes) < 64 or stage1_bytes[0x38:0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError(
            "Stage-1 binary is not a valid ARM64 Image (missing 'ARM\\x64' at +0x38)"
        )
    if len(stage1_bytes) > CHAIN_OFFSET:
        raise BootImgError(
            f"Stage-1 binary ({len(stage1_bytes)} B) exceeds CHAIN_OFFSET ({CHAIN_OFFSET} B)"
        )

    validate_xnup_payload(xnup_payload)

    linux_image_size = struct.unpack_from("<Q", stock_image, 0x10)[0]
    if linux_image_size < len(stock_image):
        linux_image_size = len(stock_image)

    prog = bytearray(stage1_bytes)
    payload_off = CHAIN_OFFSET + len(pad_to(stock_image, 16)) if xnup_payload else 0
    required_span = max(
        CHAIN_OFFSET + linux_image_size,
        payload_off + len(xnup_payload),
    )
    rounded_image_size = (required_span + 0xFFFFF) & ~0xFFFFF

    # Patch Stage-1 ARM64 Image header fields (matches mtkloader/start.S & chainboot.py).
    struct.pack_into("<Q", prog, 0x10, rounded_image_size)
    struct.pack_into("<Q", prog, 0x28, len(stock_image))
    struct.pack_into("<Q", prog, 0x30, payload_off)

    uncompressed_blob = bytes(prog) + (b"\x00" * (CHAIN_OFFSET - len(prog))) + stock_image
    if xnup_payload:
        uncompressed_blob = pad_to(uncompressed_blob, 16) + xnup_payload

    compressed_kernel = gzip.compress(uncompressed_blob, compresslevel=9, mtime=0)
    # Re-append the exact stock DTB verbatim so LK passes x0 = dtb_pa!
    new_kernel = compressed_kernel + stock_dtb

    hdr = bytearray(stock.header_raw)
    struct.pack_into("<I", hdr, 8, len(new_kernel))

    if cmdline_append:
        cur_cmd = stock.cmdline.split(b"\x00", 1)[0].decode("ascii", errors="strict")
        merged = (cur_cmd + " " + cmdline_append).strip().encode("ascii")
        if len(merged) >= 512:
            raise BootImgError(f"merged cmdline exceeds 511 bytes ({len(merged)} B)")
        hdr[64 : 64 + 512] = merged + (b"\x00" * (512 - len(merged)))

    new_sha = compute_aosp_v0_sha1(new_kernel, stock.ramdisk, stock.second)
    hdr[576:608] = new_sha

    out_img = (
        bytes(hdr)
        + pad_to(new_kernel, stock.page_size)
        + pad_to(stock.ramdisk, stock.page_size)
        + pad_to(stock.second, stock.page_size)
    )

    if len(out_img) > max_size:
        raise BootImgError(
            f"packed boot.img ({len(out_img)} B) exceeds max partition size "
            f"({max_size} B) by {len(out_img) - max_size} B"
        )

    # Full round-trip self-verification before returning!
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
    max_size: int = DEFAULT_MAX_BOOT_SIZE,
) -> dict:
    """
    Comprehensively verify a packed Meizu boot.img v0:
      - Header magic, v0 version, page alignment, partition size limit
      - AOSP v0 SHA-1 digest match
      - Exact Image.gz-dtb split & FDT structural validity
      - ARM64 header magic at +0x38 and stock ARM64 Image magic at CHAIN_OFFSET+0x38
      - res2 / res3 / image_size consistency and XNUP magic (if present)
      - Bit-for-bit equality of trailing DTB, stock Image, ramdisk, and second
        against stock_bytes (when provided).
    """
    img = parse_boot_img_v0(packed_bytes)

    if len(packed_bytes) % img.page_size != 0:
        raise BootImgError(
            f"boot.img size ({len(packed_bytes)}) is not a multiple of page_size ({img.page_size})"
        )
    if len(packed_bytes) > max_size:
        raise BootImgError(
            f"boot.img size ({len(packed_bytes)}) exceeds max_size ({max_size})"
        )

    expected_sha = compute_aosp_v0_sha1(img.kernel, img.ramdisk, img.second)
    if img.id_digest != expected_sha:
        raise BootImgError(
            f"AOSP v0 SHA-1 id mismatch: header={img.id_digest[:20].hex()} "
            f"computed={expected_sha[:20].hex()}"
        )

    gz_stream, uncomp, trailing_dtb = split_image_gz_dtb(img.kernel)
    fdt_rel = 0
    while fdt_rel < len(trailing_dtb) and trailing_dtb[fdt_rel] == 0:
        fdt_rel += 1
    fdt_count, _ = validate_fdt_blob(trailing_dtb[fdt_rel:])

    if len(uncomp) < CHAIN_OFFSET + 64:
        raise BootImgError(
            f"decompressed kernel too small ({len(uncomp)} B) to hold Stage-1 + Android Image"
        )
    if uncomp[0x38:0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError("Stage-1 ARM64 magic missing at +0x38")
    if uncomp[CHAIN_OFFSET + 0x38 : CHAIN_OFFSET + 0x3C] != ARM64_IMAGE_MAGIC:
        raise BootImgError(f"stock Android Image ARM64 magic missing at +0x{CHAIN_OFFSET + 0x38:x}")

    hdr_image_size = struct.unpack_from("<Q", uncomp, 0x10)[0]
    res2_android_len = struct.unpack_from("<Q", uncomp, 0x28)[0]
    res3_xnup_off = struct.unpack_from("<Q", uncomp, 0x30)[0]

    if res2_android_len == 0 or CHAIN_OFFSET + res2_android_len > len(uncomp):
        raise BootImgError(
            f"invalid res2 Android Image length ({res2_android_len}) vs blob ({len(uncomp)})"
        )

    xnup_len = 0
    if res3_xnup_off != 0:
        if (res3_xnup_off & 15) != 0:
            raise BootImgError(f"res3 XNUP offset 0x{res3_xnup_off:x} not 16-byte aligned")
        if res3_xnup_off >= len(uncomp):
            raise BootImgError(f"res3 XNUP offset 0x{res3_xnup_off:x} out of bounds")
        xnup_slice = uncomp[res3_xnup_off:]
        validate_xnup_payload(xnup_slice)
        xnup_len = len(xnup_slice)

    if expected_xnup_len is not None and xnup_len != expected_xnup_len:
        raise BootImgError(
            f"XNUP length mismatch: got {xnup_len}, expected {expected_xnup_len}"
        )

    if hdr_image_size < len(uncomp):
        raise BootImgError(
            f"Stage-1 image_size (0x{hdr_image_size:x}) < uncompressed blob ({len(uncomp)})"
        )

    if stock_bytes is not None:
        stock = parse_boot_img_v0(stock_bytes)
        _, stock_image, stock_dtb = split_image_gz_dtb(stock.kernel)
        if trailing_dtb != stock_dtb:
            raise BootImgError("preserved trailing DTB does NOT match stock DTB byte-for-byte!")
        embedded_android = uncomp[CHAIN_OFFSET : CHAIN_OFFSET + res2_android_len]
        if embedded_android != stock_image:
            raise BootImgError("embedded stock Android Image does NOT match stock byte-for-byte!")
        if img.ramdisk != stock.ramdisk:
            raise BootImgError("ramdisk does NOT match stock byte-for-byte!")
        if img.second != stock.second:
            raise BootImgError("second stage does NOT match stock byte-for-byte!")

    return {
        "total_size": len(packed_bytes),
        "page_size": img.page_size,
        "kernel_size": img.kernel_size,
        "gz_size": len(gz_stream),
        "uncompressed_size": len(uncomp),
        "android_image_size": res2_android_len,
        "xnup_offset": res3_xnup_off,
        "xnup_size": xnup_len,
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
    print(f"File          : {path} ({len(data)} bytes)")
    print(f"Header        : AOSP v{img.header_version}, page_size={img.page_size}")
    print(f"Addresses     : kernel=0x{img.kernel_addr:08x} ramdisk=0x{img.ramdisk_addr:08x} "
          f"tags=0x{img.tags_addr:08x}")
    print(f"Kernel blob   : {img.kernel_size} B (gz={len(gz)} B, Image={len(uncomp)} B, "
          f"DTB={len(dtb)} B [{fdt_count} FDT(s)])")
    print(f"Ramdisk/Sec   : ramdisk={img.ramdisk_size} B, second={img.second_size} B")
    print(f"SHA-1 id      : {img.id_digest[:20].hex()} ({'OK' if sha_ok else 'MISMATCH'})")
    print(f"DTB SHA-256   : {hashlib.sha256(dtb).hexdigest()}")
    print(f"Cmdline       : {cmd}")
    return 0 if sha_ok else 1


def main(argv: Optional[list[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="Meizu PRO 7 / MX6 Android boot.img v0 Stage-1 mtkloader packer"
    )
    ap.add_argument("--inspect", type=Path, help="Inspect a stock or packed boot.img v0")
    ap.add_argument("--verify-only", type=Path, help="Verify a packed boot.img v0")
    ap.add_argument("--stock", type=Path, help="Path to stock Meizu boot.img (header v0)")
    ap.add_argument("--stage1", type=Path, help="Path to flat AArch64 meizu_stage1.bin")
    ap.add_argument("--out", type=Path, help="Output boot.img path")
    ap.add_argument("--payload", type=Path, help="Pre-packed XNUP payload binary")
    ap.add_argument("--xnu-kernel", type=Path, help="XNU Mach-O kernel to wrap into XNUP")
    ap.add_argument("--xnu-ramdisk", type=Path, help="Optional ramdisk to wrap into XNUP")
    ap.add_argument(
        "--cmdline-append",
        default="",
        help="Optional extra tokens to append to boot.img cmdline",
    )
    ap.add_argument(
        "--max-size",
        type=int,
        default=DEFAULT_MAX_BOOT_SIZE,
        help=f"Maximum allowed boot.img size in bytes (default {DEFAULT_MAX_BOOT_SIZE})",
    )

    args = ap.parse_args(argv)

    try:
        if args.inspect is not None:
            return inspect_boot_img(args.inspect)

        if args.verify_only is not None:
            packed = args.verify_only.read_bytes()
            stock = args.stock.read_bytes() if args.stock else None
            info = verify_packed_boot_img(packed, stock_bytes=stock, max_size=args.max_size)
            print(
                f"VERIFY OK: {args.verify_only} ({info['total_size']} B, "
                f"page={info['page_size']}, dtb={info['dtb_size']} B [{info['dtb_count']} FDT], "
                f"xnup={info['xnup_size']} B, sha1={info['sha1']})"
            )
            return 0

        if args.stock is None or args.stage1 is None or args.out is None:
            ap.error("--stock, --stage1, and --out are required for packing")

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
        stage1_bytes = args.stage1.read_bytes()
        out_bytes = pack_boot_img_v0(
            stock_bytes=stock_bytes,
            stage1_bytes=stage1_bytes,
            xnup_payload=xnup,
            max_size=args.max_size,
            cmdline_append=args.cmdline_append,
        )
        args.out.write_bytes(out_bytes)
        info = verify_packed_boot_img(
            out_bytes,
            stock_bytes=stock_bytes,
            expected_xnup_len=len(xnup),
            max_size=args.max_size,
        )
        print(
            f"PACKED & VERIFIED OK: {args.out} ({info['total_size']} B, "
            f"stage1={len(stage1_bytes)} B, android_img={info['android_image_size']} B, "
            f"xnup={info['xnup_size']} B, gz={info['gz_size']} B, "
            f"dtb={info['dtb_size']} B verbatim [sha256={info['dtb_sha256'][:16]}...], "
            f"sha1={info['sha1']})"
        )
        return 0
    except (BootImgError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

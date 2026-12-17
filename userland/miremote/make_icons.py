#!/usr/bin/env python3
"""Generate crisp Mi Remote style AppIcon60x60@2x.png (120x120) and @3x.png (180x180) with pure stdlib."""
import math
import os
import struct
import sys
import zlib


def write_png(path, width, height, rgba_bytes):
    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xffffffff
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)
        raw.extend(rgba_bytes[y * stride:(y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def clamp01(v):
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)


def smoothstep(edge0, edge1, x):
    t = clamp01((x - edge0) / (edge1 - edge0))
    return t * t * (3.0 - 2.0 * t)


def sdf_rounded_rect(px, py, cx, cy, hw, hh, r):
    dx = abs(px - cx) - hw + r
    dy = abs(py - cy) - hh + r
    return math.hypot(max(dx, 0.0), max(dy, 0.0)) + min(max(dx, dy), 0.0) - r


def blend(dst, src, alpha):
    a = clamp01(alpha)
    return (
        dst[0] * (1.0 - a) + src[0] * a,
        dst[1] * (1.0 - a) + src[1] * a,
        dst[2] * (1.0 - a) + src[2] * a,
    )


def render_icon(size):
    buf = bytearray(size * size * 4)
    inv = 1.0 / size
    aa = 1.4 * inv

    for y in range(size):
        ny = (y + 0.5) * inv
        for x in range(size):
            nx = (x + 0.5) * inv
            # Mi Remote signature diagonal teal-emerald gradient
            t = clamp01(0.55 * ny + 0.45 * nx)
            r = 0.00 * (1 - t) + 0.00 * t
            g = 0.83 * (1 - t) + 0.51 * t
            b = 0.66 * (1 - t) + 0.58 * t
            # Subtle radial top highlight
            hl = math.exp(-((nx - 0.5) ** 2 + (ny - 0.18) ** 2) * 5.0) * 0.14
            col = (clamp01(r + hl), clamp01(g + hl), clamp01(b + hl))

            # 3 concentric IR waves radiating upward from (0.5, 0.37)
            wx = nx - 0.50
            wy = ny - 0.39
            if wy < -0.02:
                ang = math.atan2(-wy, wx)
                if 0.62 < ang < (math.pi - 0.62):
                    dist = math.hypot(wx, wy)
                    for rad, op in ((0.11, 0.95), (0.19, 0.80), (0.27, 0.62)):
                        band = abs(dist - rad)
                        a = 1.0 - smoothstep(0.017 - aa, 0.017 + aa, band)
                        col = blend(col, (1.0, 1.0, 1.0), a * op)

            # Remote body (rounded vertical pill at bottom center)
            d_body = sdf_rounded_rect(nx, ny, 0.50, 0.65, 0.165, 0.245, 0.065)
            a_body = 1.0 - smoothstep(-aa, aa, d_body)
            col = blend(col, (1.0, 1.0, 1.0), a_body * 0.97)

            if a_body > 0.05:
                # Red power button (top-left of remote)
                d_pwr = math.hypot(nx - 0.435, ny - 0.485) - 0.032
                col = blend(col, (0.95, 0.24, 0.24), (1.0 - smoothstep(-aa, aa, d_pwr)) * a_body)
                # Teal mute dot (top-right)
                d_m = math.hypot(nx - 0.565, ny - 0.485) - 0.024
                col = blend(col, (0.04, 0.62, 0.56), (1.0 - smoothstep(-aa, aa, d_m)) * a_body)
                # Central D-pad ring + center dot
                d_ring_o = math.hypot(nx - 0.50, ny - 0.625) - 0.088
                d_ring_i = math.hypot(nx - 0.50, ny - 0.625) - 0.042
                ring_a = (1.0 - smoothstep(-aa, aa, d_ring_o)) * smoothstep(-aa, aa, d_ring_i)
                col = blend(col, (0.04, 0.64, 0.58), ring_a * 0.28 * a_body)
                d_ok = math.hypot(nx - 0.50, ny - 0.625) - 0.030
                col = blend(col, (0.02, 0.56, 0.50), (1.0 - smoothstep(-aa, aa, d_ok)) * a_body)
                # Bottom 2 volume/channel bars
                d_b1 = sdf_rounded_rect(nx, ny, 0.435, 0.785, 0.032, 0.052, 0.022)
                d_b2 = sdf_rounded_rect(nx, ny, 0.565, 0.785, 0.032, 0.052, 0.022)
                col = blend(col, (0.04, 0.62, 0.56), (1.0 - smoothstep(-aa, aa, min(d_b1, d_b2))) * 0.45 * a_body)

            off = (y * size + x) * 4
            buf[off + 0] = int(clamp01(col[0]) * 255 + 0.5)
            buf[off + 1] = int(clamp01(col[1]) * 255 + 0.5)
            buf[off + 2] = int(clamp01(col[2]) * 255 + 0.5)
            buf[off + 3] = 255
    return bytes(buf)


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out_dir, exist_ok=True)
    for name, sz in (("AppIcon60x60@2x.png", 120), ("AppIcon60x60@3x.png", 180)):
        p = os.path.join(out_dir, name)
        write_png(p, sz, sz, render_icon(sz))
        print(f"wrote {p} ({sz}x{sz})")


if __name__ == "__main__":
    main()

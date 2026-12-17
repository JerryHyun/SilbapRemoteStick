#!/usr/bin/env python3
"""Turns lcd_preview's PPM files into PNGs (stdlib only: zlib + struct).

usage: to_png.py <ppm dir> <png dir> [scale=4]

For every NN_name_rR.ppm: NN_name_rR.png (scaled, nearest neighbour).  Plus contact sheets in the order of the scene
list: sheet_landscape.png (r0), sheet_portrait.png (r1), sheet_flipped.png (r2 and r3), and sheet_grey.png, the
landscape sheet in greyscale (luma), to check that no two scenes depend on colour alone to look different."""
import glob
import os
import struct
import sys
import zlib


def read_ppm(path):
    data = open(path, "rb").read()
    parts = data.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]


def write_png(path, w, h, rgb):
    raw = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(tag, body):
        c = struct.pack(">I", len(body)) + tag + body
        return c + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    open(path, "wb").write(png)


def scale(w, h, rgb, k):
    out = bytearray()
    for y in range(h):
        row = b"".join(rgb[(y * w + x) * 3:(y * w + x) * 3 + 3] * k for x in range(w))
        out += row * k
    return w * k, h * k, bytes(out)


def grey(rgb):
    out = bytearray(len(rgb))
    for i in range(0, len(rgb), 3):
        g = (299 * rgb[i] + 587 * rgb[i + 1] + 114 * rgb[i + 2]) // 1000
        out[i] = out[i + 1] = out[i + 2] = g
    return bytes(out)


def sheet(images, cols, k, gap=6):
    """images: list of (w, h, rgb) of one size, drawn on a mid-grey backdrop so black screens show their edge."""
    w, h, _ = images[0]
    rows = (len(images) + cols - 1) // cols
    W, H = cols * (w + gap) + gap, rows * (h + gap) + gap
    buf = bytearray(bytes([40, 44, 52]) * (W * H))
    for n, (iw, ih, rgb) in enumerate(images):
        ox, oy = gap + (n % cols) * (w + gap), gap + (n // cols) * (h + gap)
        for y in range(ih):
            o = ((oy + y) * W + ox) * 3
            buf[o:o + iw * 3] = rgb[y * iw * 3:(y + 1) * iw * 3]
    return W, H, bytes(buf)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    k = int(sys.argv[3]) if len(sys.argv) > 3 else 4
    os.makedirs(dst, exist_ok=True)
    by_rot = {0: [], 1: [], 2: [], 3: []}
    for path in sorted(glob.glob(os.path.join(src, "*.ppm"))):
        w, h, rgb = read_ppm(path)
        sw, sh, srgb = scale(w, h, rgb, k)
        write_png(os.path.join(dst, os.path.basename(path)[:-4] + ".png"), sw, sh, srgb)
        rot = int(path[-5])
        by_rot[rot].append((w, h, rgb))
    # a contact sheet shows the panel at 2x so 25 scenes stay viewable
    def sc(items, kk):
        return [scale(w, h, rgb, kk) for (w, h, rgb) in items]
    write_png(os.path.join(dst, "sheet_landscape.png"), *sheet(sc(by_rot[0], 2), 3, 2))
    write_png(os.path.join(dst, "sheet_grey.png"), *sheet([(w, h, grey(r)) for (w, h, r) in sc(by_rot[0], 2)], 3, 2))
    # portrait pictures are the landscape panel rotated: rotate them back for viewing (r1: 90 deg ccw, r3: cw)
    def unrot(img, rot):
        w, h, rgb = img
        px = [rgb[i:i + 3] for i in range(0, len(rgb), 3)]
        out = []
        if rot == 1:      # logical (x,y) was put at panel (159-y, x): logical x = py, logical y = 159-px
            for y in range(w):            # logical rows = panel columns reversed
                for x in range(h):
                    out.append(px[x * w + (w - 1 - y)])
            return h, w, b"".join(out)
        for y in range(w):                # r3: panel (y, 79-x)
            for x in range(h):
                out.append(px[(h - 1 - x) * w + y])
        return h, w, b"".join(out)
    port = [unrot(i, 1) for i in sc(by_rot[1], 2)]
    write_png(os.path.join(dst, "sheet_portrait.png"), *sheet(port, 6, 2))
    port3 = [unrot(i, 3) for i in sc(by_rot[3], 2)]
    write_png(os.path.join(dst, "sheet_portrait_r3.png"), *sheet(port3, 6, 2))
    write_png(os.path.join(dst, "sheet_upside_down.png"), *sheet(sc(by_rot[2], 2), 3, 2))
    print("wrote", dst)


if __name__ == "__main__":
    main()

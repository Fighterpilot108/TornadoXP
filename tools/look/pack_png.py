"""Turn tornado_look .raw frames into PNG stills and an animated PNG (stdlib only).

usage: python pack_png.py <dir>
  <name>.raw  -> <name>.png   (stills)
  anim_NN.raw -> tornado_loop.apng.png (looping APNG, 12 fps)
"""
import glob
import os
import struct
import sys
import zlib


def read_raw(path):
    with open(path, "rb") as f:
        w, h = struct.unpack("<ii", f.read(8))
        return w, h, f.read()


def chunk(tag, data):
    c = struct.pack(">I", len(data)) + tag + data
    return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def scanlines(w, h, rgb):
    stride = w * 3
    return b"".join(b"\x00" + rgb[y * stride:(y + 1) * stride] for y in range(h))


def ihdr(w, h, ctype=2):
    return chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0))


def write_png_rgba(path, w, h, rgba):
    stride = w * 4
    raw = b"".join(b"\x00" + rgba[y * stride:(y + 1) * stride] for y in range(h))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + ihdr(w, h, 6))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


def write_png(path, w, h, rgb):
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + ihdr(w, h))
        f.write(chunk(b"IDAT", zlib.compress(scanlines(w, h, rgb), 9)))
        f.write(chunk(b"IEND", b""))


def write_apng(path, frames, fps=12):
    w, h, _ = frames[0]
    seq = 0
    out = [b"\x89PNG\r\n\x1a\n", ihdr(w, h), chunk(b"acTL", struct.pack(">II", len(frames), 0))]
    for i, (_, _, rgb) in enumerate(frames):
        out.append(chunk(b"fcTL", struct.pack(">IIIIIHHBB", seq, w, h, 0, 0, 1, fps, 0, 0)))
        seq += 1
        data = zlib.compress(scanlines(w, h, rgb), 9)
        if i == 0:
            out.append(chunk(b"IDAT", data))
        else:
            out.append(chunk(b"fdAT", struct.pack(">I", seq) + data))
            seq += 1
    out.append(chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(b"".join(out))


def main():
    d = sys.argv[1]
    for p in sorted(glob.glob(os.path.join(d, "*.rgba"))):
        w, h, rgba = read_raw(p)
        write_png_rgba(p[:-5] + ".png", w, h, rgba)
        os.remove(p)
        print("png (rgba)", p[:-5] + ".png")
    anim = sorted(glob.glob(os.path.join(d, "anim_*.raw")))
    for p in sorted(glob.glob(os.path.join(d, "*.raw"))):
        if p in anim:
            continue
        w, h, rgb = read_raw(p)
        write_png(p[:-4] + ".png", w, h, rgb)
        os.remove(p)
        print("png", p[:-4] + ".png")
    if anim:
        frames = [read_raw(p) for p in anim]
        write_apng(os.path.join(d, "tornado_loop.apng.png"), frames)
        for p in anim:
            os.remove(p)
        print("apng", len(frames), "frames")


if __name__ == "__main__":
    main()

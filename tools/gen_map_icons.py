"""TornadoXP - icon sheet for the plugin's layer in X-Plane's map (src/map.cpp).

256 x 256 PNG, 8 x 8 cells of 32 px. Row 0 (top): tornado triangles EF0..EF5, hollow triangle (roping out),
white dot (storm centre). Row 1: dashes (red TOR, magenta PDS/emergency, grey ended, blue cell outline,
white arrow shaft), yellow track dot, cyan truth ring, white arrowhead. Dashes and the arrowhead point "up".
Row 2: storm from radar (orange ring), rotating storm from radar (magenta ring).
Row 3: SPC tornado outlook dashes 2% 5% 10% 15% 30% 45% 60% (SPC colours), CIG (black on white).
Usage: gen_map_icons.py <out.png>
"""
import math
import os
import struct
import sys
import zlib

N, C = 256, 32
EF = [(120, 200, 255), (70, 210, 70), (255, 225, 50), (255, 145, 30), (255, 45, 45), (230, 50, 230)]


def write_png(path, w, h, px):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += bytes(px[y * w * 4:(y + 1) * w * 4])

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(bytes(raw), 9)))
        f.write(chunk(b"IEND", b""))


px = bytearray(N * N * 4)


def put(x, y, rgb, a=1.0):
    if 0 <= x < N and 0 <= y < N:
        i = (y * N + x) * 4
        sa = a
        da = px[i + 3] / 255.0
        oa = sa + da * (1 - sa)
        if oa <= 0:
            return
        for k in range(3):
            px[i + k] = int((rgb[k] * sa + px[i + k] * da * (1 - sa)) / oa)
        px[i + 3] = int(oa * 255)


def cell(col, row, f):
    """f(u, v) -> (rgb, alpha) or None, u/v in -1..1 (v up), 4x supersampled."""
    for y in range(C):
        for x in range(C):
            acc, rgb = 0.0, (0, 0, 0)
            for sy in range(4):
                for sx in range(4):
                    u = ((x + (sx + 0.5) / 4) / C) * 2 - 1
                    v = 1 - ((y + (sy + 0.5) / 4) / C) * 2
                    r = f(u, v)
                    if r:
                        rgb, a = r
                        acc += a / 16
            if acc > 0:
                put(col * C + x, row * C + y, rgb, acc)


def tri_dist(u, v):
    """Signed distance-ish to an inverted triangle (point down), inside < 0."""
    # top edge at v = 0.75, apex at (0, -0.85): half-width 0.5 * (v + 0.85)
    return max(v - 0.75, (abs(u) - 0.5 * (v + 0.85)) / math.hypot(1.0, 0.5))


for i, col in enumerate(EF):
    cell(i, 0, lambda u, v, c=col: ((0, 0, 0), 1.0) if -0.14 < tri_dist(u, v) <= 0 else ((c, 1.0) if tri_dist(u, v) <= -0.14 else None))
cell(6, 0, lambda u, v: ((255, 255, 255), 1.0) if -0.16 < tri_dist(u, v) <= 0 else None)
cell(7, 0, lambda u, v: ((0, 0, 0), 1.0) if 0.5 < math.hypot(u, v) <= 0.68 else (((255, 255, 255), 1.0) if math.hypot(u, v) <= 0.5 else None))


def dash(rgb):
    return lambda u, v: (rgb, 1.0) if abs(u) <= 0.16 and abs(v) <= 0.62 else (((0, 0, 0), 0.6) if abs(u) <= 0.3 and abs(v) <= 0.74 else None)


cell(0, 1, dash((255, 40, 40)))
cell(1, 1, dash((240, 60, 240)))
cell(2, 1, dash((150, 150, 150)))
cell(3, 1, dash((90, 170, 255)))
cell(4, 1, dash((255, 255, 255)))
cell(5, 1, lambda u, v: ((255, 230, 60), 1.0) if math.hypot(u, v) <= 0.55 else (((0, 0, 0), 0.7) if math.hypot(u, v) <= 0.75 else None))
cell(6, 1, lambda u, v: ((60, 240, 255), 1.0) if 0.55 < math.hypot(u, v) <= 0.8 else None)
cell(7, 1, lambda u, v: ((255, 255, 255), 1.0) if (v <= 0.8 and v >= -0.6 and abs(u) <= (0.8 - v) * 0.6) else None)

def ring(rgb):
    return lambda u, v: (rgb, 1.0) if 0.42 < math.hypot(u, v) <= 0.7 else (((0, 0, 0), 0.8) if 0.3 < math.hypot(u, v) <= 0.82 else None)


cell(0, 2, ring((255, 150, 30)))
cell(1, 2, ring((240, 60, 240)))


# Row 3: SPC tornado outlook outlines (thinner dashes): 2% 5% 10% 15% 30% 45% 60%, CIG (black)
def thin_dash(rgb):
    return lambda u, v: (rgb, 1.0) if abs(u) <= 0.11 and abs(v) <= 0.55 else (((0, 0, 0), 0.5) if abs(u) <= 0.22 and abs(v) <= 0.66 else None)


for i, rgb in enumerate([(0, 160, 0), (150, 80, 40), (255, 210, 0), (255, 30, 30), (255, 0, 255), (150, 60, 240),
                         (40, 100, 200)]):
    cell(i, 3, thin_dash(rgb))
cell(7, 3, lambda u, v: ((10, 10, 10), 1.0) if abs(u) <= 0.12 and abs(v) <= 0.55 else (((255, 255, 255), 0.6) if abs(u) <= 0.24 and abs(v) <= 0.66 else None))

out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "map", "icons.png")
os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
write_png(out, N, N, px)
print("map icons written to " + out)

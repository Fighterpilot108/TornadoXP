"""County and state outlines for the Radar Station window -> map/counties.bin.

    python tools/make_counties.py            (reads scenario_cache/basemap/us-counties.json and us-states.json)

Source: US Census Bureau 2010 cartographic boundary files (counties 050, states 040, 1:20m), public domain,
as GeoJSON in scenario_cache/basemap. Format (little endian):
    "TXC1", uint32 count, then per line: uint8 kind (0 county, 1 state), uint32 n,
    float32 minLat, maxLat, minLon, maxLon, then n x (float32 lat, float32 lon)
Standard library only.
"""
import json, os, struct, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASE = os.path.join(ROOT, 'scenario_cache', 'basemap')
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'map', 'counties.bin')


def rings(geom):
    cs = geom['coordinates']
    if geom['type'] == 'Polygon':
        cs = [cs]
    for poly in cs:
        for ring in poly:
            yield ring


lines = []
for kind, name in ((0, 'us-counties.json'), (1, 'us-states.json')):
    for f in json.load(open(os.path.join(BASE, name), encoding='utf-8'))['features']:
        for r in rings(f['geometry']):
            if len(r) >= 2:
                lines.append((kind, r))
out = bytearray(b'TXC1' + struct.pack('<I', len(lines)))
pts = 0
for kind, r in lines:
    las = [p[1] for p in r]; los = [p[0] for p in r]
    out += struct.pack('<BI4f', kind, len(r), min(las), max(las), min(los), max(los))
    for lo, la in r:
        out += struct.pack('<2f', la, lo)
    pts += len(r)
os.makedirs(os.path.dirname(OUT), exist_ok=True)
open(OUT, 'wb').write(out)
print('%d lines, %d points, %d KB -> %s' % (len(lines), pts, len(out) // 1024, OUT))

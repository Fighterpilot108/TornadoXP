"""Build the plugin's siren list (sirens/sirens_us.txt), entirely offline from two local inputs:
  - sirens/osm_sirens_us.json: OpenStreetMap emergency=siren nodes in the US (Overpass download, ODbL)
  - sirens/towns_us.json: towns found in X-Plane's Global Scenery street network (build/tools/tornadoxp_towns.exe),
    each with its generated siren positions (one per 40 street km)
Rules (user 2026-12-05): every OSM siren is kept; X-Plane towns count only with >= 8 street km over >= 3 cells and
inside a US state; OpenStreetMap wins: no generated siren within 3 miles of any OSM siren.
Output lines: "lat lon src" (src o = OpenStreetMap, x = generated from X-Plane's streets). Stdlib only.

    python tools/sirens_build.py
"""
import json
import math
import os

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sd = os.path.join(root, 'sirens')
osm = json.load(open(os.path.join(sd, 'osm_sirens_us.json'), encoding='utf-8'))
towns = json.load(open(os.path.join(sd, 'towns_us.json'), encoding='utf-8'))['towns']
states = json.load(open(os.path.join(root, 'scenario_cache', 'basemap', 'us-states.json'), encoding='utf-8'))
SUPPRESS_KM = 3 * 1.609344
MIN_KM, MIN_CELLS = 8, 3


def in_ring(x, y, r):
    ins = False
    j = len(r) - 1
    for i in range(len(r)):
        xi, yi = r[i]
        xj, yj = r[j]
        if (yi > y) != (yj > y) and x < (xj - xi) * (y - yi) / (yj - yi + 1e-12) + xi:
            ins = not ins
        j = i
    return ins


polys = []
for f in states['features']:
    g = f['geometry']
    for poly in (g['coordinates'] if g['type'] == 'MultiPolygon' else [g['coordinates']]):
        r = poly[0]
        polys.append((min(p[0] for p in r), max(p[0] for p in r), min(p[1] for p in r), max(p[1] for p in r), r))


def in_us(lo, la):
    return any(x0 <= lo <= x1 and y0 <= la <= y1 and in_ring(lo, la, r) for x0, x1, y0, y1, r in polys)


o = [(e['lat'], e['lon']) for e in osm['elements']]
grid = {}
for la, lo in o:
    grid.setdefault((int(la // 0.1), int(lo // 0.1)), []).append((la, lo))


def near_osm(la, lo):
    k = math.cos(math.radians(la))
    for dr in (-1, 0, 1):
        for dc in (-1, 0, 1):
            for pla, plo in grid.get((int(la // 0.1) + dr, int(lo // 0.1) + dc), ()):
                dx = (plo - lo) * 111.32 * k
                dy = (pla - la) * 110.57
                if dx * dx + dy * dy <= SUPPRESS_KM * SUPPRESS_KM:
                    return True
    return False


gen = []
n_small = n_out = n_near = 0
for la, lo, area, skm, cells, sir in towns:
    if skm < MIN_KM or cells < MIN_CELLS:
        n_small += len(sir)
        continue
    if not in_us(lo, la):
        n_out += len(sir)
        continue
    for sla, slo in sir:
        if near_osm(sla, slo):
            n_near += 1
        else:
            gen.append((sla, slo))

out = os.path.join(sd, 'sirens_us.txt')
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('# TornadoXP outdoor warning sirens (US). lat lon src: o = OpenStreetMap (emergency=siren),\n')
    f.write('# x = generated from X-Plane Global Scenery streets. Built by tools/sirens_build.py.\n')
    f.write('# OpenStreetMap data (c) OpenStreetMap contributors, ODbL 1.0: '
            'https://www.openstreetmap.org/copyright (fetched %s)\n' % osm['osm3s']['timestamp_osm_base'][:10])
    for la, lo in o:
        f.write('%.5f %.5f o\n' % (la, lo))
    for la, lo in gen:
        f.write('%.5f %.5f x\n' % (la, lo))
print('%s: %d OSM + %d generated = %d sirens (generated dropped: %d small towns, %d outside US, %d within 3 mi of OSM); %.0f KB'
      % (out, len(o), len(gen), len(o) + len(gen), n_small, n_out, n_near, os.path.getsize(out) / 1024))

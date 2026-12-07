"""Build the plugin's siren list (sirens/sirens_us.txt), entirely offline from two local inputs:
  - sirens/osm_sirens_us.json: OpenStreetMap emergency=siren nodes in the US (Overpass download, ODbL)
  - sirens/towns_us.json: towns found in X-Plane's Global Scenery street network (build/tools/tornadoxp_towns.exe),
    each with its generated siren positions (one per 40 street km)
  - X-Plane's own airport database (Global Airports apt.dat): airports in a US state whose longest runway (land, any
    surface) is over 5,000 ft (user 2026-12-07)
Rules (user 2026-12-05): every OSM siren is kept; X-Plane towns count only with >= 8 street km over >= 3 cells and
inside a US state; OpenStreetMap wins: no generated siren within 3 miles of any OSM siren.
Airport sirens (user 2026-12-07): one per airport, at the control tower (apt.dat row 14, the tower position X-Plane
uses) if there is one, else 0.25 mi to the side of the longest runway's midpoint, on the side of the airport's
parking spots (row 1300 / old row 15; none: the right of the runway's first end). Always kept.
Output lines: "lat lon src" (src o = OpenStreetMap, x = generated from X-Plane's streets, a = airport). Stdlib only.

    python tools/sirens_build.py
"""
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scen_meta  # noqa: E402  (apt.dat path, runway surfaces)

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

AIRPORT_FT = 5000
SIDE_M = 0.25 * 1609.344


def airport_sirens():
    """[(lat, lon, id, how)] for every US land airport with a runway over AIRPORT_FT."""
    res, cur = [], None

    def done():
        if not cur or not cur['land'] or not cur['rwys']:
            return
        la1, lo1, la2, lo2, ft = max(cur['rwys'], key=lambda r: r[4])
        if ft <= AIRPORT_FT:
            return
        if cur['tower']:
            la, lo, how = cur['tower'][0], cur['tower'][1], 'tower'
        else:
            mla, mlo = (la1 + la2) / 2, (lo1 + lo2) / 2
            k = math.cos(math.radians(mla))
            ex, ny = (lo2 - lo1) * 111320.0 * k, (la2 - la1) * 111320.0  # along the runway (m east, m north)
            L = math.hypot(ex, ny) or 1.0
            rx, ry = ny / L, -ex / L  # right of the first end's direction (east, north)
            side = 1.0
            if cur['ramps']:
                cla = sum(q[0] for q in cur['ramps']) / len(cur['ramps'])
                clo = sum(q[1] for q in cur['ramps']) / len(cur['ramps'])
                if ((clo - mlo) * 111320.0 * k) * rx + ((cla - mla) * 111320.0) * ry < 0:
                    side = -1.0
            la = mla + side * ry * SIDE_M / 111320.0
            lo = mlo + side * rx * SIDE_M / (111320.0 * k)
            how = 'runway'
        if in_us(lo, la):
            res.append((la, lo, cur['id'], how))

    with open(scen_meta.APT, encoding='utf-8', errors='replace') as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] in ('1', '16', '17'):
                done()
                cur = {'land': p[0] == '1', 'id': p[4] if len(p) > 4 else '', 'rwys': [], 'tower': None, 'ramps': []}
            elif cur is None:
                continue
            elif p[0] == '100' and len(p) > 19:
                if scen_meta.surface(int(float(p[2]))) == 'water':
                    continue
                la1, lo1, la2, lo2 = float(p[9]), float(p[10]), float(p[18]), float(p[19])
                cur['rwys'].append((la1, lo1, la2, lo2, scen_meta.nm(la1, lo1, la2, lo2) * 6076.12))
            elif p[0] == '14' and len(p) > 2:
                cur['tower'] = (float(p[1]), float(p[2]))
            elif p[0] in ('1300', '15') and len(p) > 2:
                cur['ramps'].append((float(p[1]), float(p[2])))
    done()
    return res


aps = airport_sirens()
out = os.path.join(sd, 'sirens_us.txt')
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('# TornadoXP outdoor warning sirens (US). lat lon src: o = OpenStreetMap (emergency=siren),\n')
    f.write('# x = generated from X-Plane Global Scenery streets, a = airport with a runway over 5,000 ft (tower, or beside\n')
    f.write('# the longest runway; X-Plane apt.dat). Built by tools/sirens_build.py.\n')
    f.write('# OpenStreetMap data (c) OpenStreetMap contributors, ODbL 1.0: '
            'https://www.openstreetmap.org/copyright (fetched %s)\n' % osm['osm3s']['timestamp_osm_base'][:10])
    for la, lo in o:
        f.write('%.5f %.5f o\n' % (la, lo))
    for la, lo in gen:
        f.write('%.5f %.5f x\n' % (la, lo))
    for la, lo, _, _ in aps:
        f.write('%.5f %.5f a\n' % (la, lo))
print('%s: %d OSM + %d generated + %d airports (%d at the tower, %d beside the runway) = %d sirens '
      '(generated dropped: %d small towns, %d outside US, %d within 3 mi of OSM); %.0f KB'
      % (out, len(o), len(gen), len(aps), sum(1 for a in aps if a[3] == 'tower'), sum(1 for a in aps if a[3] == 'runway'),
         len(o) + len(gen) + len(aps), n_small, n_out, n_near, os.path.getsize(out) / 1024))
for want in ('KWDG', 'KOKC', 'KICT', 'KEND', 'KPNC'):
    for la, lo, i, how in aps:
        if i == want:
            print('  %s: %.5f %.5f (%s)' % (i, la, lo, how))

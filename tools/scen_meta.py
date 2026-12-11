"""Scenario metadata for the Radar Station's Scenarios tab -> scenarios_full/<name>/scenario.json
(the full scenario; tools/scen_ship.py bakes it into scenarios/<name>/).

    python tools/scen_meta.py                 every scenario folder known to radarscen.py
    python tools/scen_meta.py 2026-04-23_enid  one scenario

Writes, per scenario: title, short label, time window, the scenario airport, start airports and reported tornadoes.
  - Start airports: land airports from X-Plane's own airport database (Global Airports apt.dat) inside the
    scenario's radar box with a runway of at least MIN_RWY_FT, nearest the scenario airport first (MAX_AIRPORTS),
    each with its longest runway's end names (XPLMInitFlight's runway_start needs a runway name).
  - Reported tornadoes: NWS local storm reports of type TORNADO, from IEM (Iowa State; not the NWS warning
    system), cached in scenario_cache/lsr/<name>.geojson: one polite request per scenario, only when not cached.
Standard library only.
"""
import datetime, json, math, os, sys, time, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import radarscen as rs  # noqa: E402

def xplane_dir():
    """The X-Plane 12 folder: TORNADOXP_XPLANE, else the first line of xplane_path.txt in the project folder (a local
    file, not in git). Exits with a hint if neither is set."""
    p = os.environ.get('TORNADOXP_XPLANE', '').strip()
    f = os.path.join(ROOT, 'xplane_path.txt')
    if not p and os.path.isfile(f):
        p = open(f, encoding='utf-8-sig').readline().strip()
    if not p:
        sys.exit('Set your X-Plane 12 folder: put its path in xplane_path.txt in the project folder '
                 '(or set TORNADOXP_XPLANE).')
    return p


XPLANE = xplane_dir()
APT = os.path.join(XPLANE, 'Global Scenery', 'Global Airports', 'Earth nav data', 'apt.dat')
MIN_RWY_FT = 3000
MAX_AIRPORTS = 80
UA = {'User-Agent': 'TornadoXP-scenario-tool (offline replay builder)'}
LABELS = {'2025-06-20_enderlin': '20 Jun 2025 - Enderlin, ND (EF5)', '2026-04-17_upper_midwest': '17 Apr 2026 - Upper Midwest outbreak',
          '2026-04-23_enid': '23 Apr 2026 - Enid, OK (EF4)', '2026-06-11_chicago': '11 Jun 2026 - Chicago area outbreak',
          '2024-09-29_martinsville': '29 Sep 2024 - Martinsville, VA',
          '2013-05-31_el_reno': '31 May 2013 - El Reno, OK'}


def nm(la1, lo1, la2, lo2):
    a = math.sin(math.radians(la2 - la1) / 2) ** 2 + math.cos(math.radians(la1)) * math.cos(math.radians(la2)) * math.sin(math.radians(lo2 - lo1) / 2) ** 2
    return 2 * 3440.065 * math.asin(math.sqrt(a))


# X-Plane apt.dat runway surface codes (row 100, field 2): 1 asphalt, 2 concrete, 20-38 asphalt (XP12), 50-57 concrete
def surface(code):
    if code == 1 or 20 <= code <= 38: return 'asphalt'
    if code == 2 or 50 <= code <= 57: return 'concrete'
    return {3: 'turf', 4: 'dirt', 5: 'gravel', 12: 'dry lakebed', 13: 'water', 14: 'snow/ice'}.get(code, 'unknown')


def paved(surf):
    return surf in ('asphalt', 'concrete')


def load_all_airports():
    """Every land airport with a runway: longest runway (any surface) and longest paved runway."""
    out, cur = [], None
    def done():
        if cur and cur['land'] and cur['pts'] and cur['ft'] > 0:
            cur['lat'] = sum(q[0] for q in cur['pts']) / len(cur['pts'])
            cur['lon'] = sum(q[1] for q in cur['pts']) / len(cur['pts'])
            out.append(cur)
    with open(APT, encoding='utf-8', errors='replace') as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] in ('1', '16', '17'):
                done()
                cur = {'land': p[0] == '1', 'id': p[4], 'name': ' '.join(p[5:]), 'ft': 0, 'surf': '', 'ends': [],
                       'pft': 0, 'psurf': '', 'pends': [], 'pts': []}
            elif p[0] == '100' and cur:
                surf = surface(int(float(p[2])))
                if surf == 'water':
                    continue
                la1, lo1, la2, lo2 = float(p[9]), float(p[10]), float(p[18]), float(p[19])
                ft = nm(la1, lo1, la2, lo2) * 6076.12
                if ft > cur['ft']:
                    cur['ft'], cur['surf'], cur['ends'] = ft, surf, [p[8], p[17]]
                if paved(surf) and ft > cur['pft']:
                    cur['pft'], cur['psurf'], cur['pends'] = ft, surf, [p[8], p[17]]
                cur['pts'] += [(la1, lo1), (la2, lo2)]
    done()
    return out


def load_airports():
    out, cur = [], None
    def done():
        if cur and cur['land'] and cur['rwy_ft'] >= MIN_RWY_FT:
            cur['lat'] = sum(q[0] for q in cur['pts']) / len(cur['pts'])
            cur['lon'] = sum(q[1] for q in cur['pts']) / len(cur['pts'])
            out.append(cur)
    with open(APT, encoding='utf-8', errors='replace') as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] in ('1', '16', '17'):
                done()
                cur = {'land': p[0] == '1', 'id': p[4], 'name': ' '.join(p[5:]), 'rwy_ft': 0, 'rwy': [], 'pts': []}
            elif p[0] == '100' and cur:
                la1, lo1, la2, lo2 = float(p[9]), float(p[10]), float(p[18]), float(p[19])
                ft = nm(la1, lo1, la2, lo2) * 6076.12
                if ft > cur['rwy_ft']:
                    cur['rwy_ft'], cur['rwy'] = ft, [p[8], p[17]]
                cur['pts'] += [(la1, lo1), (la2, lo2)]
    done()
    return out


def reports(name, sc, box):
    cache = os.path.join(ROOT, 'scenario_cache', 'lsr', name + '.geojson')
    t0, t1 = rs.parse_iso(sc['start']), rs.parse_iso(sc['end'])
    if not os.path.exists(cache):
        url = rs.IEM + '/geojson/lsr.geojson?sts=%s&ets=%s' % ((t0 - datetime.timedelta(hours=1)).strftime('%Y-%m-%dT%H:%MZ'),
                                                               t1.strftime('%Y-%m-%dT%H:%MZ'))
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        open(cache, 'wb').write(urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=60).read())
        time.sleep(1.0)
    latS, latN, lonW, lonE = box
    out = []
    for f in json.load(open(cache, encoding='utf-8'))['features']:
        p = f['properties']
        if p.get('type') != 'T':
            continue
        lo, la = f['geometry']['coordinates'][:2]
        t = rs.parse_iso(p['valid'][:19] + 'Z').timestamp()
        if latS <= la <= latN and lonW <= lo <= lonE and t0.timestamp() - 3600 <= t <= t1.timestamp():
            out.append({'t': int(t), 'lat': round(la, 4), 'lon': round(lo, 4),
                        'where': ('%s, %s Co. %s' % (p.get('city', ''), p.get('county', ''), p.get('state', ''))).strip()})
    out.sort(key=lambda r: r['t'])
    return out


def main():
    names = sys.argv[1:] or [n for n in rs.SCENARIOS if os.path.isdir(os.path.join(ROOT, 'scenarios_full', n))]
    aps = load_airports()
    alls = {a['id']: a for a in load_all_airports()}
    print('%d land airports with a %d ft+ runway in %s' % (len(aps), MIN_RWY_FT, APT))
    for name in names:
        sc = rs.SCENARIOS[name]
        sdir = os.path.join(ROOT, 'scenarios_full', name)
        g = json.load(open(os.path.join(sdir, 'radar', 'index.json')))['products']['refl']['grid']
        box = (g['lat_n'] - g['ny'] * g['dlat'], g['lat_n'], g['lon_w'], g['lon_w'] + g['nx'] * g['dlon'])
        icao, ala, alo = sc['airport']
        inbox = [a for a in aps if box[0] <= a['lat'] <= box[1] and box[2] <= a['lon'] <= box[3]]
        inbox.sort(key=lambda a: nm(ala, alo, a['lat'], a['lon']))
        doc = {'name': name, 'label': LABELS.get(name, name), 'title': sc['title'], 'start': sc['start'], 'end': sc['end'],
               'airport': icao, 'box': list(box),
               'airports': [{'id': a['id'], 'name': a['name'], 'lat': round(a['lat'], 5), 'lon': round(a['lon'], 5),
                             'nm': round(nm(ala, alo, a['lat'], a['lon'])), 'rwy_ft': int(round(a['rwy_ft'], -2)), 'runways': a['rwy'],
                             'surface': alls[a['id']]['surf'] if a['id'] in alls else 'unknown'}
                            for a in inbox[:MAX_AIRPORTS]],
               'reports': reports(name, sc, box),
               # every land airport in the area, for "click the map": [id, name, lat, lon, longest runway ft, its
               # surface, its two ends, longest PAVED runway ft (0: none), its surface, its two ends]
               'all_airports': [[a['id'], a['name'], round(a['lat'], 5), round(a['lon'], 5),
                                 int(round(a['ft'], -1)), a['surf'], a['ends'][0], a['ends'][1],
                                 int(round(a['pft'], -1)), a['psurf'], (a['pends'] or ['', ''])[0], (a['pends'] or ['', ''])[1]]
                                for a in alls.values() if box[0] <= a['lat'] <= box[1] and box[2] <= a['lon'] <= box[3]],
               'sources': 'Airports: X-Plane apt.dat. Reported tornadoes: NWS local storm reports via IEM (Iowa State).'}
        if not any(a['id'] == icao for a in doc['airports']):
            print('  note: %s is not in the list (runway < %d ft?)' % (icao, MIN_RWY_FT))
        json.dump(doc, open(os.path.join(sdir, 'scenario.json'), 'w', encoding='utf-8'), indent=1)
        print('%s: %d airports (of %d in the box), %d land airports for map clicks, %d reported tornadoes' % (
            name, len(doc['airports']), len(inbox), len(doc['all_airports']), len(doc['reports'])))


if __name__ == '__main__':
    main()

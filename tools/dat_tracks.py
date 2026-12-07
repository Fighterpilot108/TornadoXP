"""Surveyed tornado damage paths for a scenario -> <scenario dir>/damage.json.

    python tools/dat_tracks.py 2026-04-23_enid                 writes scenarios_full/<name>/damage.json
    python tools/dat_tracks.py 2026-04-23_enid --dir <scen dir>  another scenario folder

Source: the NWS Damage Assessment Toolkit (services.dat.noaa.gov, ArcGIS feature service; the post-event damage
surveys, preliminary). This is NOT the NWS warning system, and only this offline tool reads it: one polite request
for the paths and one for the damage points per scenario, cached in scenario_cache/dat/ (delete to fetch again).
The plugin never contacts it.

Per path (inside the scenario's radar box and time window): office, name, start/end time (UTC), official rating,
width, length, and the path line resampled to <= SEG_KM pieces, each piece with an EF from the damage points
surveyed beside it (the points carry no link to their path, so they are matched by distance). A piece with no
point nearby takes the lower of its neighbours' ratings, so a path is never drawn stronger than its survey found;
the path's own rating caps everything, and each piece shows the strongest rating within SMOOTH_KM. EFU (unknown) counts as EF0. A path whose end time is broken (before the
start or hours later) gets one from its length at DEFAULT_MPH.
Standard library only.
"""
import datetime, json, math, os, sys, urllib.parse, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CACHE = os.path.join(ROOT, 'scenario_cache', 'dat')
SVC = 'https://services.dat.noaa.gov/arcgis/rest/services/nws_damageassessmenttoolkit/DamageViewer/FeatureServer'
UA = {'User-Agent': 'TornadoXP-scenario-tool (offline replay builder)'}
SEG_KM = 0.2        # resample paths to pieces this long at most
MATCH_KM = 0.6      # a damage point belongs to a path within (half width + this) of its line
DEFAULT_MPH = 30.0  # forward speed for a path with a broken end time
MAX_HOURS = 3.0
SMOOTH_KM = 0.4     # a piece shows the strongest damage within this distance along the path


def iso(t):
    return datetime.datetime.fromtimestamp(t, datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def parse_iso(s):
    return datetime.datetime.strptime(s, '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=datetime.timezone.utc).timestamp()


def fetch(layer, where, fields, path):
    if os.path.isfile(path):
        return json.load(open(path, encoding='utf-8'))
    q = urllib.parse.urlencode({'where': where, 'outFields': fields, 'f': 'geojson', 'outSR': '4326'})
    req = urllib.request.Request('%s/%d/query?%s' % (SVC, layer, q), headers=UA)
    with urllib.request.urlopen(req, timeout=120) as r:
        data = json.loads(r.read().decode('utf-8'))
    if data.get('properties', {}).get('exceededTransferLimit') or data.get('exceededTransferLimit'):
        sys.exit('the damage toolkit returned a partial answer (too many features) - narrow the time window')
    os.makedirs(os.path.dirname(path), exist_ok=True)
    json.dump(data, open(path, 'w', encoding='utf-8'))
    return data


def km(la1, lo1, la2, lo2):
    x = (lo2 - lo1) * 111.32 * math.cos(math.radians((la1 + la2) / 2))
    y = (la2 - la1) * 111.32
    return math.hypot(x, y)


def ef_num(s):
    s = (s or '').strip().upper()
    if s == 'EFU':
        return 0
    if len(s) == 3 and s.startswith('EF') and s[2].isdigit():
        return int(s[2])
    return None  # TSTM/Wind, N/A, empty: not tornado damage


def resample(line):
    out = [line[0]]
    for (la1, lo1), (la2, lo2) in zip(line, line[1:]):
        d = km(la1, lo1, la2, lo2)
        n = max(1, int(math.ceil(d / SEG_KM)))
        for k in range(1, n + 1):
            f = k / n
            out.append((la1 + (la2 - la1) * f, lo1 + (lo2 - lo1) * f))
    return out


def project(line, la, lo):
    """(distance km from the line, index of the nearest piece)"""
    best = (1e9, 0)
    c = math.cos(math.radians(la))
    for i, ((la1, lo1), (la2, lo2)) in enumerate(zip(line, line[1:])):
        ax, ay = (lo1 - lo) * c * 111.32, (la1 - la) * 111.32
        bx, by = (lo2 - lo) * c * 111.32, (la2 - la) * 111.32
        dx, dy = bx - ax, by - ay
        L = dx * dx + dy * dy
        f = 0.0 if L <= 0 else max(0.0, min(1.0, -(ax * dx + ay * dy) / L))
        d = math.hypot(ax + f * dx, ay + f * dy)
        if d < best[0]:
            best = (d, i)
    return best


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    name = args[0]
    sdir = os.path.join(ROOT, 'scenarios_full', name)
    if '--dir' in args:
        sdir = args[args.index('--dir') + 1]
    meta = json.load(open(os.path.join(sdir, 'scenario.json'), encoding='utf-8'))
    latS, latN, lonW, lonE = meta['box']
    t0, t1 = parse_iso(meta['start']), parse_iso(meta['end'])
    d0 = datetime.datetime.fromtimestamp(t0 - 86400, datetime.timezone.utc).strftime('%Y-%m-%d 00:00:00')
    d1 = datetime.datetime.fromtimestamp(t1 + 86400, datetime.timezone.utc).strftime('%Y-%m-%d 00:00:00')
    where = "stormdate >= TIMESTAMP '%s' AND stormdate < TIMESTAMP '%s'" % (d0, d1)
    lines = fetch(1, where, '*', os.path.join(CACHE, name + '_lines.geojson'))
    points = fetch(0, where, 'objectid,stormdate,efscale,windspeed,lat,lon,office',
                   os.path.join(CACHE, name + '_points.geojson'))
    pts = []
    for f in points.get('features', []):
        p = f['properties']
        e = ef_num(p.get('efscale'))
        if e is None or p.get('lat') is None:
            continue
        pts.append((p['lat'], p['lon'], e, p.get('office') or ''))
    tracks = []
    for f in lines.get('features', []):
        p, g = f['properties'], f.get('geometry')
        if not g or not p.get('starttime'):
            continue
        if ef_num(p.get('efscale')) is None:  # not a tornado (TSTM/Wind: straight-line wind damage, a downburst)
            continue
        parts = g['coordinates'] if g['type'] == 'MultiLineString' else [g['coordinates']]
        line = [(c[1], c[0]) for part in parts for c in part]
        if len(line) < 2:
            line = [(p['startlat'], p['startlon']), (p['endlat'], p['endlon'])]
        if not any(latS <= la <= latN and lonW <= lo <= lonE for la, lo in line):
            continue
        ts = p['starttime'] / 1000.0
        te = (p['endtime'] or 0) / 1000.0
        length_km = sum(km(*a, *b) for a, b in zip(line, line[1:]))
        note = ''
        if te <= ts or te - ts > MAX_HOURS * 3600:
            te = ts + max(60.0, length_km / (DEFAULT_MPH * 1.609) * 3600)
            note = 'end time from length (survey end time unusable)'
        if te < t0 or ts > t1:
            continue
        rating = p.get('efnum')
        rating = 0 if rating is None or rating < 0 else int(rating)
        line = resample(line)
        n = len(line) - 1
        seg = [None] * n
        half_km = (p.get('width') or 0) * 0.9144 / 2000.0
        used = 0
        for la, lo, e, off in pts:
            if off and p.get('wfo') and off != p['wfo']:
                continue
            d, i = project(line, la, lo)
            if d <= half_km + MATCH_KM:
                seg[i] = max(seg[i] or 0, min(e, rating))
                used += 1
        # fill pieces without a point: the lower of the nearest rated pieces on each side (EF0 at open ends)
        known = [i for i in range(n) if seg[i] is not None]
        for i in range(n):
            if seg[i] is None:
                lo_ = max([k for k in known if k < i], default=None)
                hi_ = min([k for k in known if k > i], default=None)
                cands = [seg[k] for k in (lo_, hi_) if k is not None]
                seg[i] = min(cands) if len(cands) == 2 else 0
        if not known:  # no damage points at all: the whole path at its rating
            seg = [rating] * n
        # damage ratings jump from building to building: each piece shows the strongest within SMOOTH_KM
        w = max(0, int(round(SMOOTH_KM / SEG_KM)))
        seg = [max(seg[max(0, i - w):i + w + 1]) for i in range(n)]
        peak = max(seg) if seg else rating
        if peak < rating and known:  # the survey's rating is the truth: lift the strongest stretch to it
            for i in range(n):
                if seg[i] == peak:
                    seg[i] = rating
        name_ = (p.get('event_id') or '').strip()
        tracks.append({
            'id': '%s %s %s' % (p.get('wfo') or '', iso(ts)[11:16].replace(':', ''), name_),
            'wfo': p.get('wfo') or '', 'name': name_, 'start': iso(ts), 'end': iso(te),
            'rating': rating, 'rating_text': p.get('efscale') or '', 'width_yd': p.get('width') or 0,
            'length_mi': round(length_km / 1.609, 2), 'injuries': p.get('injuries') or 0, 'deaths': p.get('fatalities') or 0,
            'damage_points': used, 'note': note,
            'path': [[round(la, 5), round(lo, 5), (seg[i] if i < n else seg[-1])] for i, (la, lo) in enumerate(line)],
        })
    tracks.sort(key=lambda t: t['start'])
    out = {'source': 'NWS Damage Assessment Toolkit (post-event damage surveys, preliminary), via tools/dat_tracks.py',
           'note': 'path = [lat, lon, EF of the piece from this point to the next]; times UTC',
           'tracks': tracks}
    dst = os.path.join(sdir, 'damage.json')
    json.dump(out, open(dst, 'w', encoding='utf-8'), separators=(',', ':'))
    print('%s: %d damage paths -> %s (%d KB)' % (name, len(tracks), dst, os.path.getsize(dst) // 1024))
    for t in tracks:
        efs = sorted(set(q[2] for q in t['path']))
        print('  %-40s %s-%s %-4s %5.1f mi %4d yd  %3d pts  EF along path %s %s' % (
            t['id'][:40], t['start'][11:16], t['end'][11:16], t['rating_text'], t['length_mi'], t['width_yd'],
            t['damage_points'], efs, t['note']))


if __name__ == '__main__':
    main()

"""TornadoXP - build a historical radar scenario (docs/PLAN_radar_scenario.md, Phase 3a).

    python tools/radarscen.py 2026-04-17_upper_midwest        build (or finish building) that scenario
    python tools/radarscen.py --list                           list the known scenarios

Downloads, once:
  - NOAA MRMS radar scans for the window (archive on AWS Open Data, noaa-mrms-pds), every product in PRODUCTS;
    a scenario before that archive (it starts 14 Oct 2020) sets radar='iem_n0q': IEM's archived NEXRAD base
    reflectivity mosaic every 5 min instead, reflectivity only (echo tops are then estimated, stormfind.cpp);
  - the tornado warnings of that window from the IEM archive (Iowa State; not the NWS warning system), with
    every update, and each product's text.
Everything is cached in <project>/scenario_cache/, so a re-run downloads nothing it already has.
Each radar scan is cropped to the scenario box by build/tools/tornadoxp_radar.exe and stored as a small
8-bit PNG frame (value = byte * scale + offset, byte 0 = nothing; see radar/index.json).

Output: <project>/scenarios_full/<name>/ (the full scenario, dev only; tools/scen_ship.py makes the small one that
ships in <project>/scenarios/<name>/)
  radar/index.json, radar/<product>/<YYYYMMDD-HHMMSS>.png, radar/looks/*.png (quicklooks every 30 min)
  warnings/events.geojson (every warning product: polygon, status, times, tags, storm motion), warnings/nwstext/
  summary.txt
These are REAL past warnings, kept only to replay that day offline. Nothing here is sent anywhere.
Standard library only.
"""
import argparse
import datetime as dt
import json
import math
import os
import re
import subprocess
import sys
import time
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, 'build', 'tools', 'tornadoxp_radar.exe')
CACHE = os.path.join(ROOT, 'scenario_cache')
OUT = os.path.join(ROOT, 'scenarios_full')
UA = {'User-Agent': 'TornadoXP-scenario-tool (offline replay builder)'}

S3 = 'https://noaa-mrms-pds.s3.amazonaws.com'
IEM = 'https://mesonet.agron.iastate.edu'

# short name -> MRMS product
PRODUCTS = {
    'refl': 'MergedReflectivityQCComposite_00.50',
    'echotop': 'EchoTop_18_00.50',
    'precipflag': 'PrecipFlag_00.00',
    'mesh': 'MESH_00.50',
    'azshear': 'MergedAzShear_0-2kmAGL_00.50',
}

SCENARIOS = {
    '2026-04-17_upper_midwest': dict(
        title='17 April 2026 tornado outbreak, upper Midwest (SE Minnesota, W Wisconsin, NE Iowa)',
        start='2026-04-17T18:00:00Z', end='2026-04-17T23:30:00Z',
        box=(39.6, 48.2, -98.8, -86.2),  # lat S, lat N, lon W, lon E: 250 nm tracking range around KRST
        airport=('KRST', 43.904, -92.500),
        notes='Start X-Plane at KRST, 2026-04-17 about 18:00 UTC, real weather on. First tornado warning 18:21Z.',
    ),
    '2026-06-11_chicago': dict(
        title='11 June 2026 tornado outbreak, northern Illinois / Chicago area, NW Indiana, SW Michigan',
        start='2026-06-11T20:00:00Z', end='2026-06-12T03:30:00Z',
        box=(37.8, 46.2, -93.6, -82.2),  # 250 nm tracking range around KORD
        airport=('KORD', 41.979, -87.905),
        notes='Start X-Plane at KORD, 2026-06-11 about 20:00 UTC, real weather on. Busiest 22Z-03Z (LOT, ILX, IWX, IND).',
    ),
    '2026-04-23_enid': dict(
        title='23 April 2026 outbreak: Enid, Oklahoma EF4 (plus Kansas, Nebraska, Iowa, Missouri)',
        start='2026-04-23T22:00:00Z', end='2026-04-24T04:00:00Z',
        box=(32.2, 40.6, -103.0, -92.6),  # 250 nm tracking range around KWDG
        airport=('KWDG', 36.379, -97.791),
        notes='Start X-Plane at KWDG (Enid Woodring), 2026-04-23 about 22:00 UTC, real weather on. '
              'Enid tornado warnings OUN #36/#38/#39 (Garfield County) 00:59-03:00Z.',
    ),
    '2025-06-20_enderlin': dict(
        title='20 June 2025: Enderlin, North Dakota EF5 (eastern North Dakota, NW Minnesota)',
        start='2025-06-21T00:30:00Z', end='2025-06-21T06:00:00Z',
        box=(42.7, 51.1, -103.0, -90.6),  # 250 nm tracking range around KFAR
        airport=('KFAR', 46.920, -96.816),
        notes='Start X-Plane at KFAR (Fargo), 2025-06-21 about 00:30 UTC (evening of the 20th local), real weather on. '
              'Enderlin tornado warnings FGF #15/#16 (Ransom/Cass) 02:58-04:30Z.',
    ),
    '2013-05-31_el_reno': dict(
        title='31 May 2013: El Reno, Oklahoma (the widest tornado on record, 2.6 mi) and the Oklahoma City storms',
        start='2013-05-31T21:00:00Z', end='2013-06-01T01:30:00Z',
        box=(31.2, 39.6, -102.7, -92.5),  # 250 nm tracking range around KOKC
        airport=('KOKC', 35.393, -97.601),
        radar='iem_n0q',  # before MRMS's AWS archive: NEXRAD base reflectivity mosaic only
        notes='Start X-Plane at KOKC, 2013-05-31 about 21:00 UTC, real weather on. El Reno tornado (OUN) 23:03-23:43Z. '
              'Radar: NEXRAD base reflectivity mosaic (IEM n0q), no echo tops / hail / rotation products.',
    ),
    '2024-09-29_martinsville': dict(
        title='29 September 2024: unforecast tornado warnings around Martinsville, Virginia (no SPC tornado risk)',
        start='2024-09-29T18:30:00Z', end='2024-09-29T22:30:00Z',
        box=(32.5, 40.8, -85.2, -74.9),  # 250 nm tracking range around KMTV
        airport=('KMTV', 36.630, -80.018),
        notes='Start X-Plane at KMTV (Blue Ridge, Martinsville), 2024-09-29 about 18:30 UTC, real weather on. '
              'SPC had no tornado probability anywhere that day; RNK issued 15 tornado warnings 19:14-21:45Z for small '
              'rotating cells (Henry, Franklin, Pittsylvania); only funnel clouds were reported, no confirmed tornado.',
    ),
}


def log(msg):
    print(msg, flush=True)


def iso(t):
    return t.strftime('%Y-%m-%dT%H:%M:%SZ')


def parse_iso(s):
    return dt.datetime.strptime(s, '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=dt.timezone.utc)


def fetch(url, tries=4, pause=0.0):
    for k in range(tries):
        try:
            req = urllib.request.Request(url, headers=UA)
            with urllib.request.urlopen(req, timeout=120) as r:
                data = r.read()
            if pause:
                time.sleep(pause)
            return data
        except Exception as e:  # network hiccup: wait and retry
            if isinstance(e, urllib.error.HTTPError) and e.code == 404:
                raise  # not there: no point asking again
            if k == tries - 1:
                raise
            log('  retry %d after error: %s' % (k + 1, e))
            time.sleep(3 * (k + 1))


# ------------------------------------------------------------------ radar
def s3_list(prefix):
    keys, token = [], None
    ns = '{http://s3.amazonaws.com/doc/2006-03-01/}'
    while True:
        q = {'list-type': '2', 'prefix': prefix, 'max-keys': '1000'}
        if token:
            q['continuation-token'] = token
        root = ET.fromstring(fetch(S3 + '/?' + urllib.parse.urlencode(q)))
        for c in root.findall(ns + 'Contents'):
            keys.append((c.find(ns + 'Key').text, int(c.find(ns + 'Size').text)))
        t = root.find(ns + 'NextContinuationToken')
        if t is None:
            return keys
        token = t.text


def scan_time(key):
    m = re.search(r'_(\d{8}-\d{6})\.grib2\.gz$', key)
    return dt.datetime.strptime(m.group(1), '%Y%m%d-%H%M%S').replace(tzinfo=dt.timezone.utc) if m else None


def radar_n0q(sc, out):
    """A scenario before MRMS's AWS archive: IEM's NEXRAD base reflectivity mosaic (n0q: every 5 min, 0.005 deg,
    archived since 2010), cropped by tornadoxp_radar cropn0q to the frames crop makes (0.01 deg)."""
    start, end = parse_iso(sc['start']) - dt.timedelta(minutes=4), parse_iso(sc['end'])
    latS, latN, lonW, lonE = sc['box']
    cdir = os.path.join(CACHE, 'iem_n0q')
    odir = os.path.join(out, 'radar', 'refl')
    os.makedirs(cdir, exist_ok=True)
    os.makedirs(odir, exist_ok=True)
    stats_file = os.path.join(CACHE, 'crop_%s_refl.json' % os.path.basename(out))
    stats = json.load(open(stats_file)) if os.path.exists(stats_file) else {}
    t = start.replace(second=0, microsecond=0)
    t += dt.timedelta(minutes=(-t.minute) % 5)
    times = []
    while t <= end:
        times.append(t)
        t += dt.timedelta(minutes=5)
    log('refl: %d n0q mosaics in the window (IEM archive)' % len(times))
    frames, grid, enc, missing = [], None, None, 0
    for n, t in enumerate(times):
        stem = 'n0q_' + t.strftime('%Y%m%d%H%M')
        url = IEM + t.strftime('/archive/data/%Y/%m/%d/GIS/uscomp/') + stem
        local, wld = os.path.join(cdir, stem + '.png'), os.path.join(cdir, stem + '.wld')
        try:
            for path, ext in ((local, '.png'), (wld, '.wld')):
                if not os.path.exists(path):
                    open(path + '.part', 'wb').write(fetch(url + ext, pause=0.5))
                    os.replace(path + '.part', path)
        except urllib.error.HTTPError as e:
            if e.code != 404:
                raise
            missing += 1
            log('  %s: not in the archive, skipped' % stem)
            continue
        w = [float(x) for x in open(wld).read().split()]  # dx, 0, 0, dy, x0, y0 (centre of the top-left pixel)
        name = t.strftime('%Y%m%d-%H%M%S') + '.png'
        png = os.path.join(odir, name)
        info = stats.get(name)
        if info is None or not os.path.exists(png):
            r = subprocess.run([EXE, 'cropn0q', local, png, repr(w[4]), repr(w[5]), repr(w[0]), repr(w[3]),
                                str(latS), str(latN), str(lonW), str(lonE)], capture_output=True, text=True)
            info = json.loads(r.stdout.strip() or '{"ok":false,"error":"no output"}')
            if not info.get('ok'):
                raise SystemExit('cropn0q failed for %s: %s %s' % (stem, info.get('error'), r.stderr))
            stats[name] = info
        g = {k: info[k] for k in ('nx', 'ny', 'lat_n', 'lon_w', 'dlat', 'dlon')}
        if grid is None:
            grid, enc = g, {k: info[k] for k in ('scale', 'offset', 'unit')}
        elif g != grid:
            raise SystemExit('refl: grid changed at %s' % name)
        frames.append({'t': iso(t), 'file': 'refl/' + name, 'max': info['max']})
        if (n + 1) % 10 == 0 or n + 1 == len(times):
            log('  refl %d/%d' % (n + 1, len(times)))
            json.dump(stats, open(stats_file, 'w'))
    json.dump(stats, open(stats_file, 'w'))
    if not frames:
        raise SystemExit('no n0q mosaics found for the window')
    index = {'source': 'NEXRAD base reflectivity mosaic (IEM n0q archive, Iowa State)%s' %
                       (', %d of %d missing' % (missing, len(times)) if missing else ''),
             'box': sc['box'], 'note': 'value = byte * scale + offset; byte 0 = nothing / no data. Rows north to south.',
             # 'mrms' names the encoding (the bake and the plugin look it up by that name): n0q is stored exactly as
             # MRMS's composite reflectivity is
             'products': {'refl': {'mrms': 'MergedReflectivityQCComposite_00.50', 'from': 'IEM n0q (NEXRAD base reflectivity)',
                                   'encoding': enc, 'grid': grid, 'frames': frames}}}
    os.makedirs(os.path.join(out, 'radar'), exist_ok=True)
    json.dump(index, open(os.path.join(out, 'radar', 'index.json'), 'w'), indent=1)
    return index


def radar(sc, out):
    if sc.get('radar') == 'iem_n0q':
        return radar_n0q(sc, out)
    start, end = parse_iso(sc['start']) - dt.timedelta(minutes=4), parse_iso(sc['end'])
    days = [(start.date() + dt.timedelta(days=k)).strftime('%Y%m%d') for k in range((end.date() - start.date()).days + 1)]
    latS, latN, lonW, lonE = sc['box']
    index = {'source': 'NOAA MRMS archive (AWS Open Data, noaa-mrms-pds)', 'box': sc['box'],
             'note': 'value = byte * scale + offset; byte 0 = nothing / no data. Rows north to south.',
             'products': {}}
    for short, prod in PRODUCTS.items():
        keys = []
        for day in days:
            keys += s3_list('CONUS/%s/%s/' % (prod, day))
        keys = [(k, s) for k, s in keys if scan_time(k) and start <= scan_time(k) <= end]
        log('%s: %d scans in the window' % (short, len(keys)))
        cdir = os.path.join(CACHE, 'mrms', prod)
        odir = os.path.join(out, 'radar', short)
        os.makedirs(cdir, exist_ok=True)
        os.makedirs(odir, exist_ok=True)
        stats_file = os.path.join(CACHE, 'crop_%s_%s.json' % (os.path.basename(out), short))
        stats = json.load(open(stats_file)) if os.path.exists(stats_file) else {}
        frames, grid, enc = [], None, None
        for n, (key, size) in enumerate(keys):
            local = os.path.join(cdir, os.path.basename(key))
            if not (os.path.exists(local) and os.path.getsize(local) == size):
                open(local + '.part', 'wb').write(fetch(S3 + '/' + key))
                os.replace(local + '.part', local)
            t = scan_time(key)
            name = t.strftime('%Y%m%d-%H%M%S') + '.png'
            png = os.path.join(odir, name)
            info = stats.get(name)
            if info is None or not os.path.exists(png):
                r = subprocess.run([EXE, 'crop', local, png, prod, str(latS), str(latN), str(lonW), str(lonE)],
                                   capture_output=True, text=True)
                info = json.loads(r.stdout.strip() or '{"ok":false,"error":"no output"}')
                if not info.get('ok'):
                    raise SystemExit('crop failed for %s: %s %s' % (key, info.get('error'), r.stderr))
                stats[name] = info
            g = {k: info[k] for k in ('nx', 'ny', 'lat_n', 'lon_w', 'dlat', 'dlon')}
            if grid is None:
                grid, enc = g, {k: info[k] for k in ('scale', 'offset', 'unit')}
            elif g != grid:
                raise SystemExit('%s: grid changed at %s' % (short, name))
            frames.append({'t': iso(t), 'file': short + '/' + name, 'max': info['max']})
            if (n + 1) % 25 == 0 or n + 1 == len(keys):
                log('  %s %d/%d' % (short, n + 1, len(keys)))
                json.dump(stats, open(stats_file, 'w'))
        index['products'][short] = {'mrms': prod, 'encoding': enc, 'grid': grid, 'frames': frames}
    json.dump(index, open(os.path.join(out, 'radar', 'index.json'), 'w'), indent=1)
    return index


# ------------------------------------------------------------------ warnings
def segment_for(text, wfo, eventid):
    """The part of a (possibly multi-warning) product that belongs to this event."""
    vtec = re.compile(r'/O\.[A-Z]{3}\.K%s\.TO\.W\.%04d\.' % (wfo, eventid))
    for seg in text.split('$$'):
        if vtec.search(seg):
            return seg
    return text


def tags_from(seg):
    s = ' '.join(seg.upper().split())
    tag = 'OBSERVED' if re.search(r'TORNADO\.\.\.OBSERVED', s) else 'RADAR INDICATED'
    m = re.search(r'TORNADO DAMAGE THREAT\.\.\.(CONSIDERABLE|CATASTROPHIC)', s)
    motion = None
    mm = re.search(r'TIME\.\.\.MOT\.\.\.LOC (\d{4})Z (\d{3})DEG (\d+)KT((?: \d{4,5} \d{4,5})+)', s)
    if mm:
        nums = [int(x) for x in mm.group(4).split()]
        pts = [[nums[i] / 100.0, -nums[i + 1] / 100.0] for i in range(0, len(nums) - 1, 2)]
        motion = {'time': mm.group(1), 'dir_from': int(mm.group(2)), 'kt': int(mm.group(3)), 'points': pts}
    return {'tornadotag': tag, 'damagetag': m.group(1) if m else None,
            'is_pds': 'PARTICULARLY DANGEROUS SITUATION' in s, 'is_emergency': 'TORNADO EMERGENCY' in s,
            'motion': motion}


def centroid(geom):
    pts = [q for poly in geom['coordinates'] for ring in poly[:1] for q in ring[:-1]]
    return sum(q[1] for q in pts) / len(pts), sum(q[0] for q in pts) / len(pts)


def warnings(sc, out):
    start, end = parse_iso(sc['start']), parse_iso(sc['end'])
    latS, latN, lonW, lonE = sc['box']
    cfile = os.path.join(CACHE, 'iem_sbw_%s.json' % os.path.basename(out))
    if not os.path.exists(cfile):
        url = IEM + '/api/1/vtec/sbw_interval.geojson?' + urllib.parse.urlencode(
            {'begints': iso(start - dt.timedelta(hours=3)), 'endts': iso(end), 'only_new': 'false'})
        log('IEM warning archive: ' + url)
        open(cfile, 'wb').write(fetch(url, pause=1.0))
    j = json.load(open(cfile))
    rows = [f for f in j['features'] if f['properties'].get('phenomena') == 'TO'
            and f['properties'].get('significance') == 'W' and f.get('geometry')]
    for f in rows:  # always MultiPolygon
        if f['geometry']['type'] == 'Polygon':
            f['geometry'] = {'type': 'MultiPolygon', 'coordinates': [f['geometry']['coordinates']]}
    # events (office + id) with any polygon in the box and alive during the window
    events = {}
    for f in rows:
        p = f['properties']
        events.setdefault((p['wfo'], p['eventid']), []).append(f)
    keep = {}
    for k, fs in events.items():
        inbox = any(latS <= c[0] <= latN and lonW <= c[1] <= lonE for c in (centroid(f['geometry']) for f in fs))
        alive = any(parse_iso(f['properties']['utc_polygon_end']) > start and
                    parse_iso(f['properties']['utc_polygon_begin']) < end for f in fs)
        if inbox and alive:
            keep[k] = sorted(fs, key=lambda f: f['properties']['utc_polygon_begin'])
    log('warnings: %d tornado warnings (%d products) in the box and window' % (len(keep), sum(map(len, keep.values()))))
    tdir = os.path.join(CACHE, 'nwstext')
    odir = os.path.join(out, 'warnings', 'nwstext')
    os.makedirs(tdir, exist_ok=True)
    os.makedirs(odir, exist_ok=True)
    feats = []
    for (wfo, eid), fs in sorted(keep.items(), key=lambda kv: kv[1][0]['properties']['utc_polygon_begin']):
        for f in fs:
            p = f['properties']
            pid = p['product_id']
            tf = os.path.join(tdir, pid + '.txt')
            if not os.path.exists(tf):
                open(tf, 'wb').write(fetch(IEM + '/api/1/nwstext/' + pid, pause=1.0))  # polite: 1 per second
            text = open(tf, encoding='utf-8', errors='replace').read()
            open(os.path.join(odir, pid + '.txt'), 'w', encoding='utf-8').write(text)
            t = tags_from(segment_for(text, wfo, eid))
            props = {
                'wfo': wfo, 'eventid': eid, 'phenomena': 'TO', 'significance': 'W', 'status': p['status'],
                'product_id': pid, 'issue': p['utc_issue'], 'expire': p['utc_expire'],
                'polygon_begin': p['utc_polygon_begin'], 'polygon_end': p['utc_polygon_end'],
                'locations': p.get('locations'), 'tornadotag': t['tornadotag'], 'damagetag': t['damagetag'],
                'is_pds': t['is_pds'], 'is_emergency': t['is_emergency'], 'motion': t['motion'],
                'historical': True,
            }
            feats.append({'type': 'Feature', 'properties': props, 'geometry': f['geometry']})
    gj = {'type': 'FeatureCollection', 'historical': True,
          'source': 'IEM archive (Iowa State), real warnings of %s, kept only for offline replay' % sc['start'][:10],
          'features': feats}
    json.dump(gj, open(os.path.join(out, 'warnings', 'events.geojson'), 'w'), indent=1)
    return gj


# ------------------------------------------------------------------ quicklooks + summary
def looks(sc, out, index, gj):
    refl = index['products']['refl']
    g = refl['grid']
    ldir = os.path.join(out, 'radar', 'looks')
    os.makedirs(ldir, exist_ok=True)
    start, end = parse_iso(sc['start']), parse_iso(sc['end'])
    t = start
    made = []
    while t <= end:
        fr = min(refl['frames'], key=lambda f: abs(parse_iso(f['t']) - t))
        T = fr['t']
        lines = ['M %.4f %.4f' % (sc['airport'][1], sc['airport'][2])]
        for f in gj['features']:
            p = f['properties']
            if p['status'] not in ('CAN', 'EXP') and p['polygon_begin'] <= T < p['polygon_end']:
                for poly in f['geometry']['coordinates']:
                    lines.append('P ' + ' '.join('%.4f %.4f' % (q[1], q[0]) for q in poly[0][:-1]))
        ov = os.path.join(CACHE, 'overlay.txt')
        open(ov, 'w').write('\n'.join(lines) + '\n')
        name = 'look_%s.png' % T[11:16].replace(':', '')
        subprocess.run([EXE, 'look', os.path.join(out, 'radar', fr['file']), os.path.join(ldir, name),
                        str(g['lat_n']), str(g['lon_w']), str(g['dlat']), str(g['dlon']), ov], check=True)
        made.append(name)
        t += dt.timedelta(minutes=30)
    return made


def summary(sc, out, index, gj, made):
    L = ['TornadoXP historical scenario: ' + sc['title'], '',
         'REAL past data, for offline replay only. Radar: %s. Warnings: IEM archive.' % index['source'],
         'Window: %s to %s.  Box: lat %.1f..%.1f, lon %.1f..%.1f.' % ((sc['start'], sc['end']) + tuple(sc['box'])),
         'Airport: %s (%.3f, %.3f).  %s' % (sc['airport'] + (sc['notes'],)), '', 'Radar products:']
    for short, p in index['products'].items():
        g = p['grid']
        L.append('  %-10s %-38s %3d frames  grid %dx%d at %.3f deg  value = byte*%g%+g %s' % (
            short, p['mrms'], len(p['frames']), g['nx'], g['ny'], g['dlat'],
            p['encoding']['scale'], p['encoding']['offset'], p['encoding']['unit']))
    ev = {}
    for f in gj['features']:
        p = f['properties']
        ev.setdefault((p['wfo'], p['eventid']), []).append(p)
    L += ['', 'Tornado warnings: %d (%d products incl. updates)' % (len(ev), len(gj['features']))]
    ap = sc['airport']
    for (wfo, eid), ps in sorted(ev.items(), key=lambda kv: kv[1][0]['polygon_begin']):
        first, last = ps[0], ps[-1]
        tags = sorted({p['tornadotag'] for p in ps} | {p['damagetag'] for p in ps if p['damagetag']})
        m = first['motion']
        dist = ''
        if m and m['points']:
            la, lo = m['points'][0]
            dist = '%4.0f nm from %s' % (3440.065 * math.acos(min(1.0, math.sin(math.radians(la)) * math.sin(math.radians(ap[1])) +
                    math.cos(math.radians(la)) * math.cos(math.radians(ap[1])) * math.cos(math.radians(lo - ap[2])))), ap[0])
        end_status = last['status'] if last['status'] in ('CAN', 'EXP') else 'runs to expiry'
        L.append('  %s %s #%-3d %s-%s  %d products  %-26s end: %-14s %s  %s' % (
            first['polygon_begin'][11:16], wfo, eid, first['polygon_begin'][11:16], last['polygon_end'][11:16],
            len(ps), ', '.join(tags), end_status, dist, first['locations'] or ''))
    nomot = sum(1 for f in gj['features'] if not f['properties']['motion'])
    L += ['', 'Products without a TIME...MOT...LOC line: %d' % nomot, '', 'Quicklooks (radar/looks/): ' + ', '.join(made)]
    open(os.path.join(out, 'summary.txt'), 'w').write('\n'.join(L) + '\n')
    log('\n'.join(L))


def outlook(sc, out):
    """SPC day 1 tornado outlook areas for the scenario's day (every issuance) via IEM -> outlook.json."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import outlook as spc
    start, end = parse_iso(sc['start']), parse_iso(sc['end'])
    doc = spc.fetch_json(start - dt.timedelta(hours=14), end)
    spc.write_json(os.path.join(out, 'outlook.json'), doc)
    log('outlook: %d issuances -> outlook.json' % len(doc['issuances']))
    log(spc.summary(doc))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('name', nargs='?')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--outlook-only', action='store_true', help='only (re)fetch the SPC outlook of an existing scenario')
    a = ap.parse_args()
    if a.list or not a.name:
        for k, v in SCENARIOS.items():
            print('%s  %s' % (k, v['title']))
        return
    if a.name not in SCENARIOS:
        raise SystemExit('unknown scenario %s (try --list)' % a.name)
    sc = SCENARIOS[a.name]
    out = os.path.join(OUT, a.name)
    os.makedirs(out, exist_ok=True)
    outlook(sc, out)
    if a.outlook_only:
        return
    if not os.path.exists(EXE):
        raise SystemExit('build the tool first (build.ps1): %s' % EXE)
    os.makedirs(CACHE, exist_ok=True)
    gj = warnings(sc, out)
    index = radar(sc, out)
    made = looks(sc, out, index, gj)
    summary(sc, out, index, gj, made)
    print('next: python tools/scen_ship.py %s  (start airports, damage paths, bake into scenarios/)' % a.name)


if __name__ == '__main__':
    main()

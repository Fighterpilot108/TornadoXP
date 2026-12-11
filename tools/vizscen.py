"""TornadoXP - replay page for a historical scenario: what the plugin did, on a map, in time.

    python tools/vizscen.py 2026-06-11_chicago                 realistic dice, aircraft at the scenario airport
    python tools/vizscen.py 2026-06-11_chicago --mode 1        boosted mode (2 = max)
    python tools/vizscen.py 2026-04-23_enid --seed 3 --step 2  other dice; every 2nd radar frame (smaller page)

Runs build/tools/tornadoxp_headless.exe over the scenario window with --track (every storm's state each 30 sim-s),
then writes <project>/viz/<scenario>/:
  index.html (the page, from tools/viz/index.html), data.js (warnings, outlook, storm track, plugin log, map),
  radar/*.png (the scenario's reflectivity frames, recoloured: the grayscale bytes stay, a palette is added),
  radio/*.wav (weather radio: every new warning with its alert header, every upgrade of its wording without;
  src/radio, local playback only - not for publishing or broadcast).
Open index.html in a browser; it needs no network. Standard library only.
"""
import argparse
import csv
import datetime as dt
import json
import os
import shutil
import struct
import subprocess
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import radarscen  # noqa: E402  (the scenario table)

EXE = os.path.join(ROOT, 'build', 'tools', 'tornadoxp_headless.exe')
RADIO = os.path.join(ROOT, 'build', 'tools', 'tornadoxp_radio_cli.exe')
BASEMAP = os.path.join(ROOT, 'scenario_cache', 'basemap')
PAGE = os.path.join(ROOT, 'tools', 'viz', 'index.html')


def parse_iso(s):
    return dt.datetime.strptime(s, '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=dt.timezone.utc)


# --- reflectivity palette (dBZ -> RGBA), NWS-like; byte 0 = nothing
REFL_STOPS = [(5, (4, 233, 231)), (10, (1, 159, 244)), (15, (3, 0, 244)), (20, (2, 253, 2)), (25, (1, 197, 1)),
              (30, (0, 142, 0)), (35, (253, 248, 2)), (40, (229, 188, 0)), (45, (253, 149, 0)), (50, (253, 0, 0)),
              (55, (212, 0, 0)), (60, (188, 0, 0)), (65, (248, 0, 253)), (70, (152, 84, 198)), (75, (253, 253, 253))]


def refl_palette(scale, offset):
    plte, trns = bytearray(), bytearray()
    for b in range(256):
        dbz = b * scale + offset
        rgb, a = (0, 0, 0), 0
        if b > 0 and dbz >= REFL_STOPS[0][0]:
            for lo, c in REFL_STOPS:
                if dbz >= lo:
                    rgb = c
            a = 120 if dbz < 15 else 175 if dbz < 25 else 215
        plte += bytes(rgb)
        trns.append(a)
    return bytes(plte), bytes(trns)


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)


def recolour_png(src, dst, plte, trns):
    """8-bit grayscale PNG -> the same pixels as palette indices (no decoding: the filtered bytes are identical)."""
    raw = open(src, 'rb').read()
    assert raw[:8] == b'\x89PNG\r\n\x1a\n', src
    out, pos = [raw[:8]], 8
    while pos < len(raw):
        n = struct.unpack('>I', raw[pos:pos + 4])[0]
        kind, data = raw[pos + 4:pos + 8], raw[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b'IHDR':
            w, h, depth, ctype = struct.unpack('>IIBB', data[:10])
            if depth != 8 or ctype != 0:
                raise SystemExit('%s: expected 8-bit grayscale, got depth %d type %d' % (src, depth, ctype))
            out += [chunk(b'IHDR', data[:9] + b'\x03' + data[10:]), chunk(b'PLTE', plte), chunk(b'tRNS', trns)]
        elif kind in (b'IDAT', b'IEND'):
            out.append(chunk(kind, data))
    open(dst, 'wb').write(b''.join(out))


# --- map outlines clipped to the box
def rings_of(geom):
    if geom['type'] == 'Polygon':
        return geom['coordinates']
    return [r for p in geom['coordinates'] for r in p]


def clip_outlines(path, box, nd):
    latS, latN, lonW, lonE = box
    out = []
    for f in json.load(open(path, encoding='utf-8', errors='replace'))['features']:
        for r in rings_of(f['geometry']):
            if not r:
                continue
            xs, ys = [p[0] for p in r], [p[1] for p in r]
            if max(xs) < lonW or min(xs) > lonE or max(ys) < latS or min(ys) > latN:
                continue
            flat, last = [], None
            for x, y in r:
                q = (round(x, nd), round(y, nd))
                if q != last:
                    flat += [q[0], q[1]]
                    last = q
            out.append(flat)
    return out


def epoch(s):
    return int(parse_iso(s).timestamp())


def main():
    ap = argparse.ArgumentParser(description='Replay page for a TornadoXP historical scenario.')
    ap.add_argument('name')
    ap.add_argument('--mode', type=int, default=0, help='brain mode: 0 realistic, 1 boosted, 2 max')
    ap.add_argument('--seed', type=int, default=0, help='brain.seed (other dice)')
    ap.add_argument('--step', type=int, default=1, help='use every Nth radar frame')
    ap.add_argument('--out', help='output folder (default viz/<name>)')
    ap.add_argument('--no-radio', dest='radio', action='store_false',
                    help='skip the weather radio audio (tornadoxp_radio_cli, Windows speech)')
    ap.add_argument('--lat', type=float), ap.add_argument('--lon', type=float)
    a = ap.parse_args()
    sc = radarscen.SCENARIOS.get(a.name)
    if not sc:
        raise SystemExit('unknown scenario %s (radarscen.py --list)' % a.name)
    sdir = os.path.join(ROOT, 'scenarios_full', a.name)  # full-resolution radar (the sim runs the baked copy)
    out = a.out or os.path.join(ROOT, 'viz', a.name)
    icao, alat, alon = sc['airport']
    if a.lat is not None:
        alat, alon = a.lat, a.lon

    # 1. the headless run
    track_csv = os.path.join(ROOT, 'build', 'viz_track.csv')
    cmd = [EXE, ROOT, a.name, sc['start'], sc['end'], str(alat), str(alon), 'brain.mode=%d' % a.mode,
           'brain.scenario_dice=1',  # the dice, not the damage paths (scenarios are historical in the plugin)
           'brain.seed=%d' % a.seed, '--track', track_csv]
    print('running', ' '.join(cmd[1:]), flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise SystemExit(res.stdout + res.stderr)
    summary = [l.strip() for l in res.stdout.splitlines() if l.strip() and not l.strip().startswith('log:')]
    print('\n'.join(summary))

    t0, t1 = epoch(sc['start']), epoch(sc['end'])
    if os.path.exists(out):
        shutil.rmtree(out)
    os.makedirs(os.path.join(out, 'radar'))
    # 2. plugin log, sim time stamps HH:MM:SS -> epoch (the run is shorter than a day)
    log = []
    base = dt.datetime.fromtimestamp(t0, dt.timezone.utc).replace(hour=0, minute=0, second=0)
    for line in open(os.path.join(ROOT, 'build', 'headless.log'), encoding='utf-8', errors='replace'):
        if len(line) < 10 or line[2] != ':' or line[5] != ':':
            continue
        h, m, s = int(line[:2]), int(line[3:5]), int(line[6:8])
        t = int((base + dt.timedelta(hours=h, minutes=m, seconds=s)).timestamp())
        if t < t0 - 3600:
            t += 86400
        text = line[9:].rstrip()
        kind = text.split(':', 1)[0]
        if kind == 'Radar' and not text.startswith('Radar: new'):
            continue  # per-scan tracker chatter
        log.append([t, text])

    # 3. storm track: per sample time, one row per storm
    times, rows = [], []
    with open(track_csv, newline='') as f:
        for r in csv.DictReader(f):
            t = int(r['t'])
            if not times or times[-1] != t:
                times.append(t)
                rows.append([])
            rows[-1].append([int(r['id']), float(r['lat']), float(r['lon']), float(r['torLat']), float(r['torLon']),
                             int(r['stage']), int(r['ef']), int(r['peak']), int(r['shape']), int(r['warned']),
                             int(r['radarId']), int(r['latched']), int(r['pending']), int(float(r['torAt'])),
                             r['warnKey']])

    # 4. warnings (every product: polygon valid polygon_begin..polygon_end)
    warns = []
    ev = json.load(open(os.path.join(sdir, 'warnings', 'events.geojson'), encoding='utf-8'))
    for f in ev['features']:
        p = f['properties']
        g = f['geometry']
        polys = [[[round(x, 3), round(y, 3)] for x, y in poly[0]] for poly in g['coordinates']] if g else []
        warns.append({'pid': p['product_id'], 'key': '%s.TO.W.%d' % (p['wfo'], p['eventid']), 'wfo': p['wfo'], 'id': p['eventid'],
                      'status': p['status'], 'b': epoch(p['polygon_begin']), 'e': epoch(p['polygon_end']),
                      'issue': epoch(p['issue']), 'tor': p.get('tornadotag'), 'dmg': p.get('damagetag'),
                      'pds': bool(p.get('is_pds')), 'emer': bool(p.get('is_emergency')),
                      'loc': p.get('locations') or '', 'poly': polys})

    # 4b. weather radio: each new warning read with the alert header (src/radio: two-tone + sound-alike bursts that
    # are not a SAME message, nothing near 1050 Hz), each upgrade of its wording (observed / considerable /
    # catastrophic / PDS / emergency) read without it. For local playback only.
    radio = []
    if a.radio:
        rank = lambda w: (w['tor'] == 'OBSERVED') + 2 * (w['dmg'] == 'CONSIDERABLE' or w['pds']) + \
            4 * (w['dmg'] == 'CATASTROPHIC' or w['emer'])
        level, todo = {}, []
        for w in sorted(warns, key=lambda w: (w['b'], w['pid'])):
            if w['e'] < t0 or w['b'] > t1 or w['status'] in ('CAN', 'EXP'):
                continue
            new = w['status'] == 'NEW'
            if new or rank(w) > level.get(w['key'], 0):
                todo.append((w, new))
            level[w['key']] = max(level.get(w['key'], 0), rank(w))
        os.makedirs(os.path.join(out, 'radio'), exist_ok=True)
        done = set()
        for k, (w, new) in enumerate(todo):
            if w['pid'] in done:
                continue
            done.add(w['pid'])
            txt = os.path.join(sdir, 'warnings', 'nwstext', w['pid'] + '.txt')
            wav = os.path.join(out, 'radio', w['pid'] + '.wav')
            if not os.path.exists(txt):
                continue
            r = subprocess.run([RADIO, txt, wav, '--header', 'near' if new else 'off', '--fs', '11025'],
                               capture_output=True, text=True)
            if r.returncode != 0 or not os.path.exists(wav):
                print('  radio: %s failed: %s' % (w['pid'], (r.stderr or r.stdout).strip()))
                continue
            tags = ', '.join(x for x in (w['tor'], w['dmg'], 'PDS' if w['pds'] else '', 'EMERGENCY' if w['emer'] else '') if x)
            radio.append({'t': w['b'], 'pid': w['pid'], 'file': 'radio/' + w['pid'] + '.wav', 'key': w['key'],
                          'kind': 'new' if new else 'update', 'tags': tags, 'loc': w['loc']})
            if k % 10 == 0:
                print('  radio %d/%d' % (k, len(todo)), flush=True)

    # 5. outlook
    outlook = []
    ol = os.path.join(sdir, 'outlook.json')
    if os.path.exists(ol):
        for i in json.load(open(ol))['issuances']:
            outlook.append({'prodiss': i['prodiss'], 'issue': i['issue'], 'expire': i['expire'],
                            'areas': [{'th': ar['threshold'],
                                       'rings': [[[round(x, 3), round(y, 3)] for x, y in ring] for ring in ar['rings']]}
                                      for ar in i['areas']]})

    # 6. radar frames
    idx = json.load(open(os.path.join(sdir, 'radar', 'index.json')))
    refl = idx['products']['refl']
    plte, trns = refl_palette(refl['encoding']['scale'], refl['encoding']['offset'])
    frames = [fr for fr in refl['frames'] if t0 - 300 <= epoch(fr['t']) <= t1][::max(1, a.step)]
    for k, fr in enumerate(frames):
        name = os.path.basename(fr['file'])
        recolour_png(os.path.join(sdir, 'radar', fr['file']), os.path.join(out, 'radar', name), plte, trns)
        fr['_out'] = 'radar/' + name
        if k % 50 == 0:
            print('  radar %d/%d' % (k, len(frames)), flush=True)
    g = refl['grid']

    data = {
        'name': a.name, 'title': sc['title'], 'notes': sc.get('notes', ''), 't0': t0, 't1': t1, 'box': sc['box'],
        'airport': [icao, alat, alon], 'mode': ['realistic', 'boosted', 'max'][a.mode], 'seed': a.seed, 'summary': summary,
        'grid': {'latN': g['lat_n'] + g['dlat'] / 2, 'lonW': g['lon_w'] - g['dlon'] / 2,
                 'latS': g['lat_n'] + g['dlat'] / 2 - g['ny'] * g['dlat'], 'lonE': g['lon_w'] - g['dlon'] / 2 + g['nx'] * g['dlon']},
        'frames': [[epoch(fr['t']), fr['_out']] for fr in frames],
        'warnings': warns, 'outlook': outlook, 'log': log, 'radio': radio,
        'track': {'t': times, 'rows': rows},
        'states': clip_outlines(os.path.join(BASEMAP, 'us-states.json'), sc['box'], 3),
        'counties': clip_outlines(os.path.join(BASEMAP, 'us-counties.json'), sc['box'], 3),
    }
    with open(os.path.join(out, 'data.js'), 'w', encoding='utf-8') as f:
        f.write('window.SCEN=')
        json.dump(data, f, separators=(',', ':'))
        f.write(';\n')
    shutil.copy(PAGE, os.path.join(out, 'index.html'))
    size = sum(os.path.getsize(os.path.join(d, x)) for d, _, fs in os.walk(out) for x in fs)
    print('wrote %s (%d radar frames, %.1f MB)' % (out, len(frames), size / 1e6))


if __name__ == '__main__':
    main()

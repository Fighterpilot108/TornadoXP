"""TornadoXP - live feed (docs/PLAN_radar_scenario.md, Phase 4).

    python livefeed.py --lat 31.23 --lon -94.75                 around a point (the plugin passes the aircraft's)
    python livefeed.py --lat 31.23 --lon -94.75 --out <dir>     default out: <plugin>/live next to this tools folder

Keeps a folder in the historical-scenario format (radarscen.py) up to date with live data, so the plugin's
scenario code plays it on X-Plane's clock (set to real time):
  - NOAA MRMS radar: the newest scans of the 5 products from AWS Open Data (noaa-mrms-pds), checked every
    --radar-s; each scan cropped to a box --range-nm around the point by tornadoxp_radar.exe; older than
    --keep-h pruned.
  - Tornado warnings from IEM (Iowa State; NOT the NWS warning system), every --warn-s: the interval API for the
    last 3 hours with every update, and each new product's text once (at most 1 request per second).
Writes radar/index.json, radar/<product>/*.png, warnings/events.geojson, warnings/nwstext/, status.json.
Files are replaced whole (write + rename), so the plugin never reads half a file. Standard library only.
"""
import argparse
import datetime as dt
import json
import math
import os
import shutil
import subprocess
import sys
import time
import traceback
import urllib.parse
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import radarscen as rs  # noqa: E402  (fetch, parsers, product list)
import outlook as spc  # noqa: E402  (SPC tornado outlook areas via IEM)


rs.UA = {'User-Agent': 'TornadoXP-livefeed (flight-sim weather add-on)'}

UTC = dt.timezone.utc


LOGFILE = None  # <out>/livefeed.log: messages survive the console window closing


def log(msg):
    line = time.strftime('%Y-%m-%d %H:%M:%S ') + msg
    print(line, flush=True)
    if LOGFILE:
        try:
            with open(LOGFILE, 'a', encoding='utf-8') as f:
                f.write(line + '\n')
        except OSError:
            pass


def find_exe():
    for d in (HERE, os.path.join(os.path.dirname(HERE), 'build', 'tools')):
        for n in ('tornadoxp_radar.exe', 'tornadoxp_radar'):
            p = os.path.join(d, n)
            if os.path.exists(p):
                return p
    raise SystemExit('tornadoxp_radar(.exe) not found next to this script or in build/tools (run build.ps1)')


def write_json(path, obj, indent=None):
    tmp = path + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        json.dump(obj, f, indent=indent)
    # Windows refuses to replace a file another program has open (the plugin reads these every few seconds):
    # wait for it instead of failing (2026-12-03: an unprotected failure here is the likely cause of the feed
    # stopping by itself after ~45 min)
    for k in range(40):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            time.sleep(0.05)
    os.replace(tmp, path)  # still busy after 2 s: let the caller see the error


CLOCK_OFFSET = dt.timedelta(0)  # --now (tests): pretend it is that time
CLOCK_FIXED = None              # --now with --once: the clock stands still (comparable test runs)


def now_utc():
    return CLOCK_FIXED or dt.datetime.now(UTC) + CLOCK_OFFSET


def stamp(t):
    return t.strftime('%Y%m%d-%H%M%S')


class Live:
    def __init__(self, a):
        self.a = a
        self.exe = find_exe()
        self.out = os.path.abspath(a.out)
        r = a.range_nm / 60.0
        self.box = [round(a.lat - r, 2), round(a.lat + r, 2),
                    round(a.lon - r / math.cos(math.radians(a.lat)), 2), round(a.lon + r / math.cos(math.radians(a.lat)), 2)]
        self.prod = {}       # short -> {'mrms', 'encoding', 'grid', 'frames': [...]}
        self.last_key = {}   # short -> newest S3 key handled
        self.texts = {}      # product id -> text
        self.events_json = None
        self.n_warn = 0
        self.err = ''
        self.last_scan = None
        self.start()

    # ------------------------------------------------------------ folder
    def start(self):
        idx_path = os.path.join(self.out, 'radar', 'index.json')
        old = None
        if os.path.exists(idx_path):
            try:
                old = json.load(open(idx_path))
            except Exception:
                old = None
        if old and old.get('live') and old.get('box') == self.box:
            for short, p in old['products'].items():
                p['frames'] = [f for f in p['frames'] if os.path.exists(os.path.join(self.out, 'radar', f['file']))]
                self.prod[short] = p
                if p['frames']:
                    t = rs.parse_iso(p['frames'][-1]['t'])
                    self.last_key[short] = 'CONUS/%s/%s/MRMS_%s_%s.grib2.gz' % (
                        p['mrms'], t.strftime('%Y%m%d'), p['mrms'], stamp(t))
            log('resuming the live folder (same box): %d reflectivity scans kept' %
                len(self.prod.get('refl', {}).get('frames', [])))
        else:
            for sub in ('radar', 'warnings'):
                shutil.rmtree(os.path.join(self.out, sub), ignore_errors=True)
            log('new live folder for box lat %.2f..%.2f lon %.2f..%.2f' % tuple(self.box))
        os.makedirs(os.path.join(self.out, 'warnings', 'nwstext'), exist_ok=True)
        tdir = os.path.join(self.out, 'warnings', 'nwstext')
        for n in os.listdir(tdir):
            if n.endswith('.txt'):
                self.texts[n[:-4]] = open(os.path.join(tdir, n), encoding='utf-8', errors='replace').read()

    # ------------------------------------------------------------ radar
    def s3_after(self, prefix, after):
        ns = '{http://s3.amazonaws.com/doc/2006-03-01/}'
        q = {'list-type': '2', 'prefix': prefix, 'start-after': after, 'max-keys': '200'}
        root = ET.fromstring(rs.fetch(rs.S3 + '/?' + urllib.parse.urlencode(q)))
        return [(c.find(ns + 'Key').text, int(c.find(ns + 'Size').text)) for c in root.findall(ns + 'Contents')]

    def radar(self):
        now = now_utc()
        cut = now - dt.timedelta(minutes=self.a.backfill_min)
        new_scans = 0
        for short, mrms in rs.PRODUCTS.items():
            keys = []
            for day in sorted({cut.date(), now.date()}):
                prefix = 'CONUS/%s/%s/' % (mrms, day.strftime('%Y%m%d'))
                after = prefix + 'MRMS_%s_%s' % (mrms, stamp(cut))
                if self.last_key.get(short, '') > after:
                    after = self.last_key[short]
                keys += self.s3_after(prefix, after)
            keys = [(k, s) for k, s in keys if rs.scan_time(k) and cut <= rs.scan_time(k) <= now]  # <= now: --now tests
            p = self.prod.setdefault(short, {'mrms': mrms, 'frames': []})
            odir = os.path.join(self.out, 'radar', short)
            os.makedirs(odir, exist_ok=True)
            for key, size in keys:
                t = rs.scan_time(key)
                gz = os.path.join(self.out, 'radar', '_download.grib2.gz')
                open(gz, 'wb').write(rs.fetch(rs.S3 + '/' + key))
                name = stamp(t) + '.png'
                r = subprocess.run([self.exe, 'crop', gz, os.path.join(odir, name), mrms] + [str(v) for v in self.box],
                                   capture_output=True, text=True)
                os.remove(gz)
                try:
                    info = json.loads(r.stdout.strip())
                except ValueError:
                    info = {'ok': False, 'error': (r.stderr or 'no output').strip()}
                if not info.get('ok'):
                    log('%s %s: crop failed: %s' % (short, name, info.get('error')))
                    self.last_key[short] = key
                    continue
                grid = {k: info[k] for k in ('nx', 'ny', 'lat_n', 'lon_w', 'dlat', 'dlon')}
                if p.get('grid') not in (None, grid):  # MRMS changed its grid: start this product over
                    for f in p['frames']:
                        try:
                            os.remove(os.path.join(self.out, 'radar', f['file']))
                        except OSError:
                            pass
                    p['frames'] = []
                p['grid'] = grid
                p['encoding'] = {k: info[k] for k in ('scale', 'offset', 'unit')}
                p['frames'].append({'t': rs.iso(t), 'file': short + '/' + name, 'max': info['max']})
                self.last_key[short] = key
                new_scans += 1
                if short == 'refl':
                    self.last_scan = t
                    log('radar %s  max %.0f dBZ  (%.1f min old)' % (t.strftime('%H:%M:%SZ'), info['max'],
                                                                     (now_utc() - t).total_seconds() / 60))
        # prune
        old = now - dt.timedelta(hours=self.a.keep_h)
        for short, p in self.prod.items():
            keep = []
            for f in p['frames']:
                if rs.parse_iso(f['t']) < old:
                    try:
                        os.remove(os.path.join(self.out, 'radar', f['file']))
                    except OSError:
                        pass
                else:
                    keep.append(f)
            p['frames'] = keep
        if new_scans or not os.path.exists(os.path.join(self.out, 'radar', 'index.json')):
            index = {'source': 'NOAA MRMS, live (AWS Open Data, noaa-mrms-pds)', 'live': True, 'box': self.box,
                     'updated': rs.iso(now_utc()),
                     'note': 'value = byte * scale + offset; byte 0 = nothing / no data. Rows north to south.',
                     'products': {k: v for k, v in self.prod.items() if v.get('grid')}}
            write_json(os.path.join(self.out, 'radar', 'index.json'), index, indent=1)

    # ------------------------------------------------------------ warnings
    def warnings(self):
        end = now_utc()
        begin = end - dt.timedelta(hours=3)
        url = rs.IEM + '/api/1/vtec/sbw_interval.geojson?' + urllib.parse.urlencode(
            {'begints': rs.iso(begin), 'endts': rs.iso(end + dt.timedelta(minutes=5)), 'only_new': 'false'})
        j = json.loads(rs.fetch(url, tries=2))
        latS, latN, lonW, lonE = self.box
        rows = []
        for f in j['features']:
            p = f['properties']
            if p.get('phenomena') != 'TO' or p.get('significance') != 'W' or not f.get('geometry'):
                continue
            if f['geometry']['type'] == 'Polygon':
                f['geometry'] = {'type': 'MultiPolygon', 'coordinates': [f['geometry']['coordinates']]}
            la, lo = rs.centroid(f['geometry'])
            if latS <= la <= latN and lonW <= lo <= lonE:
                rows.append(f)
        rows.sort(key=lambda f: (f['properties']['utc_polygon_begin'], f['properties']['product_id']))
        tdir = os.path.join(self.out, 'warnings', 'nwstext')
        feats = []
        for f in rows:
            p = f['properties']
            pid = p['product_id']
            if pid not in self.texts:
                try:
                    text = rs.fetch(rs.IEM + '/api/1/nwstext/' + pid, tries=1, pause=1.0).decode('utf-8', 'replace')
                    self.texts[pid] = text
                    open(os.path.join(tdir, pid + '.txt'), 'w', encoding='utf-8').write(text)
                    log('TOR %s #%d %s %s %s' % (p['wfo'], p['eventid'], p['status'], pid,
                                                ' '.join(str(x) for x in (p.get('locations') or '').split()[:6])))
                except Exception as e:  # not in IEM yet: next round
                    log('text %s not available yet (%s)' % (pid, e))
                    continue
            t = rs.tags_from(rs.segment_for(self.texts[pid], p['wfo'], p['eventid']))
            feats.append({'type': 'Feature', 'geometry': f['geometry'], 'properties': {
                'wfo': p['wfo'], 'eventid': p['eventid'], 'phenomena': 'TO', 'significance': 'W', 'status': p['status'],
                'product_id': pid, 'issue': p['utc_issue'], 'expire': p['utc_expire'],
                'polygon_begin': p['utc_polygon_begin'], 'polygon_end': p['utc_polygon_end'],
                'locations': p.get('locations'), 'tornadotag': t['tornadotag'], 'damagetag': t['damagetag'],
                'is_pds': t['is_pds'], 'is_emergency': t['is_emergency'], 'motion': t['motion'], 'live': True}})
        gj = {'type': 'FeatureCollection', 'live': True,
              'source': 'IEM (Iowa State), live tornado warnings; not the NWS warning system', 'features': feats}
        s = json.dumps(gj)
        if s != self.events_json:
            write_json(os.path.join(self.out, 'warnings', 'events.geojson'), gj)
            self.events_json = s
        active = {(f['properties']['wfo'], f['properties']['eventid']) for f in feats
                  if f['properties']['status'] not in ('CAN', 'EXP') and f['properties']['polygon_end'] > rs.iso(end)}
        self.n_warn = len(active)

    def status(self):
        write_json(os.path.join(self.out, 'status.json'), {
            'wall': time.time(), 'now': rs.iso(now_utc()), 'center': [self.a.lat, self.a.lon], 'box': self.box,
            'radar_last': rs.iso(self.last_scan) if self.last_scan else None,
            'radar_scans': len(self.prod.get('refl', {}).get('frames', [])),
            'tor_active': self.n_warn, 'error': self.err})

    def run(self):
        log('TornadoXP live feed: radar every %ds, warnings every %ds, box %d nm around %.3f, %.3f -> %s' % (
            self.a.radar_s, self.a.warn_s, self.a.range_nm, self.a.lat, self.a.lon, self.out))
        next_r = next_w = 0.0
        self.next_o = 0.0
        while True:
            try:
                next_r, next_w = self.step(next_r, next_w)
            except KeyboardInterrupt:
                raise
            except Exception:  # never let one bad cycle end the feed
                log('ERROR (feed keeps running)\n' + traceback.format_exc())
            time.sleep(2)

    def step(self, next_r, next_w):
        if True:
            t = time.time()
            errs = []
            if t >= next_w:
                next_w = t + self.a.warn_s
                try:
                    self.warnings()
                except Exception as e:
                    errs.append('warnings: %s' % e)
            if t >= getattr(self, 'next_o', 0.0):
                self.next_o = t + self.a.outlook_s
                try:
                    end = now_utc()
                    doc = spc.fetch_json(end - dt.timedelta(hours=30), end)
                    spc.write_json(os.path.join(self.out, 'outlook.json'), doc)
                    log('outlook: %d issuances (SPC day 1 tornado areas via IEM)' % len(doc['issuances']))
                except Exception as e:
                    self.next_o = t + 300  # try again in 5 min
                    errs.append('outlook: %s' % e)
            if t >= next_r:
                next_r = t + self.a.radar_s
                try:
                    self.radar()
                except Exception as e:
                    errs.append('radar: %s' % e)
            for e in errs:
                log('ERROR ' + e)
            self.err = '; '.join(errs)
            self.status()
        return next_r, next_w


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--lat', type=float, required=True)
    ap.add_argument('--lon', type=float, required=True)
    ap.add_argument('--range-nm', type=float, default=250)
    ap.add_argument('--out', default=os.path.join(os.path.dirname(HERE), 'live'))
    ap.add_argument('--radar-s', type=int, default=30)
    ap.add_argument('--warn-s', type=int, default=60)
    ap.add_argument('--outlook-s', type=int, default=1800, help='SPC outlook refresh (it changes ~5 times a day)')
    ap.add_argument('--backfill-min', type=int, default=36)
    ap.add_argument('--keep-h', type=float, default=2.0)
    ap.add_argument('--now', help='test: pretend it is this UTC time (2026-04-24T01:00:00Z)')
    ap.add_argument('--once', action='store_true', help='test: one round, then exit')
    a = ap.parse_args()
    global LOGFILE, CLOCK_OFFSET, CLOCK_FIXED
    if a.now:
        CLOCK_OFFSET = rs.parse_iso(a.now) - dt.datetime.now(UTC)
        if a.once:
            CLOCK_FIXED = rs.parse_iso(a.now)
    os.makedirs(a.out, exist_ok=True)
    LOGFILE = os.path.join(a.out, 'livefeed.log')
    try:
        live = Live(a)
        if a.once:
            live.next_o = 0.0
            live.step(0.0, 0.0)
            return
        live.run()
    except KeyboardInterrupt:
        log('stopped')
    except BaseException:
        log('FATAL\n' + traceback.format_exc())
        raise


if __name__ == '__main__':
    main()

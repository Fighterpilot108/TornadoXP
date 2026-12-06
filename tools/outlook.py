"""SPC Day 1 TORNADO outlook areas from the Iowa Environmental Mesonet (IEM) archive -> TornadoXP outlook.json.

No requests to SPC/NOAA: IEM's archive service returns every Day 1 issuance in a time window as a zipped shapefile
(~10 KB per day), https://mesonet.agron.iastate.edu/cgi-bin/request/gis/outlooks.py (d=1, type=C, sts, ets).

outlook.json:
  {"source": ..., "generated_at": ISO, "issuances": [
     {"prodiss": unix, "issue": unix, "expire": unix, "cycle": int,
      "areas": [{"threshold": "0.05" | "CIG1" ..., "rings": [[[lon, lat], ...], ...]}]}]}
Rings of one area are tested even-odd (holes subtract), so overlapping ("cake") and cut-out layers both work.

Usage:
  outlook.py --start 2026-04-17T00:00Z --end 2026-04-18T06:00Z --out outlook.json
  outlook.py --hours 30 --out outlook.json          (the last 30 hours: what live mode uses)
Also imported by radarscen.py and livefeed.py (fetch_json / write_json).
"""
import argparse
import datetime as dt
import io
import json
import os
import struct
import time
import urllib.request
import zipfile

URL = 'https://mesonet.agron.iastate.edu/cgi-bin/request/gis/outlooks.py?d=1&type=C&sts=%s&ets=%s'
UA = {'User-Agent': 'TornadoXP (X-Plane plugin; SPC outlook areas via IEM, a few requests a day)'}


def _iso(t):
    return t.strftime('%Y-%m-%dT%H:%MZ')


def _unix(stamp):  # YYYYMMDDHHMM (UTC)
    return int(dt.datetime.strptime(stamp, '%Y%m%d%H%M').replace(tzinfo=dt.timezone.utc).timestamp())


def download(start, end, tries=3):
    url = URL % (_iso(start), _iso(end))
    for k in range(tries):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=60) as r:
                return r.read()
        except Exception:
            if k == tries - 1:
                raise
            time.sleep(5 * (k + 1))


def _dbf(data):
    n, hl, rl = struct.unpack('<IHH', data[4:12])
    fields, p = [], 32
    while data[p] != 0x0D:
        fields.append((data[p:p + 11].split(b'\0')[0].decode('ascii'), data[p + 16]))
        p += 32
    rows, p = [], hl
    for _ in range(n):
        rec, o, row = data[p + 1:p + rl], 0, {}
        p += rl
        for name, ln in fields:
            row[name] = rec[o:o + ln].decode('latin-1').strip()
            o += ln
        rows.append(row)
    return rows


def _shp(data):
    """Polygon records -> list of rings per record ([[lon, lat], ...]); None for a null shape."""
    out, p = [], 100
    while p + 8 <= len(data):
        length = struct.unpack('>i', data[p + 4:p + 8])[0] * 2
        c = data[p + 8:p + 8 + length]
        p += 8 + length
        stype = struct.unpack('<i', c[0:4])[0]
        if stype == 0:
            out.append(None)
            continue
        if stype not in (5, 15, 25):
            raise ValueError('unexpected shape type %d' % stype)
        nparts, npts = struct.unpack('<ii', c[36:44])
        parts = list(struct.unpack('<%di' % nparts, c[44:44 + 4 * nparts])) + [npts]
        q = 44 + 4 * nparts
        pts = [struct.unpack('<dd', c[q + 16 * i:q + 16 * i + 16]) for i in range(npts)]
        out.append([[[round(x, 5), round(y, 5)] for x, y in pts[parts[k]:parts[k + 1]]] for k in range(nparts)])
    return out


def parse(zbytes):
    z = zipfile.ZipFile(io.BytesIO(zbytes))
    names = z.namelist()
    shp = z.read(next(n for n in names if n.lower().endswith('.shp')))
    dbf = z.read(next(n for n in names if n.lower().endswith('.dbf')))
    rows, shapes = _dbf(dbf), _shp(shp)
    if len(rows) != len(shapes):
        raise ValueError('shapefile: %d records but %d shapes' % (len(rows), len(shapes)))
    iss = {}
    for row, rings in zip(rows, shapes):
        if rings is None or row.get('CATEGORY') != 'TORNADO' or row.get('DAY') not in ('1', '1.0'):
            continue
        key = row['PRODISS']
        if key not in iss:
            iss[key] = {'prodiss': _unix(row['PRODISS']), 'issue': _unix(row['ISSUE']), 'expire': _unix(row['EXPIRE']),
                        'cycle': int(float(row.get('CYCLE') or -1)), 'areas': []}
        iss[key]['areas'].append({'threshold': row['THRESHOLD'], 'rings': rings})
    return sorted(iss.values(), key=lambda i: i['prodiss'])


def fetch_json(start, end):
    return {'source': 'SPC Day 1 tornado outlook via Iowa Environmental Mesonet (IEM) archive',
            'generated_at': dt.datetime.now(dt.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
            'window': [_iso(start), _iso(end)],
            'issuances': parse(download(start, end))}


def write_json(path, doc):
    tmp = path + '.tmp'
    with open(tmp, 'w', newline='\n') as f:
        json.dump(doc, f, separators=(',', ':'))
    for k in range(40):  # the plugin may have the file open for a moment
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            time.sleep(0.05)
    os.replace(tmp, path)


def summary(doc):
    L = []
    for i in doc['issuances']:
        th = sorted({a['threshold'] for a in i['areas']})
        L.append('  issued %s cycle %d valid %s-%s: %s' % (
            dt.datetime.fromtimestamp(i['prodiss'], dt.timezone.utc).strftime('%d %H:%MZ'), i['cycle'],
            dt.datetime.fromtimestamp(i['issue'], dt.timezone.utc).strftime('%d %H:%MZ'),
            dt.datetime.fromtimestamp(i['expire'], dt.timezone.utc).strftime('%d %H:%MZ'), ' '.join(th)))
    return '\n'.join(L) if L else '  (no tornado areas)'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--start')
    ap.add_argument('--end')
    ap.add_argument('--hours', type=float, help='instead of start/end: the last N hours')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    p = lambda s: dt.datetime.strptime(s.rstrip('Z'), '%Y-%m-%dT%H:%M').replace(tzinfo=dt.timezone.utc)
    if a.hours:
        end = dt.datetime.now(dt.timezone.utc)
        start = end - dt.timedelta(hours=a.hours)
    else:
        start, end = p(a.start), p(a.end)
    doc = fetch_json(start, end)
    write_json(a.out, doc)
    print('%d issuances -> %s' % (len(doc['issuances']), a.out))
    print(summary(doc))


if __name__ == '__main__':
    main()

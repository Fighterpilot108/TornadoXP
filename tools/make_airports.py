"""Airports for the Radar Station's right-click "Spawn at airport" -> map/airports.txt.

    python tools/make_airports.py

Every land airport with a runway (no heliports, no seaplane bases, no water runways) from X-Plane's own airport
database (Global Airports apt.dat, GPL) inside the MRMS radar area (20-55 N, 130-60 W). One line per airport, tab
separated:
    id  name  lat  lon  ft  surface  end1  end2  paved_ft  paved_surface  paved_end1  paved_end2
ft/surface/ends = the longest runway; paved_* = the longest asphalt or concrete runway (paved_ft 0: none).
Standard library only; reuses the apt.dat reader in scen_meta.py.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scen_meta  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LAT_S, LAT_N, LON_W, LON_E = 20.0, 55.0, -130.0, -60.0


def main():
    aps = [a for a in scen_meta.load_all_airports() if LAT_S <= a['lat'] <= LAT_N and LON_W <= a['lon'] <= LON_E]
    aps.sort(key=lambda a: a['id'])
    out = os.path.join(ROOT, 'map', 'airports.txt')
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        for a in aps:
            pe = a['pends'] or ['', '']
            row = [a['id'], a['name'].replace('\t', ' '), '%.5f' % a['lat'], '%.5f' % a['lon'], str(int(round(a['ft'], -1))),
                   a['surf'], a['ends'][0], a['ends'][1], str(int(round(a['pft'], -1))), a['psurf'], pe[0], pe[1]]
            f.write('\t'.join(row) + '\n')
    print('%d airports (%d with a paved runway) -> %s' % (len(aps), sum(1 for a in aps if a['pft'] > 0), out))


if __name__ == '__main__':
    main()

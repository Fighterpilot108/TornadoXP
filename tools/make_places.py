"""Town names for the Radar Station scope -> map/places.txt.

    python tools/make_places.py

Sources (US Census Bureau, public domain), in scenario_cache/places:
    gaz_place.zip    2023 Gazetteer, places (name, internal point lat/lon)
                     https://www2.census.gov/geo/docs/maps-data/data/gazetteer/2023_Gazetteer/2023_Gaz_place_national.zip
    sub-est2023.csv  2023 population estimates, cities and towns (SUMLEV 162)
                     https://www2.census.gov/programs-surveys/popest/datasets/2020-2023/cities/totals/sub-est2023.csv
Incorporated places with at least MIN_POP people (Census designated places have no estimate and are left out).
Output lines, biggest first: "lat lon population name". Standard library only.
"""
import csv, io, os, sys, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'scenario_cache', 'places')
OUT = os.path.join(ROOT, 'map', 'places.txt')
MIN_POP = 500
SUFFIXES = (' city and borough', ' consolidated government (balance)', ' metropolitan government (balance)',
            ' unified government (balance)', ' (balance)', ' city', ' town', ' village', ' borough', ' municipality',
            ' plantation', ' township')

pop = {}
with open(os.path.join(SRC, 'sub-est2023.csv'), encoding='latin-1', newline='') as f:
    for r in csv.DictReader(f):
        if r['SUMLEV'] == '162':
            pop[r['STATE'] + r['PLACE']] = int(r['POPESTIMATE2023'] or 0)

z = zipfile.ZipFile(os.path.join(SRC, 'gaz_place.zip'))
name = next(n for n in z.namelist() if n.lower().endswith('.txt'))
rows = []
with z.open(name) as fh:
    rd = csv.reader(io.TextIOWrapper(fh, encoding='utf-8', errors='replace'), delimiter='\t')
    head = [h.strip() for h in next(rd)]
    ix = {h: i for i, h in enumerate(head)}
    for r in rd:
        r = [c.strip() for c in r]
        p = pop.get(r[ix['GEOID']])
        if not p or p < MIN_POP:
            continue
        nm = r[ix['NAME']]
        for s in SUFFIXES:
            if nm.endswith(s):
                nm = nm[:-len(s)]
                break
        rows.append((p, float(r[ix['INTPTLAT']]), float(r[ix['INTPTLONG']]), nm))
rows.sort(key=lambda x: -x[0])
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
    f.write('# Town names for the TornadoXP Radar Station: US Census Bureau 2023 Gazetteer + population estimates (public domain)\n')
    for p, la, lo, nm in rows:
        f.write('%.4f %.4f %d %s\n' % (la, lo, p, nm))
print('%d places >= %d people -> %s (%d KB)' % (len(rows), MIN_POP, OUT, os.path.getsize(OUT) // 1024))

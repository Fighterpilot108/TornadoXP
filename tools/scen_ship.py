"""Make the small scenario that ships, from the full one (user plan 2026-12-07: baked storm cells, no radar bundle).

    python tools/scen_ship.py 2026-04-23_enid          one scenario
    python tools/scen_ship.py --all                     every scenario in scenarios_full/

Steps, on <project>/scenarios_full/<name>/ (made by tools/radarscen.py):
  1. tools/scen_meta.py   scenario.json (label, start airports from X-Plane's apt.dat, reported tornadoes)
  2. tools/dat_tracks.py  damage.json (surveyed tornado damage paths, NWS Damage Assessment Toolkit; cached)
  3. tornadoxp_radar bake -> <project>/scenarios/<name>/: the storm finder's cores for every scan (radar/cells.json),
     a reduced reflectivity loop for the pictures (every 2nd scan, 2 km), and the warnings, outlook and the rest.
build.ps1 then mirrors scenarios/ into the plugin. Standard library only.
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FULL = os.path.join(ROOT, 'scenarios_full')
EXE = os.path.join(ROOT, 'build', 'tools', 'tornadoxp_radar.exe')


def run(cmd):
    print('>', ' '.join(os.path.relpath(c, ROOT) if os.path.isabs(c) else c for c in cmd), flush=True)
    r = subprocess.run(cmd, cwd=ROOT)
    if r.returncode != 0:
        sys.exit('failed (%d): %s' % (r.returncode, ' '.join(cmd)))


def ship(name):
    if not os.path.isdir(os.path.join(FULL, name)):
        sys.exit('no full scenario %s in %s (tools/radarscen.py %s first)' % (name, FULL, name))
    py = sys.executable
    run([py, '-I', os.path.join(ROOT, 'tools', 'scen_meta.py'), name])
    run([py, '-I', os.path.join(ROOT, 'tools', 'dat_tracks.py'), name])
    extra = []
    try:  # 5-minute radar (scenarios before MRMS's archive, tools/radarscen.py radar_n0q): every scan in the pictures
        import datetime as dt, json
        fr = json.load(open(os.path.join(FULL, name, 'radar', 'index.json')))['products']['refl']['frames']
        ts = [dt.datetime.strptime(f['t'], '%Y-%m-%dT%H:%M:%SZ') for f in fr]
        gaps = sorted((b - a).total_seconds() for a, b in zip(ts, ts[1:]))
        if gaps and gaps[len(gaps) // 2] >= 240:
            extra = ['--every', '1']
    except (OSError, KeyError, ValueError):
        pass
    run([EXE, 'bake', os.path.join(FULL, name), os.path.join(ROOT, 'scenarios', name)] + extra)


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    if not os.path.exists(EXE):
        sys.exit('build the tools first (build.ps1): %s' % EXE)
    names = sorted(n for n in os.listdir(FULL) if os.path.isdir(os.path.join(FULL, n))) if args[0] == '--all' else args
    for n in names:
        ship(n)


if __name__ == '__main__':
    main()

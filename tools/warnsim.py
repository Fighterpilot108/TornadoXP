"""TornadoXP warning simulator: "sends" simulated tornado warnings to the plugin, offline.

It plays a scenario in (optionally sped-up) real time and, every few seconds, writes what a live warning
feed would show at that moment into the plugin's feed folder - the same files the live Iowa Environmental
Mesonet (IEM) feed will provide later, so the plugin's test path and live path are the same:

  feed/sbw.geojson            warnings active now (latest polygon per warning), IEM geojson/sbw.py fields
  feed/nwstext/<id>.txt       each warning / statement text (TIME...MOT...LOC gives storm position + motion)
  feed/outlook.json           SPC day-1 tornado outlook (IEM json/spcoutlook.py format)
  feed/clock.json             test only: scenario time, speed-up, wall-clock stamp
  feed/truth.json             test only: where the storms really are (for the map's error check)
  feed/scenario_summary.txt   the whole timeline, readable

Everything is fake and marked as a test (VTEC class "T", SIMULATED TEST banner, "simulated": true).
Nothing is sent anywhere: the files are only read by the TornadoXP plugin on this PC.

Usage:
  warnsim.py run [--storms N] [--seed S] [--rate R] [--start MIN] [--out DIR]
  warnsim.py run --scenario test_02_outbreak     replay an old tools/gen_warnings.py scenario
  warnsim.py summary [--storms N] [--seed S]     print the timeline only
  warnsim.py clear [--out DIR]                   empty the feed folder
"""
import argparse
import datetime as dt
import json
import math
import os
import random
import re
import shutil
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_warnings as gw  # town list, location wording, warning text  # noqa: E402

# The 80 x 80 mile test square centred on Manhattan, Kansas
CENTRE = (39.18, -96.57)
BOX = (38.60, 39.76, -97.32, -95.82)  # lat min, lat max, lon min, lon max
TICK_S = 5.0

# Default scenario "kansas_discrete": five discrete supercells moving north-east, each one a test case.
#   t0/life: minutes from scenario start; from: deg the storm comes from; turn: deg/min (right) after turn_at
STORMS = [
    dict(name="off-position re-issue", lat=39.42, lon=-97.15, t0=0, dfrom=235, kt=30, life=55),
    dict(name="upgrade + right turn", lat=39.02, lon=-97.18, t0=10, dfrom=240, kt=33, life=75, turn=0.6, turn_at=30),
    dict(name="cancelled early", lat=38.68, lon=-97.10, t0=25, dfrom=230, kt=28, life=60, cancel_at=20),
    dict(name="emergency wedge", lat=39.40, lon=-96.40, t0=40, dfrom=240, kt=30, life=35, warn_min=36),
    dict(name="late storm, south", lat=38.70, lon=-96.45, t0=55, dfrom=245, kt=35, life=45),
]
# Warning wording per storm, per product in order (NEW, CON, CON, NEW, ...): (tornadotag, damagetag)
TAGS = [
    {"w1": ("RADAR INDICATED", None), "w2": ("OBSERVED", None)},
    {"w1": ("RADAR INDICATED", None), "w1c1": ("OBSERVED", None), "w1c2": ("OBSERVED", "CONSIDERABLE"),
     "w2": ("OBSERVED", "CONSIDERABLE")},
    {"w1": ("RADAR INDICATED", None)},
    {"w1": ("OBSERVED", "CATASTROPHIC")},
    {"w1": ("OBSERVED", None), "w2": ("OBSERVED", "CONSIDERABLE")},
]


def heading_at(s, m):
    """Heading (deg, toward) of storm s at m minutes after its start."""
    h = (s["dfrom"] + 180.0) % 360.0
    if s.get("turn"):
        h += s["turn"] * max(0.0, m - s.get("turn_at", 0))
    return h % 360.0


def pos_at(s, m):
    """Truth position of storm s at m minutes after its start (integrated, so turns curve the track)."""
    lat, lon = s["lat"], s["lon"]
    kmpm = s["kt"] * 1.852 / 60.0
    t = 0.0
    while t < m - 1e-9:
        step = min(1.0, m - t)
        h = math.radians(heading_at(s, t + step / 2))
        lat, lon = gw.offset(lat, lon, math.sin(h) * kmpm * step, math.cos(h) * kmpm * step)
        t += step
    return lat, lon


def clip(p):
    return (round(min(max(p[0], BOX[0]), BOX[1]), 3), round(min(max(p[1], BOX[2]), BOX[3]), 3))


def front_corners(rng, lat, lon, h, kt, minutes):
    travel = kt * 1.852 * minutes / 60.0
    front = travel + rng.uniform(5, 8)
    w = rng.uniform(8, 11) + travel * 0.18
    skew = rng.uniform(0.05, 0.3)  # NWS polygons often lean right of the motion
    ux, uy = math.sin(math.radians(h)), math.cos(math.radians(h))
    px, py = uy, -ux
    pts = []
    for a, sd in ((front, w * (1 + skew)), (front, -w * (1 - skew))):
        pts.append(clip(gw.offset(lat, lon, a * ux + sd * px, a * uy + sd * py)))
    return pts


def back_corners(rng, lat, lon, h):
    back, w = rng.uniform(3, 5), rng.uniform(4, 6)
    ux, uy = math.sin(math.radians(h)), math.cos(math.radians(h))
    px, py = uy, -ux
    return [clip(gw.offset(lat, lon, -back * ux - w * px, -back * uy - w * py)),
            clip(gw.offset(lat, lon, -back * ux + w * px, -back * uy + w * py))]


def counties_in(poly):
    out = []
    for town in gw.TOWNS:
        if gw.point_in_poly((town[1], town[2]), poly) and (town[3], town[4]) not in out:
            out.append((town[3], town[4]))
    if not out:
        tn = gw.nearest_town(poly[0], (0, 0))
        out = [(tn[3], tn[4])]
    return out


def statement_text(p, ev):
    """Severe weather statement (status CON or CAN) for an existing tornado warning."""
    t = p["time"]
    loc = gw.compass_from(gw.nearest_town(p["loc"], (0, 0)), p["loc"])
    kind = "CAN" if p["kind"] == "CAN" else "CON"
    vtec = "/T.%s.KTOP.TO.W.%04d.000000T0000Z-%s/" % (kind, ev["eventid"], ev["expire"].strftime("%y%m%dT%H%MZ"))
    lines = [gw.BANNER, "", "WWUS53 KTOP %s" % t.strftime("%d%H%M"), "SVSTOP", vtec, "",
             "Severe Weather Statement (SIMULATED TEST)", gw.cdt(t), ""]
    if kind == "CAN":
        lines += ["The tornado warning has been cancelled. The storm which prompted the warning has weakened.", ""]
    else:
        mph = round(p["kt"] * 1.15078 / 5) * 5
        lines += ["...A TORNADO WARNING REMAINS IN EFFECT UNTIL %s..." % gw.cdt(ev["expire"]), "",
                  "At %s, a %s was located %s, moving %s at %d mph." % (
                      gw.cdt(t), "confirmed tornado" if p["tornadotag"] == "OBSERVED" else "tornadic storm",
                      loc, gw.bearing_name(p["h"]), mph), ""]
    lines += ["LAT...LON " + " ".join("%s %s" % (gw.ddmm(a), gw.ddmm(b)) for a, b in p["poly"]),
              "TIME...MOT...LOC %s %03dDEG %dKT %s %s" % (t.strftime("%H%MZ"), round(p["dfrom"]) % 360,
                                                         round(p["kt"]), gw.ddmm(p["loc"][0]), gw.ddmm(p["loc"][1])),
              "", "TORNADO...%s" % p["tornadotag"]]
    if p["damagetag"]:
        lines.append("TORNADO DAMAGE THREAT...%s" % p["damagetag"])
    lines += ["", "$$", "", gw.BANNER, ""]
    return "\n".join(lines)


def build(n_storms, seed, start):
    """All products of the scenario, in time order. start: datetime of scenario minute 0."""
    rng = random.Random(seed)
    storms = []
    for i, base in enumerate(STORMS[:n_storms]):
        s = dict(base)
        s["id"] = i + 1
        s["lat"] += rng.uniform(-0.03, 0.03)
        s["lon"] += rng.uniform(-0.03, 0.03)
        s["kt"] += rng.uniform(-2, 2)
        s["tags"] = TAGS[i]
        storms.append(s)
    events, products = [], []
    eventid = rng.randrange(10, 40)
    used_pids = set()

    def product(s, ev, kind, m, tags, poly_front=None, offset_km=0.0):
        nonlocal used_pids
        lat, lon = pos_at(s, m - s["t0"])
        h = heading_at(s, m - s["t0"])
        if offset_km:  # radar position estimate off to the right of the truth
            lat, lon = gw.offset(lat, lon, math.cos(math.radians(h)) * offset_km, -math.sin(math.radians(h)) * offset_km)
        else:
            lat, lon = gw.offset(lat, lon, rng.uniform(-0.4, 0.4), rng.uniform(-0.4, 0.4))
        t = start + dt.timedelta(minutes=m)
        # each product gets a unique id (one per office and minute, like real product ids)
        while True:
            suffix = "WFUS53-TORTOP" if kind == "NEW" else "WWUS53-SVSTOP"
            pid = "%s-KTOP-%s" % (t.strftime("%Y%m%d%H%M"), suffix)
            if pid not in used_pids:
                break
            t += dt.timedelta(minutes=1)
        used_pids.add(pid)
        mins = (ev["expire"] - t).total_seconds() / 60.0
        front = poly_front or front_corners(rng, lat, lon, h, s["kt"], mins)
        poly = back_corners(rng, lat, lon, h) + front
        p = dict(storm=s["id"], ev=ev, kind=kind, time=t, loc=(lat, lon), h=h, dfrom=(h + 180) % 360, kt=s["kt"],
                 tornadotag=tags[0], damagetag=tags[1], poly=poly, front=front, pid=pid)
        products.append(p)
        return p

    for s in storms:
        warn_min = s.get("warn_min", 40)
        end = s["t0"] + s["life"]
        k, m = 1, s["t0"]
        while m < end - 8:
            tags = s["tags"].get("w%d" % k) or s["tags"].get("w%d" % (k - 1)) or ("OBSERVED", None)
            ev = dict(storm=s["id"], eventid=eventid, issue=start + dt.timedelta(minutes=m),
                      expire=start + dt.timedelta(minutes=m + warn_min), n=k)
            eventid += 1
            events.append(ev)
            first = product(s, ev, "NEW", m, tags, offset_km=3.0 if (s["id"] == 1 and k == 2) else 0.0)
            ev["issue"] = first["time"]
            w = dict(eventid=ev["eventid"], issue=first["time"], expire=ev["expire"], lat=first["loc"][0],
                     lon=first["loc"][1], dir_from=first["dfrom"], dir_to=first["h"], speed_kt=s["kt"],
                     poly=first["poly"], counties=counties_in(first["poly"]), tornadotag=tags[0], damagetag=tags[1],
                     hailtag=rng.choice([1.0, 1.25, 1.5, 1.75, 2.0, 2.5]))
            first["text"] = gw.warning_text(w, (0, 0))
            nxt = m + warn_min - 5  # re-issued downstream a few minutes before it ends
            cancel = s.get("cancel_at")
            c = 1
            for cm in (m + 15, m + 30):
                if cm >= min(nxt, end, m + warn_min - 3) or (cancel is not None and cm >= s["t0"] + cancel):
                    continue
                ctags = s["tags"].get("w%dc%d" % (k, c)) or tags
                tags = ctags
                p = product(s, ev, "CON", cm, ctags, poly_front=first["front"])
                p["text"] = statement_text(p, ev)
                c += 1
            if cancel is not None and s["t0"] + cancel < m + warn_min:
                p = product(s, ev, "CAN", s["t0"] + cancel, tags, poly_front=first["front"])
                p["text"] = statement_text(p, ev)
                ev["cancelled"] = p["time"]
                break
            if nxt >= end - 8 and m + warn_min > end + 3:  # the storm's tornado ends: last warning cancelled
                p = product(s, ev, "CAN", end, tags, poly_front=first["front"])
                p["text"] = statement_text(p, ev)
                ev["cancelled"] = p["time"]
            m, k = nxt, k + 1
    products.sort(key=lambda p: p["time"])
    return storms, events, products


def feature(p, ev, status):
    ring = [[b, a] for a, b in p["poly"]]
    ring.append(ring[0])
    props = {
        "status": status, "phenomena": "TO", "significance": "W", "ps": "Tornado Warning", "wfo": "TOP",
        "eventid": ev["eventid"], "year": ev["issue"].year, "issue": gw.iso(ev["issue"]),
        "expire": gw.iso(ev["expire"]), "expire_utc": gw.iso(ev["expire"]),
        "polygon_begin": gw.iso(p["time"]), "polygon_end": gw.iso(ev["expire"]), "product_id": p["pid"],
        "tornadotag": p["tornadotag"], "damagetag": p["damagetag"], "hailtag": None,
        "is_emergency": p["damagetag"] == "CATASTROPHIC", "is_pds": p["damagetag"] == "CONSIDERABLE",
        "simulated": True,
    }
    return {"type": "Feature", "id": "TOP.TO.W.%04d.%s" % (ev["eventid"], gw.iso(p["time"])), "properties": props,
            "geometry": {"type": "MultiPolygon", "coordinates": [[ring]]}}


def atomic_write(path, text):
    tmp = path + ".tmp"
    with open(tmp, "w", newline="\n") as f:
        f.write(text)
    for _ in range(20):  # the plugin may be reading it right now (Windows): retry briefly
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            time.sleep(0.05)
    os.replace(tmp, path)


def summary_lines(storms, products, start):
    out = [gw.BANNER, "", "Scenario kansas_discrete, start %s, square lat %.2f..%.2f lon %.2f..%.2f" % (
        gw.iso(start), BOX[0], BOX[1], BOX[2], BOX[3]), ""]
    for s in storms:
        out.append("Storm %d (%s): starts +%d min at %.2f, %.2f, from %03d at %.0f kt, life %d min" % (
            s["id"], s["name"], s["t0"], s["lat"], s["lon"], s["dfrom"], s["kt"], s["life"]))
    out.append("")
    for p in products:
        tags = p["tornadotag"] + (", " + p["damagetag"] if p["damagetag"] else "")
        out.append("%s  +%3d min  storm %d  %s TO.W.%04d  from %03.0f at %2.0f kt  at %.2f, %.2f  [%s]" % (
            p["time"].strftime("%H%MZ"), (p["time"] - start).total_seconds() / 60, p["storm"], p["kind"],
            p["ev"]["eventid"], p["dfrom"], p["kt"], p["loc"][0], p["loc"][1], tags))
    return out


def default_out():
    xp = os.environ.get("TORNADOXP_XPLANE", "").strip()
    f = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "xplane_path.txt")
    if not xp and os.path.isfile(f):
        xp = open(f, encoding="utf-8-sig").readline().strip()
    if not xp:
        sys.exit("Set your X-Plane 12 folder: put its path in xplane_path.txt in the project folder (or set TORNADOXP_XPLANE).")
    return os.path.join(xp, "Resources", "plugins", "TornadoXP", "feed")


def clear(out):
    if os.path.isdir(out):
        for name in os.listdir(out):
            p = os.path.join(out, name)
            shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
    os.makedirs(os.path.join(out, "nwstext"), exist_ok=True)


def load_replay(name, start):
    """An old gen_warnings.py scenario as products (NEW only), shifted to start now."""
    d = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test_warnings", name)
    with open(os.path.join(d, "sbw.geojson")) as f:
        sbw = json.load(f)
    feats = sbw["features"]
    t_first = min(dt.datetime.strptime(x["properties"]["issue"], "%Y-%m-%dT%H:%M:00Z") for x in feats)
    shift = start - t_first
    products, events = [], []
    for x in feats:
        pr = x["properties"]
        issue = dt.datetime.strptime(pr["issue"], "%Y-%m-%dT%H:%M:00Z") + shift
        expire = dt.datetime.strptime(pr["expire"], "%Y-%m-%dT%H:%M:00Z") + shift
        ev = dict(storm=0, eventid=pr["eventid"], issue=issue, expire=expire)
        events.append(ev)
        with open(os.path.join(d, "nwstext", pr["product_id"] + ".txt")) as f:
            text = f.read()
        text = re.sub(r"(TIME\.\.\.MOT\.\.\.LOC )\d{4}Z", lambda m: m.group(1) + issue.strftime("%H%MZ"), text)
        pid = issue.strftime("%Y%m%d%H%M") + "-" + pr["product_id"].split("-", 1)[1]
        ring = x["geometry"]["coordinates"][0][0]
        mm = re.search(r"TIME\.\.\.MOT\.\.\.LOC \d{4}Z (\d+)DEG (\d+)KT (\d+) (\d+)", text)
        loc = (int(mm.group(3)) / 100.0, -int(mm.group(4)) / 100.0) if mm else (ring[0][1], ring[0][0])
        products.append(dict(storm=0, ev=ev, kind="NEW", time=issue, loc=loc, h=0, dfrom=float(mm.group(1)) if mm else 0,
                             kt=float(mm.group(2)) if mm else 0, tornadotag=pr["tornadotag"],
                             damagetag=pr["damagetag"], poly=[(b, a) for a, b in ring[:-1]], pid=pid, text=text))
    products.sort(key=lambda p: p["time"])
    return [], events, products


def run(a):
    out = a.out
    clear(out)
    now0 = dt.datetime.now(dt.timezone.utc).replace(tzinfo=None, second=0, microsecond=0)
    start = now0 - dt.timedelta(minutes=a.start)
    if a.scenario:
        storms, events, products = load_replay(a.scenario, start)
    else:
        storms, events, products = build(a.storms, a.seed, start)
    lines = summary_lines(storms, products, start)
    with open(os.path.join(out, "scenario_summary.txt"), "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines[2:]))
    print("\nWriting to %s every %.0f s, speed x%g. Ctrl+C to stop.\n" % (out, TICK_S, a.rate))
    issue = start.replace(hour=16, minute=30) if start.hour >= 17 else start - dt.timedelta(hours=1)
    # SIMULATED SPC-style tornado outlook (same format as tools/outlook.py): nested circles around the test area
    # (2% 320 km, 5% 230 km, 10% 150 km, 15% 90 km, CIG1 = the 10% circle) - never sent anywhere
    def circle(lat, lon, km, n=36):
        return [[round(lon + km / (111.32 * math.cos(math.radians(lat))) * math.sin(2 * math.pi * k / n), 5),
                 round(lat + km / 110.54 * math.cos(2 * math.pi * k / n), 5)] for k in range(n + 1)]
    unix = lambda t: int(t.replace(tzinfo=dt.timezone.utc).timestamp())
    clat, clon = 39.18, -96.57  # Manhattan, KS: the middle of the test area
    areas = [{"threshold": th, "rings": [circle(clat, clon, km)]}
             for th, km in (("0.02", 320), ("0.05", 230), ("0.10", 150), ("0.15", 90), ("CIG1", 150))]
    outlook = {"source": "SIMULATED test outlook (tools/warnsim.py)", "simulated": True,
               "issuances": [{"prodiss": unix(issue), "issue": unix(issue), "expire": unix(issue + dt.timedelta(hours=20)),
                              "cycle": issue.hour, "areas": areas}]}
    atomic_write(os.path.join(out, "outlook.json"), json.dumps(outlook))
    end = max(ev["expire"] for ev in events) + dt.timedelta(minutes=3)
    wall0 = time.time()
    written, announced = set(), set()
    try:
        while True:
            wall = time.time()
            now = start + dt.timedelta(minutes=a.start) + dt.timedelta(seconds=(wall - wall0) * a.rate)
            feats = []
            for ev in events:
                latest = None
                for p in products:
                    if p["ev"] is ev and p["time"] <= now:
                        latest = p
                if latest is None:
                    continue
                if latest["kind"] == "CAN":
                    if now < latest["time"] + dt.timedelta(minutes=2):
                        feats.append((latest, feature(latest, ev, "CAN")))
                    continue
                if now >= ev["expire"]:
                    continue
                feats.append((latest, feature(latest, ev, latest["kind"])))
            for p, _ in feats:  # texts first, so the plugin finds them when it reads sbw.geojson
                if p["pid"] not in written:
                    atomic_write(os.path.join(out, "nwstext", p["pid"] + ".txt"), p["text"])
                    written.add(p["pid"])
            for p in products:
                if p["time"] <= now and p["pid"] not in announced:
                    announced.add(p["pid"])
                    tags = p["tornadotag"] + (", " + p["damagetag"] if p["damagetag"] else "")
                    print("%s  storm %d  %s TO.W.%04d  from %03.0f at %.0f kt  [%s]" % (
                        p["time"].strftime("%H%MZ"), p["storm"], p["kind"], p["ev"]["eventid"], p["dfrom"], p["kt"], tags))
            atomic_write(os.path.join(out, "sbw.geojson"), json.dumps(
                {"type": "FeatureCollection", "features": [f for _, f in feats], "generated_at": gw.iso(now),
                 "count": len(feats), "simulated": True}, indent=1))
            truth = []
            for s in storms:
                m = (now - start).total_seconds() / 60.0 - s["t0"]
                if 0 <= m <= s["life"]:
                    la, lo = pos_at(s, m)
                    h = heading_at(s, m)
                    truth.append({"storm": s["id"], "lat": round(la, 5), "lon": round(lo, 5),
                                  "dir_from": round((h + 180) % 360, 1), "speed_kt": round(s["kt"], 1)})
            atomic_write(os.path.join(out, "truth.json"), json.dumps({"storms": truth, "simulated": True}))
            atomic_write(os.path.join(out, "clock.json"), json.dumps(
                {"now": now.strftime("%Y-%m-%dT%H:%M:%SZ"), "rate": a.rate, "wall": wall, "simulated": True}))
            if now > end:
                print("%s  scenario over (all warnings ended)" % now.strftime("%H%MZ"))
                break
            time.sleep(TICK_S)
    except KeyboardInterrupt:
        print("stopped")


def main():
    sys.stdout.reconfigure(line_buffering=True)  # event lines show up at once, also when redirected
    ap = argparse.ArgumentParser(description="TornadoXP offline warning simulator")
    ap.add_argument("cmd", choices=["run", "summary", "clear"])
    ap.add_argument("--storms", type=int, default=5)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--rate", type=float, default=1.0, help="scenario speed-up (x2 fine; x4+ makes clouds lag)")
    ap.add_argument("--start", type=float, default=0.0, help="start this many scenario minutes in")
    ap.add_argument("--scenario", default=None, help="replay an old test_warnings scenario instead")
    ap.add_argument("--out", default=default_out())
    a = ap.parse_args()
    a.storms = max(1, min(a.storms, len(STORMS)))
    if a.cmd == "clear":
        clear(a.out)
        print("cleared " + a.out)
    elif a.cmd == "summary":
        start = dt.datetime.now(dt.timezone.utc).replace(tzinfo=None, second=0, microsecond=0)
        storms, _, products = build(a.storms, a.seed, start)
        print("\n".join(summary_lines(storms, products, start)))
    else:
        run(a)


if __name__ == "__main__":
    main()

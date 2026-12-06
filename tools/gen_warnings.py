"""TornadoXP - simulated tornado warnings for offline testing.

Writes test scenarios in the same layout the plugin will read live from the Iowa Environmental
Mesonet (IEM) in step 4, so the test path and the live path share one parser:

  <out>/<scenario>/sbw.geojson          like IEM geojson/sbw.py (storm-based warning polygons)
  <out>/<scenario>/nwstext/<id>.txt     like IEM api/1/nwstext/<product_id> (the warning text,
                                         which carries the storm motion: TIME...MOT...LOC)
  <out>/<scenario>/outlook.json         like IEM json/spcoutlook.py (cat=TORNADO, day 1)
  <out>/<scenario>/summary.txt          human-readable overview

Everything here is fake and marked as a test: the VTEC product class is "T" (test), each text
starts and ends with a SIMULATED TEST banner, and every GeoJSON feature has "simulated": true.
Nothing is sent anywhere; the files are only read by the TornadoXP plugin.

Usage: gen_warnings.py [out_dir] [--count N] [--seed S] [--lat LAT --lon LON]
"""
import argparse
import datetime as dt
import json
import math
import os
import random
import shutil

BANNER = "THIS IS A SIMULATED TEST WARNING FOR TORNADOXP - NOT A REAL WARNING"

# Places around the test spot (39.19, -96.26, northeastern Kansas): name, lat, lon, county UGC, county name
TOWNS = [
    ("Wamego", 39.20, -96.31, "KSC149", "Pottawatomie"),
    ("St. Marys", 39.19, -96.07, "KSC149", "Pottawatomie"),
    ("Louisville", 39.25, -96.31, "KSC149", "Pottawatomie"),
    ("Belvue", 39.22, -96.18, "KSC149", "Pottawatomie"),
    ("Westmoreland", 39.39, -96.41, "KSC149", "Pottawatomie"),
    ("Onaga", 39.49, -96.17, "KSC149", "Pottawatomie"),
    ("Wheaton", 39.50, -96.32, "KSC149", "Pottawatomie"),
    ("Havensville", 39.51, -96.08, "KSC149", "Pottawatomie"),
    ("Olsburg", 39.43, -96.62, "KSC149", "Pottawatomie"),
    ("Manhattan", 39.18, -96.57, "KSC161", "Riley"),
    ("Riley", 39.30, -96.83, "KSC161", "Riley"),
    ("Leonardville", 39.36, -96.86, "KSC161", "Riley"),
    ("Randolph", 39.43, -96.76, "KSC161", "Riley"),
    ("Alma", 39.02, -96.29, "KSC197", "Wabaunsee"),
    ("Paxico", 39.07, -96.17, "KSC197", "Wabaunsee"),
    ("Eskridge", 38.86, -96.10, "KSC197", "Wabaunsee"),
    ("Maple Hill", 39.08, -96.03, "KSC197", "Wabaunsee"),
    ("Alta Vista", 38.86, -96.49, "KSC197", "Wabaunsee"),
    ("Harveyville", 38.79, -95.96, "KSC197", "Wabaunsee"),
    ("Topeka", 39.05, -95.69, "KSC177", "Shawnee"),
    ("Rossville", 39.14, -95.95, "KSC177", "Shawnee"),
    ("Silver Lake", 39.10, -95.86, "KSC177", "Shawnee"),
    ("Dover", 38.97, -95.94, "KSC177", "Shawnee"),
    ("Holton", 39.47, -95.74, "KSC085", "Jackson"),
    ("Hoyt", 39.25, -95.71, "KSC085", "Jackson"),
    ("Mayetta", 39.34, -95.72, "KSC085", "Jackson"),
    ("Circleville", 39.51, -95.86, "KSC085", "Jackson"),
    ("Frankfort", 39.70, -96.42, "KSC117", "Marshall"),
    ("Blue Rapids", 39.68, -96.66, "KSC117", "Marshall"),
    ("Marysville", 39.84, -96.65, "KSC117", "Marshall"),
    ("Seneca", 39.83, -96.06, "KSC131", "Nemaha"),
    ("Centralia", 39.72, -96.13, "KSC131", "Nemaha"),
    ("Sabetha", 39.90, -95.80, "KSC131", "Nemaha"),
    ("Junction City", 39.03, -96.83, "KSC061", "Geary"),
    ("Council Grove", 38.66, -96.49, "KSC127", "Morris"),
    ("White City", 38.79, -96.73, "KSC127", "Morris"),
    ("Emporia", 38.40, -96.18, "KSC111", "Lyon"),
    ("Admire", 38.64, -96.10, "KSC111", "Lyon"),
    ("Osage City", 38.63, -95.83, "KSC139", "Osage"),
    ("Burlingame", 38.75, -95.83, "KSC139", "Osage"),
    ("Valley Falls", 39.34, -95.46, "KSC087", "Jefferson"),
    ("Oskaloosa", 39.22, -95.31, "KSC087", "Jefferson"),
    ("Hiawatha", 39.85, -95.54, "KSC013", "Brown"),
    ("Clay Center", 39.38, -97.12, "KSC027", "Clay"),
    ("Washington", 39.82, -97.05, "KSC201", "Washington"),
    # west and north of Manhattan (the 80 x 80 mile test square of tools/warnsim.py)
    ("Abilene", 38.92, -97.21, "KSC041", "Dickinson"),
    ("Chapman", 38.97, -97.02, "KSC041", "Dickinson"),
    ("Enterprise", 38.90, -97.12, "KSC041", "Dickinson"),
    ("Herington", 38.67, -96.94, "KSC041", "Dickinson"),
    ("Hope", 38.69, -97.08, "KSC041", "Dickinson"),
    ("Wakefield", 39.22, -97.02, "KSC027", "Clay"),
    ("Green", 39.43, -97.00, "KSC027", "Clay"),
    ("Morganville", 39.47, -97.20, "KSC027", "Clay"),
    ("Clifton", 39.57, -97.28, "KSC201", "Washington"),
    ("Linn", 39.68, -97.09, "KSC201", "Washington"),
    ("Barnes", 39.71, -96.87, "KSC201", "Washington"),
    ("Waterville", 39.69, -96.75, "KSC117", "Marshall"),
    ("Axtell", 39.87, -96.26, "KSC117", "Marshall"),
    ("Dwight", 38.84, -96.59, "KSC127", "Morris"),
    ("Wilsey", 38.64, -96.68, "KSC127", "Morris"),
    ("Ogden", 39.11, -96.71, "KSC161", "Riley"),
    ("Keats", 39.24, -96.72, "KSC161", "Riley"),
]
REF_LAT, REF_LON = 39.19, -96.26  # centre of the town list
OUTLOOK_PROBS = ["0.02", "0.05", "0.10", "0.15", "0.30", "0.45", "0.60"]

KM_PER_DEG_LAT = 111.32


def km_per_deg_lon(lat):
    return 111.32 * math.cos(math.radians(lat))


def offset(lat, lon, east_km, north_km):
    return lat + north_km / KM_PER_DEG_LAT, lon + east_km / km_per_deg_lon(lat)


def dist_km(a, b):
    dn = (a[0] - b[0]) * KM_PER_DEG_LAT
    de = (a[1] - b[1]) * km_per_deg_lon((a[0] + b[0]) / 2)
    return math.hypot(de, dn)


def bearing_name(deg):
    names = ["north", "north-northeast", "northeast", "east-northeast", "east", "east-southeast", "southeast",
             "south-southeast", "south", "south-southwest", "southwest", "west-southwest", "west",
             "west-northwest", "northwest", "north-northwest"]
    return names[int((deg % 360) / 22.5 + 0.5) % 16]


def compass_from(place, pt):
    """'5 miles southwest of Wamego' style location of pt relative to place."""
    dn = (pt[0] - place[1]) * KM_PER_DEG_LAT
    de = (pt[1] - place[2]) * km_per_deg_lon(pt[0])
    d_mi = math.hypot(de, dn) / 1.609
    if d_mi < 1.5:
        return "near " + place[0]
    b = math.degrees(math.atan2(de, dn)) % 360
    return "%d miles %s of %s" % (round(d_mi), bearing_name(b), place[0])


def nearest_town(pt, shift):
    return min(TOWNS, key=lambda t: dist_km(pt, (t[1] + shift[0], t[2] + shift[1])))


def point_in_poly(pt, poly):
    y, x = pt
    inside = False
    for i in range(len(poly)):
        y1, x1 = poly[i]
        y2, x2 = poly[(i + 1) % len(poly)]
        if (y1 > y) != (y2 > y) and x < (x2 - x1) * (y - y1) / (y2 - y1) + x1:
            inside = not inside
    return inside


def ddmm(v):
    """IEM / NWS text coordinates: hundredths of a degree, longitude positive west."""
    return "%d" % round(abs(v) * 100)


def cdt(t):
    """Local time text (warning season: Central Daylight Time, UTC-5)."""
    lt = t - dt.timedelta(hours=5)
    h = lt.hour % 12 or 12
    return "%d%02d %s CDT" % (h, lt.minute, "AM" if lt.hour < 12 else "PM")


def iso(t):
    return t.strftime("%Y-%m-%dT%H:%M:00Z")


def make_polygon(rng, lat, lon, dir_to, speed_kt, minutes):
    """NWS-style storm-based polygon: narrow behind the storm, widening along its path."""
    travel = speed_kt * 1.852 * minutes / 60.0
    back, front = rng.uniform(3, 6), travel + rng.uniform(4, 9)
    w_back, w_front = rng.uniform(4, 7), rng.uniform(8, 14) + travel * 0.18
    ux, uy = math.sin(math.radians(dir_to)), math.cos(math.radians(dir_to))  # along track (east, north)
    px, py = uy, -ux  # right of track
    skew = rng.uniform(-0.25, 0.35)  # NWS boxes often lean right of the motion
    corners = [(-back, -w_back), (-back, w_back), (front, w_front * (1 + skew)), (front, -w_front * (1 - skew))]
    pts = []
    for a, s in corners:
        e = a * ux + s * px + rng.uniform(-0.8, 0.8)
        n = a * uy + s * py + rng.uniform(-0.8, 0.8)
        pts.append(offset(lat, lon, e, n))
    return [(round(p[0], 2), round(p[1], 2)) for p in pts]


def warning_text(w, shift):
    t = w["issue"]
    d = w["expire"]
    pt = (w["lat"], w["lon"])
    town = nearest_town(pt, shift)
    loc = compass_from((town[0], town[1] + shift[0], town[2] + shift[1]), pt)
    counties = w["counties"]
    ugc = "KSC" + "-".join(c[3:] for c, _ in counties) + "-" + d.strftime("%d%H%M") + "-"
    vtec = "/T.NEW.KTOP.TO.W.%04d.%s-%s/" % (w["eventid"], t.strftime("%y%m%dT%H%MZ"), d.strftime("%y%m%dT%H%MZ"))
    mph = round(w["speed_kt"] * 1.15078 / 5) * 5
    move = bearing_name(w["dir_to"])
    source = {"OBSERVED": "Weather spotters confirmed a tornado.",
              "RADAR INDICATED": "Radar indicated rotation."}[w["tornadotag"]]
    if w["damagetag"] == "CATASTROPHIC":
        lead = "a confirmed large and extremely dangerous tornado was located %s, moving %s at %d mph." % (loc, move, mph)
        hazard = "Deadly tornado."
    elif w["tornadotag"] == "OBSERVED":
        lead = "a confirmed tornado was located %s, moving %s at %d mph." % (loc, move, mph)
        hazard = "Damaging tornado." if w["damagetag"] else "Tornado."
    else:
        lead = "a severe thunderstorm capable of producing a tornado was located %s, moving %s at %d mph." % (loc, move, mph)
        hazard = "Tornado and %.2f inch hail." % w["hailtag"]
    impact = {
        None: "Flying debris will be dangerous to those caught without shelter. Mobile homes will be damaged or "
              "destroyed. Damage to roofs, windows, and vehicles will occur. Tree damage is likely.",
        "CONSIDERABLE": "You are in a life-threatening situation. Flying debris may be deadly to those caught "
                        "without shelter. Mobile homes will be destroyed. Considerable damage to homes, "
                        "businesses, and vehicles is likely and complete destruction is possible.",
        "CATASTROPHIC": "You are in a life-threatening situation. Flying debris may be deadly to those caught "
                        "without shelter. Mobile homes will be destroyed. Considerable damage to homes, "
                        "businesses, and vehicles is likely and complete destruction is possible.",
    }[w["damagetag"]]
    towns_in = sorted({t2[0] for t2 in TOWNS if point_in_poly((t2[1] + shift[0], t2[2] + shift[1]), w["poly"])})
    county_txt = "\n".join("  %s County in northeast Kansas..." % name for _, name in counties)
    latlon = " ".join("%s %s" % (ddmm(p[0]), ddmm(p[1])) for p in w["poly"])
    lines = [
        BANNER,
        "",
        "WFUS53 KTOP %s" % t.strftime("%d%H%M"),
        "TORTOP",
        ugc,
        vtec,
        "",
        "Tornado Warning (SIMULATED TEST)",
        "TornadoXP test scenario generator, modeled on Topeka KS warnings",
        "%s %s" % (cdt(t), (t - dt.timedelta(hours=5)).strftime("%a %b %d %Y")),
        "",
    ]
    if w["damagetag"] == "CATASTROPHIC":
        lines += ["...TORNADO EMERGENCY FOR %s..." % (", ".join(towns_in[:2]).upper() or "THE WARNED AREA"), ""]
    elif w["damagetag"] == "CONSIDERABLE":
        lines += ["...PARTICULARLY DANGEROUS SITUATION...", ""]
    lines += [
        "The simulated warning service in Topeka has issued a",
        "",
        "* Tornado Warning for...",
        county_txt,
        "",
        "* Until %s." % cdt(d),
        "",
        "* At %s, %s" % (cdt(t), lead),
        "",
        "  HAZARD...%s" % hazard,
        "",
        "  SOURCE...%s" % source,
        "",
        "  IMPACT...%s" % impact,
        "",
        "* Locations impacted include...",
        "  %s." % (", ".join(towns_in) if towns_in else "Rural areas of the warned counties"),
        "",
        "LAT...LON %s" % latlon,
        "TIME...MOT...LOC %s %03dDEG %dKT %s %s" % (t.strftime("%H%MZ"), round(w["dir_from"]) % 360,
                                                   round(w["speed_kt"]), ddmm(w["lat"]), ddmm(w["lon"])),
        "",
        "TORNADO...%s" % w["tornadotag"],
    ]
    if w["damagetag"]:
        lines.append("TORNADO DAMAGE THREAT...%s" % w["damagetag"])
    lines += ["MAX HAIL SIZE...%.2f IN" % w["hailtag"], "", "$$", "", BANNER, ""]
    return "\n".join(lines)


def tag_roll(rng, outlook, storm_tier):
    """Warning wording. storm_tier rises as a storm keeps producing (later warnings are often upgraded)."""
    big = float(outlook) if outlook[0] == "0" else 0.1
    p_obs = 0.15 + 0.25 * storm_tier
    p_pds = (0.03 + 0.25 * big) * (0.5 + storm_tier)
    p_emerg = (0.005 + 0.06 * big) * (0.3 + storm_tier)
    tornadotag = "OBSERVED" if rng.random() < p_obs else "RADAR INDICATED"
    r = rng.random()
    damagetag = "CATASTROPHIC" if r < p_emerg else "CONSIDERABLE" if r < p_emerg + p_pds else None
    if damagetag:
        tornadotag = "OBSERVED" if rng.random() < 0.8 else tornadotag
    return tornadotag, damagetag


def make_scenario(rng, idx, kind, centre):
    shift = (centre[0] - REF_LAT, centre[1] - REF_LON)
    year = 2026
    day = dt.datetime(year, 4, 1) + dt.timedelta(days=rng.randrange(0, 75))
    t0 = day.replace(hour=rng.choice([20, 21, 22, 23]), minute=rng.randrange(0, 60, 2))
    if kind == "single":
        outlook = rng.choices(OUTLOOK_PROBS[:4], weights=[3, 4, 3, 1])[0]
        n_storms = 1
    else:
        outlook = rng.choices(OUTLOOK_PROBS[2:], weights=[3, 3, 3, 2, 1])[0]
        n_storms = rng.randint(3, 6)
    cig = None
    if outlook >= "0.10" and rng.random() < 0.6:
        cig = rng.choices(["CIG1", "CIG2", "CIG3"], weights=[5, 3, 1] if outlook < "0.30" else [2, 4, 2])[0]
    dir_from = rng.uniform(205, 255)  # storms come from the southwest
    base_speed = rng.uniform(22, 42)
    warnings = []
    eventid = rng.randrange(8, 40)
    for s in range(n_storms):
        sdir = (dir_from + rng.uniform(-10, 10)) % 360
        dir_to = (sdir + 180) % 360
        speed = max(15.0, base_speed + rng.uniform(-6, 6))
        start = t0 + dt.timedelta(minutes=0 if s == 0 else rng.randrange(5, 90))
        # first warning issued so the storm reaches the centre in 15-40 minutes, passing up to 25 km to the side
        lead_min = rng.uniform(15, 40)
        along = -speed * 1.852 * lead_min / 60.0
        side = rng.uniform(-25, 25) if (s > 0 or kind == "outbreak") else rng.uniform(-8, 8)
        ux, uy = math.sin(math.radians(dir_to)), math.cos(math.radians(dir_to))
        e, n = along * ux + side * uy, along * uy - side * ux
        lat, lon = offset(centre[0], centre[1], e, n)
        n_warn = rng.choices([1, 2, 3], weights=[4, 4, 2] if kind == "outbreak" else [5, 4, 1])[0]
        t = start
        for k in range(n_warn):
            minutes = rng.choice([30, 30, 35, 40, 45])
            tornadotag, damagetag = tag_roll(rng, outlook, k / 2.0)
            poly = make_polygon(rng, lat, lon, dir_to, speed, minutes)
            counties = []
            for town in TOWNS:
                if point_in_poly((town[1] + shift[0], town[2] + shift[1]), poly) and (town[3], town[4]) not in counties:
                    counties.append((town[3], town[4]))
            if not counties:
                tn = nearest_town((lat, lon), shift)
                counties = [(tn[3], tn[4])]
            w = dict(storm=s + 1, eventid=eventid, issue=t, expire=t + dt.timedelta(minutes=minutes), lat=lat, lon=lon,
                     dir_from=sdir, dir_to=dir_to, speed_kt=speed, poly=poly, counties=counties,
                     tornadotag=tornadotag, damagetag=damagetag,
                     hailtag=rng.choice([1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 2.75]))
            warnings.append(w)
            eventid += 1
            # a follow-on warning downstream, issued a few minutes before this one ends
            step = minutes - rng.randrange(3, 8)
            t = t + dt.timedelta(minutes=step)
            moved = speed * 1.852 * step / 60.0
            lat, lon = offset(lat, lon, moved * ux, moved * uy)
            # storms wobble and turn right a little over time
            dir_to = (dir_to + rng.uniform(-4, 10)) % 360
            sdir = (dir_to + 180) % 360
            ux, uy = math.sin(math.radians(dir_to)), math.cos(math.radians(dir_to))
            speed = max(15.0, speed + rng.uniform(-4, 4))
    warnings.sort(key=lambda w: w["issue"])
    return dict(name="test_%02d_%s" % (idx, kind), kind=kind, outlook=outlook, cig=cig, t0=t0, warnings=warnings,
                shift=shift, centre=centre)


def write_scenario(sc, out):
    d = os.path.join(out, sc["name"])
    if os.path.isdir(d):
        shutil.rmtree(d)
    os.makedirs(os.path.join(d, "nwstext"))
    features = []
    for w in sc["warnings"]:
        pid = "%s-KTOP-WFUS53-TORTOP" % w["issue"].strftime("%Y%m%d%H%M")
        w["product_id"] = pid
        with open(os.path.join(d, "nwstext", pid + ".txt"), "w", newline="\n") as f:
            f.write(warning_text(w, sc["shift"]))
        ring = [[p[1], p[0]] for p in w["poly"]]
        ring.append(ring[0])
        props = {
            "status": "NEW", "phenomena": "TO", "significance": "W", "ps": "Tornado Warning", "wfo": "TOP",
            "eventid": w["eventid"], "polygon_begin": iso(w["issue"]), "polygon_end": iso(w["expire"]),
            "expire": iso(w["expire"]), "expire_utc": iso(w["expire"]), "issue": iso(w["issue"]),
            "hvtec_nwsli": None, "year": w["issue"].year, "product_id": pid, "href": None, "link": None,
            "windtag": None, "hailtag": w["hailtag"], "tornadotag": w["tornadotag"], "damagetag": w["damagetag"],
            "waterspouttag": None, "is_emergency": w["damagetag"] == "CATASTROPHIC",
            "is_pds": w["damagetag"] == "CONSIDERABLE", "windthreat": None, "hailthreat": None,
            "product_signature": "TornadoXP test", "floodtag_damage": None, "squalltag": None,
            "max_windtag": None, "max_hailtag": w["hailtag"], "max_is_pds": w["damagetag"] == "CONSIDERABLE",
            "max_is_emergency": w["damagetag"] == "CATASTROPHIC", "max_floodtag_damage": None,
            "simulated": True,
        }
        features.append({"type": "Feature", "id": "TOP.TO.W.%04d.%s" % (w["eventid"], iso(w["issue"])),
                         "properties": props, "geometry": {"type": "MultiPolygon", "coordinates": [[ring]]}})
    gen = iso(sc["t0"])
    with open(os.path.join(d, "sbw.geojson"), "w", newline="\n") as f:
        json.dump({"type": "FeatureCollection", "features": features, "generated_at": gen,
                   "count": len(features), "simulated": True, "scenario_name": sc["name"],
                   "scenario_kind": sc["kind"], "scenario_centre": [sc["centre"][0], sc["centre"][1]]}, f, indent=1)
    issue = sc["t0"].replace(hour=16, minute=30)
    expire = (sc["t0"] + dt.timedelta(days=1)).replace(hour=12, minute=0)
    outlooks = [{"day": 1, "utc_issue": iso(issue), "utc_expire": iso(expire), "utc_product_issue": iso(issue),
                 "threshold": sc["outlook"], "category": "TORNADO"}]
    if sc["cig"]:
        outlooks.append(dict(outlooks[0], threshold=sc["cig"]))
    with open(os.path.join(d, "outlook.json"), "w", newline="\n") as f:
        json.dump({"outlooks": outlooks, "generated_at": gen, "simulated": True}, f, indent=1)
    # readable overview
    lines = [BANNER, "", "Scenario %s (%s)" % (sc["name"], sc["kind"]),
             "Centre %.2f, %.2f; tornado outlook %d%%%s" % (sc["centre"][0], sc["centre"][1],
                                                           round(float(sc["outlook"]) * 100),
                                                           ", " + sc["cig"] if sc["cig"] else ""),
             "Start %s" % iso(sc["t0"]), ""]
    for w in sc["warnings"]:
        tags = w["tornadotag"] + (", " + w["damagetag"] if w["damagetag"] else "")
        lines.append("Storm %d  TO.W %04d  %s - %s  from %03.0f deg at %2.0f kt  at %.2f, %.2f  [%s]  %s" % (
            w["storm"], w["eventid"], w["issue"].strftime("%H%MZ"), w["expire"].strftime("%H%MZ"), w["dir_from"],
            w["speed_kt"], w["lat"], w["lon"], tags, ", ".join(n for _, n in w["counties"])))
    with open(os.path.join(d, "summary.txt"), "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    return lines


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out", nargs="?", default=os.path.join(os.path.dirname(__file__), "..", "test_warnings"))
    ap.add_argument("--count", type=int, default=12)
    ap.add_argument("--seed", type=int, default=20261202)
    ap.add_argument("--lat", type=float, default=REF_LAT)
    ap.add_argument("--lon", type=float, default=REF_LON)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    os.makedirs(a.out, exist_ok=True)
    for old in os.listdir(a.out):
        if old.startswith("test_") and os.path.isdir(os.path.join(a.out, old)):
            shutil.rmtree(os.path.join(a.out, old))
    for i in range(a.count):
        kind = "single" if i % 2 == 0 else "outbreak"
        sc = make_scenario(rng, i + 1, kind, (a.lat, a.lon))
        lines = write_scenario(sc, a.out)
        print("\n".join(lines[2:]))
        print()


if __name__ == "__main__":
    main()

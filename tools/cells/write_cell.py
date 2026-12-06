"""Write a test storm-cell layout into X-Plane's TornadoXP art folder (the plugin reloads it live).
   python write_cell.py <layout> <storm_cell.txt path> [cloud base, m above ground; default 950]
Layouts: job6 (big tower + 6 shoulders, ~40 km), job6anvil (job6 + anvil fan)."""
import math, sys

UX, UY = 0.72, 0.69  # down-shear unit vector (NE)
BASE = int(float(sys.argv[3])) if len(sys.argv) > 3 else 950


def build(name):
    rows = []

    def rec(u, v, r, p, *layers):
        rows.append((u * UX - v * UY, u * UY + v * UX, r, p, layers))

    if name.startswith("job6"):
        rec(1.5, 0, 6.0, 0.3, (3, 1.0, BASE, 15000))
        for k in range(6):
            a = math.radians(60 * k + 30)
            u, v = 1.5 + 12 * math.cos(a), 12 * math.sin(a)
            rec(u, v, 4.5, 0.6 if u > 3 else 0.0, (3, 1.0, BASE + 100, 11500 + 900 * (k % 2)))
    if name == "job6anvil":
        for u, vs, r in [(20, [-5, 5], 4.5), (30, [-10, 0, 10], 5.0), (40, [-14, -5, 5, 14], 5.0)]:
            for v in vs:
                rec(u, v, r, 0.0, (2.6, 0.9, 10200, 12600))
    if name.startswith("dome"):
        rec(1.5, 0, 3.5, 0.3, (3, 1.0, BASE, 15000))                       # overshooting core
        for ring, n, r, top in [(7, 6, 2.6, 13500), (13, 10, 2.5, 11000), (19, 14, 2.3, 8000)]:
            for k in range(n):
                a = math.radians(360 * k / n + 15 * ring)
                u, v = 1.5 + ring * math.cos(a), ring * math.sin(a)
                if name == "dome_anvil" and ring == 19 and u > 12:
                    continue                                               # anvil owns this space
                jitter = ((k * 37) % 7 - 3) * 250
                rec(u, v, r, 0.6 if u > 3 and ring < 19 else 0.0, (3, 1.0, BASE + 50 * (ring > 7), top + jitter))
    if name == "dome_anvil":
        for u, vs, r in [(22, [-6, 6], 4.0), (30, [-11, 0, 11], 4.5), (40, [-15, -5, 5, 15], 5.0)]:
            for v in vs:
                rec(u, v, r, 0.0, (3, 1.0, 9800, 12800))
    if name == "few":
        rec(1.5, 0, 6.0, 0.4, (3, 1.0, BASE, 15000))                       # giant tower
        rec(-9.0, -3.0, 4.0, 0.0, (3, 1.0, BASE + 100, 10500))             # upshear shoulder / flank
        rec(24, 0, 7.0, 0.0, (3, 1.0, 9500, 13500))                        # anvil plate
        rec(40, 0, 7.0, 0.0, (3, 1.0, 10000, 13000))                       # anvil plate, far end
    if name == "shared":
        # tower and anvil share layer 2 (9.5 km up) so X-Plane can blend them into one cloud
        rec(1.5, 0, 6.0, 0.4, (3, 1.0, BASE, 9500), (3, 1.0, 9500, 15000))
        rec(-9.0, -3.0, 4.0, 0.0, (3, 1.0, BASE + 100, 9500), (3, 1.0, 9500, 10500))
        rec(18, 0, 6.0, 0.0, (3, 0.0, BASE, 9500), (3, 1.0, 9500, 13500))
        rec(32, 0, 7.0, 0.0, (3, 0.0, BASE, 9500), (3, 1.0, 9800, 13000))
    if name == "shared2":
        rec(1.5, 0, 6.0, 0.4, (3, 1.0, BASE, 9000), (3, 1.0, 9000, 15000))
        rec(-9.0, -3.0, 4.0, 0.0, (3, 1.0, BASE + 100, 9000), (3, 1.0, 9000, 10500))
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u, v, r, 0.0, (3, 0.0, BASE, 9000), (3, 1.0, 9000, 14000))
    if name == "shared3":
        S = 11000  # split height: tower body below, shared anvil layer above
        rec(1.5, 0, 6.0, 0.4, (3, 1.0, BASE, S), (3, 1.0, S, 15500))
        rec(-9.0, -3.0, 4.0, 0.0, (3, 1.0, BASE + 100, 10000), (3, 0.0, S, S + 500))
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u, v, r, 0.0, (3, 0.0, BASE, S), (3, 1.0, S, 14500))
    if name == "shared4":
        S = 11000
        rec(1.5, 0, 6.0, 0.4, (3, 1.0, BASE, S + 300), (3, 1.0, S - 300, 15500))
        rec(-9.0, -3.0, 4.0, 0.0, (3, 1.0, BASE + 100, 10000), (3, 0.0, S, S + 500))
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u, v, r, 0.0, (3, 0.0, BASE, S), (3, 1.0, S - 300, 14500))
    if name in ("shape1", "shape2", "shape3"):
        S = 11000
        tower = lambda c: ((3, c, BASE, S + 300), (3, c, S - 300, 15500))
        core_cover = 0.92 if name == "shape3" else 1.0
        rec(1.5, 0, 4.5, 0.4, *tower(core_cover))
        sat_cover = {"shape1": 0.75, "shape2": 0.9, "shape3": 0.8}[name]
        for k in range(8):
            a = math.radians(45 * k + 10)
            rr = 9.0 + (k % 2) * 1.5
            u, v = 1.5 + rr * math.cos(a), rr * math.sin(a)
            if name == "shape2":   # stepped shoulders: lower body, same bases
                layers = ((3, sat_cover, BASE, 9500 + 500 * (k % 3)), (3, 0.0, S - 300, S))
            else:
                layers = tower(sat_cover)
            rec(u, v, 3.0, 0.5 if u > 3 else 0.0, *layers)
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u, v, r, 0.0, (3, 0.0, BASE, S), (3, 1.0, S - 300, 14500))
    if name == "shape4":
        S = 11000
        tower = lambda c: ((3, c, BASE, S + 300), (3, c, S - 300, 15500))
        rec(1.5, 0, 6.0, 0.4, *tower(1.0))                                  # solid core (as job 15)
        for k in range(8):
            a = math.radians(45 * k + 10)
            rr = 11.0 + (k % 2) * 2.0
            u, v = 1.5 + rr * math.cos(a), rr * math.sin(a)
            if u > 9:
                continue                                                    # downshear: anvil side
            rec(u, v, 3.0, 0.5 if u > 3 else 0.0, *tower(0.85))
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u, v, r, 0.0, (3, 0.0, BASE, S), (3, 1.0, S - 300, 14500))
    if name == "shape5":
        S = 11000
        tower = lambda c: ((3, c, BASE, S + 300), (3, c, S - 300, 15500))
        rec(1.5, 0, 6.0, 0.4, *tower(1.0))
        for k in range(8):
            a = math.radians(45 * k + 10)
            rr = 8.5 + (k % 2) * 1.0
            u, v = 1.5 + rr * math.cos(a), rr * math.sin(a)
            if u > 8:
                continue
            rec(u, v, 3.5, 0.5 if u > 3 else 0.0, *tower(0.9))
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u, v, r, 0.0, (3, 0.0, BASE, S), (3, 1.0, S - 300, 14500))
    if name == "shape6":
        S = 11000
        rec(1.5, 0, 6.0, 0.4, (3, 1.0, BASE, S + 300), (3, 1.0, S - 300, 15500))
        for k in range(10):
            a = math.radians(36 * k + 5)
            rr = 9.0 + (k % 3) * 0.8
            u, v = 1.5 + rr * math.cos(a), rr * math.sin(a)
            if u > 8:
                continue
            top = S + 300 - 400 * (k % 3)                                   # lumpy shoulders, same base
            rec(u, v, 2.5, 0.5 if u > 3 else 0.0, (3, 1.0, BASE, top), (3, 1.0, S - 300, 15500 - 600 * (k % 2)))
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u, v, r, 0.0, (3, 0.0, BASE, S), (3, 1.0, S - 300, 14500))
    if name == "shape5big":
        # shape5 scaled by 10/6 (core 10 nm), tower body to 45,000 ft (13.7 km)
        k_ = 10.0 / 6.0
        S = 13400
        # All three of X-Plane's layer slots are ours, so real weather can't drop its own layer into the tower
        # (2026-12-01: a 2.1-5.7 km cumulus layer cut it in two). X-Plane drops layers that overlap another
        # and layers above the report's height limit (the old 13.1-16.5 km layer was both), so: one tall
        # tower layer, the anvil level directly on top of it (touching, no overlap), and an empty
        # placeholder holding the third slot.
        T = S + 300  # tower top
        tower = lambda c: ((3, c, BASE, T), (3, c, T, 16500), (3, 0.0, 16500, 17000))
        rec(1.5, 0, 10.0, 0.4, *tower(1.0))
        for k in range(8):
            a = math.radians(45 * k + 10)
            rr = (8.5 + (k % 2) * 1.0) * k_
            u, v = 1.5 + rr * math.cos(a), rr * math.sin(a)
            if u > 8 * k_:
                continue
            rec(u, v, 3.5 * k_, 0.5 if u > 3 else 0.0, *tower(0.9))
        for u, v, r in [(16, 0, 5.0), (26, -7, 5.0), (26, 7, 5.0), (38, -13, 6.0), (38, 0, 6.0), (38, 13, 6.0)]:
            rec(u * k_, v * k_, r * k_, 0.0, (3, 0.0, BASE, S), (3, 1.0, S, 16000), (3, 0.0, 16000, 16500))
    if not rows:
        raise SystemExit("unknown layout " + name)
    return rows


rows = build(sys.argv[1])
with open(sys.argv[2], "w", newline="\n") as f:
    f.write(f"# TornadoXP storm cell - test layout '{sys.argv[1]}' (tools/cells/write_cell.py)\n")
    for e, n, r, p, layers in rows:
        f.write(f"{e:.2f} {n:.2f} {r:.2f} {p:.2f}  " +
                "  ".join(f"{t:.2f} {c:.2f} {b:.0f} {tp:.0f}" for t, c, b, tp in layers) + "\n")
print(len(rows), "reports written")

# TornadoXP - Tornado brain + outlook gate (plan, 2026-12-04)

Replaces the placeholder rule "every tornado warning = a tornado on the ground" with a brain that decides whether,
when, how strong and how long. Adds an SPC outlook gate so quiet days cost nothing.

## Decisions (user, 2026-12-04)
- G1 Gate: radar storms become TornadoXP storms only inside the SPC Day 1 TORNADO >= 2% area, plus a buffer
  (brain.gate_buffer_km, default 10). Storms outside are ignored (X-Plane's own real weather covers them).
- G2 Fallback: a tornado warning on a storm outside the area spawns that storm anyway (the tracker already follows
  every radar cell, so it comes with its motion history), immediate weather send + regen.
- G3 Keep once spawned: a storm that leaves the area stays until it decays.
- G4 No outlook available (download failed, old scenario without one): only warned storms spawn.
- B1 Tagged warnings always make a tornado: tornado tag OBSERVED, damage tag CONSIDERABLE / CATASTROPHIC, PDS,
  emergency. Observed spawns immediately at the warning's storm location.
- B2 Warning ends (CAN/EXP, no follow-up warning on the storm) while a tornado is down: it ropes out.

## Outlook data (Phase 1)
Source: IEM archive, verified 2026-12-04 (no SPC/NOAA requests):
`https://mesonet.agron.iastate.edu/cgi-bin/request/gis/outlooks.py?d=1&type=C&sts=<ISO Z>&ets=<ISO Z>`
-> zip shapefile (~10 KB per day). DBF fields ISSUE, EXPIRE, PRODISS (YYYYMMDDHHMM), TYPE, DAY, THRESHOLD
("0.02".."0.60", "CIG1".."CIG3"), CATEGORY ("TORNADO", ...), CYCLE (6/13/16/20; -1 = superseded re-issue).
- tools/outlook.py (stdlib): download + parse .shp/.dbf -> our `outlook.json`: list of issuances
  {prodiss, issue, expire, cycle, areas: [{threshold, polygons[[lon,lat]...]}]}, TORNADO category only.
- radarscen.py: fetches the scenario day once -> <scenario>/outlook.json; back-fill 2026-04-17_upper_midwest.
- livefeed.py: last 30 h every 30 min -> <plugin>/live/outlook.json.
- warnsim.py / gen_warnings.py: a simulated polygon outlook around the test area (marked simulated).
- Plugin src/outlook.cpp: load + reload on change; OutlookAt(lat, lon, t) -> {torProb, cig, valid}: the newest
  issuance with prodiss <= t < expire; highest probability polygon containing the point; DistToArea(lat, lon, prob)
  for the buffer.
- Map layer: outlook areas (2% / 5% / 10%+ outlines, CIG hatch) - toggle in the Feed window.

## Gate (Phase 1)
- storms.cpp radar promotion: a tracked radar cell becomes a Storm only if OutlookAt(...) >= brain.gate_min_prob
  (0.02) or within the buffer of that area; or it gets a tornado warning (G2); or no outlook -> warned only (G4).
- radar finder/tracker unchanged (still every cell, worker thread).
- Log: "Gate: S12 spawned (5% area)", "Gate: radar cell 431 ignored (outside 2% + 10 km)" (rate-limited),
  "Gate: S14 spawned by warning ARX#31 outside the outlook".
- Checkpoint: 17 Apr replay + a live day; compare storm counts with and without the gate.

## Brain (Phase 2: core, Phase 3: life curve / cyclic / UI)
src/brain.cpp, no XPLM (offline-testable in tornadoxp_radar report).
1. Per storm, on each NEW tornado warning (not CON updates): decide.
   - Tagged (B1): yes.
   - Radar indicated: roll. Realistic: 2% 20%, 5% 25%, 10% 30%, 15% 35%, 30%+ 45%. Boosted: 2% 20%, 5% 40%,
     10% 60%, 15% 70%, 30% 80%, 45%+ 100%. Outside the outlook (fallback storms): 2% numbers.
2. When: observed immediately; others after a random 0..brain.delay_max_min (8) minutes.
3. Peak EF, hidden: Realistic = EF climatology (EF0 ~50, EF1 ~35, EF2 ~10, EF3 ~4, EF4 ~1, EF5 rare) shifted up by
   tornado % and CIG (CIG1 favours EF2+, CIG2 EF3+, CIG3 EF4+); Boosted (and Max) = 20/30/25/15/8/2. Floors: CONSIDERABLE >= EF2,
   CATASTROPHIC >= EF3. Shapes: EF0-1 rope, EF2-4 cone, EF5 wedge (EF4 moved to cone 2026-12-10).
4. Lifetime: Brooks 2004 path length (Weibull per F/EF) / storm speed, clamped 2..90 min.
5. Life curve (Phase 3): touchdown as rope -> strengthen to peak by ~1/3 of life (existing transitions) -> hold ->
   weaken -> rope out -> lift. Warning ends first -> rope out (B2).
6. Cyclic (Phase 3): after a lift, a still-warned storm (or a new warning) may roll again after 10-25 min, odds
   x brain.cycle_mul (0.6) per cycle.
7. Seeded by warning key (+ brain.seed): a replay gives the same tornadoes; change the seed to reroll.
8. Log each decision: "S12 TOR ARX.22: 10% CIG1, radar indicated, roll 0.27 < 0.30 -> tornado in 4.2 min,
   peak EF2 (hidden), life 14 min".
9. Offline stats (Phase 2 checkpoint): 17 Apr replay x 200 seeds, both modes -> tornadoes per day, EF mix, lifetimes.
10. UI (Phase 3): Feed window mode Realistic / Boosted / Max (Max = every warning makes a tornado), reroll; map labels "warned" vs "tornado EFx" (current, not peak).

## Phases
1. Outlook data + gate + fallback + map layer. Checkpoint in sim.
2. Brain core (roll, timing, peak EF, lifetime, B1/B2) + offline stats. Checkpoint.
3. Life curve, cyclic storms, UI. Checkpoint.

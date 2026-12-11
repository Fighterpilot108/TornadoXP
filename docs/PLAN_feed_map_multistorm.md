# TornadoXP plan: warning simulator, multi-storm placement, map

Written 2026-12-02 (max-effort planning pass). Execute phase by phase, stopping at each checkpoint for the
user's in-sim check. Status (2026-12-03): Phases 0, 1 and 2 DONE and checked by the user; Phase 3 polish
skipped for now (nothing to polish). Next work: PLAN_radar_scenario.md.

## 1. Goal (user's words, condensed)

- A map for the plugin: radar, a symbol at each tornado with its intensity, stage, speed, direction and
  more, and the warning polygons, so the user can see how the program is performing.
- A system that makes multiple discrete simulated warnings and sends them to TornadoXP. TornadoXP digests
  them and decides where storms and tornadoes go.
- No brain yet. Only storm placement, tornado placement and warning placement.
- Test area: an 80 x 80 mile square centred on Manhattan, Kansas.

Data flow:

    tools/warnsim.py  --writes, in (scaled) real time-->  <plugin>/feed/   (IEM-format files + clock + truth)
        <plugin>/feed/  --polled every 2 s-->  feed.cpp   (reads active warnings + their TIME...MOT...LOC)
        feed.cpp  -->  storms.cpp   (tracks storms, places tornadoes, placeholder tornado rule)
        storms.cpp  -->  weather.cpp  (X-Plane clouds for every storm)
                    -->  tornado.cpp  (3-D tornadoes, by distance tier)
                    -->  map.cpp      (layer in X-Plane's own map)

## 2. Decisions (recommendation first; the user confirms or changes)

D1. Map = a layer in X-Plane's own map (Map window and the IOS map).
    - Radar = X-Plane's built-in NEXRAD layer. It draws X-Plane's weather, which is our storms (today's
      screenshots: the echo moved with our storm and its red cores matched our rain reports). We do not
      draw radar ourselves.
    - Our layer shows up as a "TornadoXP" checkbox, like LiveTraffic and xPilot do. The map can be popped
      out to a second monitor.
    - No OpenGL of our own (keeps the CMakeLists rule "no drawing callbacks or OpenGL"): symbols with
      XPLMDrawMapIconFromSheet, text with XPLMDrawMapLabel, polygon outlines as chains of small rotated
      dash icons.
    - Not recommended: a separate web-page map (needs a web server inside the plugin and internet map
      tiles, and its radar would be our guess, not what X-Plane shows).

D2. The sender is a separate offline Python program, tools/warnsim.py.
    - It "sends" by writing, every 5 s, the files the live IEM feed will provide later into
      <plugin>/feed/: the currently active warnings (sbw.geojson), the warning texts (TIME...MOT...LOC),
      the SPC outlook. Plus two test-only files: clock.json (scenario time and speed-up) and truth.json
      (where the storms really are, used only to show placement error on the map).
    - The plugin only ever sees what is active "now", so it tracks storms incrementally: the same job it
      will do with live data. Later, only the transport changes (files -> polite IEM polling).
    - Nothing leaves the PC. Everything is marked simulated: VTEC class /T., SIMULATED TEST banner,
      "simulated": true.

D3. Placeholder tornado rule (no brain; clearly marked and replaced in step 2):
    - Every storm with an active tornado warning has a tornado on the ground.
    - Touchdown when first warned. Rope-out when its last warning ends or is cancelled.
    - Shape and EF from the warning wording: RADAR INDICATED -> rope EF1; OBSERVED -> cone EF2;
      CONSIDERABLE -> cone EF3; CATASTROPHIC -> wedge EF4. An upgrade in an update runs the existing
      transition (rope -> cone, cone -> wedge).
    - Joining late (warning issued more than 2 min before feed time): the tornado appears already on the
      ground, without the touchdown animation.

D4. All tornadoes in 3-D, by distance tier (the user's earlier spec): full detail near; card + wall cloud
    to about 100 km; map only beyond. Built in Phase 2, after the feed and map work is checked with one
    3-D tornado on the "focused" storm.

D5. Cleanup before the multi-tornado refactor (Phase 0). Remove render paths that are switched off or
    retired, and the old in-plugin scenario player that the sender replaces:
    - mesh-band funnel fallback (every shape and transition stage has a bake now; a missing bake falls
      back to the particle funnel);
    - retired wall-cloud mesh / wall impostor / scud skirt code (art already retired 2026-12-01);
    - old particle wall rings (wall.*, used only when wallp is off);
    - particle anvil (anvil.enabled 0; particle clouds rejected 2026-11-24);
    - rain shafts (rain.on 0; abandoned 2026-11-25);
    - scenario player + "Test warnings / Next storm / +5 min / Speed x" buttons (warnings.cpp).
    This removes roughly a third of tornado.cpp (about 1,350 lines, about 60 globals), so the refactor
    is smaller and safer. Backup first (the project is not a git repository).

Also to confirm: 5 storms in the default scenario; default speed-up x1 with x2 allowed (x4 and up make
the clouds lag: X-Plane needs about 90 s to blend each weather change).

## 3. The sender: tools/warnsim.py

Test area: the 80 x 80 mile square centred on Manhattan, KS (39.18 N, 96.57 W):
lat 38.60 to 39.76, lon -97.32 to -95.82. Every truth track, tornado position and polygon stays inside
it; the generator checks and re-rolls a storm that would leave.

Default scenario "kansas_discrete" (seeded, repeatable):
- 5 discrete supercells, a classic setup: storms start along a roughly N-S line in the west half and
  move NE (from 225-250 deg) at 25-40 kt.
- 45 km or more apart, so their X-Plane cells stay separate (our cell reaches about 27 km from its
  centre, not counting the anvil).
- Starts staggered over about 60 min; the scenario runs about 110 min.
- Each storm: 1-3 tornado warnings of 30-45 min, each re-issued downstream a few minutes before it ends
  (same storm, new event number).
- Severe weather statement updates (status CON) every ~15 min, with a fresh TIME...MOT...LOC and the
  polygon trimmed behind the storm.
- Truth tracks curve gently, so straight-line extrapolation drifts between updates, as it does live.

Built-in test cases (one each):
- a storm that turns right mid-life (motion changes between updates);
- a warning cancelled early (CAN);
- an upgrade during a warning: radar indicated -> observed -> considerable (rope -> cone transition);
- a late storm forming at the south end;
- a re-issued warning whose position is a few km off the previous one's extrapolation (association plus
  smooth correction).

Command line:
- run [--storms N] [--seed S] [--rate R] [--start MIN] [--out DIR]
  (--out defaults to the deployed plugin's feed folder; same X-Plane path rule as build.ps1);
- run --scenario test_02_outbreak (replay one of the old test_warnings scenarios through the feed);
- clear (wipe the feed folder);
- summary (print the scenario's timeline without running it).

Scenario time starts at the current UTC minute (minus --start), so label times look live.

Output (written every 5 s, each file to a temp name, then renamed; texts before sbw.geojson):
- feed/sbw.geojson: only warnings active at scenario-now, the latest polygon per warning, fields as the
  IEM feed checked on 2026-12-02 (status, phenomena, significance, wfo, eventid, issue, expire,
  polygon_begin/end, product_id, tornadotag, damagetag, is_pds, is_emergency, hailtag, MultiPolygon).
  How IEM shows CON updates in its current feed is to be confirmed against a real sample before the
  live step.
- feed/nwstext/<product_id>.txt: the warning or statement text (TIME...MOT...LOC line).
- feed/outlook.json: SPC day-1 tornado outlook (IEM spcoutlook format).
- feed/clock.json: {"now": ISO time, "rate": R, "wall": unix seconds when written, "simulated": true}.
- feed/truth.json: true storm positions and motion at scenario-now (test-only).
- feed/scenario_summary.txt, plus one console line per event:
  "21:34Z TOR TOP.0012 NEW storm 3 OBSERVED from 240 at 32 kt".

Shared code: move the town list, polygon builder and warning-text builder out of gen_warnings.py into
tools/warnfmt.py, used by both. Extend the town list to cover the whole square (Abilene, Chapman,
Enterprise, Herington, Hope, Wakefield, Green, Morganville, Clifton, Linn, Barnes, Waterville, Axtell,
Dwight and others), office TOP.

## 4. Plugin side

### 4.1 Feed reader: src/feed.cpp (replaces the scenario player in warnings.cpp; keeps its parsers)
- Polls <plugin>/feed every 2 s by file time; parses only on change; a file caught mid-write is
  retried next poll.
- Warning key = office + phenomena + significance + event number + year. Keeps status (NEW, CON, CAN,
  EXP), polygon (newly stored), issue, expire, polygon_begin/end, tags, product_id.
- TIME...MOT...LOC read once per product id (cached).
- Feed time: clock.json (now + rate x seconds since "wall"); for the live feed later: UTC.
- "Feed stale" when nothing has changed for 60 s (sender stopped).
- No recentring in feed mode: the scenario is in real coordinates.

### 4.2 Storm tracker: src/storms.cpp (grows out of the chaining in warnings.cpp and motion.cpp)
- One storm per chain of warnings, ids S1, S2... in order of appearance.
- Association: same event -> same storm. A new event joins the storm whose extrapolated position at the
  new TIME is within warn.chain_km (12 km); otherwise a new storm.
- Position now = the latest TIME...MOT...LOC extrapolated to feed time.
- When an update moves it, blend the difference out over feed.blend_s (90 s), no teleport. More than
  feed.snap_km (6 km) -> snap plus an immediate weather send and regen.
- Lifetime: from the first warning; after the last one ends, feed.grace_s (15 min) of grace (still
  moving, cloud stays), then removed (its cloud blends out).
- Per storm:
  - tornado drift (today's 150 m wander and rope-out curl);
  - track history (a point every 30 s);
  - inside-polygon check (logged once if outside for more than 60 s);
  - distance and bearing from the aircraft;
  - truth error (display only; never used for placement).
- Runs the placeholder rule (D3).
- The preview's manual tornado becomes "storm 0" when no feed runs (manual Move buttons still work).
- Log lines for every digest event, e.g.:
  - "Feed: TOR TOP.0012 NEW -> new storm S3"
  - "Feed: TOP.0012 CON -> S3, correction 0.6 km"
  - "Feed: TOR TOP.0015 continues S3"
  - "Feed: S3 warnings ended -> rope-out"

### 4.3 Weather for all storms: src/weather.cpp (split out of preview.cpp)
- One X-Plane weather update holding every storm's cell: the storm_cell.txt layout turned to the
  storm's heading, 90 s lead, plus the deck over each tornado.
- Today's rules carry over: one send per 90 s; immediate + regen on the first send, a snap, or a turn of
  30 deg or more; small turns step 10 deg per send.
- Budget:
  - the full 13-report cell for the 3 nearest storms;
  - a lite cell for the others (core, 2 flanks, 2 anvil reports);
  - at most wx.max_reports (60) in total;
  - storms beyond wx.max_range_km (200) skipped;
  - counts logged on each send.
- To measure in Phase 1: does a storm that appears mid-session build by itself, or does it need a regen?
  Fallback: regen when a new storm appears (short stall).

### 4.4 Map layer: src/map.cpp
- Layer "TornadoXP" in the Map window and the IOS map (map-creation hook, plus XPLMMapExists at
  enable). Markings type. Draws from a snapshot the flight loop refreshes.
- Draws:
  - warning polygons: red dashed outline; magenta for PDS or emergency; grey for 10 min after they end;
  - tornado symbol: inverted triangle coloured by EF, hollow while roping out or lifted;
  - storm centre dot + motion arrow (length = 30 min of travel);
  - track trail (dots);
  - optional: storm cell footprint (dashed circle where we placed the core report, to compare with the
    NEXRAD echo);
  - optional: truth marker (hollow cyan ring).
- Label next to each tornado. Compact by default (lines 1-3); full with a checkbox; line 1 only when
  zoomed far out.
  1. "S3 TORNADO EF3 Cone (136-165 mph)"
  2. "On ground 12 min - mature" (stage: touchdown / on ground / growing / shrinking / roping out /
     lifted)
  3. "Moving NE (060) at 32 kt / 37 mph"
  4. "Width 260 m, path 8.4 km"
  5. "TOR TOP.0012 OBSERVED, CONSIDERABLE - ends 22:15Z (31 min)"
  6. "48 km SE of you"
  7. "3D full | inside polygon | truth 0.4 km" (debug line)
- A storm without a tornado (grace period): small dot + "S2 storm - warning ended 4 min ago".
- Icons from a generated sheet, map/icons.png (gen_art.py has a PNG writer), deployed to
  <plugin>/map/.

### 4.5 Multi-tornado 3-D (Phase 2): src/tornado.cpp refactor
- All per-tornado state moves into one Twister struct; the module keeps a list. That covers position,
  shape/EF/seed, transition, life cycle, card, particle rings, wall cloud, dust, timers and the derived
  shape numbers.
- Shared: the loaded art objects. The card OBJ bakes in the EF scale and cloud base, so it is written
  once per shape + EF + stage and shared by tornadoes that match.
- Tiers by camera distance (tunable):
  - full: within ~15 km, nearest 3 (particle funnel up close as today, dust, wall cloud);
  - card + wall cloud: to ~100 km, nearest 8;
  - beyond that: map only (no objects).
  Tier changes create or destroy instances (async objects, no stall).
- Particle budget: check whether a .pss MAX_PARTICLES cap is per tornado or shared by all. If shared,
  scale far tornadoes' dust and wall puffs down so the near one keeps its look.
- The preview window's shape/EF/transition/life buttons act on the focused tornado.

### 4.6 Windows, commands, build
- New "Feed" window (Plugins > TornadoXP > Feed window):
  - Start feed, Stop feed;
  - status: feed time, rate, age; storms, tornadoes, warnings; weather reports in the last send;
  - Focus prev/next storm; camera to the focused storm (Chaser / Storm / Close pass);
  - checkboxes: full labels, truth markers, cell footprints, ended polygons, freeze aircraft.
- Commands tornadoxp/feed_start, feed_stop, focus_next, focus_prev (bindable; drivable from the web API).
- Preview cameras target the focused storm in feed mode. Freezing the aircraft becomes optional.
  (2026-12-10: the freeze aircraft option was removed entirely; the aircraft is never frozen.)
- build.ps1: deploy map/; create feed/; keep test_warnings for replay.
- CMakeLists.txt: new source files.
- gen_art.py: icon sheet; new tunables (feed.*, wx.max_reports, wx.max_range_km, tier.*).

## 5. Phases and checkpoints

Phase 0 - backup + cleanup (D5)
- Copy the project and the deployed plugin to a backup folder next to the project (TornadoXP_backup_<date>_before-multistorm).
- Remove the dead paths; build.
- In-sim check: the single preview tornado looks exactly as before (rope, cone, wedge, transitions,
  touchdown, rope-out, wall cloud, dust).
- CHECKPOINT: the user confirms nothing changed.

Phase 1 - sender + feed + tracker + weather for all storms + map
- 3-D: one tornado on the focused storm. All storms get X-Plane clouds.
- Test: warnsim.py run (5 storms, x2) at Manhattan with the map popped out, NEXRAD on, TornadoXP layer
  on. Check:
  - [ ] polygons, symbols, arrows, trails and labels;
  - [ ] each tornado inside its polygon;
  - [ ] truth error under 1 km;
  - [ ] a re-issued warning keeps the same storm id;
  - [ ] updates blend with no jumps;
  - [ ] a cancel ropes out;
  - [ ] an upgrade transitions;
  - [ ] the right-turning storm turns;
  - [ ] a NEXRAD echo at every storm;
  - [ ] FPS and GPU with 5 storms;
  - [ ] whether a new storm builds without a regen.
- CHECKPOINT.

Phase 2 - all tornadoes in 3-D, by tier
- Test:
  - [ ] every tornado visible from the Storm camera at 60 km;
  - [ ] walk the focus through all storms;
  - [ ] FPS next to one tornado with 4 others in view;
  - [ ] particle caps;
  - [ ] tier switching invisible or acceptable.
- CHECKPOINT. DONE 2026-12-03: all tornadoes visible, no FPS problems, tier switch not noticeable.
  Fixed on the way: X-Plane crash when a weather update was open while an object loaded (X-Plane bug;
  weather reports now gathered first and sent in one short update, never while our objects load).

Phase 3 - polish from the user's feedback (label wording, colours, scenario mix), update notes.
  Skipped for now (2026-12-03); the next phases are in PLAN_radar_scenario.md.

## 6. Risks and things to verify early

- XPLMDrawMapIconFromSheet: path form (relative to the X-Plane folder or absolute) and the dash rotation
  sign on a rotated (track-up) map. Verify on day 1 with a test icon.
- Map labels: multi-line works by drawing several labels; does X-Plane hide overlapping labels?
- X-Plane weather with 5+ storms (about 70 reports): GPU load; storms appearing mid-session; NEXRAD
  coverage for storms up to ~90 km from the aircraft (the square's corners).
- Particle caps shared across instances (4.5).
- Refactor size: mitigated by Phase 0 and by doing the move in one mechanical pass.
- Speed-up above x2: clouds lag (X-Plane's ~90 s blend).

## 7. Out of scope now

The brain (spawn odds, EF draw, lifetimes, cyclic storms), live IEM polling, severe thunderstorm
warnings (storms appear only when first tornado-warned; SVR warnings could reveal them earlier later),
real radar imagery, sound, flight effects.

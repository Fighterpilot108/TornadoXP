# TornadoXP plan: storms from radar, tested on a historical outbreak

Written 2026-12-03. Follows PLAN_feed_map_multistorm.md (Phases 0-2 done; Phase 3 polish skipped for now).
Execute phase by phase, stopping at each checkpoint for the user's check.
Status: AWAITING THE USER'S GO (read section 2 and confirm or change the decisions).

## 1. Goal (user's words, condensed)

- TornadoXP only touches severe storms. X-Plane's own real weather does everything else.
- Storms exist before any warning, as in real life: TornadoXP reads radar within about 150 nm of the aircraft
  and spawns the severe storms on top of X-Plane's weather.
- Tornado warnings then put tornadoes in those storms; expiring warnings rope them out; radar decides when a
  storm dies.
- First, test it end to end on a prebuilt scenario of a real outbreak: historical radar plus the warnings that
  came with it, played from start to finish.
- Rules kept: no requests to the NWS warning system (warnings come from IEM, Iowa State); NOAA radar data
  is fine. Official X-Plane SDK only. Nothing coded without the user's go.

The chosen outbreak: 17 April 2026, upper Midwest (SE Minnesota, W Wisconsin, NE Iowa).
- Daytime: first tornado 1:46 pm CDT, last of the supercell phase about 5:30 pm; sunset about 8 pm.
- Discrete supercells; EF3 Cream WI (3:27 pm), EF3 Kronenwetter WI (4:46 pm), EF2 Stewartville MN (2:17 pm).
- Airport: KRST (Rochester MN); backup KLSE. Scenario window 18:00-23:30 UTC (1:00-6:30 pm CDT).
- The night squall line in Illinois is left out.

Data checked 2026-12-03 (verified, not assumed):
- MRMS archive (NOAA Open Data on AWS, noaa-mrms-pds, CONUS/<product>/20260417/): every product below has a
  file every 2 minutes for that day (120 files for 20-23Z each).
    MergedReflectivityQCComposite_00.50  1.4-1.7 MB   strongest echo in the column (dBZ)
    EchoTop_18_00.50                     0.66 MB      height of the 18 dBZ echo top (km)
    PrecipFlag_00.00                     0.20 MB      precip type (6 convective, 7 hail ...)
    MESH_00.50                           0.07 MB      max expected hail size (mm)
    MergedAzShear_0-2kmAGL_00.50         0.42 MB      low-level rotation (shear, 1/s)
    RotationTrack60min_00.50             0.26 MB      rotation swaths of the last hour
    VIL_00.50                            0.51 MB      vertically integrated liquid
- File format: GRIB2, regular lat/lon grid 7000 x 3500 at 0.01 deg (55.0N..20.0N, 130.0W..60.0W).
  Data packed as one 16-bit greyscale PNG (template 5.41); value = (-9990 + X) / 10 for reflectivity.
  The PNG uses all five row filters, so plain Python is too slow to decode it (49 MB per scan): the
  decoding is done in C++ (section 2, R3).
- IEM warning archive (geojson/sbw.py?sts=...&ets=...): the whole day is there. Within 150 nm of KRST:
  47 tornado warnings (ARX 26, DVN 9, DMX 4, GRB 4, MKX 2, DLH 1, MPX 1), first 18:21Z, last 23:05Z;
  also 254 severe thunderstorm warnings in the response. Each feature has product_id, so the warning text
  (TIME...MOT...LOC) can be fetched once from IEM (api/1/nwstext/<product_id>), as the existing test
  scenarios already use.
- Still to check (first day of Phase 3a): how warning updates and cancellations (CON/CAN/EXP) appear in the
  archive query (the test query returned only status NEW rows); the user checks that X-Plane loads that day's
  historical weather at KRST, 2026-04-17 about 18:00 UTC.

## 2. Decisions (recommendation first; the user confirms or changes)

R1. The scenario is built once, offline, and then never touches a server again.
    - tools/radarscen.py (Python, standard library only, like the other tools) downloads the radar files
      for the window and the region, plus the IEM warnings and their texts, with a pause between requests.
      Downloads are cached, so a re-run fetches nothing new. About 450 MB to download for 18:00-23:30Z.
    - The decoder (R3) crops each scan to the scenario box and stores it as a small 8-bit PNG per product
      (you can open the frames in any image viewer). Box: 39.6-48.2N, 86.2-98.8W (the 250 nm tracking
      range around KRST, R5; enlarged 2026-12-03 from 41.5-46.5N, 88-97W). About 200 MB for the scenario.
    - The warnings are stored in the same format as the existing test scenarios (sbw.geojson per update,
      nwstext/*.txt), so the plugin's feed reader keeps working.
    - Folder: <plugin>/scenarios/2026-04-17_upper_midwest/ (radar/, warnings/, summary.txt, report.txt).

R2. A historical scenario runs on X-Plane's own clock, not the sender's.
    - Reason: X-Plane shows that day's historical weather for the sim's date and time. If the scenario ran
      on a separate clock (the sender's), radar storms and X-Plane's clouds would drift apart as soon as the
      sim is paused, sped up or its time changed.
    - So the plugin reads the scenario folder itself and reveals each radar scan and warning only when the
      sim's UTC time (date + zulu time datarefs) passes its timestamp. It never looks ahead, so it does the
      same job it will do with live data.
    - Start: set X-Plane to 2026-04-17, about 18:00 UTC, at KRST, real weather on; pick the scenario in
      TornadoXP's window. Speed: X-Plane's own time controls.
    - The simulated sender (warnsim.py) stays as it is for the made-up test scenarios.
    - Not recommended: replaying through the sender at its own speed (drifts from X-Plane's weather).

R3. Radar decoding and storm finding in C++, in a module that does not use the X-Plane SDK.
    - src/radar.cpp: GRIB2 reader for this one case (lat/lon grid, PNG packing), cropping, the storm finder,
      and the tracker. No XPLM calls, so it also builds as a small command-line program,
      tornadoxp_radar.exe, used by radarscen.py (crop) and for the offline report (R7).
    - PNG decoding: stb_image (one header, public domain / MIT) in third_party/. It also covers live
      mode later, which reads the same GRIB2 files.
    - The plugin uses the same code, so what the report measures is what the sim shows.

R4. What counts as a severe storm (starting values; the report tunes them):
    - A cell: connected area of composite reflectivity >= 45 dBZ (1 km grid), split into separate cores
      at a higher level (55 dBZ) so a line or cluster becomes several storms.
    - Severe: core >= 50 dBZ, 18 dBZ echo top >= 10 km, and at least one of: core >= 55 dBZ, hail
      (MESH) >= 19 mm, low-level rotation (AzShear) above a threshold, or convective precip flag.
      Stratiform rain is never a storm.
    - Spawn: severe in 2 scans in a row (4 min). Grow early: a cell that is near severe gets the storm
      already, so it is built before it matters (X-Plane needs a regenerate for each new storm).
    - Decay: below the rules for 3 scans (6 min), then the storm is removed and its clouds fade
      (X-Plane's blend). A storm with a tornado on the ground is never removed before the tornado ends.
    - Two ranges (user, 2026-12-03), both tunable:
        weather range 150 nm: only storms this close are sent to X-Plane as clouds (beyond it X-Plane's own
        real weather is enough, and the 60-report budget goes to the near storms);
        tracking range 250 nm: storms are found and tracked this far out, so a storm reaching the 150 nm ring
        already has its motion and history and is built ahead of time (no surprise regenerate); the map
        shows them too. 3-D tornado tiers unchanged (full ~15 km, card ~100 km).
    - Limits: at most wx.max_reports 60 weather reports (nearest 3 storms full, the rest lite, as now);
      at most one X-Plane regenerate every few minutes (new storms in between wait or join the next one).

R5. Tracking (within the 250 nm tracking range, R4): each scan, every cell is matched to a storm by predicted position (last motion) within about
    15 km; merges keep the stronger storm, splits make a new one. Motion (direction and speed) is a smoothed
    average over the last 10-20 minutes and points the storm's layout and anvil as today.

R6. Warnings and tornadoes:
    - A new tornado warning attaches to the radar storm inside its polygon (the one with the strongest
      rotation, else the strongest core). That storm gets the tornado, using the existing rule (D3 in the
      old plan: RADAR INDICATED rope EF1, OBSERVED cone EF2, CONSIDERABLE cone EF3, CATASTROPHIC wedge EF4,
      upgrades transition).
    - Where the tornado sits: at the low-level rotation maximum near the core if there is one (the radar's
      mesocyclone), else the warning's TIME...MOT...LOC point, kept inside the storm.
    - No radar storm in the polygon: the storm is made from the warning, as today, and it is logged as a miss.
    - Warning expires or is cancelled: rope-out, lift; the storm stays until radar ends it (R4).
    - Map: radar storms get their own symbol; a storm with a tornado gets today's tornado symbol.

R7. The offline report ("training"): tornadoxp_radar.exe report <scenario> runs the same storm finder over
    every scan and compares with the warnings. It writes report.txt:
    - lead time: how many minutes each tornado warning's storm existed before the warning;
    - misses: warnings with no radar storm in the polygon;
    - extra storms: severe storms that never got a tornado warning (some are right: severe storms
      without tornadoes; too many means the rules are too loose);
    - continuity: storms that flickered, split, doubled or jumped;
    - load: storms within 150 nm of KRST over time, weather reports, regenerates per hour.
    Thresholds are tuned until the numbers are good, without starting X-Plane. A second outbreak (for
    example 6 March 2026, SW Michigan, one supercell) can be added later to check the rules are not fitted
    to one day.

## 3. Phases and checkpoints

Phase 3a - the scenario
- Backup first (as before). Add stb_image. src/radar.cpp: GRIB2 read + crop; tornadoxp_radar.exe crop.
- tools/radarscen.py: download (cached, polite), crop, warnings + texts, summary.txt.
- Check how updates/cancellations come out of the IEM archive; write them so the feed reader sees each one
  at its own time.
- Test:
  - [ ] the user loads 2026-04-17 18:00 UTC at KRST: X-Plane shows that day's weather;
  - [ ] a few radar frames opened as images: storms where the outbreak pages say (Stewartville about 19:20Z,
        Cream about 20:26Z, Kronenwetter about 21:46Z);
  - [ ] every tornado warning in the folder, with its text, updates and end.
- CHECKPOINT.

Phase 3b - storm finder, tracker, report (offline)
- src/radar.cpp: cells, severe rules, tracking, warning matching; tornadoxp_radar.exe report.
- Tune until the report is good.
- Test:
  - [ ] report.txt: lead time for most warnings (target: storm present 10+ minutes before most of them);
  - [ ] few misses, explained one by one;
  - [ ] storms do not flicker or double; tracks are smooth;
  - [ ] storm count and regenerates per hour are reasonable.
- CHECKPOINT: the user reads the report.

- RESULT 2026-12-03 (17 April, aircraft at KRST, weather range 150 nm, 48 warnings):
  - storm already there at the warning: 43 (90%), median lead 40 min (37 with 10+ min); later: 4; missed: 1;
  - warnings that changed storm: 10; warned storm lost by radar: 7; storm centre to NWS storm location 5.9 km;
  - storms spawned in range: 109, median life 52 min, 5 short-lived, no doubles; up to 29 at once;
  - new storms 15-27 per hour at the peak; with at most one regenerate per 15 min: 3-4 regenerates per hour.
  - Tuned rules (stormfind.h defaults): cells >= 45 dBZ split into cores every 5 dBZ, cores within 15 km merged;
    spawn when severe 2 scans in a row (core >= 55 dBZ, top >= 11 km, and core >= 60 or hail >= 25 mm or
    rotation >= 0.010/s); kept while >= 45 dBZ / 7 km (hysteresis), ends after 5 weak or lost scans; a storm
    carrying a warning is held (coasts up to 10 lost scans); two storms closer than 8 km merge (warned or older
    stays); a warning takes the storm nearest its own TIME...MOT...LOC point (moved along its motion), within
    20 km, else one in its polygon, and keeps it while it fits.
  - Open for 3c: up to ~29 severe storms in 150 nm vs the 60-report budget (3 full + 3 lite today): far storms
    need a cheaper "mini" cell (1-2 reports), or the budget is shared differently.

Phase 3c - in the sim (built 2026-12-03, mini cells + regenerate limit as suggested; awaiting the sim test)
- Plugin: scenario mode on X-Plane's clock (R2), radar storms (R4-R6) into storms.cpp / the weather send /
  the map; regenerate limit; logs for every spawn, attach, miss and decay.
- Test (start to finish, KRST, 2026-04-17 from 18:00 UTC):
  - [ ] storms appear from radar before the first warning (18:21Z) and sit on X-Plane's own storm clouds;
  - [ ] each tornado warning puts its tornado in the right storm; misses logged;
  - [ ] expiring warnings rope tornadoes out; storms stay until radar ends them;
  - [ ] storms end when radar does, clouds fade;
  - [ ] map: radar storms, tornado storms, polygons;
  - [ ] FPS, regenerates, no crashes over the full 5.5 hours (X-Plane time speed-up allowed);
  - [ ] pausing or changing the sim time does not break it.
- CHECKPOINT.

Phase 4 (later, after 3c) - live: the same code on live MRMS radar and live IEM warnings, with the sim clock
near real time and real weather on. Plan agreed 2026-12-03 (user: "keep this plan in mind", NOT started; wait for go):
- Verified 2026-12-03: the AWS MRMS bucket is near real time (scan 06:42:36Z uploaded 06:43:18Z), so live radar
  lags 1-3 min.
- tools/livefeed.py (own console window, like the sender): every 2 min the newest scans of the 5 products from AWS
  (only new files, ~3 MB per scan), cropped by tornadoxp_radar.exe to a 250 nm box around the chosen airport; every
  60 s the IEM interval API (last ~3 h, all statuses) for TOR warnings in the box + each new product's text once
  (<= 1 request/s). Writes the scenario folder format into <plugin>/live/; prunes data older than ~2 h. Nothing
  from the NWS warning system.
- Plugin "Go live": scenario mode on the live folder, re-reading radar/index.json and events.geojson when they
  change (today they load once); X-Plane's UTC clock, which must be on the real date/time (warn if > ~10 min off);
  everything labelled LIVE vs REPLAY.
- Cool-season storms (East Texas, December) are often lower-topped (8-10 km): consider radar.severeTopKm 9 for a
  live run (tornado.cfg, no rebuild); warnings without a radar storm still get a storm made from the warning.
- BUILT 2026-12-03 (user go, East Texas event day; 12Z outlook ENH 10% tor CIG1 at KLFK/KSHV): tools/livefeed.py
  (S3 start-after listing every 30 s, backfill 36 min, keep 2 h, IEM every 60 s, texts once, status.json; resumes
  the folder if the box is unchanged), feed.cpp FeedStartLive (events re-read on change, year from wall clock,
  clock-off and stale warnings, LIVE caption), radarstorms.cpp (products snapshot per job, queue by scan time,
  index.json re-read, live.<key> finder overrides), sender.cpp Proc helper + LiveFeedStart/Stop, storms.cpp
  LiveModeStart, Feed window "Go live", command tornadoxp/go_live, build.ps1 deploys livefeed.py + radarscen.py +
  tornadoxp_radar.exe into <plugin>/tools. Dry run of the script OK (16:15Z, 2.5 min radar lag). Not yet run in sim.
- Dry run on whatever storms exist, then the live day: pick an airport near SPC's risk (via IEM; e.g. KTYR, KGGG,
  KLFK, KSHV), X-Plane on real time + real weather, start ~1 h before storms, keep the log; afterwards build a
  historical scenario of the day with radarscen.py for replay and cool-season tuning.

## 4. Risks and things to verify early

- X-Plane's historical weather for that date (user check, Phase 3a). If it is missing, the scenario still runs
  over preset weather.
- Regenerates: each new storm needs one (found 2026-12-02); an outbreak may want many. Early spawning and the
  regenerate limit are the answers; the report counts them first.
- Our storms on top of X-Plane's real storm clouds: X-Plane's model storms may sit next to ours and look like
  doubles. Watch in 3c.
- Weather updates while objects load: the crash rule from 2026-12-02 stays (short update, never while our
  objects load). More storms means more sends.
- Sim clock: pausing, time jumps and X-Plane's speed-up; storms must not jump or vanish.
- Report budget: 60 reports; if many severe storms are inside 150 nm, the far ones get the lite cell.
- Tuning to one day: add a second outbreak to the report before calling the rules done.

## 5. Out of scope now

Live mode (Phase 4), severe thunderstorm warnings as storm sources (radar does that job), the brain (spawn
odds, EF draw, lifetimes), sound, flight effects, drawing our own radar image.

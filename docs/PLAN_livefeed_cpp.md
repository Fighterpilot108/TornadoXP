# Plan: live feed without Python (tools/livefeed.py -> tornadoxp_live.exe)

Status: BUILT + INSTALLED 2026-12-05 (steps 1-6 on Windows; T1-T5 passed; T6 live hour, T7 in-sim, Linux pending). User decisions: helper hidden (D1), Run sender dropped (D2), no Python in the plugin (D3).

## Goal

"Go live" must work on a PC with no Python installed. Replace tools/livefeed.py (and the parts of radarscen.py
and outlook.py it borrows) with a small C++ program, tornadoxp_live(.exe), that writes exactly the same files
into <plugin>/live/. The plugin's live-mode code (feed.cpp, radarstorms.cpp, outlook.cpp) is not changed.

What stays Python (developer tools only, never shipped or needed by users): gen_art.py, gen_map_icons.py,
radarscen.py (builds scenarios), vizscen.py, sirens_build.py, the voicetest scripts, warnsim.py / gen_warnings.py
(see decision D2).

## Ground rules (why this is safe)

1. Separate process, as today. The helper never runs inside X-Plane: a crash or a network hang in it cannot
   stall or crash the sim. The plugin already notices a stopped feed ("livefeed STOPPED?") and restarts it
   (LiveFeedEnsure, live.restart_s).
2. Same file contract. The plugin only reads files; the helper writes the same files, whole (write .tmp, then
   rename, retrying while the plugin has the file open - the 2026-12-03 lesson).
3. Same sources, same politeness. MRMS from AWS Open Data; warnings + product text + SPC outlook from IEM. NO
   requests to NWS/NOAA warning systems. Same intervals (radar 30 s, warnings 60 s, outlook 30 min, retry 5 min),
   same 1 request/second for product texts, same User-Agent strings, no cache-busters.
4. One bad cycle never ends the feed: each part (radar / warnings / outlook) is caught separately and reported in
   status.json "error", exactly like the Python.
5. No new runtime dependencies: Windows uses WinHTTP (built into Windows, uses the Windows certificate store and
   proxy settings); static C runtime (/MT) like our other tools, so no Visual C++ redistributable.

## The file contract (unchanged)

<plugin>/live/
  status.json                 wall, now, center, box, radar_last, radar_scans, tor_active, error
  radar/index.json            live, box, updated, products{short: mrms, encoding, grid, frames[t, file, max]}
  radar/<short>/<YYYYMMDD-HHMMSS>.png
  warnings/events.geojson     FeatureCollection, one Feature per TOR product (props as livefeed.py)
  warnings/nwstext/<product_id>.txt
  outlook.json                issuances[prodiss, issue, expire, cycle, areas[threshold, rings]]
  livefeed.log                kept as the log name, so the plugin's messages and the user's habits stay valid

Byte-identical output is NOT the goal (number formatting differs between Python and C++); identical CONTENT is.
Tests compare parsed JSON, and PNG frames byte for byte (same crop code).

## What gets ported (about 1000-1200 lines of C++)

From livefeed.py / radarscen.py / outlook.py:
- Command line: --lat --lon --range-nm --out --radar-s --warn-s --outlook-s --backfill-min --keep-h (same
  defaults), plus --parent-pid (new, see below) and --now <ISO> (test hook, see Testing).
- Box from lat/lon/range (same rounding to 0.01 deg).
- Start-up / resume: reuse an old live folder if index.json says live and the box is the same (keep frames whose
  PNG exists, rebuild the last S3 key per product); otherwise wipe radar/ and warnings/. Load cached nwstext.
  New: delete leftover *.tmp files (a killed helper can leave one).
- Radar: S3 ListObjectsV2 per product per day (prefix + start-after, max-keys 200), scan time from the key name,
  download the .grib2.gz, crop to the box, append the frame, MRMS grid change -> restart that product, prune
  frames older than --keep-h, write index.json when anything changed.
  Crop runs IN the helper by linking src/radar.cpp (the code tornadoxp_radar.exe uses today), from memory:
  no temp .gz file and no second process. tornadoxp_radar.exe no longer needs to be shipped.
- Warnings: IEM /api/1/vtec/sbw_interval.geojson for the last 3 hours (+5 min), keep TO.W with geometry,
  Polygon -> MultiPolygon, centroid inside the box, sort by (polygon_begin, product_id); fetch each new
  product's text once (1 per second, a failure waits for the next round); segment_for + tags_from (OBSERVED,
  CONSIDERABLE / CATASTROPHIC, PDS, TORNADO EMERGENCY, TIME...MOT...LOC); write events.geojson only when its
  content changed; count active warnings for status.json.
- Outlook: IEM outlooks.py zip for the last 30 hours; read the zip (central directory + raw deflate, decoded by
  stb's zlib already in the project), the .dbf table and the .shp polygons (types 5/15/25), keep TORNADO day 1,
  group by PRODISS, sort; write outlook.json.
- status.json every 2 s loop, log to console + livefeed.log with the same message wording.

New small building blocks:
- http.cpp: GET with timeout and retries (as fetch(): tries, growing pause). Windows: WinHTTP with automatic
  proxy. Linux: libcurl loaded at run time (dlopen libcurl.so.4, present on practically every desktop Linux);
  if missing, status.json error "libcurl not found" instead of a crash.
- url encoding for the query strings (ISO times contain ':').
- json writer (the project already has a JSON reader, src/json.h); geometry from IEM is passed through.
- small XML scan for <Contents><Key>/<Size> in the S3 listing (fixed, simple format; no XML library).
- UTC time helpers (format, parse, timegm/_mkgmtime).
- regex for the warning text: std::regex (the patterns are simple; texts are a few KB).

## Plugin side (small)

- sender.cpp: "Go live" starts <plugin>/tools/tornadoxp_live.exe (Linux: tornadoxp_live) directly instead of
  python livefeed.py; same arguments plus --parent-pid. If the exe is missing, log it (no Python fallback in
  release; see D3).
- --parent-pid: the helper exits by itself when X-Plane is gone (Windows: wait on the X-Plane process handle;
  Linux: parent check). Today, if X-Plane crashes, the Python console keeps running and downloading until
  someone closes it. This is a stability improvement.
  Also put the helper in a Windows Job Object (kill-on-close) so it can never outlive X-Plane.
- Text updates: "tools/livefeed.py" -> "the live feed helper" in feed.cpp / sender.cpp / ui.cpp messages.
- build.ps1: deploy tornadoxp_live.exe into <plugin>/tools/; stop deploying livefeed.py, radarscen.py,
  outlook.py, tornadoxp_radar.exe (and remove the old copies from the plugin folder).
- CMake: new target tornadoxp_live (sources: tools/live/*.cpp + src/radar.cpp; Windows links winhttp).

## Testing (side by side with the Python, which stays in the repo as the reference)

T1  Warning text tags: run the C++ segment_for/tags_from over all 643 cached product texts
    (scenario_cache/nwstext) and compare with the Python results: must match for every product.
T2  Outlook: for each of the 5 scenario windows and for "last 30 hours", C++ outlook.json vs outlook.py output,
    compared as parsed JSON (rings rounded to 5 decimals like the Python).
T3  One pass at a fixed past time: add --now <ISO> to both livefeed.py and tornadoxp_live (radar, warnings,
    outlook all use that time instead of the clock; AWS and IEM both keep the archive). Run both for e.g.
    2026-04-24T01:00Z around KWDG (Enid) into two folders; compare index.json + events.geojson + outlook.json as
    parsed JSON and every PNG frame byte for byte.
T4  Resume: stop and restart the helper on the same folder (frames kept, nothing downloaded twice); restart with a
    different centre (folder wiped).
T5  Faults: network unplugged (errors in status.json, the feed keeps running, recovers when back); kill the
    helper (plugin restarts it); kill X-Plane (helper exits within a few seconds); plugin holding a file open
    during a rename.
T6  Live hour: Python and C++ running at the same time into two folders, then compare as in T3.
T7  In sim: Go live, map + storms + radio as before; then a PC (or user account) without Python on PATH.
T8  Headless: the existing headless harness can play a C++-written live folder as a scenario, as a final check
    that the plugin code reads it the same way.

## Order of work

1. Building blocks: http (Windows), time, url, json writer, atomic write, log. Tiny self-test command.
2. Warnings part + T1.
3. Outlook part + T2.
4. Radar part with in-process crop.
5. Main loop, resume, prune, status, --parent-pid; --now hook in both programs; T3, T4, T5.
6. Plugin + build.ps1 switch-over; T6, T7, T8.
7. Linux: http via libcurl; built and tested together with the Linux build (CI), not before.
Estimate: one to two sittings for 1-6 on Windows. The usual time sink is chasing small content differences in
T3/T6.

## Risks

- Content differences we don't notice -> covered by T1-T3/T6 against the Python reference.
- std::regex differs from Python re in edge cases -> T1 covers every product text we have.
- TLS/proxy problems on some PCs: WinHTTP uses the system settings (same as browsers); Python had its own
  certificate bundle. If a user is behind an unusual proxy, the error shows in status.json and the Debug window.
- Antivirus: an unsigned exe that downloads data may be flagged on some PCs (the same was true for python.exe
  running a script). Code signing is a release question, not part of this plan.
- Linux libcurl missing on a minimal install -> clear error message, documented in the README.

## Decisions for the user

D1  Console window: keep the helper's console window open while live (as now, shows the log lines), or run it
    hidden and show its state only in the Debug window (log still in live/livefeed.log)?
D2  "Run sender" (warnsim.py, the offline warning simulator): keep it as a developer-only button that still
    needs Python, hide it in release builds, or port it too? (Test warning + scenarios already cover users.)
D3  Keep a Python fallback ("python livefeed.py" if the exe is missing) for development, or remove it entirely?

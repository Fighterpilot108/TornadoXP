# TornadoXP - ideas for after v1.0

Not planned for v1.0. Each entry: what, why, and what we already know.

## Non-discrete storm modes (user, 2026-12-05)

Today every storm is a discrete cell: the radar finder (stormfind.cpp) picks out cores, each becomes one storm with
one wall cloud and one tornado, and the weather sent to X-Plane is built around a single cell.

Make the plugin handle the other storm modes:
- QLCS / squall lines and bow echoes: a line of convection, with brief tornadoes at kinks and mesovortices along the
  leading edge rather than under one updraft.
- Embedded supercells and clusters: rotation inside a larger rain area.
- Tropical (landfalling hurricane) mini-supercells: small, shallow, fast cells in rain bands (27 and 29 September
  2024, Helene and after, around Martinsville VA).

What the scenarios already show:
- 11 June 2026 (Chicago): the evening line's tracked rain cores sat 20-30 km behind the warned circulation; matching
  needed radar.warn_far_km 30 "behind" to find them (11 -> 3 misses). A line-aware matcher would place the
  circulation on the leading edge instead.
- 29 September 2024 (Martinsville): small rotating cells with no SPC tornado risk; tests the no-outlook path.

Pieces it would touch (storm modes): the storm finder (line objects, not only cells), matching warnings to a point on a line,
the cloud/weather layout (a line instead of one cell), and the brain (QLCS tornado odds, life and strength differ:
mostly EF0-EF1 and short).

## Better storm cell visuals (user, 2026-12-05)

The back (rear) side of the storm cell looks blocky. Smooth it out so the cell reads as one cloud from every side,
not only from the front where the wall cloud and inflow are shaped. Look at how the cell is laid out from X-Plane
weather reports (preview.cpp / sender.cpp: the full 13-report cell and the lite cells) and at the art around it
(cloud puffs, shelf, anvil) on the rear flank.

## Smoother tornado tracks (user, 2026-12-05)

Tornado tracks turn too sharply. Real damage paths curve gently; ours bend at corners. Where the corners come from:
- each warning update (SVS) resets the storm's reference position and motion (TIME...MOT...LOC); the correction is
  blended out over feed.blend_s, but an update further off than the blend allows "snaps" (log: "moved it 8.5 km:
  snapped"), and a new heading starts at once;
- a latched radar storm sits on the warning's storm location, so its track follows those jumps;
- the track is stored as points (Storm::track) and drawn as straight segments on the map and in the replay page.
Ideas: blend heading changes over a minute or two instead of at once, replace snaps by a fast curved catch-up,
and draw/store the path as a smoothed curve (e.g. Catmull-Rom through the points).

## Fewer X-Plane weather rebuilds in scenarios (user, 2026-12-07) - performance

A scenario is fully known in advance (baked storm cells, warnings, damage paths; the headless runs 6 h in ~3 s), so
the plugin can plan X-Plane's weather instead of reacting. Today Enid (22-04Z, parked at KWDG) forces 39 rebuilds
(15-25 s freezes with real weather on), ~6.3 per hour: 20 "new storm near you", 9 "storms that waited", 8 "warning
moved a storm", 1 new storm further out, 1 start. Same in every brain mode (the dice only decide tornadoes).
Why not zero: a weather record is a fixed spot with no time, and a NEW cloud only forms at a rebuild (found
2026-12-02); moving an existing cloud by re-sending (90 s rule) blends without one.

Option A - look ahead and batch (works with known X-Plane behaviour):
- run the tracker ahead on the baked cells; every rebuild also sends each storm that will appear in the next
  lookahead window (15-20 min) where it will be, so no storm forces its own rebuild; rebuilds on a fixed timetable;
- warning latches are known in advance: glide the storm to the warning's storm location over the minutes before
  (a blended move) instead of a jump;
- clouds show up to one window before radar calls the storm severe (fine: 50 dBZ / 30k ft tops means a big cloud
  already existed);
- estimate: ~3-4 per hour (~18-24 for Enid instead of 39); measure 15 / 20 / 30 min windows headless first;
- left over: storms entering the 150 nm weather range because the aircraft flew toward them (a wider lookahead
  range covers most).

Option B - grow clouds from early seeds (needs a sim test first):
- send a weak small cell where a storm will form, then strengthen and move it by re-sends only;
- if X-Plane blends a weak existing cloud into a big one without a rebuild, freezes drop to about the start only;
- test (~10 min in the sim): one weak cell sent, made strong 2 min later, no rebuild - does it grow?

Suggested order: A first (headless window comparison), B's sim test alongside; B would sit on top of A.

## Quick start in scenarios (was "Get me to the action"; user, 2026-12-10)

BUILT 2026-12-11: the Scenarios tab's Quick start box (data: scenarios/<name>/quick_starts.json, also in
scenarios_full/<name>/; max_rain for "The Return of the EF5").

A one-click start for each scenario: spawn the aircraft at a chosen airport at a chosen time, close to a tornado,
so people can see one without hunting for it (playtest 2026-12-10: a player could not find the tornado at night).

Ideas:
- each scenario carries one or more "action points": airport ICAO + scenario time (UTC) + which tornado it is for;
  picked from the baked damage paths so the tornado is on the ground and in view a few minutes after spawn;
- prefer daylight times and an airport a few miles off the path (safe distance, good view, not in the core);
- a button in the scenario window (and the preview map) that jumps the scenario clock to that time and moves the
  aircraft to the airport (ramp or runway), then starts play;
- only sure in Historical brain mode (real tornadoes); in the dice modes, either switch to Historical for the jump
  or pick the storm with the best odds;
- watch the known spawn problems: tires blowing on spawn and storms lost after an aircraft swap/reload.

Decided (user, 2026-12-10): renamed "Quick start". On the Scenarios page the left "Start airport" box (airport list)
is removed and replaced by the quick start options; players who want a specific airport use Map pick on the right.

How it works (user, 2026-12-10): the scenario is still picked in the drop-down at the top of the Scenarios page;
the quick start list on the left shows only that scenario's quick starts (Enderlin: 1 and 2; Upper Midwest: 3).

Quick start list (user picks; name, scenario, time, airport):
1. "The Return of the EF5" - Enderlin, 21 Jun 2025 03:58Z, ND13 Sky Haven (46.627, -97.620; 2,860 ft asphalt
   runway 12/30). Enderlin #1 (EF5) touches down 04:02Z, 4 minutes after the start, and passes 3.1 NM from the
   airport. Night (22:58 CDT). Weather (user, 2026-12-11): every storm in this quick start gets maximum rain
   (precipitation 1.0 on all of its rainy reports, whatever its radar strength), hoping X-Plane's own lightning
   then strikes as often as in the Enderlin footage (several times a second).
2. "Spiritwood/Urbana EF3" - Enderlin, 21 Jun 2025 01:46Z, KJMS Jamestown Regional (46.930, -98.678; 6,490 ft asphalt).
   Spiritwood/Urbana (EF3) touches down 01:51Z, 5 minutes after the start, and is on the ground until 02:20Z, about
   8-9 NM east of the airport. Daylight (20:46 CDT, before sunset).
3. "Rochester EF2" - Upper Midwest, 17 Apr 2026 19:15Z, KRST Rochester International (43.908, -92.500; 9,030 ft
   concrete). Marion, MN (EF2) touches down 19:19Z, 4 minutes after the start, 2.3 NM from the airport and passes
   1.9 NM away (on the ground until 19:36Z). Then NW of Elgin (EF1) 19:33Z, 9 NM. Daylight (14:15 CDT).
4. "Ringle EF3" - Upper Midwest, 17 Apr 2026 21:52Z, KAUW Wausau Downtown (44.926, -89.626; 5,190 ft asphalt).
   Ringle, WI (EF3, 600 yd wide, 13.5 mi) is already on the ground at the start (touched down 21:46Z, 5.7 NM from
   the airport), about 6 NM away, until 22:03Z. Glandon (EF1) is near its end, about 15 NM away (lifts 21:55Z).
   Daylight (16:52 CDT).
5. "Vance AFB takes a Direct Hit" - Enid, 24 Apr 2026 01:08Z, KEND Vance AFB (36.340, -97.917; 9,220 ft asphalt). Enid (EF4,
   600 yd wide, 9.5 mi) touches down 01:11Z, 3 minutes after the start, 1.0 NM from the airport, and passes 0.6 NM
   away (on the ground until 01:48Z). Around sunset (20:08 CDT).
6. "Kouts Twins" - Chicago, 12 Jun 2026 00:44Z, IN90 Wietbrock, IN (41.260, -87.481; 2,800 ft turf; was 3C0 De Motte).
   Kouts (EF3, 450 yd wide, 22.5 mi) touches down 00:48Z, 4 minutes after the start, about 9 NM from the airport
   (on the ground until 01:24Z). Schneider-Hebron (EF0) is already down 00:36-00:58Z, 4 NM away; Cedar Lake (EF0)
   00:32-00:38Z, 5 NM. Daylight (19:44 CDT).
7. "The 2.6 Mile Wide Monster" - El Reno, 31 May 2013 23:00Z, KRQO El Reno Regional (35.473, -98.006; 5,610 ft concrete). El Reno
   (replayed EF5, 2.6 mi wide) touches down 23:03Z, 3 minutes after the start, about 4.5 NM west of the airport, and
   passes about 1.4 NM south of it (on the ground until 23:43Z). Two small EF0s touch down 23:12-23:14Z within 2 NM.
   Daylight (18:00 CDT).

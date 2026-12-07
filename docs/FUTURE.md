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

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

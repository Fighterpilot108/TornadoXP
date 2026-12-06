# Plan: the Radar Station window (end-user UI)

Design: the approved mockup https://claude.ai/artifact/LzgBLEXhi5UWNxVMKnKaCV (2026-12-05).
User go: 2026-12-05 ("add it to X-Plane").

## Rule clarification (2026-12-05)
3-D direct drawing (XPLMRegisterDrawCallback, Modern3D), Vulkan hooks and shader changes stay out (2026-11-30
rule). 2-D drawing inside our own window (XPLMCreateWindowEx draw function) is allowed: the SDK documents it
("the OpenGL context will be set properly for 2-D window drawing"); use XPLMSetGraphicsState, XPLMBindTexture2d and
XPLMGenerateTextureNumbers, no fog or lighting.

## How it draws
Software-rendered: the window chrome and the scope are drawn by our own code into two RGBA images (CPU), uploaded
as textures only when something changed, and drawn as two textured quads; text with XPLMDrawString. Minimal GL,
no GL state surprises, pixel-exact Win95 bevels. The scope has a cached base (radar + county lines, rebuilt when
the scan or the view changes) and an overlay (warnings, aircraft, range rings) composited at most every 0.5 s or
on change.

## Stages
1. Window + scope (this stage): modern window, self-decorated Win95 frame (drag by the title bar, close,
   pop out to an OS window / back), Radar tab: Feed buttons (Go Live, Play Scenario, Stop), layer toggles (radar,
   county lines, warnings, range rings), dark mode, scope (real reflectivity, county + state lines, warnings with
   observed+ flashing, selected warning magenta, aircraft, range rings), range 25/50/100/250 NM, drag to pan, mouse
   wheel zoom, Center on aircraft, legend, warning list (click = select), selected-warning panel, weather radio box
   (Enabled/Disabled, Replay / Skip / Stop), status bar. Menu item + command to open it. Frame-time check in sim.
2. (BUILT 2026-12-05) Settings tab (instant apply, saved to Output/preferences/TornadoXP.json), radio warnings OFF by default, per-sound volumes,
   first-start disclaimer, warning text window beside the radar, town names (Census places), radio Stop.
3. Polish - USER DECISIONS 2026-12-05: keep the X-Plane font; popped-out window already fine; VR left as built (untested, user has no VR); Debug window stays in the release. Only open item: sharper drawing at UI scale above 100% (optional).

## Data
- County and state lines: map/counties.bin built by tools/make_counties.py from US Census Bureau 2010
  cartographic boundaries (public domain; scenario_cache/basemap).
- Radar: the newest reflectivity frame of the running scenario / live folder (radarstorms.cpp RadarReflAt).
- Warnings: FeedWarnings() (active ones).

# TornadoXP

Version 1.0.3

Severe weather and tornadoes for X-Plane 12.

TornadoXP builds supercell thunderstorms from real radar data, places them in X-Plane's own weather, and spawns
tornadoes when tornado warnings are issued.

> **Not an official warning source.** TornadoXP is a flight simulator add-on. Warnings reach it through an unofficial
> third party and may be late, incomplete, or stop updating without notice. Never use TornadoXP to make safety
> decisions. For real severe weather, rely on NOAA Weather Radio, weather.gov, local TV and radio, and Wireless
> Emergency Alerts on your phone.

## Features

- **Live mode** - real radar and real tornado warnings around your aircraft, as they happen (100 or 250 NM).
- **Scenarios** - five recorded tornado days, replayed start to finish from archived radar and warnings:
  - 31 May 2013 - El Reno, Oklahoma (the widest tornado on record, replayed at EF5) - start KOKC
  - 20 June 2025 - Enderlin, North Dakota (EF5) - start KFAR
  - 17 April 2026 - Upper Midwest outbreak (SE Minnesota, W Wisconsin, NE Iowa) - start KRST
  - 23 April 2026 - Enid, Oklahoma (EF4) - start KWDG
  - 11 June 2026 - Chicago area outbreak - start KORD
- **Storms from radar** - severe radar cells become storm cells in X-Plane's volumetric clouds, with towers and anvils,
  limited to the SPC tornado outlook area of the day.
- **3-D tornadoes** - rope, cone and wedge funnels that touch down, grow, move with the storm and rope out, with a
  debris cloud and power flashes where they cross power lines.
- **Tornado brain** - decides which warnings produce a tornado, when, how strong and for how long, based on the SPC
  outlook and the warning's wording (radar indicated, observed, considerable, catastrophic, PDS, emergency).
  Scenarios always replay the real tornadoes along their NWS-surveyed damage paths, with their real strengths.
- **Radar Station** - a Win95-style radar window: reflectivity, county lines, town names, warning polygons (observed
  and stronger ones flash), range rings, pan and zoom, and the full text of each warning. In live mode the radar
  covers the whole US, and tornado warnings beyond your live range show as dashed outlines.
- **Spawn at airport** - right-click the radar map to find the closest airport and the closest paved airport, then
  spawn your aircraft there. Works in live mode and in scenarios.
- **Quick starts** - one click puts you at a chosen airport a few minutes before a famous tornado touches down
  (seven of them across the five days, such as "The Return of the EF5" and "The 2.6 Mile Wide Monster").
- **Scenario picker** - preview each recorded day on a radar loop with its warnings, the tornadoes actually
  reported and their surveyed damage paths (coloured by EF rating), or pick your own start time and right-click the
  map for a start airport.
- **Airports** - airports with a runway of 5,000 ft or more are marked on the radar and scenario maps.
- **Sounds** - tornado roar by distance, outdoor warning sirens in warned towns and at airports with a runway of
  5,000 ft or more across the US, and an optional computer-voice weather radio that reads warnings aloud.
- **Flight effects** - the tornado's winds act on your aircraft, from heavy turbulence to being thrown about.
- **Map layer** - storms and warnings on X-Plane's map.

## Requirements

- X-Plane 12.3 or newer (64-bit)
- Windows 10 or 11, 64-bit.
- An internet connection for live mode. Scenarios work offline.
- About 800 MB of disk space.

## Installing

1. Close X-Plane.
2. Unzip the download and copy the `TornadoXP` folder into `X-Plane 12/Resources/plugins/`.
   You should end up with `X-Plane 12/Resources/plugins/TornadoXP/win_x64/TornadoXP.xpl`.
3. Start X-Plane. The plugin shows up under **Plugins > TornadoXP**.

To uninstall, delete the `TornadoXP` folder. Your settings are kept in
`X-Plane 12/Output/preferences/TornadoXP.json`; delete that too for a clean removal.

## Getting started

For step-by-step instructions, see `USER_GUIDE.md`.

Open **Plugins > TornadoXP > Radar Station**. The first time, a disclaimer appears; read it and press
**Acknowledge**. Live mode stays locked until you do.

Then a welcome box asks a few first choices (tornado brain, tornado markers, weather radio, aircraft winds, dark
mode); press **Done**. They are all in Settings too.

### Live mode

1. Set X-Plane to the real date and time, with real weather on (**Go Live** stays greyed out until X-Plane's clock is
   right).
2. In the Radar Station's **Radar** tab, press **Go Live**.
3. The radar across the US appears within a few seconds; warnings within your live range and the detailed radar
   around you load in the background, with a progress bar at the bottom of the Radar Station. Storms appear as they
   are found; tornadoes follow tornado warnings.
4. Press **Stop** to end live mode.

### Scenarios

1. Open the **Scenarios** tab and pick a day from the list.
2. Pick a **quick start** on the left: a chosen airport and time a few minutes before a tornado. Or choose your own:
   use the time slider and play button to choose when to start (the preview shows the radar, the warnings in force
   and the tornadoes actually reported that day), and right-click the map to find the closest airport to a spot.
3. Check the **Start** box: airport, date and time.
4. Press **Play Scenario**. X-Plane loads the airport, date and time, and the day plays from there.

## Settings

Everything is in the Radar Station's **Settings** tab. Changes apply at once and are saved for next time.

- **Tornado brain (live mode)** - scenarios always replay the real tornadoes; this only affects live mode.
  - **Realistic** - tornado odds close to real life; most warnings produce no tornado.
  - **Boosted** - more and stronger tornadoes.
  - **Max** - every tornado warning produces a tornado.
- **Radio warnings** - off by default. Enable, range, volume.
- **Sounds** - master volume, sirens and tornado roar (each on/off with its own volume).
- **Live feed** - range, 100 or 250 NM.
- **Flight** - whether tornado winds affect your aircraft, and their strength.
- **Aircraft changes** - keep a scenario or live mode running when you load another aircraft or flight (default on).
- **Radar map** - mark each tornado on the ground on the Radar tab's map, with its rating (default off).
- **Window** - floating, popped out into its own window, or VR.
- **About** - shows the disclaimer again.

## Commands

These can be bound to keys or buttons in X-Plane's keyboard and joystick settings:

- `tornadoxp/radar_station` - show or hide the Radar Station
- `tornadoxp/go_live` - start live mode
- `tornadoxp/feed_stop` - stop live mode or a scenario
- `tornadoxp/focus_next`, `tornadoxp/focus_prev` - move the 3-D tornado view to the next or previous storm
- `tornadoxp/view_chaser`, `view_aircraft`, `view_close`, `view_storm` - camera views
- `tornadoxp/orbit_left`, `orbit_right`, `release_camera` - camera control

**Plugins > TornadoXP > Debug window** has extra tools for testing: test warnings, a wind test, power flashes,
brain cycling and more.

## Data sources

- Tornado warnings: Iowa Environmental Mesonet (IEM), Iowa State University. If IEM fails twice in a row (about 2 to 4 minutes), warnings come from a backup source, Esri's ArcGIS Living Atlas "NWS Watches and Warnings" layer, until IEM answers again (the Radar Station status bar says so; storm location and motion are then estimated).
- Radar: NOAA Multi-Radar/Multi-Sensor (MRMS), via the NOAA Open Data Dissemination program on AWS.
- Tornado outlooks: Storm Prediction Center outlooks, via IEM.
- Roads and power lines: X-Plane's own Global Scenery.
- Siren locations: partly OpenStreetMap ((c) OpenStreetMap contributors, ODbL 1.0).
- Counties and towns: US Census Bureau.
- Airports: X-Plane's own airport data.

Full credits, including third-party code, are in `CREDITS.txt`.

## Known limits

- Storms are discrete supercells. Squall lines, bow echoes and tropical rain bands are not modelled yet.
- X-Plane builds its clouds its own way, so the same storm can look different from one flight to the next.
- When storms first form near you, X-Plane may pause briefly while it rebuilds its weather.
- The live feed helper (`tools/tornadoxp_live.exe`) is not digitally signed, so Windows SmartScreen or your
  antivirus may ask about it the first time live mode starts. It only downloads public radar and warning data.

## License

Copyright (C) 2026 Fighterpilot108

TornadoXP is free and open source, released under the GNU General Public License version 3 (GPL v3). You may
use it, share it and change it. If you share it, or a changed version of it, you must share the source code under
the same license. See `LICENSE.txt` for the full text.

The code and data from others listed in `CREDITS.txt` keep their own licenses. For example, the siren locations
from OpenStreetMap stay under the Open Database License.

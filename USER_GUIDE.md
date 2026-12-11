# TornadoXP User Guide

Version 1.0.3

This guide shows you how to install TornadoXP, go live with real weather, play a recorded tornado day, and set
TornadoXP up the way you like.

> **Not an official warning source.** TornadoXP is a flight simulator add-on. Never use it to make safety decisions.
> For real severe weather, rely on NOAA Weather Radio, weather.gov, local TV and radio, and Wireless Emergency
> Alerts on your phone.

## Contents

1. [Installing](#1-installing)
2. [The Radar Station](#2-the-radar-station)
3. [Going live](#3-going-live)
4. [Playing a scenario](#4-playing-a-scenario)
5. [Settings](#5-settings)

---

## 1. Installing

You need:

- X-Plane 12.3 or newer
- Windows 10 or 11, 64-bit
- An internet connection for live mode (scenarios work offline)
- About 800 MB of free disk space

Steps:

1. Close X-Plane.
2. Unzip the download. Inside is a folder called `TornadoXP`.
3. Copy the `TornadoXP` folder into `X-Plane 12/Resources/plugins/`.
4. Check that this file exists: `X-Plane 12/Resources/plugins/TornadoXP/win_x64/TornadoXP.xpl`.
   If you see `TornadoXP/TornadoXP/...` instead, you copied one folder too deep: move the inner `TornadoXP`
   folder up one level.
5. Start X-Plane and load any flight. The **Plugins** menu now has a **TornadoXP** entry.

**Updating:** close X-Plane, delete the old `TornadoXP` folder, and copy in the new one. Your settings are kept.

**Uninstalling:** delete the `TornadoXP` folder. Your settings are saved in
`X-Plane 12/Output/preferences/TornadoXP.json`; delete that file too for a clean removal.

---

## 2. The Radar Station

Everything in TornadoXP is done from the Radar Station window. Open it from
**Plugins > TornadoXP > Radar Station**.

You can also bind the command `tornadoxp/radar_station` to a key or joystick button (X-Plane **Settings >
Keyboard** or **Joystick**) to show and hide it.

### The disclaimer

The first time you open the Radar Station, a disclaimer appears. Read it and press **Acknowledge**. Live mode stays
locked until you do. You only see it again if its text changes in a later version, or if you press **Show
disclaimer** in Settings.

### First choices

Right after the disclaimer, a **Welcome to TornadoXP** box asks a few things once: the **tornado brain** for live
mode (Realistic, Boosted or Max), whether to **mark tornadoes on the radar map**, whether the **weather radio** reads
the warnings near you aloud, whether **tornado winds can push and throw your aircraft**, and **dark mode**. Press
**Done** to save them. Every one of them is on the Settings tab as well, to change later.

### Tabs

The window has three tabs along the top:

- **Radar** - the live radar scope, the list of tornado warnings and the weather radio controls.
- **Scenarios** - pick and start a recorded tornado day.
- **Settings** - everything you can change (see [Settings](#5-settings)).

Drag the blue title bar to move the window. Close it with the **x** in the top right corner; TornadoXP keeps
running while the window is closed.

---

## 3. Going live

Live mode shows real radar and real tornado warnings around your aircraft, as they happen. Storms build in
X-Plane's clouds from the radar, and tornadoes come down when tornado warnings are issued.

### Before you start

1. **Set X-Plane to the real date and time.** In X-Plane's weather and time settings, use the real date and time
   (or set them to now by hand). Live mode follows X-Plane's clock, so warnings only line up with the radar and sky
   when X-Plane's time is right. While X-Plane's clock is more than 10 minutes off, **Go Live** is greyed out and
   the Feed box says so. Playing a scenario sets X-Plane to that day's date, so switch back to the real date and
   time before going live again. If live mode is already running when the clock goes off, the status bar says
   **Live feed paused**; it picks up again as soon as X-Plane is back on the real date and time.
2. **Turn on real weather** in X-Plane, so the sky around the storms matches the day.
3. **Fly where the weather is.** TornadoXP only looks at the area around your aircraft (250 NM by default). On a
   quiet day there may be nothing to see. The Storm Prediction Center's outlooks (spc.noaa.gov) show where severe
   storms are expected; start at an airport inside the risk area.

### Starting live mode

1. Open the Radar Station and go to the **Radar** tab.
2. Press **Go Live** (in the **Feed** box on the left).
3. Wait a minute or two. TornadoXP downloads the latest radar scans and warnings in the background. The radar
   across the US appears within a few seconds; storms then appear in X-Plane's sky as they are found. While it is
   loading, a progress bar at the bottom of the Radar Station shows what it is doing (warning texts, radar scans,
   finding storms), so you can see it is working.
4. When a tornado warning is issued, its polygon appears on the scope and in the warning list. Whether a tornado
   actually comes down, and how strong it is, depends on your **Tornado brain** setting.

### Reading the Radar tab

- **Scope** - radar reflectivity around your aircraft (the arrow in the middle), county lines, town names, range
  rings and tornado warning polygons.
  - Red polygons are tornado warnings.
  - Polygons flashing white and red are **TOR OBSERVED**: a tornado has been reported, or the warning says
    considerable or catastrophic damage, a particularly dangerous situation, or a tornado emergency.
  - The selected warning turns magenta.
  - Dashed red outlines are **OUT OF RANGE** tornado warnings: warnings in force anywhere else in the US, beyond
    your live range. They are shown for information only: they are not in the warning list, and they don't make
    storms, tornadoes, radio warnings or sirens.
  - Dark grey outlines are **CANCELLED** tornado warnings: warnings the weather office cancelled early. Each one
    stays on the scope until the time it would have ended, then disappears. Cancelled warnings are not in the
    warning list, and they don't make storms, tornadoes, radio warnings or sirens.
  - Radar shows across the whole US in live mode: in full detail within your live range, and in a little less
    detail beyond it, so you can drag the scope anywhere.
- **Range** - 25, 50, 100 or 250 NM from your aircraft to the edge of the scope. You can also use the mouse wheel
  over the scope. Drag the scope to look around; **Center on aircraft** brings it back.
- **Show on scope** - turn radar, county lines, warnings, cancelled warnings, town names and range rings on or off.
- **Spawn at airport** - move your aircraft to an airport picked on the map:
  1. Right-click anywhere on the scope. The box shows the closest airport to that spot and the closest airport with
     a paved runway, each with its runway surface and length. Both are marked on the scope.
  2. The closest one is selected; click the other to use it instead.
  3. Press **Spawn aircraft**. X-Plane starts a new flight with your aircraft on that airport's longest runway (or its
     longest paved runway, for the paved pick), engines running, at the current date and time.

  A running scenario carries on at the same moment. Live mode restarts around your new position, since it only
  covers the area around your aircraft.
- **Display** - **Dark Mode** switches the window to dark colours.
- **Tornado warnings** - every warning in force. Click one to select it.
- **Selected warning** - the counties, whether the tornado is radar indicated or observed, its motion, when it
  was issued and expires, and its distance from you. **Show warning text...** opens the full warning text in a
  window beside the Radar Station.
- **Weather radio** - if radio warnings are on (see [Settings](#5-settings)), a computer voice reads new warnings
  near you. **Replay** reads the last one again, **Skip** moves to the next one waiting, and **Stop** silences the
  current reading (new warnings are still read).
- **Status bar** - at the bottom. If the warnings source can't be reached, it says **WARNINGS SOURCE UNREACHABLE
  (retrying)** and the warning list says so too. After the second failed try (about 2 to 4 minutes), TornadoXP
  switches to a backup source (Esri's copy of the NWS alerts) and the status bar says **warnings via backup
  source**. Backup warnings show **(backup)** instead of a warning number, and their storm location and motion are
  estimated from the warning text. To go easy on the main source, TornadoXP tries it again after 5 minutes, then
  every 10 minutes, and switches back as soon as it answers. A warning already on the scope stays the same
  warning when the source switches back: it is not announced again, and it changes from **(backup)** to its real
  number.

### Stopping

Press **Stop** in the **Feed** box. Storms and tornadoes are removed, and X-Plane's weather returns to normal over
the next minute or two.

---

## 4. Playing a scenario

Scenarios are real tornado days, recorded from archived radar and warnings, that play start to finish. They work
offline and don't need X-Plane set to any particular date: TornadoXP sets the date and time for you.

TornadoXP comes with five days:

- **31 May 2013** - El Reno, Oklahoma: the widest tornado on record, 2.6 miles. Officially rated EF3, it is replayed
  at EF5 (mobile radar measured EF5 winds). Its radar is the older NEXRAD reflectivity mosaic, every 5 minutes.
- **20 June 2025** - Enderlin, North Dakota (EF5)
- **17 April 2026** - Upper Midwest outbreak (SE Minnesota, W Wisconsin, NE Iowa)
- **23 April 2026** - Enid, Oklahoma (EF4)
- **11 June 2026** - Chicago area outbreak

### Steps

1. **Load the aircraft you want to fly.** The scenario uses your current aircraft and livery.
2. Open the Radar Station and go to the **Scenarios** tab.
3. **Pick a day** from the drop-down list in the **Scenario** box. A short description and the number of warnings
   and reported tornadoes appear under it.
4. **The quickest way: pick a quick start** in the **Quick start** box on the left. Each one starts you at a chosen
   airport and time a few minutes before a tornado, close enough to see it (for example "The return of the EF5" at
   Sky Haven, ND13, for the Enderlin EF5). The map jumps to that time and zooms in around the airport, and the
   **Start** box shows the quick start. Then go to step 8. To choose your own time and airport instead, use steps 5
   and 6 (moving the time or picking an airport on the map replaces the quick start).
5. **Pick a start time.** The map in the middle is a preview of the day:
   - Use **< Play loop >** and the time slider under the map to move through the day. The radar, the warnings in
     force and the tornadoes that were actually reported (triangles) update as you go.
   - The surveyed damage path of each tornado is drawn on the map, coloured by its EF rating (see the legend).
   - Airports with a runway of 5,000 ft or more are marked on the map.
   - The date and time you will start at are shown under the map.
6. **Pick a start airport** by right-clicking anywhere on the map (the same as on the Radar tab). The **Map pick**
   box shows the closest airport to that spot and the closest airport with a paved runway, with each one's runway
   surface, length and distance. The closest one is selected; click the other to use it instead. The start airport
   has a white ring on the map. If you pick none, the scenario starts at its own airport (shown in the **Start** box).
7. **Zoom the map** if you need a closer look: the zoom buttons in the **Map** box (Full, 100, 50, 25 NM) or the
   mouse wheel over the map. Drag the map with the left mouse button to move around while zoomed in. The **Radar**
   button in the same box turns the radar on the map off and on, so the damage paths and reports are easier to see.
8. Check the **Start** box: it shows the airport, runway, date and time (and the quick start, if you picked one).
9. Press **Play Scenario**.

X-Plane loads a new flight: your aircraft on the airport's longest runway (or its longest paved runway, if you
picked the paved airport), engines running, real weather, at the chosen date and time. Once the flight has loaded,
the scenario starts and the Radar Station switches to the **Radar** tab. From there it works just like live mode.

To end a scenario, press **Stop** in the Radar tab's **Feed** box.

---

## 5. Settings

Open the **Settings** tab in the Radar Station. There is no OK or Apply button: every change takes effect right
away and is saved for next time.

### Tornado brain (live mode)

Decides which tornado warnings produce a tornado in live mode, when, how strong, and for how long. Scenarios do not
use this setting: they always replay the real tornadoes. Each one touches down, follows its NWS-surveyed damage path
with its real rating, and lifts at the times the survey gives.

- **Realistic** (default) - follows real tornado statistics. Most tornado warnings do not produce a tornado, and
  most tornadoes are weak. The chance is higher on days with a higher Storm Prediction Center tornado risk, and
  warnings that say a tornado has been observed always produce one.
- **Boosted** - a higher chance of a tornado for each warning, and stronger tornadoes more often.
- **Max** - every tornado warning produces a tornado.

### Window

Where the Radar Station is shown:

- **Floating in X-Plane** (default) - a window inside X-Plane's screen.
- **Popped out (own window)** - a separate Windows window you can move to another monitor.
- **VR** - inside the headset, when X-Plane is in VR.

### About

The version, the data sources, and **Show disclaimer** to read the disclaimer again.

### Radio warnings

A computer voice reads new tornado warnings aloud, after the alert tones. It is **off by default**.

- **Enable radio warnings** - turns the weather radio on or off.
- **Read warnings within** - only warnings within 25, 50, 100 (default) or 250 NM of your aircraft are read.
  **All** reads every warning.
- **Radio volume** - the voice and tones.

### Sounds

- **Master volume** - all TornadoXP sounds.
- **Outdoor warning sirens** - sirens sound in towns inside a tornado warning, heard when you are near them. Every
  US airport with a runway of 5,000 ft or more has a siren too (on its control tower, or beside its runway).
  **Siren volume** sets how loud.
- **Tornado roar** - the roar of a tornado, louder the closer you get. **Roar volume** sets how loud.

### Live feed

- **Radar range** - how far around your aircraft live mode looks for storms and warnings: **100 NM** or
  **250 NM** (default). A change takes effect the next time you press **Go Live**.

### Flight

- **Tornado winds affect the aircraft** (default on) - the tornado's winds push, lift and roll your aircraft when
  you get close: from heavy turbulence at the edge to being thrown about in the core.
- **Wind strength** - from 0 to 300% (default 300%). Lower it if the winds are too violent for you.

### Aircraft changes

- **Keep the scenario or live mode running** (default on) - loading another aircraft, or starting a new flight,
  does not stop a scenario or live mode. The storms are sent to X-Plane again, which can pause the sim for a few
  seconds. A scenario keeps running as long as X-Plane's date and time stay inside the scenario's time span (the
  range of the time slider on the Scenarios tab). If they move outside it, or the scenario plays past its last radar
  scan, the scenario stops and the status bar says why. Turn this off to have a new aircraft or flight stop the
  scenario or live mode instead.

### Radar map

- **Mark tornadoes on the radar map** (default off) - puts a red triangle, pointing down, on the Radar tab's map
  at each tornado on the ground, with its current rating next to it (for example EF2). The mark follows the
  tornado and goes away when it lifts. The map's legend shows the mark while this is on.

---

## Getting help

- Check `X-Plane 12/Log.txt` for lines starting with `TornadoXP`; they say what the plugin is doing.
- See `README.md` for an overview, `CREDITS.txt` for data sources and credits, and `LICENSE.txt` for the license.

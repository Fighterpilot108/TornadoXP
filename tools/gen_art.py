"""Generate TornadoXP's art files.

Writes into the given folder (default: ../art):
  puff.png         4x4 atlas of soft cloud puffs (procedural value-noise)
  tornado.pss      X-Plane 12 particle system: funnel puffs, dust, debris chunks
  funnel_ring.obj  a ring of funnel emitters; ring radius comes from an instance dataref
  debris_ring.obj  a ring of ground-level debris emitters

Pure standard library so it runs anywhere Python 3 does.
"""
import math
import os
import random
import struct
import sys
import zlib

RING_EMITTERS = 8
DREF_RADIUS = "tornadoxp/ring/radius"
# Slot order for the emitters' DATAREFS list (slot 0 is the conventional empty entry).
SLOTS = ["", "tornadoxp/ring/emit", "tornadoxp/ring/speed", "tornadoxp/ring/jitter",
         "tornadoxp/ring/vjitter", "tornadoxp/ring/size", "tornadoxp/ring/alpha", "tornadoxp/ring/life",
         "tornadoxp/ring/clean", "tornadoxp/ring/dirt", "tornadoxp/ring/scud"]
S_EMIT, S_SPEED, S_JIT, S_VJIT, S_SIZE, S_ALPHA, S_LIFE, S_CLEAN, S_DIRT, S_SCUD = range(1, 11)

# Numbers the plugin reads live from tornado.cfg (any key left out falls back to the plugin's default).
TUNING = {
    "cloud_base": 700,          # m above ground: storm base (storm_cell.txt) and funnel height. Was 950;
                                # lowered 2026-12-01 so the funnel's top hides in real X-Plane cloud
    "spin_factor": 0.5,         # rotation = EF wind * factor / mid radius
    # funnel
    "funnel.rings": 64,         # stacked emitter rings (more = finer; puffs per ring shrink to match)
    "funnel.coverage": 24.0,    # how many puff-areas cover the funnel wall (was 8, but the rate was 8x
                                # too high: now emitted per ring, so 24 = 3/8 of the old puff count)
    "funnel.puff_r": 0.75,      # puff size relative to local radius ...
    "funnel.puff_dy": 0.9,      # ... or to ring spacing, whichever is larger
    "funnel.min_size": 6,
    "funnel.max_size": 350,
    "funnel.wall": 0.95,        # emitters sit at this fraction of the radius
    "funnel.jitter": 0.06,      # random spread around each emitter, fraction of radius
    "funnel.dirt_top": 0.3,     # dusty colour fades out by this fraction of the height
    "funnel.life_per_omega": 0.6,  # radians of turn per puff life (funnel_ring.obj aims puffs by half of it)
    "funnel.life_min": 1.0,
    # close range: the funnel card is swapped for the particle funnel. Distances from the funnel's axis,
    # like the preview panel's "km out"; the card is hidden inside <shape>.lod_near
    "rope.lod_near": 200, "cone.lod_near": 400, "wedge.lod_near": 700,
    "lod.fade": 300,            # particle funnel fades in over this much beyond lod_near
    "lod.slack": 100,           # card comes back only this far beyond lod_near (so it can't flicker)
    "lod.alpha": 1.0,
    "lod.hide_card": 0,         # 0: the card stays behind the particle funnel (blocks lights behind it)
    "funnel.life_max": 5.0,
    "funnel.particle_bottom": 0.12,  # full particle fuzz below this height (fraction)
    "funnel.particle_top": 0.88,     # ... and ramping up above this one (mesh now reaches the base)
    "funnel.particle_mid": 0.12,     # faint sheath in between, where the mesh is crisp
    # mesh funnel (smooth condensation tube)
    "mesh.enabled": 1,
    "mesh.bands": 24,
    "mesh.top": 0.97,           # mesh runs up into the cloud base (opaque; ends cut inside the cloud)
    "mesh.segments": 40,
    "mesh.radius": 0.9,         # mesh radius as fraction of the profile radius
    "mesh.u_repeat": 2,
    "mesh.overlap": 0.12,       # bands overlap; opaque, so the joins hide each other
    "mesh.spin_stagger": 0,     # degrees of extra turn per band (0 = streaks line up across seams)
    "mesh.pitch_sign": 1,       # flip to -1 if bands bend the wrong way
    "mesh.roll_sign": 1,
    # wall cloud (lowered disc of dark puffs under the cloud base)
    "wall.min_radius": 900,
    "wall.radius_mul": 2.2,
    "wall.lower": 120,          # how far the centre hangs below the base (m)
    "wall.gap": 140,            # keeps the puffs' tops under the X-Plane cloud base
    "wall.depth": 50,
    "wall.coverage": 3.0,
    "wall.puff": 200,
    "wall.alpha": 0.7,
    "wall.edge_fade": 0.85,     # outer rings fade by this much (0 = hard edge)
    "wall.rings": 7,
    # wall cloud built from particles (2026-12-01): rings of emitters shaped like the volumetric look-dev.
    # When on, the mesh / impostor wall clouds below are not used; the X-Plane deck stays over it.
    "wallp.enabled": 1,
    "wallp.radius": 1000,      # rim radius (m)
    "wallp.lower": 320,        # underside centre hangs this far below the storm base (m): 380 m above ground
    "wallp.rim_up": 110,       # underside rises this much toward the rim (m)
    "wallp.top": -130,         # top rings sit this far relative to the storm base (m): their puffs' tops reach
                               # about the base. Particles draw OVER X-Plane's clouds, so nothing may stick up.
    "wallp.step": 75,          # vertical spacing of the side rings (m)
    "wallp.puff": 280,         # body puff size (m)
    "wallp.coverage": 5.0,     # puff density of the body
    "wallp.alpha": 1.0,
    "wallp.life": 15,          # s; puffs fade in/out, so the body keeps churning
    "wallp.rpm": 0.3,          # turns per minute (puffs move at the matching orbital speed; wall_ring.obj
                               # aims them inward by half the arc they cover, so they fly a chord of the ring)
    "wallp.interior": 1,       # second, inner ring at each height: thickness, no sky through the middle
    "wallp.scud": 1,           # scud on/off
    "wallp.scud_puff": 120,
    "wallp.scud_coverage": 1.0,
    "wallp.scud_alpha": 0.5,
    "wallp.scud_life": 20,
    "wallp.funnel_trim": 0,    # 0: funnel runs up into the X-Plane cloud base (hidden there); 1: cut inside
    "wallp.funnel_into": 150,  # ... the wall cloud, this far above its underside
    "wallmesh.enabled": 1,     # wall cloud = the baked, spinning wallcloud.obj (tools/look wall); turns off the two below
    "wallmesh.offset": 450,    # its centre sits this far from the funnel top, away from the lean (m)
    "wallmesh.rpm": 0.5,       # turns per minute, counter-clockwise
    "wallmesh.y": 0,           # raise (+) / lower (-) the whole wall cloud (m)
    "wallmesh.deck_nm": 2.5,   # X-Plane cloud deck (unlowered report) over the wall cloud; buries its top
    "wallmesh.deck_lower": 150,
    "wallimp.enabled": 1,      # wall cloud = the baked volumetric flipbook card (wallimp.*), when present
    "wallimp.push": 40,        # card sits this far in front of the funnel, toward the camera (m)
    "wallscud.enabled": 1,     # moving scud skirts (wallscud.obj)
    "wallscud.frame_s": 2.0,   # seconds per scud flipbook frame (16 frames loop)
    "wallscud.speed0": 1.4,    # outer / middle / inner skirt turn rate, times the wall cloud's
    "wallscud.speed1": 0.7,
    "wallscud.speed2": 1.9,
    "wallscud.bob": 15,        # skirts drift up and down this much (m)
    "wall.xp": 1,              # wall cloud = a lowered X-Plane cloud report over the tornado
    "wall.particles": 0,       # also draw the particle wall-cloud puffs (objects always draw over them)
    "wall.xp_lower": 300,      # metres the wall cloud hangs below the storm base
    "wall.xp_nm": 1.5,         # its radius
    "imp.overlap": 0.5,        # funnel strip segments overlap this fraction of a segment, up and down
    "wall.life": 25,
    "wall.speed": 4,
    "wall.spin": 0.08,          # fraction of the funnel's rotation rate
    # debris skirt
    "debris.radius_mul": 1.1,   # ring radius = funnel base radius * this + 10 m (hugs the base)
    "debris.size_per_rb": 0.22, # dust puffs at least this fraction of the base radius (wedge: ~90 m)
    "debris.coverage": 18.0,    # dust puffs alive = coverage x (ring / puff size) x 3 x EF factor (~450-1800)
    "debris.rate0": 60,
    "debris.rate_per_ef": 60,
    "debris.speed_mul": 0.35,   # of the EF wind speed
    "debris.jitter_mul": 0.2,
    "debris.size_mul": 1.1,
    "debris.alpha": 0.6,
    "debris.lift": 0.0,         # emitters sit this many puff-sizes above the ground (0: skirt sits on it)
    "imp.sink": 40,             # funnel card sunk this far: its faded bottom goes under the terrain
    "rope.lod_hide_card": 1,
    "imp.smooth": 3,            # smoothing passes on the card's bend (softens the joints between segments)
    "rope.imp_segments": 64,
    "ropecone1.imp_segments": 64, "ropecone2.imp_segments": 48, "ropecone3.imp_segments": 40,
    # shape transitions (rope -> cone): card steps through baked stages, each swap hidden by the particle funnel
    # life cycle (birth: funnel lowers as a rope; death: shrink to rope, rope out, lift off)
    "life.descent_s": 40,       # birth: seconds for the funnel to lower from the base to the ground
    "life.dust_start": 0.55,    # dust whirl starts when the tip is this far down (fraction of the base height)
    "life.tip_len": 70,         # length of the tapering particle tip below the card's edge (m)
    "life.tip_up": 35,          # ... and how far it reaches up over the edge (m)
    "life.ropeout_s": 40,       # death: seconds of stretching / tilting / writhing
    "life.ropeout_lean": 2.2,   # lean, sway and twist grow to these multiples during rope-out (particles
    "life.ropeout_sway": 2.5,   # alone draw it now, so it can bend far more than the card could)
    "life.ropeout_twist": 1.5,
    "life.handoff_s": 6,        # seconds for the particles to take over from / hand over to the card
    "life.gaps": 0.5,           # how far rope-out breaks the funnel into sections (0 none .. 1 nearly gone)
    "life.wisp": 0.6,           # share of soft wisp puffs in the life-cycle funnel
    "life.strand_start": 0.7,   # the funnel splits into strands above this fraction of its height ...
    "life.strands": 3,          # ... into this many ...
    "life.strand_spread": 1.2,  # ... spreading this far apart (x the funnel radius) at the cloud base ...
    "life.strand_r": 0.35,      # ... each thinning to this fraction of the radius ...
    "life.strand_twist_m": 140, # ... and twisting round each other once every 2*pi x this many metres
    "imp.max_slope": 1.0,       # card: max sideways step per segment height (1 = 45 deg); keeps it joined
    "rope.imp_overlap": 1.2,    # rope card segments overlap more, so they can tilt further (others 0.5)
    "ropecone1.imp_overlap": 1.0,
    "life.lift_s": 25,          # death: seconds for the funnel to lift into the base
    "morph.seconds": 60,        # length of a transition
    "morph.veil": 1.0,          # how thick the particle funnel gets around a card swap
    "morph.veil_s": 6.0,        # it starts thickening this many seconds before the swap ...
    "morph.veil_full_s": 1.5,   # ... and is full within this many seconds of it    # rope card: twice the bending segments (its joints showed); others 32, max 64    # rope: particle funnel only up close (too thin to need the card behind)
    "debris.life": 8.0,
    "debris.life_per_ef": 0.8,
    # storm sky via X-Plane weather
    # anvil (our particles - X-Plane's weather can't draw one)
    "anvil.enabled": 0,
    "anvil.bearing": 46,        # downshear direction, degrees true (storm heads north-east)
    "anvil.length": 35000,      # m downshear
    "anvil.step": 5000,         # emitter grid spacing (m)
    "anvil.width0": 5000,       # half-width at the tower (m) ...
    "anvil.spread": 0.35,       # ... growing by this much per metre downshear
    "anvil.base": 10000,        # m above ground
    "anvil.thickness": 1800,
    "anvil.dome": 1500,         # extra height over the updraft (overshooting top)
    "anvil.puff": 3000,         # particle size (m)
    "anvil.coverage": 2.0,
    "anvil.alpha": 0.75,
    "anvil.life": 90,
    "anvil.speed": 3,
    # Storm camera (whole cumulonimbus)
    # rain shafts (our own objects; X-Plane only draws rain near the camera)
    "rain.on": 0,                 # live; OFF: abandoned 2026-11-25 (thin panels read as glassy rectangles)
    "rain.alpha": 0.16,           # opacity of one plane at the curtain's middle (8 planes overlap)
    "rain.size": 1.0,             # scales every shaft's radius (re-run gen_art)
    "rain.into_cloud": 500,       # m the curtain reaches up inside the cloud base
    "view.storm_az": 200,       # camera sits on this bearing from the tornado (deg)
    "view.storm_dist": 60000,   # m (whole supercell in frame with X-Plane's ~92Ã‚Â° lens)
    "view.storm_agl": 300,      # m above ground
    "view.storm_look_up": 7000, # aim this far above the funnel's middle (m)
    "wx.cloud_type": 3,         # 3 = cumulonimbus
    "wx.coverage": 1.0,
    "wx.base_offset": 40,       # m above our wall cloud's top
    "wx.tops": 12000,
    "wx.visibility": 40000,     # m; long enough to see the whole storm from the Storm camera
    "wx.precip": 0.0,
    "wx.radius_nm": 6,
    # moving storm: re-send no faster than X-Plane blends a change in (~90 s), led ~90 s of travel ahead
    # (2026-12-02 live test; at 60 kt, 39 s re-sends left the drawn cloud trailing the tornado)
    "wx.move_min_s": 90,
    "wx.move_resend_m": 300,  # just "has moved": the 90 s timer sets the pace at any speed
    "wx.move_lead_s": 90,
    # multi-tornado detail by camera distance (tornado.cpp): full = particle funnel up close, dust, wall cloud,
    # card; card = card + wall cloud; beyond card_km nothing (map only). 10% hysteresis, hold_s minimum per tier.
    "tier.full_km": 15, "tier.full_n": 3,
    "tier.card_km": 100, "tier.card_n": 8,
    "tier.hold_s": 3,
    "tier.card_debris": 0,      # 1 = dust skirt in the card tier too
    "tier.card_keep_s": 30,     # unused shared card objects are unloaded after this
    "tier.particle_budget": 1,  # 0 = off: every tornado emits its full amount
    "tier.particle_fill": 0.9,  # the budget fills each particle type to this fraction of its MAX_PARTICLES
    "imp.lod_m": 150000,        # card objects draw out to this distance (m)
    # historical radar scenarios (docs/PLAN_radar_scenario.md, Phase 3c). Storm finder rules: radar.<key> overrides
    # stormfind.h FinderParams (e.g. radar.severeDbz); the defaults there were tuned on 17 April 2026.
    "wx.max_reports": 90,       # weather reports in one send (3 full + 3 lite + minis for the rest)
    "wx.lite_storms": 3,        # radar mode: after the full ones, this many lite cells; the rest a 1-report mini
    "wx.regen": 1,              # preview (Debug) only: X-Plane's regenerate after an immediate send; scenario / live never
    "wx.mid_immediate": 0,      # scenario / live: 0 = "apply at once" only for a session's first send (no mid-flight freezes)
    "wx.base_s": 600,           # reuse each storm's X-Plane weather read for this long (each read = a weather-file re-read)
    "perf.step_ms": 50,         # log any plugin step (or Radar Station frame) slower than this ("Perf: ...")
    "perf.gap_s": 0.5,          # log any gap between frames longer than this (X-Plane stalled)
    "wx.check": 0,              # 1 = log X-Plane's weather after each send (diagnostic; costs a weather read)
    "wx.regen_min_s": 900,      # radar mode: at most one weather regenerate per 15 min for new storms...
    "wx.regen_near_km": 75,     # ...but a new storm this close may have one...
    "wx.regen_near_min_s": 180, # ...3 min after the last
    "radar.warn_km": 20,        # a warning latches the radar storm within this of its own storm location (or in its polygon);
                                # a latched storm sits at the warning's storm location until the warning ends and the tornado lifts
    "radar.warn_far_km": 30,    # ...or within this if it lies behind the warning's storm location along its motion
    "radar.warn_far_dir": -1,   # (the rain core trails the circulation; -1 behind, 1 ahead, 0 either side)
    "wx.latch_regen_km": 15,    # a warning latching a storm near you rebuilds the weather (freeze) only if it moves it more than this
    "warn.radar_wait_s": 240,   # radar mode: warnings wait (seconds) for the radar start-up catch-up before matching
    "radar.relatch_km": 8,     # a storm latched to one warning is taken by another only within this (same circulation)
    "radar.tor_rot": 8,         # unwarned storms: rotation (0.001/s) that puts the wall cloud at the radar's rotation
    "radar.tor_max_km": 10,     # ...if it is within this of the storm centre
    "radar.anchor_s": 30,       # how fast that anchor follows (s)
    "radar.precip_ref_dbz": 60, # radar storms' rain follows reflectivity: x precip_ref_mul at this dBZ, ~10x per 16 dBZ
    "radar.precip_ref_mul": 2.5,
    "radar.precip_min_mul": 0.2, "radar.precip_max_mul": 3.0,
    "wallp.fade_s": 15,         # a wall cloud forms only for a tornado-warned storm; it thins out over this once the
                                # tornado has lifted and no warning is active (plus the puffs' own life)
    "radar.lost_grace_s": 120,  # a storm radar lost (nothing on the ground) goes after this
    # live mode (Phase 4, tools/livefeed.py): live.<finder key> overrides radar.<key> while live
    "live.range_nm": 250,       # the live feed helper's radar box around the aircraft
    "live.clock_tol_s": 600,    # warn when X-Plane's clock is this far from real time
    "live.stale_s": 180,        # the live feed helper not heard from for this long: shown as stopped
    "radar.severeDbz": 50,      # spawn rule (user 2026-12-03): core >= 50 dBZ and tops >= 30,000 ft (severeTopKm 9.144)...
    "radar.strongDbz": 50,      # ...with no 60 dBZ / hail / rotation needed (60 here brings that back)
    "radar.catchup_scans": 15,  # on start / a time jump: storms rebuilt from this many earlier scans
    # tornado brain / outlook gate (docs/PLAN_brain.md): radar storms spawn only in the SPC tornado area of at least
    # gate_min_prob or within gate_buffer_km of it; no outlook -> only warned storms; a warning always spawns its storm
    "brain.gate": 1,
    "brain.gate_min_prob": 0.02,
    "brain.gate_buffer_km": 10,
    "brain.mode": 0,            # 0 realistic, 1 boosted, 2 max = every warning (chances and EF mix in src/brain.cpp; brain.real_05 / brain.boost_05 etc. override)
    "brain.seed": 0,            # dice: a replay repeats; change it for another outcome
    "brain.delay_max_min": 8,   # radar-indicated warnings: touchdown 0..this many minutes after issue (observed: at once)
    "brain.ef_shift": 0.35,     # realistic: how much the tornado % and CIG push peak EF up
    # tornado life = path length / storm speed, at least (user 2026-12-04, by peak EF) ... at most life_max_min
    "brain.life_min_ef0": 5, "brain.life_min_ef1": 5, "brain.life_min_ef2": 10, "brain.life_min_ef3": 10,
    "brain.life_min_ef4": 20, "brain.life_min_ef5": 20, "brain.life_max_min": 90,
    "brain.ramp_frac": 0.33,    # life curve: rope at touchdown -> peak EF by this fraction of its life ...
    "brain.weaken_frac": 0.75,  # ... holds, then weakens back to a rope from here to the end (rope-out)
    "brain.cycle_max": 3,       # cyclic storms: re-rolls after a lift while still warned
    "brain.cycle_min_min": 10, "brain.cycle_max_min": 25,  # wait before each re-roll (minutes)
    "brain.cycle_mul": 0.6,     # odds x this per cycle
    # weather radio (src/radio_play.cpp): tornado warnings near the aircraft read aloud. Each warning heard for the
    # first time gets the alert header + end of message, an upgrade of its wording is read without; plain updates no.
    "radio.enabled": 1,
    "radio.range_nm": 100,      # warnings whose polygon is within this of the aircraft (Feed window: 25..250 nm / all)
    "radio.header": 1,          # alert header (sound-alike bursts + two-tone; never a real SAME message, no 1050 Hz)
    "radio.eom": 1,             # end-of-message bursts after a reading with a header
    "radio.interrupt": 0,       # 1: a tornado emergency / catastrophic warning cuts into a reading (real stations: no)
    "radio.volume": 1.0,        # 0..1
    "radio.bus": 8,             # X-Plane audio bus: 8 UI (always heard), 7 interior, 0 COM1
    "radio.voice_pct": 35, "radio.static_pct": 100, "radio.rate": 1, "radio.tone_s": 8,
    "radio.queue_max": 8,       # warnings waiting at most; the least dangerous oldest drop out
    # flight effects (src/flight.cpp): the winds of tornadoes on the ground act on the aircraft as force through the
    # SDK's plugin force datarefs; realistic by default (user 2026-12-05: a light aircraft can be tossed, an airliner
    # flown low through a strong tornado is lost)
    "flight.enabled": 1,
    "flight.strength": 1.0,     # x the wind (0.5 = half the wind speed)
    "flight.force_mul": 3.0,    # x the forces and moments on the aircraft (user 2026-12-05: x3), before the limits
    "flight.pull_g": 0.5,       # pull toward the funnel's centre, g at the core edge (0 = off); not x force_mul
    "flight.launch": 1,         # aircraft on the ground under a big tornado's core is thrown up (not realistic, wanted)
    "flight.launch_ef": 4,      # ... by tornadoes of this EF (funnel EF) or more
    "flight.launch_ft": 1000,   # ... so the climb peaks this high above where it started
    "flight.launch_g": 4,       # ... upward push limit, g (gravity included)
    "flight.launch_r": 1.0,     # ... inside this x the wind core radius
    "flight.launch_start_ft": 100,  # ... only if below this height above ground
    "flight.launch_max_s": 20,  # ... push gives up after this long
    "flight.ef_shift": 1,    # winds of this many EF steps higher than the funnel (user: EF0 blows like an EF1 ...)
    "flight.updraft": 0.8,      # updraft at the core edge, x the peak wind (half of it at the ground: lofts aircraft)
    "flight.size_mul": 1.5,     # wind core, reach and core minimum x this (user: 50% larger than the funnel)
    "flight.core_min_m": 30,    # wind core radius at least this (else the funnel's base radius)
    "flight.max_g": 15,         # force limit (g on the aircraft) - keeps the flight model stable
    "flight.max_mom": 3,        # moment limit (x weight x span)
    "flight.span_m": 0,         # 0: wingspan estimated from the aircraft's mass
    # tornado roar (src/roar.cpp; sounds/roar_{0,3,6}km.wav)
    "sound.enabled": 1,
    "sound.volume": 4.0,        # x everything (above 1 amplifies; user 2026-12-05: x4)
    "sound.range_m": 6000,      # roar starts this far from the tornado (user 2026-12-05) ...
    "sound.fade_m": 1000,       # ... fading in over this much ...
    "sound.full_m": 400,        # ... then ~1/distance up to full at this distance
    "sound.rolloff": 1.0,       # 1 = 1/distance (6 dB per halving); lower = flatter
    "sound.ef_min": 0.45,       # loudness at EF0 (EF5 = 1)
    "sound.height_m": 150,      # the sound comes from this high on the funnel
    "sound.max": 2,             # nearest tornadoes that roar at once (3 sound channels each)
    "sound.bus": 5,             # X-Plane audio bus: 5 exterior environment (muffled in the cockpit by X-Plane)
    # outdoor warning sirens (src/sirens.cpp; sirens/sirens_us.txt, sounds/siren.wav)
    "siren.enabled": 1,
    "siren.volume": 3.0,        # x everything (above 1 amplifies)
    "siren.range_mi": 3,        # heard within this many miles of the camera (user 2026-12-05) ...
    "siren.fade_m": 800,        # ... fading out over the last this much of it ...
    "siren.full_m": 150,        # ... ~1/distance from full at this distance
    "siren.rolloff": 1.0,
    "siren.load_mi": 20,        # working set: sirens within this many miles of the camera
    "siren.scan_s": 2,          # working set / warning check every this many s
    "siren.stagger_s": 8,       # each siren starts 0..this s after its warning (towns don't sound in lockstep)
    "siren.repeat_s": 240,      # one cycle, then repeat every this many s while warned ...
    "siren.repeat_jitter_s": 40,  # ... + 0..this
    "siren.max": 6,             # nearest sirens heard at once
    "siren.height_m": 15,       # on a pole
    "siren.preview_nm": 3,      # Debug window "Siren preview": sirens within this many nm of the camera sound
    "siren.bus": 5,             # X-Plane audio bus: 5 exterior environment (muffled in the cockpit by X-Plane)
    # Debug "Test warning" (feed.cpp FeedAddTestWarning): warning polygon centred on the aircraft
    "test.warn_prob": 0.05,     # SPC tornado probability the brain uses for its strength (user: 5%)
    "test.warn_storm_km": 6,    # observed tornado this far upwind, coming at the aircraft
    "test.warn_from": 240,      # storm moving from (deg)
    "test.warn_kt": 30,         # storm speed
    "test.warn_min": 45,        # warning length (min)
    "test.warn_len_km": 24,     # polygon length along the motion, centred on the aircraft
    "test.warn_wid_km": 14,     # polygon width (a bit narrower behind, wider ahead)
    "test.dist_m": 2000,     # Wind test (Feed window / menu): the preview tornado this far ahead of the nose ...
    "test.speed_kt": 30,        # ... coming straight at the aircraft at this speed
    # power flashes (test: Flash button / command tornadoxp/flash): a burst of 2-5 blue-white pulses at the tornado's base
    "flash.enabled": 1,
    "flash.pulses_min": 2, "flash.pulses_max": 5,
    "flash.pulse_min_s": 0.06, "flash.pulse_max_s": 0.35,  # how long one pulse stays lit
    "flash.gap_max_s": 0.45,    # dark gap between pulses (0..this)
    "flash.long_chance": 0.4,   # chance the last pulse is a long arcing glow (x2.5 .. x4 as long)
    "flash.max_s": 0.5,         # whole burst at most this long (user 2026-12-04); longer ones are squeezed to fit
    "flash.decay_s": 0.12,      # fade after each pulse
    "flash.glow_rate": 150,     # glow particles per second at full brightness (additive: more = brighter)
    "flash.glow_size": 150,     # m, glow puff size at full brightness
    "flash.size_min": 0.5,      # dim pulses are this much smaller
    "flash.offset_m": 60,       # the flash happens this far from the funnel's centre (random direction)
    # road crossings (user 2026-12-04: any road, power line or not): chance per crossing, then a cooldown
    "flash.roads": 1,           # 0: flashes only from the button
    "flash.road_chance": 1.0,   # user 2026-12-04: every crossing flashes (was 0.5); the cooldown still applies
    "flash.cooldown_s": 5,
    "flash.road_check_s": 0.25, # how often each tornado's path is tested
    "flash.powerlines": 1,      # power lines away from roads count too (user 2026-12-04); 0: roads only
    "roads.keep_s": 120,        # a road tile no tornado has used for this long is freed (reloads when needed)
    "flash.light_steps": 4,     # spill-light brightness steps = flash_light.obj instances (art-time: re-run gen_art)
    "flash.lights": 1,          # 0: glow particles only
    # per shape
    "cone.lean": 180, "cone.sway": 45,
    # lower per-puff opacity: many faint overlapping puffs blend into a smooth tube
    "rope.alpha": 0.55, "cone.alpha": 0.45, "wedge.alpha": 0.4,
}


def gen_cfg(path):
    with open(path, "w", newline="\n") as f:
        f.write("# TornadoXP tuning - written by tools/gen_art.py, reloaded live by the plugin\n")
        for k, v in TUNING.items():
            f.write(f"{k} {v}\n")


# --------------------------------------------------------------------------- texture
def write_png(path, w, h, rgba):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw.extend(rgba[y * w * 4:(y + 1) * w * 4])

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(bytes(raw), 9)))
        f.write(chunk(b"IEND", b""))


def make_noise(seed, n=64):
    rnd = random.Random(seed)
    grid = [[rnd.random() for _ in range(n)] for _ in range(n)]

    def vnoise(x, y):
        xi, yi = int(math.floor(x)), int(math.floor(y))
        xf, yf = x - xi, y - yi
        u, v = xf * xf * (3 - 2 * xf), yf * yf * (3 - 2 * yf)
        a = grid[yi % n][xi % n]
        b = grid[yi % n][(xi + 1) % n]
        c = grid[(yi + 1) % n][xi % n]
        d = grid[(yi + 1) % n][(xi + 1) % n]
        return (a + (b - a) * u) + ((c + (d - c) * u) - (a + (b - a) * u)) * v

    def fbm(x, y):
        s, amp = 0.0, 0.5
        for _ in range(4):
            s += amp * vnoise(x, y)
            x, y, amp = x * 2.03 + 1.7, y * 2.03 + 9.2, amp * 0.5
        return s

    return fbm


def gen_puffs(path, cell=128, cells=4):
    """Atlas: cells 0-7 smooth puffs (funnel), 8-11 lumpy cloud puffs (dust, anvil), 12-15 dense
    puffs (wall cloud: a solid core with a short lumpy edge, so a few layers are already opaque)."""
    size = cell * cells
    px = bytearray(size * size * 4)
    for cy in range(cells):
        for cx in range(cells):
            idx = cy * cells + cx
            lumpy = idx >= 8
            fbm = make_noise(1000 + idx)
            rnd = random.Random(idx)
            # round (particles are never rotated, so ovals line up into a visible pattern)
            sx = sy = 0.82 + 0.1 * rnd.random()
            for y in range(cell):
                for x in range(cell):
                    u = (x + 0.5) / cell * 2 - 1
                    v = (y + 0.5) / cell * 2 - 1
                    d = math.sqrt((u / sx) ** 2 + (v / sy) ** 2)
                    if idx >= 12:
                        # dense: opaque over most of the disc, lumpy billowed rim
                        n = fbm(u * 1.6 + idx * 3.1, v * 1.6 + idx * 1.7)
                        n2 = fbm(u * 4.0 + idx * 5.3, v * 4.0 + idx * 2.9)
                        ang = math.atan2(v, u)
                        # billowed outline: a few big lobes plus small lumps push the radius in and out
                        lobe = fbm(math.cos(ang) * 1.3 + idx * 4.1 + 20, math.sin(ang) * 1.3 + idx * 2.3 + 20)
                        dl = d * (1.0 + 0.35 * (lobe - 0.5) + 0.22 * (n2 - 0.5))
                        t = max(0.0, min(1.0, (1.0 - dl) / 0.45))  # 0 at the outline, 1 well inside
                        a = t * t * (3 - 2 * t)
                        shade = 0.86 + 0.14 * (n - 0.5)
                    elif lumpy:
                        # soft, low-contrast lumps: big features only, no crisp blobs to recognise
                        n = fbm(u * 1.2 + idx * 3.1, v * 1.2 + idx * 1.7)
                        fall = max(0.0, 1 - d * d) ** 1.4
                        a = max(0.0, min(1.0, fall * (0.55 + 0.6 * n)))
                        shade = 0.86 + 0.12 * (n - 0.5) - 0.08 * v
                    else:
                        # Smooth, nearly featureless puff: real condensation funnels read as an even tube.
                        fall = max(0.0, 1 - d * d) ** 1.8
                        n = fbm(u * 1.0 + idx * 3.1, v * 1.0 + idx * 1.7)
                        a = max(0.0, min(1.0, fall * (0.96 + 0.06 * (n - 0.5))))
                        shade = 0.93 + 0.02 * (n - 0.5) - 0.04 * v
                    c = max(0, min(255, int(shade * 235)))
                    o = ((cy * cell + y) * size + (cx * cell + x)) * 4
                    px[o:o + 4] = bytes((c, c, min(255, c + 4), int(a * 255)))
    write_png(path, size, size, px)


def gen_band_texture(path, w=128, h=512):
    """Skin for the mesh funnel. u wraps around the funnel (2 repeats), v = height
    (0 ground .. 1 cloud base). Nearly uniform condensation grey with faint helical
    striations, dirt-tinted near the ground, alpha fading at both ends so particles
    and the wall cloud take over there."""
    rnd = random.Random(77)
    waves = [(rnd.randint(3, 14), rnd.random() * math.tau, 0.3 + 0.7 * rnd.random(), rnd.choice((0, 1, 1, 2)))
             for _ in range(8)]
    tot = sum(a for _, _, a, _ in waves)
    px = bytearray(w * h * 4)
    for y in range(h):
        v = 1 - (y + 0.5) / h  # PNG row 0 is the top of the image = top of the funnel
        dirt = max(0.0, min(1.0, 1 - v / 0.22))
        for x in range(w):
            u = (x + 0.5) / w
            # The mesh is drawn alpha-TESTED (opaque): alpha only cuts the ends. Bottom just above the
            # ground (debris covers it); top a ragged edge hidden inside the cloud base.
            cut = 0.955 + 0.03 * math.sin(math.tau * (3 * u + 0.37)) + 0.015 * math.sin(math.tau * (11 * u + 0.1))
            alpha = 1.0 if 0.01 < v < cut else 0.0
            s = sum(a * math.sin(math.tau * k * (u + sk * v) + ph) for k, ph, a, sk in waves) / tot
            g = 0.50 + 0.02 * s  # darker than the sky behind it, like the reference photos
            r_, g_, b_ = g, g * 1.01, g * 1.03
            r_ = r_ * (1 - dirt) + 0.52 * dirt
            g_ = g_ * (1 - dirt) + 0.47 * dirt
            b_ = b_ * (1 - dirt) + 0.40 * dirt
            o = (y * w + x) * 4
            px[o:o + 4] = bytes((int(min(1, r_) * 255), int(min(1, g_) * 255), int(min(1, b_) * 255),
                                 int(alpha * 255)))
    write_png(path, w, h, px)


# --------------------------------------------------------------------------- particle system
def multi_table(name, slot_rows, interp="LINEAR"):
    """A dataref-driven table using several slots (X-Plane multiplies them)."""
    out = [name]
    for slot, rows in slot_rows:
        out += [f"SLOT {slot}", f"INTERP_MODE {interp}"]
        out += ["\t" + "\t".join(f"{v:.6f}" for v in r) for r in rows]
    out.append("END_KEYFRAME_TABLE")
    return out


def table(name, rows, slot=None, interp="LINEAR"):
    out = [name]
    if slot is not None:
        out.append(f"SLOT {slot}")
    out.append(f"INTERP_MODE {interp}")
    for r in rows:
        out.append("\t" + "\t".join(f"{v:.6f}" for v in r))
    out.append("END_KEYFRAME_TABLE")
    return out


def particle(name, max_particles, size_curve, alpha_curve, tint0, tint1, gravity, turbulence, drag, spin,
             diffuse=0.8, ambient=0.9, lumpy=False, dense=False):
    # puff.png cells: 0-7 smooth (funnel), 8-11 lumpy (dust, anvil), 12-15 dense (wall cloud)
    start, count = (12, 4) if dense else ((8, 4) if lumpy else (0, 8))
    L = ["PARTICLE", f" NAME {name}", f" MAX_PARTICLES {max_particles}", " BILLBOARD_MODE BILLBOARD",
         " BLEND_MODE BLEND", " TEX_CELLS_X 4", " TEX_CELLS_Y 4", f" ANIM_CELL_START {start}",
         f" ANIM_CELL_COUNT {count}", " ANIM_CELL_REPEAT 0", " ANIM_CELL_RANDOM 1"]
    L += table("ANIM_CELL_KF", [(0, 0), (1, 0)])
    L += table("SIZE_CURVE", size_curve)
    L += table("ALPHA_CURVE", alpha_curve)
    L += table("LENGTH_CURVE", [(0, 0), (1, 0)])
    L += table("INTENSITY_CURVE", [(0, 1000), (1, 1000)])
    L += [f" DIFFUSE {diffuse:.6f}", f" AMBIENT {ambient:.6f}"]
    L += table("EMISSIVE", [(0, 0), (1, 0)])
    L += table("TINT", [(0, *tint0), (1, *tint1)])
    L += table("GRAVITY_CURVE", [(0, gravity), (1, gravity)])
    L += table("TURBULENCE", turbulence)
    L += table("DRAG_CURVE", drag)
    L += table("SPIN_CURVE", [(0, spin), (1, spin)])
    L += table("ELASTICITY", [(0, 0), (1, 0)])
    L += [" COLLISION_MODE NONE", "END_PARTICLE"]
    return L


def const(lo, hi=None):
    hi = lo if hi is None else hi
    return [(0, lo, hi), (1, lo, hi)]


def scaled(top, lo_frac=1.0, hi_frac=1.0):
    """Dataref-driven: value maps linearly 0..top -> [lo_frac*v, hi_frac*v]."""
    return [(0, 0, 0), (top, top * lo_frac, top * hi_frac)]


def sub_emitter(ptype, emit_frac, speed, heading, pitch, dx, dy, size, alpha, life, thinning=0.0, mix_slot=None):
    L = ["SUB_EMITTER", f" PARTICLE_TYPE {ptype}"]
    rate = [(S_EMIT, scaled(5000, emit_frac, emit_frac))]
    if mix_slot:  # share of the emission (clean vs dirty funnel puffs)
        rate.append((mix_slot, [(0, 0, 0), (1, 1, 1)]))
    L += multi_table("EMIT_RATE", rate)
    L += table("INITIAL_SPEED", speed[1], speed[0]) if speed[0] else table("INITIAL_SPEED", speed[1])
    L += table("ROTATION_SPEED", const(1), interp="CUBIC_AVG")
    L += table("INITIAL_HEADING", const(*heading))
    L += table("INITIAL_PITCH", const(*pitch))
    L += table("DX", dx[1], dx[0]) if dx[0] else table("DX", dx[1])
    L += table("DY", dy[1], dy[0]) if dy[0] else table("DY", dy[1])
    L += table("DZ", dx[1], dx[0]) if dx[0] else table("DZ", dx[1])
    L += table("DLON", const(0), interp="CUBIC_AVG")
    L += table("DLAT", const(0), interp="CUBIC_AVG")
    L += table("DRAD", const(0), interp="CUBIC_AVG")
    L += table("INITIAL_ROTATION", const(0, 360))
    L += table("INITIAL_SIZE", size[1], size[0]) if size[0] else table("INITIAL_SIZE", size[1])
    L += table("INITIAL_ALPHA", alpha[1], alpha[0]) if alpha[0] else table("INITIAL_ALPHA", alpha[1])
    L += table("TIME_TO_LIVE", life[1], life[0]) if life[0] else table("TIME_TO_LIVE", life[1])
    L += [" HIDE_UNTIL_COLLIDE 0", " RANDOMIZE_ROLL 1", f" THINNING {thinning:.6f}", "END_SUB_EMITTER"]
    return L


def emitter(name, subs):
    L = ["EMITTER", f" NAME {name}", " EMIT_MODE STREAM"]
    for s in subs:
        L += s
    L.append(f"DATAREFS {len(SLOTS)}")
    L += [f"DREF {d}" for d in SLOTS]
    L.append("END_EMITTER")
    return L


# --------------------------------------------------------------------------- power flash (art-time numbers;
# re-run gen_art.py and deploy -ArtOnly to try new ones; the plugin's flash.* keys in TUNING are live)
FLASH_ART = {
    "tint": (0.45, 0.78, 1.0),       # glow colour (blue-white arc)
    "core_tint": (0.85, 0.95, 1.0),  # hot point at the ground
    # 2026-12-04 test: 6000 / 20000 nits with 600 puffs/s was a blinding white ball -> about 1/5
    "glow_nits": 1200,               # emissive brightness of the glow puffs (fades over their short life)
    "core_nits": 4000,
    "light_rgb": (0.45, 0.78, 1.0),  # spill light colour
    "light_cd": 1500000,             # spill intensity at full brightness (split over flash.light_steps)
}
FLASH_SLOTS = ["", "tornadoxp/flash/glow", "tornadoxp/flash/size"]
F_GLOW, F_SIZE = 1, 2
# (2026-12-04: a third particle of huge faint puffs under the cloud base, to fake a lit base, was tried and dropped:
# the user didn't like the look. X-Plane's spill lights don't light its clouds.)


def glow_particle(name, max_particles, tint, nits, size_curve, alpha_curve=((0, 1), (0.3, 0.7), (1, 0))):
    L = ["PARTICLE", f" NAME {name}", f" MAX_PARTICLES {max_particles}", " BILLBOARD_MODE BILLBOARD",
         " BLEND_MODE ADD", " TEX_CELLS_X 4", " TEX_CELLS_Y 4", " ANIM_CELL_START 0",
         " ANIM_CELL_COUNT 8", " ANIM_CELL_REPEAT 0", " ANIM_CELL_RANDOM 1"]
    L += table("ANIM_CELL_KF", [(0, 0), (1, 0)])
    L += table("SIZE_CURVE", size_curve)
    L += table("ALPHA_CURVE", list(alpha_curve))
    L += table("LENGTH_CURVE", [(0, 0), (1, 0)])
    L += table("INTENSITY_CURVE", [(0, 1), (1, 1)])
    L += [" DIFFUSE 0.000000", " AMBIENT 0.000000"]
    L += table("EMISSIVE", [(0, nits), (0.4, nits * 0.5), (1, 0)])
    L += table("TINT", [(0, *tint), (1, *tint)])
    L += table("GRAVITY_CURVE", [(0, 0), (1, 0)])
    L += table("TURBULENCE", [(0, 0), (1, 0)])
    L += table("DRAG_CURVE", [(0, 0), (1, 0)])
    L += table("SPIN_CURVE", [(0, 0), (1, 0)])
    L += table("ELASTICITY", [(0, 0), (1, 0)])
    L += [" COLLISION_MODE NONE", "END_PARTICLE"]
    return L


def flash_particles():
    L = glow_particle("tornado_flash_glow", 3000, FLASH_ART["tint"], FLASH_ART["glow_nits"],
                      [(0, 0.7), (0.3, 1.0), (1, 1.25)])
    L += glow_particle("tornado_flash_core", 1500, FLASH_ART["core_tint"], FLASH_ART["core_nits"],
                       [(0, 1.0), (1, 1.1)])
    return L


def flash_emitter():
    """Particles 9 (glow) and 10 (core), driven by the flash instance's own datarefs: glow = particles per second,
    size = glow puff size (m)."""
    glow = sub_emitter(9, emit_frac=1.0,
                       speed=(0, const(0, 8)), heading=(0, 360), pitch=(-10, 60),
                       dx=(F_SIZE, [(0, 0, 0), (2000, -600, 600)]),
                       dy=(F_SIZE, [(0, 0, 0), (2000, 0, 500)]),
                       size=(F_SIZE, scaled(2000, 0.8, 1.2)),
                       alpha=(0, const(1.0)),
                       life=(0, const(0.15, 0.3)))
    core = sub_emitter(10, emit_frac=0.5,
                       speed=(0, const(0, 3)), heading=(0, 360), pitch=(0, 60),
                       dx=(F_SIZE, [(0, 0, 0), (2000, -100, 100)]),
                       dy=(F_SIZE, [(0, 0, 0), (2000, 0, 80)]),
                       size=(F_SIZE, scaled(2000, 0.2, 0.3)),
                       alpha=(0, const(1.0)),
                       life=(0, const(0.08, 0.15)))
    L = ["EMITTER", " NAME tornado_flash", " EMIT_MODE STREAM"] + glow + core
    L.append(f"DATAREFS {len(FLASH_SLOTS)}")
    L += [f"DREF {d}" for d in FLASH_SLOTS]
    L.append("END_EMITTER")
    return L


def gen_flash_obj(path):
    """The flash glow: just the emitter (its datarefs set the rate and size)."""
    L = ["I", "800", "OBJ", "", "PARTICLE_SYSTEM tornado.pss", "POINT_COUNTS 0 0 0 0", "",
         "EMITTER tornado_flash 0 0 0 0 0 0"]
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")


def gen_flash_light_obj(path):
    """One brightness step of the flash's spill light. X-Plane ignores ANIM_show on lights in instanced objects
    (2026-12-04 test: always on), so the plugin places flash.light_steps instances of this object and moves each
    one to the flash or far underground. An up-facing light (funnel, cloud base from below) and a down-facing one
    (ground). Lights from Resources/bitmaps/world/lites/lights.txt: airplane_generic_static = SPILL_HW_DIR with
    R G B INTENSITY DX DY DZ WIDTH (width = cos of the half angle)."""
    n = TUNING["flash.light_steps"]
    r, g, b = FLASH_ART["light_rgb"]
    cd = FLASH_ART["light_cd"] / n
    L = ["I", "800", "OBJ", "", "POINT_COUNTS 0 0 0 0", "",
         f"LIGHT_PARAM airplane_generic_static 0 10 0 {r} {g} {b} {cd:.0f}cd 0 1 0 0",
         f"LIGHT_PARAM airplane_generic_static 0 60 0 {r} {g} {b} {cd:.0f}cd 0 -1 0 0"]
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")


def gen_pss(path):
    L = ["A", "1200", "PARTICLE_SYSTEM", "", " TEXTURE puff.png"]
    # 0: funnel condensation puffs - the close-range funnel (the card is swapped for these within ~1 km):
    # dense billowy puffs in the card's darker tint, no drag so they keep their orbital speed
    L += particle("tornado_funnel", 30000,
                  size_curve=[(0, 0.8), (0.3, 1.0), (1, 1.15)],
                  alpha_curve=[(0, 0), (0.15, 1), (0.75, 0.95), (1, 0)],
                  tint0=(0.66, 0.68, 0.72), tint1=(0.64, 0.66, 0.70),
                  gravity=-0.02, turbulence=[(0, 0.0), (1, 0.0)], drag=[(0, 0.0), (1, 0.0)], spin=0.0,
                  diffuse=0.6, ambient=1.0, dense=True)
    # 1: debris skirt - low, wide, dark dust hugging the ground
    L += particle("tornado_dust", 4000,
                  size_curve=[(0, 0.9), (0.5, 1.6), (1, 2.2)],
                  alpha_curve=[(0, 0), (0.1, 0.85), (0.6, 0.6), (1, 0)],
                  tint0=(0.56, 0.51, 0.44), tint1=(0.60, 0.56, 0.50),
                  gravity=-0.01, turbulence=[(0, 0.1), (1, 0.25)], drag=[(0, 0.12), (1, 0.3)], spin=0.08,
                  diffuse=0.7, ambient=0.9, lumpy=True)
    # 2: debris chunks
    L += particle("tornado_chunks", 6000,
                  size_curve=[(0, 1.0), (1, 1.0)],
                  alpha_curve=[(0, 0), (0.05, 1), (0.9, 1), (1, 0)],
                  tint0=(0.20, 0.18, 0.15), tint1=(0.20, 0.18, 0.15),
                  gravity=0.5, turbulence=[(0, 0.2), (1, 0.2)], drag=[(0, 0.2), (1, 0.3)], spin=1.5,
                  diffuse=0.6, ambient=0.7)
    # 3: funnel puffs near the ground, carrying dirt
    L += particle("tornado_funnel_dirty", 15000,
                  size_curve=[(0, 0.8), (0.3, 1.0), (1, 1.15)],
                  alpha_curve=[(0, 0), (0.15, 1), (0.75, 0.95), (1, 0)],
                  tint0=(0.58, 0.52, 0.45), tint1=(0.56, 0.51, 0.45),
                  gravity=-0.02, turbulence=[(0, 0.0), (1, 0.0)], drag=[(0, 0.0), (1, 0.0)], spin=0.0,
                  diffuse=0.6, ambient=1.0, dense=True)
    # 4: wall cloud - big lumpy puffs, long-lived, slowly churning (lighter tone: outside, upper part)
    # No drag: puffs keep their sideways (orbital) speed, so the wall cloud visibly turns. Tints are much
    # lighter than they look - X-Plane's lighting under the storm darkens them a lot (v1 came out sooty).
    L += particle("tornado_wallcloud", 16000,
                  size_curve=[(0, 0.75), (0.5, 1.0), (1, 1.15)],
                  alpha_curve=[(0, 0), (0.2, 1), (0.8, 1), (1, 0)],
                  tint0=(0.85, 0.86, 0.88), tint1=(0.83, 0.84, 0.86),
                  gravity=0.0, turbulence=[(0, 0.02), (1, 0.02)], drag=[(0, 0.0), (1, 0.0)], spin=0.02,
                  diffuse=0.6, ambient=1.0, dense=True)

    # 5: anvil - huge flat-lit lumpy puffs, very long-lived, drifting slowly
    L += particle("tornado_anvil", 4000,
                  size_curve=[(0, 0.85), (0.5, 1.0), (1, 1.1)],
                  alpha_curve=[(0, 0), (0.15, 1), (0.85, 1), (1, 0)],
                  tint0=(0.92, 0.93, 0.95), tint1=(0.90, 0.91, 0.93),
                  gravity=0.0, turbulence=[(0, 0.0), (1, 0.0)], drag=[(0, 0.95), (1, 0.95)], spin=0.01,
                  diffuse=0.85, ambient=0.75, lumpy=True)
    # 6: wall cloud, darker tone (underside, core) - mixed with 4 per ring through the clean/dirt slots
    L += particle("tornado_wallcloud_dark", 16000,
                  size_curve=[(0, 0.75), (0.5, 1.0), (1, 1.15)],
                  alpha_curve=[(0, 0), (0.2, 1), (0.8, 1), (1, 0)],
                  tint0=(0.62, 0.64, 0.67), tint1=(0.60, 0.62, 0.65),
                  gravity=0.0, turbulence=[(0, 0.02), (1, 0.02)], drag=[(0, 0.0), (1, 0.0)], spin=0.02,
                  diffuse=0.6, ambient=1.0, dense=True)
    # 7: scud - ragged puffs under the wall cloud that rise, grow and dissolve
    L += particle("tornado_scud", 8000,
                  size_curve=[(0, 0.5), (0.4, 1.0), (1, 1.4)],
                  alpha_curve=[(0, 0), (0.2, 0.9), (0.65, 0.75), (1, 0)],
                  tint0=(0.70, 0.72, 0.75), tint1=(0.74, 0.76, 0.79),
                  gravity=-0.03, turbulence=[(0, 0.15), (1, 0.3)], drag=[(0, 0.05), (1, 0.1)], spin=0.05,
                  diffuse=0.6, ambient=1.0, lumpy=True)

    # 8: wisps - soft, faint puffs of the life-cycle funnel (birth, rope-out) that spread, shed and drift
    L += particle("tornado_wisp", 20000,
                  size_curve=[(0, 0.7), (0.5, 1.3), (1, 2.2)],
                  alpha_curve=[(0, 0), (0.15, 0.8), (0.6, 0.5), (1, 0)],
                  tint0=(0.70, 0.72, 0.75), tint1=(0.74, 0.76, 0.79),
                  gravity=-0.01, turbulence=[(0, 0.2), (1, 0.5)], drag=[(0, 0.2), (1, 0.4)], spin=0.05,
                  diffuse=0.6, ambient=1.0)
    # 9, 10: power flash glow and its hot core (types must follow 0-8 in this order: flash_emitter uses 9 and 10)
    L += flash_particles()

    def funnel_sub(ptype, mix):
        return sub_emitter(ptype, emit_frac=1.0, mix_slot=mix,
                           speed=(S_SPEED, scaled(300, 0.8, 1.0)), heading=(0, 0), pitch=(-5, 5),
                           dx=(S_JIT, [(0, 0, 0), (2000, -2000, 2000)]),
                           dy=(S_VJIT, [(0, 0, 0), (2000, -2000, 2000)]),
                           size=(S_SIZE, scaled(2000, 0.85, 1.0)),
                           alpha=(S_ALPHA, scaled(1, 0.85, 1.0)),
                           life=(S_LIFE, scaled(100, 0.7, 1.0)))
    funnel = funnel_sub(0, S_CLEAN)
    funnel_dirty = funnel_sub(3, S_DIRT)
    funnel_wisp = sub_emitter(8, emit_frac=1.0, mix_slot=S_SCUD,
                              speed=(S_SPEED, scaled(300, 0.8, 1.0)), heading=(0, 0), pitch=(-5, 20),
                              dx=(S_JIT, [(0, 0, 0), (2000, -2000, 2000)]),
                              dy=(S_VJIT, [(0, 0, 0), (2000, -2000, 2000)]),
                              size=(S_SIZE, scaled(2000, 0.6, 1.0)),
                              alpha=(S_ALPHA, scaled(1, 0.5, 0.9)),
                              life=(S_LIFE, scaled(100, 1.2, 2.0)))
    dust = sub_emitter(1, emit_frac=1.0,
                       speed=(S_SPEED, scaled(300, 0.5, 1.0)), heading=(-15, 15), pitch=(4, 18),
                       dx=(S_JIT, [(0, 0, 0), (2000, -2000, 2000)]),
                       dy=(S_VJIT, [(0, 0, 0), (2000, 0, 2000)]),
                       size=(S_SIZE, scaled(2000, 0.7, 1.2)),
                       alpha=(S_ALPHA, scaled(1, 0.6, 1.0)),
                       life=(S_LIFE, scaled(100, 0.7, 1.0)))
    # chunks stay within a few hundred metres (were thrown across the whole field as black dots)
    chunks = sub_emitter(2, emit_frac=0.3,
                         speed=(S_SPEED, scaled(300, 0.5, 1.1)), heading=(-60, 60), pitch=(20, 65),
                         dx=(S_JIT, [(0, 0, 0), (2000, -2000, 2000)]),
                         dy=(0, const(0, 10)),
                         size=(0, const(1.0, 3.5)),
                         alpha=(0, const(1.0)),
                         life=(0, const(5.0, 11.0)))
    def wall_sub(ptype, mix):
        return sub_emitter(ptype, emit_frac=1.0, mix_slot=mix,
                           speed=(S_SPEED, scaled(300, 0.85, 1.0)), heading=(0, 0), pitch=(-3, 3),
                           dx=(S_JIT, [(0, 0, 0), (2000, -2000, 2000)]),
                           dy=(S_VJIT, [(0, 0, 0), (2000, -2000, 2000)]),
                           size=(S_SIZE, scaled(2000, 0.8, 1.1)),
                           alpha=(S_ALPHA, scaled(1, 0.8, 1.0)),
                           life=(S_LIFE, scaled(100, 0.8, 1.0)))
    wall_light, wall_dark = wall_sub(4, S_CLEAN), wall_sub(6, S_DIRT)
    scud = sub_emitter(7, emit_frac=1.0, mix_slot=S_SCUD,
                       speed=(S_SPEED, scaled(300, 0.4, 1.0)), heading=(-35, 35), pitch=(10, 35),
                       dx=(S_JIT, [(0, 0, 0), (2000, -2000, 2000)]),
                       dy=(S_VJIT, [(0, 0, 0), (2000, -2000, 2000)]),
                       size=(S_SIZE, scaled(2000, 0.6, 1.2)),
                       alpha=(S_ALPHA, scaled(1, 0.6, 1.0)),
                       life=(S_LIFE, scaled(100, 0.6, 1.0)))
    L += emitter("tornado_funnel", [funnel, funnel_dirty, funnel_wisp])
    L += emitter("tornado_debris", [dust, chunks])
    L += emitter("tornado_wall", [wall_light, wall_dark, scud])
    anvil = sub_emitter(5, emit_frac=1.0,
                        speed=(S_SPEED, scaled(300, 0.5, 1.0)), heading=(0, 0), pitch=(-2, 2),
                        dx=(S_JIT, [(0, 0, 0), (20000, -20000, 20000)]),
                        dy=(S_VJIT, [(0, 0, 0), (5000, -5000, 5000)]),
                        size=(S_SIZE, [(0, 0, 0), (10000, 7500, 11000)]),
                        alpha=(S_ALPHA, scaled(1, 0.8, 1.0)),
                        life=(S_LIFE, scaled(300, 0.8, 1.0)))
    L += emitter("tornado_anvil", [anvil])
    L += flash_emitter()
    L += [" TEX_CELLS_X 1", " TEX_CELLS_Y 1", "DATAREFS 0", "END_PARTICLE_SYSTEM"]
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")


# --------------------------------------------------------------------------- objects
def gen_ring_obj(path, emitter_name, heading_offset_deg, pitch_deg, count=RING_EMITTERS):
    """Emitters spaced around a ring. Each emitter slides out along its own spoke by
    the ring radius (instance dataref), so one object fits every height and shape.
    Emitter heading = spoke angle (+ offset) so particles leave tangentially."""
    L = ["I", "800", "OBJ", "", "PARTICLE_SYSTEM tornado.pss", "POINT_COUNTS 0 0 0 0", ""]
    for j in range(count):
        th = 2 * math.pi * j / count
        cx, cz = math.cos(th), math.sin(th)
        psi = (math.degrees(th) + heading_offset_deg) % 360
        L += ["ANIM_begin",
              f"ANIM_trans 0 0 0 {cx * 2000:.3f} 0 {cz * 2000:.3f} 0 2000 {DREF_RADIUS}",
              f"EMITTER {emitter_name} 0 0 0 {psi:.2f} {pitch_deg:.2f} 0",
              "ANIM_end"]
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")


ANVIL_TEST = False     # experiment (2026-11-24): X-Plane drew no anvil either way
WEATHER_ANVIL = False  # X-Plane can't draw an anvil from weather; towers only
CORE_COVER = 1.0       # coverage in the middle of the storm ...
EDGE_COVER = 0.9       # ... falling to this at its edge


def gen_cell(path, seed=11):
    """Supercell as a cluster of X-Plane weather reports (one per line):
       east_km north_km radius_nm precip  [type cover base_m top_m] x up to 3 layers
    Positions are relative to the tornado; heights are metres above its ground.
    Storm moves to the north-east, so the rain core and anvil sit downshear (NE)
    and the flanking line trails to the south-west. Cloud types: 0 cirrus,
    1 stratus, 2 cumulus, 3 cumulonimbus."""
    # X-Plane turns each report into a column and blends neighbouring reports slot by slot,
    # so the storm is a mosaic of many small reports, and the anvil always lives in slot 1.
    rnd = random.Random(seed)
    base = TUNING["cloud_base"]
    rows = []
    ux, uy = 0.72, 0.69    # down-shear unit vector (towards the north-east)
    vx, vy = -0.69, 0.72   # across-shear unit vector

    def at(u, v):
        return u * ux + v * vx, u * uy + v * vy

    def rec(u, v, r, precip, *layers):
        e, n = at(u, v)
        rows.append((e, n, r, precip, layers))

    NO_TOWER = (3, 0.0, base, base + 1000)   # empty slot 0, keeps the anvil in slot 1

    def anvil_layer(u, v):
        """Anvil: fan widening and thinning downshear; None outside it."""
        if u < -2 or u > 38:
            return None
        half = 5.0 + 0.35 * max(u, 0)
        side = abs(v) / half
        if side > 1:
            return None
        cover = (0.95 - 0.55 * max(u, 0) / 38) * (1 - 0.6 * side ** 3)
        return (2.6, cover, 9600 + rnd.uniform(-250, 250), 11900 + rnd.uniform(-300, 300))

    # --- core: dome of small towers, tallest over the updraft (just behind the tornado), rain only down-shear
    step, a, b = 2.2, 8.0, 5.0       # grid step and core half-length / half-width (km)
    cu = 3.0                         # core centre, km down-shear of the tornado
    for i in range(-5, 6):
        for j in range(-4, 5):
            u = cu + i * step + rnd.uniform(-0.5, 0.5)
            v = j * step + rnd.uniform(-0.5, 0.5)
            rr = math.hypot((u - cu) / a, v / b)
            if rr > 1:
                continue
            dup = math.hypot((u - 0.8) / 1.4, v)                   # distance from the updraft, stretched down-shear
            top = base + (13500 - base) * max(0.0, 1 - (dup / 10.0) ** 1.6) + rnd.uniform(-700, 500)
            top = max(top, base + 2500)
            if dup < 1.6:
                top = 14500                                         # overshooting top
            # Partial coverage: X-Plane fills 100% cells into solid slabs with wall-like edges, while
            # partial cells grow separate billowing towers. Graded smoothly from core to edge.
            cover = CORE_COVER - (CORE_COVER - EDGE_COVER) * rr ** 1.5 + rnd.uniform(-0.06, 0.06)
            precip = 0.0 if u < 2.0 else min(0.9, 0.25 + 0.7 * (1 - rr))
            anv = anvil_layer(u, v)
            if ANVIL_TEST and anv:
                top = min(top, anv[2] - 200)  # layers must not overlap: tower ends below the anvil base
            tower = (3, cover, base + (0 if u < 2.0 else rnd.uniform(150, 400)), top)
            if not WEATHER_ANVIL:
                # towers rise into the particle anvil; only the overshooting top pokes out above it
                t = min(tower[3], 12300 + rnd.uniform(-300, 200)) if dup >= 1.6 else 14000
                rec(u, v, 1.0 + rnd.uniform(-0.1, 0.15), precip, (tower[0], tower[1], tower[2], t))
                continue
            anv = anv or (2.6, 0.0, 9600, 11900)
            if ANVIL_TEST:
                anv = (1.0, anv[1], anv[2], anv[3])                 # stratus-type anvil
            rec(u, v, 1.0 + rnd.uniform(-0.1, 0.15), precip, tower, anv)
    # --- anvil beyond the core: slot 1 only
    for i in range(0, 11 if WEATHER_ANVIL else 0):
        for j in range(-6, 7):
            u = 4.0 + i * 3.6 + rnd.uniform(-0.8, 0.8)
            v = j * 3.6 + rnd.uniform(-0.8, 0.8)
            if math.hypot((u - cu) / a, v / b) <= 1:
                continue                                            # already covered by the core
            anv = anvil_layer(u, v)
            if anv:
                if ANVIL_TEST:  # anvil alone in slot 0, as a high stratus deck
                    rec(u, v, 2.0, 0.0, (1.0, anv[1], anv[2], anv[3]))
                else:
                    rec(u, v, 2.0, 0.0, NO_TOWER, anv)
    # --- flanking line: towers stepping down to the south-west, plus small companions
    for k in range(8):
        d = 3.0 + 1.8 * k
        top = 9500 - 900 * k + rnd.uniform(-400, 400)
        rec(-d + rnd.uniform(-0.4, 0.4), rnd.uniform(-0.6, 0.6) - 0.15 * d, 0.75 - 0.03 * k, 0.0,
            (2.6, 0.9, base + 100, max(top, base + 1500)))
        if rnd.random() < 0.6:
            rec(-d + rnd.uniform(-1.2, 1.2), rnd.uniform(-1.8, 1.8), 0.5, 0.0,
                (2.2, 0.8, base + 200, base + rnd.uniform(1200, 3000)))
    with open(path, "w", newline="\n") as f:
        f.write("# TornadoXP storm cell - written by tools/gen_art.py, reloaded live by the plugin\n")
        f.write("# east_km north_km radius_nm precip  then per layer: type cover base_m top_m (heights above ground)\n")
        for e, n, r, p, layers in rows:
            f.write(f"{e:.2f} {n:.2f} {r:.2f} {p:.2f}  " +
                    "  ".join(f"{t:.2f} {c:.2f} {b:.0f} {tp:.0f}" for t, c, b, tp in layers) + "\n")


# ---------------------------------------------------------------- rain shafts
# X-Plane draws rain only near the camera, so distant rain curtains are our own objects:
# a "star" of vertical, soft-edged, streaky planes through one axis (densest in the middle from
# any direction), hanging from just inside the cloud base to the ground. Grey albedo, normal up,
# so X-Plane's lighting, cloud shadow and haze shade them like everything else.
RAIN_PLANES = 8
RAIN_SIZES = {"s": 2500.0, "m": 4000.0, "l": 6000.0}   # shaft radius (m)


def gen_rain_texture(path, w=256, h=512, seed=5):
    rnd = random.Random(seed)
    cols = [rnd.random() for _ in range(w)]
    # smooth the column noise a little: streaks a few texels wide
    streak = [(cols[(x - 1) % w] + 2 * cols[x] + cols[(x + 1) % w]) / 4 for x in range(w)]
    lumps = [rnd.random() for _ in range(17)]
    peak = TUNING["rain.alpha"]
    rgba = bytearray()
    for row in range(h):
        t = 1.0 - row / (h - 1)                      # PNG row 0 = top of the shaft (t = 1)
        bottom = 0.55 + 0.45 * min(1.0, t / 0.25)     # thinner where it reaches the ground
        top = 1.0 - max(0.0, (t - 0.8) / 0.2) ** 1.5  # fades out inside the cloud
        for x in range(w):
            u = x / (w - 1)
            d = abs(2 * u - 1)
            # ragged, lumpy edge: the curtain's width wobbles with height
            li = (t * 3 + u * 2) * 8
            i0 = int(li) % 16
            wob = lumps[i0] + (lumps[i0 + 1] - lumps[i0]) * (li - int(li))
            across = max(0.0, 1 - (d / (0.75 + 0.25 * wob)) ** 2) ** 1.5
            a = peak * across * bottom * top * (0.55 + 0.45 * streak[x])
            g = int(140 + 30 * streak[x])
            rgba += bytes((g, g + 4, g + 12, max(0, min(255, int(a * 255)))))
    write_png(path, w, h, rgba)


def gen_rain_obj(path, radius, height):
    n = RAIN_PLANES
    L = ["I", "800", "OBJ", "", "TEXTURE rain_shaft.png", "GLOBAL_no_shadow",
         f"POINT_COUNTS {4 * n} 0 0 {6 * n}", ""]
    y0 = -60.0  # a little below ground so uneven terrain never shows a gap
    for k in range(n):
        th = math.pi * k / n
        c, s_ = math.cos(th) * radius, math.sin(th) * radius
        for (x, y, z, u, v) in [(-c, y0, -s_, 0, 0), (c, y0, s_, 1, 0), (c, height, s_, 1, 1), (-c, height, -s_, 0, 1)]:
            L.append(f"VT {x:.1f} {y:.1f} {z:.1f} 0 1 0 {u} {v}")
    idx = []
    for k in range(n):
        b = 4 * k
        idx += [b, b + 1, b + 2, b, b + 2, b + 3]
    for i in range(0, len(idx), 10):
        chunk = idx[i:i + 10]
        if len(chunk) == 10:
            L.append("IDX10 " + " ".join(map(str, chunk)))
        else:
            L += ["IDX " + str(j) for j in chunk]
    L += ["", "ATTR_LOD 0 250000", "ATTR_no_cull", f"TRIS 0 {len(idx)}"]
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(L) + "\n")


def gen_rain(out):
    height = TUNING["cloud_base"] + TUNING["rain.into_cloud"]
    for key, r in RAIN_SIZES.items():
        gen_rain_obj(os.path.join(out, f"rain_shaft_{key}.obj"), r * TUNING["rain.size"], height)
    gen_rain_texture(os.path.join(out, "rain_shaft.png"))
    # where it rains: the forward flank, downshear (NE) of the updraft, plus a thin curtain wrapping
    # around behind the tornado (hook). The tornado itself sits under the rain-free base.
    ux, uy = 0.72, 0.69
    shafts = [("l", 10, 8), ("l", 16, -4), ("l", 22, 6), ("m", 14, 14), ("m", 28, -2), ("m", 6, -10),
              ("s", 30, 10), ("s", 4, 9), ("s", -4, 7)]
    with open(os.path.join(out, "rain_shafts.txt"), "w", newline="\n") as f:
        f.write("# TornadoXP rain shafts (gen_art.py): size east_km north_km heading_deg, relative to the tornado\n")
        for i, (size, u, v) in enumerate(shafts):
            e, n_ = u * ux - v * uy, u * uy + v * ux
            f.write(f"{size} {e:.2f} {n_:.2f} {(i * 37) % 180}\n")


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "art")
    os.makedirs(out, exist_ok=True)
    gen_pss(os.path.join(out, "tornado.pss"))
    # funnel puffs: life = life_per_omega / omega, so each sweeps the same arc; aimed inward by half of
    # it they fly a chord and stay on the funnel wall (negative offset = inward)
    gen_ring_obj(os.path.join(out, "funnel_ring.obj"), "tornado_funnel",
                 -math.degrees(TUNING["funnel.life_per_omega"] / 2), 0)
    gen_ring_obj(os.path.join(out, "debris_ring.obj"), "tornado_debris", 10, 0)  # mostly around: it swirls
    # Wall-cloud puffs fly straight; aimed inward by half the arc they sweep in one life (omega * life / 2,
    # the same for every ring), they fly a chord and stay on their ring. Negative offset = inward
    # (debris uses +35 for around-and-outward).
    chord = math.degrees(TUNING["wallp.rpm"] * 2 * math.pi / 60 * TUNING["wallp.life"] / 2)
    gen_ring_obj(os.path.join(out, "wall_ring.obj"), "tornado_wall", -chord, 0, count=12)
    gen_ring_obj(os.path.join(out, "anvil_ring.obj"), "tornado_anvil", 0, 0, count=6)
    gen_flash_obj(os.path.join(out, "flash.obj"))
    gen_flash_light_obj(os.path.join(out, "flash_light.obj"))
    gen_cfg(os.path.join(out, "tornado.cfg"))
    # Storm cell: layout "shape5big" (shape5 scaled to a 10 nm core, tower to 45,000 ft), picked 2026-11-25: one 10 nm tower
    # (layers 950-13700 / 13100-16500 m) ringed by overlapping 85-90% satellites, plus an anvil fan
    # sharing the upper layer so X-Plane joins it to the tower top. See tools/cells/write_cell.py.
    # (The older 39-report mosaic is still available as gen_cell().)
    import subprocess, sys as _sys
    subprocess.run([_sys.executable, "-I", os.path.join(os.path.dirname(os.path.abspath(__file__)), "cells", "write_cell.py"),
                    "shape5big", os.path.join(out, "storm_cell.txt"), str(TUNING["cloud_base"])], check=True)
    gen_rain(out)
    png = os.path.join(out, "puff.png")
    if not os.path.exists(png) or "--textures" in sys.argv:
        gen_puffs(png)
    band = os.path.join(out, "funnel_band.png")
    if not os.path.exists(band) or "--textures" in sys.argv:
        gen_band_texture(band)
    print("Art written to", os.path.abspath(out))


if __name__ == "__main__":
    main()

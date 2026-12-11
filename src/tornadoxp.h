// TornadoXP - shared declarations
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace tx {

// ---------- logging ----------
void Log(const std::string& msg);

// ---------- paths ----------
extern std::string gPluginDir;   // .../Resources/plugins/TornadoXP
extern std::string gSystemDir;   // X-Plane root

// ---------- user-facing state ----------
enum Shape { Rope = 0, Cone = 1, Wedge = 2 };
struct State {
    bool  spinPaused = false;
    bool  showFunnel = true;
    bool  showDebris = true;
    bool  stormSky = true;      // X-Plane weather clouds around the tornado (the storm itself is X-Plane's own weather)
    // movement (motion.cpp)
    bool  moveOn = false;       // manual movement in the preview
    float moveDirFrom = 240;    // deg the storm comes from
    float moveKt = 30;          // storm speed (knots)
    // warning feed (feed.cpp, storms.cpp, map.cpp)
    bool  feedMode = false;     // storms and tornadoes come from the warning feed (else: the manual preview tornado)
    bool  radarMode = false;    // feed mode with a historical scenario: storms come from radar, warnings attach to them
    bool  mapFullLabels = false;  // map: all label lines (else the first three)
    bool  mapTruth = true;        // map: simulator truth markers (test feeds only)
    bool  mapCells = false;       // map: where each storm's core weather report was placed
    bool  mapEnded = true;        // map: warnings that ended in the last 10 minutes, in grey
    bool  mapOutlook = true;      // map: SPC tornado outlook areas (2% green, 5% brown, 10% yellow, ...; CIG black)
    int   brainMode = -1;         // live mode's tornado brain: -1 = brain.mode from tornado.cfg, 0 realistic, 1 boosted, 2 max (scenarios: always historical)
    int   brainSeedAdd = 0;       // Feed window "Reroll": added to brain.seed (new dice for warnings decided from now)
};
extern State gState;
const char* ShapeName(Shape s);

// ---------- the user's settings (settings.cpp; Radar Station > Settings), saved in Output/preferences ----------
struct UserSettings {
    int  brainMode = 0;          // live mode: 0 realistic, 1 boosted, 2 max (scenarios always replay the surveyed damage paths)
    bool radioOn = false;        // radio warnings: OFF by default (user 2026-12-05)
    int  radioRangeNm = 100;     // 25 / 50 / 100 / 250, 0 = every warning
    int  radioVol = 100;         // % of radio.volume
    int  liveRangeNm = 250;      // live radar box around the aircraft: 100 / 250
    int  windowMode = 0;         // Radar Station: 0 floating in X-Plane, 1 popped out, 2 VR
    int  masterVol = 100;        // % for every TornadoXP sound
    bool sirensOn = true;
    int  sirenVol = 100;         // % of siren.volume
    bool roarOn = true;
    int  roarVol = 100;          // % of sound.volume
    bool windsOn = true;
    int  windStrength = 300;     // % force on the aircraft (300 = the x3 the user chose)
    bool keepOnReload = true;    // a new aircraft / flight keeps a scenario (inside its window) or live mode running;
                                 // off: the old way (it stops them; a scenario time change only rebuilds the storms)
    bool markTornadoes = false;  // Radar Station map: a mark and the rating at each tornado on the ground
    bool scenShowRadar = true;   // Scenarios tab map: the radar scans (its Radar button)
    bool dark = false;           // Radar Station dark mode and its scope layers / range
    bool showRadar = true, showCounties = true, showWarnings = true, showTowns = true, showRings = true;
    bool showCancelled = true;   // cancelled warnings: dark grey outlines until their planned end
    int  rangeIdx = 2;           // 25 / 50 / 100 / 250 NM
    int  ackVersion = 0;         // disclaimer acknowledged (kDisclaimerVersion)
    bool setupDone = false;      // the welcome box (first choices, after the disclaimer) has been answered
};
// Bump ONLY when the disclaimer text (radarwin.cpp kDisc) changes: users then see it again and must re-acknowledge.
constexpr int kDisclaimerVersion = 1;
extern UserSettings gSettings;
void SettingsLoad();
void SettingsSave();
void SettingsApply();              // push to radio, sirens, roar, winds, brain

// ---------- art (art.cpp) ----------
bool        ArtInit();                 // register datarefs, load objects
void        ArtShutdown();
bool        ArtEnsureLoaded();         // first load (called from PreviewStart)
bool        ArtReload();              // copy art/ to a fresh live folder and reload
void        ArtPoll(float dt);         // reload automatically when files in art/ change
std::string ArtStatus();
void*       ArtFunnelObj();            // XPLMObjectRef
void*       ArtDebrisObj();
void*       ArtWallObj();
void*       ArtFlashObj();             // power flash (flash.obj), null if missing
void*       ArtFlashLightObj();        // one brightness step of its spill light (flash_light.obj)
extern const char* kFlashDrefs[];      // null-terminated: glow, size
std::string ArtLiveDir();              // folder the current art was loaded from ("" if none)
bool ArtLoading();                     // an art (re)load is still in flight (async objects)
std::string ArtRelPath(const std::string& absPath);  // path as XPLMLoadObject wants it
extern const char* kInstanceDrefs[];   // null-terminated, order matches InstanceData
constexpr int kImpSegments = 64;       // max segments of the camera-facing impostor strip (<shape>.imp_segments)
bool        WallParticlesWanted();     // the particle wall cloud (wallp.*) replaces all the others
extern const char* const* kImpDrefs;   // null-terminated: frame, x0..x31, a0..a31
struct InstanceData {                  // packed floats fed to every tornado instance
    float radius, emit, speed, jitter, vjitter, size, alpha, life, clean, dirt, scud;
};
float Tune(const std::string& key, float def);  // value from art/tornado.cfg (live-reloaded)
void  SetTune(const std::string& key, float v);  // temporary override (until tornado.cfg is reloaded)

// ---------- tornado (tornado.cpp): any number of tornadoes, each with an id ----------
// All of them: per frame, art reload, removal
void  TornadoUpdate(float dt);         // per frame: tiers by camera distance, life cycles, instances
void  TornadoRemoveAll();
void  TornadoArtUnloading();           // before an art reload: instances and card objects go
void  TornadoArtLoaded();              // after it: rebuild every tornado's instances
void  TornadoParamsChanged();          // tuning reloaded: every tornado's numbers and card
void  TornadoFlightReloaded();         // new aircraft / flight, storms carry on: rebuild instances (particles)
void  TornadoTierCounts(int& full, int& card, int& off);
bool  TornadoCardsLoading();  // a funnel card object is still loading (async)
// One tornado by id (feed mode: one per storm, storms.cpp)
int   TwCreate(double lat, double lon, double groundElevM, Shape shape, int ef, int seed, const std::string& label);
void  TwRemove(int id);
bool  TwExists(int id);
float TwGroundK(int id);            // 0..1 of the funnel on the ground now (roar, winds)
Shape TwShape(int id);
int   TwEf(int id);
void  TwSetEf(int id, int ef);
void  TwStartTransition(int id, Shape from, Shape to);  // neighbours only (rope <-> cone <-> wedge)
bool  TwInTransition(int id);
void  TwStartBirth(int id);            // life cycle: funnel lowers to the ground as a rope
void  TwStartDeath(int id);            // life cycle: shrink to a rope, rope out, lift off
void  TwSetGone(int id);               // life cycle: lifted (nothing on the ground; wall cloud stays)
void  TwSetWall(int id, bool on, bool now = false);  // wall cloud on/off (fades over wallp.fade_s unless now)
bool  TwLifeBusy(int id);              // a birth / death sequence is running (or it has lifted)
void  TwFlash(int id);                 // power flash: a burst of blue-white pulses at the base
void  TwMoveTo(int id, double lat, double lon, double groundElevM, float offE, float offN);  // base; offset from storm centre (m)
const char* TwTierName(int id);        // "full", "card", "off"
// The selected tornado: the preview window's buttons, the cameras and manual movement act on it
void  TornadoSelect(int id);           // feed mode: the focused storm's tornado
int   TornadoSelected();
void  TornadoPlaceAt(double lat, double lon, double groundElevM);  // the manual preview tornado (replaces all)
bool  TornadoExists();                 // a tornado is selected
Shape TornadoShape();
int   TornadoEf();
void  TornadoSetShape(Shape s);        // ends a running transition (and life-cycle stage)
void  TornadoSetEf(int ef);
void  TornadoNewVariation();           // new seed
void  TornadoStartTransition(Shape from, Shape to);  // animated shape change
bool  TornadoInTransition();
void  TornadoCancelTransition();
void  TornadoStartBirth();
void  TornadoFlash();                  // power flash at the selected tornado (test button / command)
void  TornadoStartDeath();
void  TornadoSetGone();
bool  TornadoLifeBusy();
float TornadoTransitionProgress();     // 0..1
void  TornadoBaseLocal(double& x, double& y, double& z);
void  TornadoTargetLocal(double& x, double& y, double& z); // good camera look-at point
float TornadoSizeHint();               // rough outer radius in metres, for camera distance
void  TornadoGeo(double& lat, double& lon, double& elev);
void  TornadoMoveTo(double lat, double lon, double groundElevM, float offE, float offN);  // base; offset from storm centre (m)
void  TornadoStormLocal(double& x, double& y, double& z);  // storm centre under the wall cloud (local coords)
float TornadoDeathProgress();          // 0 .. 1 through rope-out and lift (0 when not dying)
std::string TornadoDescribe();

// ---------- preview (preview.cpp) ----------
enum View { ViewChaser = 0, ViewAircraft = 1, ViewClose = 2, ViewStorm = 3 };
bool PreviewActive();
void PreviewStart(bool camera = true);  // camera false: X-Plane's camera is left alone (Go Live)
void PreviewStop();
void PreviewSetView(View v);
void PreviewOrbit(float deg);
void PreviewZoom(float factor);
void PreviewRaise(float metres);
void PreviewToggleAutoOrbit();
bool PreviewAutoOrbit();
void PreviewReleaseCamera();
void PreviewUpdate(float dt);          // runs in the pre-flight-model loop (weather calls live here)
void PreviewStormSkyChanged();
void PreviewArtReloaded();
void PreviewSetSingleCell(bool on);
void PreviewWindTest(float speedKt);  // flight effects test: preview tornado 3 km ahead, coming at you at speedKt
void PreviewStormJumped();             // the storm moved far at once: resend its weather immediately
void PreviewSetMaxRain(bool on);
void PreviewSetStartApplyNow(bool on); // scenario start: apply the storms at once at wx.start_regen_s (weather.json)       // every storm at maximum rain until the session stops (a quick start)
void PreviewFlightReloaded();          // a new aircraft / flight while a scenario or live mode runs: resend like a start
void PreviewResendStorm();             // send the storm cell to X-Plane again (next flight loop)    // Weather Lab: one big Cb report vs the 39-report cell
void PreviewShutdown();
std::string PreviewDescribe();

// ---------- movement (motion.cpp) ----------
void AircraftGeo(double& lat, double& lon, double& elev);
void MotionUpdate(float dt);           // per frame, before TornadoUpdate
void MotionReset();
void MotionStormJumped();              // next update moves the storm to its new place at once
bool MotionMoving();
void MotionStormGeo(double& lat, double& lon, double& elev);  // storm centre
// where its X-Plane weather goes (with lead); atTornado: centred on the tornado instead of the storm centre
void MotionWxCentre(double& lat, double& lon, double& elev, bool atTornado = false);
float MotionSpeedKt();    // the preview storm's speed (0 when stopped)
float MotionHeadingTo();  // deg the storm moves toward (also when stopped: its last/manual direction)
std::string MotionDescribe();
void MotionShutdown();

// ---------- warning feed (feed.cpp): simulated warnings made in the plugin, scenarios, or live/ (the live feed helper) ----------
using LatLon = std::pair<double, double>;
struct FeedWarning {
    std::string key;                 // office.phenomena.significance.event.year: one warning through its updates
    std::string wfo, status, productId, tornadoTag, damageTag;
    int    eventId = 0;
    double issue = 0, expire = 0, polyBegin = 0;  // unix seconds (UTC)
    bool   pds = false, emergency = false;
    std::vector<LatLon> poly;
    std::string area;                // counties as IEM lists them: "Cass [TX], Marion [TX]" (scenario / live feeds)
    bool   haveMotion = false;       // TIME...MOT...LOC from the product text
    double tmlTime = 0, tmlLat = 0, tmlLon = 0;
    float  dirFrom = 0, speedKt = 0;
    float  testProb = -1;            // Debug "Test warning": SPC tornado probability the brain uses (-1: the outlook's)
    bool Active(double now) const { return status != "CAN" && status != "EXP" && now < expire; }
};
struct TruthStorm { int id = 0; double lat = 0, lon = 0; float dirFrom = 0, speedKt = 0; };
void   FeedStart();
void   FeedStop();
void   FeedAddManualStorm();
void   FeedAddTestWarning();         // Debug "Test warning": a tornado warning centred on the aircraft (everything fires)
bool   FeedRunning();
bool   FeedStartScenario(const std::string& dir);  // historical scenario: real past warnings on X-Plane's UTC clock
bool   FeedScenario();               // a historical scenario (or live mode) is playing
bool   FeedStartLive(const std::string& dir);  // live mode: <plugin>/live/ kept up to date by the live feed helper
bool   FeedLive();                   // live mode is on
bool   XPlaneOnRealTime(double* offSec = nullptr);  // X-Plane on the real date and time (live mode needs it); off = sim - real
std::string WarnNum(const FeedWarning& w);  // "#12", or "(backup)" (backup source numbers)
const std::vector<FeedWarning>& FeedCancelledWarnings();  // scenario/live: cancelled early, until their planned end
bool   FeedLiveWarningsDown();       // live: the warnings source cannot be reached (helper keeps retrying)
bool   FeedLiveWarningsBackup();     // live: IEM down, warnings come from the backup source (Esri)
std::string FeedScenarioName();      // the playing scenario's folder name ("LIVE" in live mode)
void   RebuildNoticeShow(bool on);   // radarwin.cpp: the "Rebuilding the weather" box, top right (preview.cpp times it)
void   RadarWinShow();                // radarwin.cpp: the Radar Station window (end-user UI)
void   RadarWinToggle();
void   RadarWinShutdown();
void   RadarWinUpdate(float dt);        // flight loop: Play Scenario waiting for its flight
void   RadarWinFlightLoaded();          // XPLM_MSG_AIRPORT_LOADED
bool   RadarWinPendingStart();          // Play Scenario / Spawn aircraft waits for its new flight (it restarts the feed itself)
bool   LiveFeedStart(double lat, double lon);  // sender.cpp: start tools/tornadoxp_live (hidden) around this point
void   LiveFeedStop();
bool   LiveFeedRunning();
void   LiveFeedEnsure(float dt);     // flight loop: restart the helper if it ended by itself
std::string LiveFeedDescribe();      // Debug window line
double FeedScenarioStart();          // its first warning (unix seconds UTC)
bool   FeedTakeRestart();            // true once after the feed clock jumped (new / restarted scenario)
bool   FeedTakeStopRequest();        // true once when a scenario must stop (X-Plane's time left its window)
std::string FeedStopMessage();       // why the last scenario stopped by itself (Radar Station status bar; "" none)
void   FeedPoll(float dt);           // flight loop: re-read changed files every feed.poll_s
double FeedNow();                    // feed time (unix seconds UTC): scenario clock, or UTC for a live feed
float  FeedRate();                   // scenario speed-up (1 live)
const std::vector<FeedWarning>& FeedWarnings();
const std::vector<TruthStorm>& FeedTruth();
std::string FeedDescribe();
std::string FeedProductText(const std::string& productId);  // a product's text from the running feed ("" if none)

// ---------- weather radio (radio_play.cpp): tornado warnings near the aircraft read aloud ----------
void RadioInit();
void RadioShutdown();
void RadioUpdate(float dt);          // flight loop, after StormsUpdate
void RadioSetOn(bool on);
bool RadioOn();
void RadioSkip();                    // stop the reading now; the next in the queue follows
void RadioReplay();                  // read the last warning again
void RadioStop();
void RadioUseSettingsRange();         // drop a Debug-window range pick: gSettings.radioRangeNm from now                    // silence now and drop the waiting queue (new warnings are still read)
std::string RadioPlayingKey();       // warning key being read (or tuned in), "" when quiet
void RadioCycleRange();              // 25 / 50 / 100 / 150 / 250 nm / every warning
std::string RadioRangeLabel();
std::string RadioDescribe();         // one line for the Feed window

// ---------- flight effects (flight.cpp): the winds of tornadoes on the ground act on the user's aircraft ----------
void FlightUpdate(float dt);         // flight loop (before the flight model), after StormsUpdate
void FlightSetOn(bool on);
void FlightReset();                  // a new aircraft: forget the launch in progress and the peak push
bool FlightOn();
std::string FlightDescribe();        // one line for the Feed window

// ---------- tornado roar (roar.cpp): 3-D looping roar of tornadoes within sound.range_m of the camera ----------
void RoarUpdate(float dt);           // flight loop, after StormsUpdate
void RoarShutdown();
void RoarSetOn(bool on);
bool RoarOn();
std::string RoarDescribe();          // one line for the Debug window
bool LoadPcm16Wav(const std::string& path, std::vector<int16_t>& samples, int& fs);  // mono PCM16 WAV

// ---------- outdoor warning sirens (sirens.cpp): sirens/sirens_us.txt, sound inside tornado warnings ----------
void SirensUpdate(float dt);         // flight loop, after StormsUpdate
void SirensShutdown();
void SirensSetOn(bool on);
bool SirensOn();
void SirensSetPreview(bool on);      // Debug window: every siren within siren.preview_nm of the camera sounds
bool SirensPreview();
std::string SirensDescribe();        // one line for the Debug window
std::string HhMmZ(double t);         // "2134Z"
double DistKm(double lat1, double lon1, double lat2, double lon2);
float  BearingDeg(double lat1, double lon1, double lat2, double lon2);  // from 1 to 2, true
bool   PointInPoly(double lat, double lon, const std::vector<LatLon>& poly);
void   OffsetLatLon(double& lat, double& lon, double eastM, double northM);

// ---------- radar storms (radarstorms.cpp): a scenario's radar scans, storm finder + tracker on a worker thread ----------
struct RadarStorm {
    int id = 0;
    double t = 0, lat = 0, lon = 0;  // scan time and storm centre (reflectivity core)
    float ve = 0, vn = 0;            // motion, km per minute east / north
    float maxDbz = 0, topKm = 0, meshMm = 0, rot = 0;  // rot: low-level rotation, 0.001/s (0 = none found)
    double rotLat = 0, rotLon = 0;
    bool severe = false, matched = false;
    float ageMin = 0;
};
bool  RadarStart(const std::string& scenarioDir, bool live = false);  // live: index.json is re-read as it changes
void  RadarStop();
bool  RadarRunning();
bool  RadarIdle();                   // no scan in work (tools/headless waits for it)
bool  RadarCatchUpProgress(int& done, int& total);  // catch-up running: scans done / total (0/0 = waiting)
bool  RadarReady();                  // the start-up / time-jump catch-up has published its storms
struct RadarReflInfo {               // the newest reflectivity frame at a time (Radar Station window)
    std::string path;
    double t = 0, latN = 0, lonW = 0, dLat = 0.01, dLon = 0.01;
    int nx = 0, ny = 0;
    float scale = 0.5f, offset = -32;
};
bool  RadarReflAt(double t, RadarReflInfo& out);
void  RadarUpdate(double simT, double acLat, double acLon, const std::set<int>& hold, float dt);  // main thread, every frame
bool  RadarSnapshot(std::vector<RadarStorm>& out, double& scanT, bool onlyNew);       // the latest storms
float RadarWeatherRangeNm();
void  RadarForget();                 // drop the last snapshot (the storms were cleared after a time jump)
std::string RadarDescribe();
std::vector<std::string> ScenarioList();  // folders in <plugin>/scenarios

// ---------- storms (storms.cpp): storms tracked from the feed, their tornadoes (placeholder rule) ----------
enum class TorStage { None, Touchdown, OnGround, RopeOut, Lifted };
struct Storm {
    int id = 0;
    // reference position/motion: the latest TIME...MOT...LOC, extrapolated; plus a correction that blends out
    std::string refProduct;
    double refTime = 0, refLat = 0, refLon = 0;
    float  dirFrom = 240, speedKt = 30;
    double corrE = 0, corrN = 0;     // m, blended to 0 over feed.blend_s
    float  corrAge = 0, corrKm = 0;
    double lat = 0, lon = 0, elev = 0;  // storm centre now (displayed)
    double torLat = 0, torLon = 0;      // tornado base now
    float  offE = 0, offN = 0, tgtE = 0, tgtN = 0, tgtT = 0;  // tornado wander around the centre (m)
    // warnings
    bool   warned = false;           // has an active tornado warning now
    double firstIssue = 0, endedAt = 0;
    std::string warnKey, tornadoTag, damageTag;
    int    eventId = 0;
    double expire = 0;
    bool   pds = false, emergency = false;
    // tornado (placeholder rule: warned = on the ground; shape and EF from the warning wording)
    TorStage stage = TorStage::None;
    float  stageT = 0;               // real seconds in this stage
    Shape  shape = Rope, target = Rope;
    float  morphT = 0;               // 0..1 toward the next shape
    int    ef = 1;
    double groundSince = 0;          // feed time of touchdown
    float  pathKm = 0;
    std::vector<LatLon> track;
    double trackT = 0;
    bool   inside = true;
    float  outsideS = 0;
    bool   outsideLogged = false;
    float  truthKm = -1;             // distance to the simulator's truth (test feeds only)
    float  wxHdg = -1;               // weather layout heading last sent (preview.cpp)
    bool   wxFull = true;            // last send used the full 13-report cell
    bool   wxSent = false;           // included in the last weather send
    double wxLat = 0, wxLon = 0;     // where its core report went (with lead)
    float  wxCoreNm = 0;             // core report radius
    int    tw = -1;                  // its 3-D tornado (tornado.cpp id)
    TorStage twStage = TorStage::None;  // stage the 3-D tornado was last driven to
    // radar mode: the storm comes from radar (radarstorms.cpp)
    int    radarId = 0;              // tracker id (0 = a storm made from a warning)
    bool   radarLost = false;        // radar no longer tracks it (kept while it has a tornado / warning)
    double radT = 0, radLat = 0, radLon = 0;  // last radar position and its scan time
    float  radVe = 0, radVn = 0;     // km per minute
    float  maxDbz = 0, topKm = 0, meshMm = 0, rot = 0;
    double rotLat = 0, rotLon = 0;
    float  ancE = 0, ancN = 0;       // wall cloud anchor from the storm centre (m): the radar's rotation (unwarned storms)
    bool   latched = false;          // a warning holds it: placed by the warning's storm location, not by radar
    // tornado brain (brain.cpp, docs/PLAN_brain.md): one decision per warning, again if its wording is upgraded
    std::map<std::string, int> decided;  // warning key -> tag level it was decided at
    bool   torPending = false;       // a tornado will touch down at torAt
    double torAt = 0, torEnd = 0;    // feed time: touchdown, end of its life (rope-out starts)
    int    peakEf = 0;               // its hidden peak (ef = what it is now, following the life curve)
    int    cycles = 0;               // cyclic re-rolls so far (after a lift, still warned)
    double nextCycleT = 0;           // feed time of the next cyclic re-roll (0 = none scheduled)
    // Historical brain mode: this storm's tornado follows a surveyed damage path (index into the scenario's paths)
    int    hist = -1;
    float  histE = 0, histN = 0;     // how far its centre is pulled toward that tornado now (m; blended out after)
    bool   noCloud = false;          // made for a path next to another storm: no weather of its own (that storm's covers it)
};
struct EndedPoly { std::vector<LatLon> poly; double endedAt = 0; };
void StormsUpdate(float dt);         // flight loop, after FeedPoll
void StormsClear();
std::vector<Storm>& StormList();
const std::vector<EndedPoly>& StormsEndedPolys();
int  StormsFocused();                // index into StormList, -1 none
void StormsFocusStep(int dir);       // next / previous storm gets the camera and the preview window's buttons
void FeedModeStart();                // start the preview in feed mode and read the feed
bool ScenarioModeStart(const std::string& name, bool camera = true);  // feed mode on a historical scenario: radar storms + its warnings
bool LiveModeStart(bool camera = false);                // feed mode on live radar + live warnings (the live feed helper), X-Plane on real time
void StormsFocusTornado(int dir);    // next / previous storm with a tornado
int  StormsHistoricalPaths();        // Historical brain mode: damage paths of the running scenario (0: dice decide)
void FeedModeStop();
const char* StageName(const Storm& s);
int  StormsGateHeld();
bool ScenarioStartQuiet(float seconds);  // a scenario started less than `seconds` ago (sirens and radio wait)               // radar storms the outlook gate holds back now (radar mode)
float TornadoGroundWidthM(Shape s, int ef);  // tornado.cpp: funnel width at the ground

// ---------- SPC Day 1 tornado outlook (outlook.cpp; tools/outlook.py writes outlook.json from IEM) ----------
struct OutlookArea {
    std::string threshold;            // "0.05", "CIG1", ...
    float prob = 0;                   // tornado probability (0 for a CIG area)
    int   cig = 0;                    // conditional intensity group 1..3 (0 for a probability area)
    std::vector<std::vector<LatLon>> rings;  // even-odd
};
void  OutlookUse(const std::string& path);  // the feed's outlook.json (reloaded when it changes)
void  OutlookClear();
void  OutlookPoll(float dt);
// Tornado probability and CIG level at a point at time t (unix UTC). False: no outlook in force (none loaded, or
// none valid then); prob 0 inside an outlook in force = outside every tornado area.
bool  OutlookAt(double lat, double lon, double t, float& prob, int& cig);
// km from the point to the nearest area of at least minProb (0 inside), -1 if no outlook or no such area
float OutlookDistKm(double lat, double lon, double t, float minProb);
const std::vector<OutlookArea>* OutlookAreas(double t, double* prodiss = nullptr);  // in force at t, or null
std::string OutlookDescribe(double t);

// ---------- roads (roads.cpp): X-Plane's road network under the tornadoes, for power flashes ----------
void RoadsInit();                    // worker thread that loads scenery tiles
void RoadsShutdown();
void RoadsPoll();                    // main thread, every frame (log lines, option changes)
// Path a -> b crossed a road? Crossing point nearest a, road direction (unit east/north), DSF road subtype.
bool RoadsCrossing(double lat1, double lon1, double lat2, double lon2, double& cLat, double& cLon, float& dirE,
                   float& dirN, int& subtype);

// ---------- map (map.cpp): layer in X-Plane's map ----------
void MapInit();
void MapShutdown();

// ---------- weather lab (wxlab.cpp): hidden X-Plane cloud controls ----------
void WxLabShow();
void WxLabUpdate();                   // pre-flight-model loop: applies queued changes
void WxLabShutdown();

// ---------- ui (ui.cpp) ----------
void UiCreate();
void UiDestroy();
void UiShow();
void UiHide();
void UiRefresh();
void UiFeedShow();

}  // namespace tx

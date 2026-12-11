// TornadoXP - preview mode: place a tornado near the aircraft and fly a scripted camera around it
// (also the camera and storm weather of feed mode: scenarios and live mode).
#include "tornadoxp.h"
#include "xpweather.h"

#include "XPLMCamera.h"
#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"
#include "XPLMScenery.h"
#include "XPLMUtilities.h"
#include "XPLMWeather.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <fstream>
#include <sstream>
#include <vector>

namespace tx {

// One weather report in the storm cell, read from art/storm_cell.txt. Positions are km from
// the tornado (east, north); heights are metres above the tornado's ground.
struct CellLayer { float type, cover, base, top; };
struct CellRecord {
    float eastKm = 0, northKm = 0, radiusNm = 6, precip = 0;
    std::vector<CellLayer> layers;
};

static std::vector<CellRecord> LoadCell() {
    std::vector<CellRecord> out;
    std::ifstream in(std::filesystem::path(ArtLiveDir()) / "storm_cell.txt");
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        CellRecord r;
        if (!(ls >> r.eastKm >> r.northKm >> r.radiusNm >> r.precip)) continue;
        CellLayer l;
        while (r.layers.size() < 3 && (ls >> l.type >> l.cover >> l.base >> l.top)) r.layers.push_back(l);
        if (!r.layers.empty()) out.push_back(r);
    }
    return out;
}

// ---------------------------------------------------------------- storm sky (X-Plane weather)
// Weather calls are only allowed from the pre-flight-loop callback, so UI actions
// just raise a flag and PreviewUpdate does the work.
static bool sWxActive = false, sWxWantSet = false, sWxWantClear = false;
// XPLMEndWeatherUpdate's updateImmediately is meant for an initial setup: only the first send of a
// preview session forces it. Later re-sends (art reload, Weather Lab) and the clear on stop let
// X-Plane blend the change in at its next weather recalculation (1-2 minutes).
static bool sWxInitial = true;
static bool sSingleCell = false;  // Weather Lab: one big Cb report instead of the 39-report cell
static float sWxCheck = -1;  // seconds until we log what X-Plane actually did with our weather
// After X-Plane starts (or a new flight loads) the drawn clouds can stay stuck on the start-up weather
// although our reports are in; X-Plane's own "regenerate weather" command rebuilds them. Run once, a few
// seconds after the first storm send of each preview session.
static float sRegenIn = -1;
static bool sMaxRain = false;
// A scenario that asks for it (scenarios/<name>/weather.json "start_apply_now", user 2026-12-11: the Enid storm
// stayed a flat disc - the 20 s regenerate made no freeze, X-Plane never redrew it): at wx.start_regen_s the storms
// are sent again with "apply now" instead, which makes X-Plane rebuild its clouds (one 15-25 s freeze).
static bool sStartApplyNow = false;
static float sApplyNowIn = -1;
static bool sForceImmediate = false;  // the next send applies at once
// the "Rebuilding the weather" box (radarwin.cpp): 1 = shown, waiting for the send; 2 = sent, waiting for X-Plane's
// freeze (a frame gap of 2 s or more) to pass; hidden 1 s after it, or after 15 s if no freeze is seen
static int sNotice = 0;
static double sNoticeSent = 0, sNoticeStallEnd = 0, sNoticeLastFrame = 0;
static double WallS() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void NoticeHide() {
    if (sNotice) RebuildNoticeShow(false);
    sNotice = 0;
}  // a quick start's maximum rain: every storm's rainy reports at precip 1.0
// Radar mode: many storms appear over an outbreak and each new one needs a regenerate. At most one per
// wx.regen_min_s; a new storm within wx.regen_near_km may have one after wx.regen_near_min_s. The rest are sent
// at once (X-Plane draws them at the next regenerate) and wait here.
static double sElapsed = 0, sLastRegen = -1e9;
static std::set<int> sPendingRegen;
// X-Plane's weather at each mini storm (XPLMGetWeatherAtLocation is slow; dozens of far storms per send): reused
// for wx.mini_base_s
static std::map<int, std::pair<double, XPLMWeatherInfo_t>> sBaseCache;

static void WxReport() {
    char buf[300];
    XPLMDataRef src = XPLMFindDataRef("sim/weather/region/weather_source");
    float t[3] = {0}, c[3] = {0}, b[3] = {0};
    XPLMGetDatavf(XPLMFindDataRef("sim/weather/region/cloud_type"), t, 0, 3);
    XPLMGetDatavf(XPLMFindDataRef("sim/weather/region/cloud_coverage_percent"), c, 0, 3);
    XPLMGetDatavf(XPLMFindDataRef("sim/weather/region/cloud_base_msl_m"), b, 0, 3);
    std::snprintf(buf, sizeof buf,
                  "Weather check: source %d (0 preset, 1 real, 2 controlpad, 3 plugin); region layers "
                  "type/cover/base = %.1f/%.2f/%.0f, %.1f/%.2f/%.0f, %.1f/%.2f/%.0f",
                  src ? XPLMGetDatai(src) : -1, t[0], c[0], b[0], t[1], c[1], b[1], t[2], c[2], b[2]);
    Log(buf);
    // feed mode: what X-Plane actually holds at the focused storm (does the anvil layer survive?)
    const int f = StormsFocused();
    if (gState.feedMode && f >= 0) {
        const Storm& st = StormList()[f];
        XPLMWeatherInfo_t w{};
        w.structSize = sizeof w;
        XPLMGetWeatherAtLocation(st.wxLat, st.wxLon, st.elev + 500.0, &w);
        std::snprintf(buf, sizeof buf,
                      "Weather check at S%d: tropopause %.0f m MSL; layers type/cover/base-top m MSL = "
                      "%.0f/%.2f/%.0f-%.0f, %.0f/%.2f/%.0f-%.0f, %.0f/%.2f/%.0f-%.0f",
                      st.id, w.troposphere_alt, w.cloud_layers[0].cloud_type, w.cloud_layers[0].coverage,
                      w.cloud_layers[0].alt_base, w.cloud_layers[0].alt_top, w.cloud_layers[1].cloud_type,
                      w.cloud_layers[1].coverage, w.cloud_layers[1].alt_base, w.cloud_layers[1].alt_top,
                      w.cloud_layers[2].cloud_type, w.cloud_layers[2].coverage, w.cloud_layers[2].alt_base,
                      w.cloud_layers[2].alt_top);
        Log(buf);
    }
}

// A moving storm's weather is sent again every wx.move_resend_s, a little ahead of it (MotionWxCentre);
// X-Plane blends each change in by itself (no regenerate, which stalls the sim).
static float sWxMoveT = 0;
static bool sWxQuiet = false;  // routine move re-sends log one short line
static double sSentLat = 0, sSentLon = 0;  // storm centre at the last send (no lead)
static float sSentHdg = 0;                 // storm heading at the last send

// Reports are gathered first (including the slow XPLMGetWeatherAtLocation reads) and handed to X-Plane in one
// short Begin..End (WxFlush). X-Plane bug (2026-11-30, 2026-12-02 twice, crash dumps): an object loading on a
// worker thread while any plugin holds a weather update open trips XPLM's "XPLMBeginWeatherUpdate() called
// without matching XPLMEndWeatherUpdate()" check, whose error report re-runs the check until the stack
// overflows. Here: a new funnel card started loading the same frame the new-storm send opened its update.
// So the update stays open only while the ready reports are copied in, and never while our objects load
// (PreviewUpdate waits for ArtLoading / TornadoCardsLoading).
struct WxRec {
    double lat, lon, elev;
    XPLMWeatherInfo_t info;
};
static std::vector<WxRec> sWxOut;
static float sWxOpenMs = 0;  // how long the last update was open
static void WxPut(double lat, double lon, double elev, const XPLMWeatherInfo_t& w) { sWxOut.push_back({lat, lon, elev, w}); }
static void WxFlush(int immediate) {
    const auto t0 = std::chrono::steady_clock::now();
    gWx.Begin();
    for (WxRec& r : sWxOut) gWx.SetAt(r.lat, r.lon, r.elev, &r.info);
    gWx.End(0, immediate);
    sWxOpenMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    sWxOut.clear();
}

// The weather at a storm's location, ready to be reused for its reports: our cloud layers replace X-Plane's.
static XPLMWeatherInfo_t BaseInfo(double lat, double lon, double elev) {
    XPLMWeatherInfo_t w{};
    w.structSize = sizeof w;
    XPLMGetWeatherAtLocation(lat, lon, elev + 500.0, &w);
    w.structSize = sizeof w;
    // On a read, pressure_alt is the pressure at the queried altitude; on a set it is taken as the
    // station's QNH (it raised the local QNH from 1013.6 to 1050.8 hPa in the 2026-11-30 test).
    // 0 = "use sea-level pressure instead" (XPLMWeather.h), i.e. the pressure_sl we just read.
    w.pressure_alt = 0;
    w.cloud_layers[0].cloud_type = Tune("wx.cloud_type", 3);  // 3 = cumulonimbus
    w.cloud_layers[0].coverage = Tune("wx.coverage", 1.0f);
    w.cloud_layers[0].alt_base = float(elev + Tune("cloud_base", 950) + Tune("wx.base_offset", 40));
    w.cloud_layers[0].alt_top = float(elev + Tune("wx.tops", 12000));
    for (int i = 1; i < XPLM_NUM_CLOUD_LAYERS; ++i) w.cloud_layers[i].coverage = 0;
    w.visibility = Tune("wx.visibility", 15000);
    w.precip_rate = Tune("wx.precip", 0.0f);
    w.radius_nm = Tune("wx.radius_nm", 20);
    // Layers above a report's vertical limit are dropped (and leave their slot to real weather): keep the
    // whole storm (anvil to 16.5 km above ground) under it, with room for high ground.
    w.max_altitude_msl_ft = Tune("wx.max_alt_ft", 65000);
    w.age = 0;
    // X-Plane derives the tropopause itself when given 0 (typically 11-13 km over the plains) and drops cloud
    // layers above it: our anvil layer (13.4-16 km above ground) vanished and the storms became flat-topped
    // boxes (2026-12-02). So it is set high enough for the anvil; wx.tropopause_agl 0 = X-Plane's own.
    {
        static bool logged = false;
        if (!logged) {
            logged = true;
            char b[120];
            std::snprintf(b, sizeof b, "Storm sky: X-Plane's own tropopause here: %.0f m MSL", w.troposphere_alt);
            Log(b);
        }
    }
    const float tropo = Tune("wx.tropopause_agl", 16600);
    w.troposphere_alt = tropo > 0 ? float(elev + tropo) : 0.0f;
    return w;
}

// One storm's cell (art/storm_cell.txt, laid out for a storm moving toward wx.layout_heading, 060) turned to
// heading hdg. lite: only the core, the two rainy flanks and the first two anvil reports (far storms).
// others: the other storms' centres. An anvil report (empty lower layer) landing within wx.anvil_clear_km of
// another storm is left out: X-Plane gives each spot to its nearest report, so it emptied that storm's tower
// below the anvil and split it in two (2026-12-02, storms 45 km apart, each anvil fan reaching 60 km).
static int AddCell(const std::vector<CellRecord>& cell, const XPLMWeatherInfo_t& w, double lat, double lon,
                   double elev, float hdg, int level, const std::vector<LatLon>* others = nullptr, int* skipped = nullptr,
                   float precipMul = 1.0f) {
    const double rot = (hdg - Tune("wx.layout_heading", 60)) * 3.14159265 / 180.0;
    const double cr = std::cos(rot), sr = std::sin(rot);
    const double mPerDegLat = 111320.0, mPerDegLon = 111320.0 * std::cos(lat * 3.14159265 / 180.0);
    int n = 0;
    for (size_t k = 0; k < cell.size(); ++k) {
        if (level == 1 && !(k == 0 || k == 1 || k == 6 || k == 7 || k == 8)) continue;  // lite
        if (level == 2 && k != 0) continue;                                               // mini: the tower only
        const CellRecord& r = cell[k];
        XPLMWeatherInfo_t rw = w;  // same temperatures, pressure, winds as the storm's location
        for (int i = 0; i < XPLM_NUM_CLOUD_LAYERS; ++i) {
            if (i < int(r.layers.size())) {
                const CellLayer& L = r.layers[i];
                rw.cloud_layers[i].cloud_type = L.type;
                rw.cloud_layers[i].coverage = std::clamp(L.cover * Tune("wx.cover_scale", 1.0f), 0.0f, 1.0f);
                rw.cloud_layers[i].alt_base = float(elev + L.base);
                rw.cloud_layers[i].alt_top = float(elev + L.base + (L.top - L.base) * Tune("wx.tops_scale", 1.0f));
            } else {
                rw.cloud_layers[i].coverage = 0;
            }
        }
        rw.precip_rate = std::clamp(r.precip * Tune("wx.precip_scale", 1.0f) * precipMul, 0.0f, 1.0f);
        rw.radius_nm = r.radiusNm * Tune("wx.radius_scale", 1.0f);
        const double e = r.eastKm * cr + r.northKm * sr, nn = -r.eastKm * sr + r.northKm * cr;
        const double rLat = lat + nn * 1000.0 / mPerDegLat, rLon = lon + e * 1000.0 / mPerDegLon;
        if (others && (r.layers.empty() || r.layers[0].cover < 0.05f)) {
            bool clash = false;
            for (const LatLon& o : *others)
                if (DistKm(o.first, o.second, lat, lon) > 1.0 &&
                    DistKm(o.first, o.second, rLat, rLon) < Tune("wx.anvil_clear_km", 30))
                    clash = true;
            if (clash) {
                if (skipped) ++*skipped;
                continue;
            }
        }
        WxPut(rLat, rLon, elev, rw);
        ++n;
    }
    return n;
}

// The deck over the tornado: a report like the main tower, unlowered, that the particle wall cloud's top
// reaches into (without it the open sky over the tornado showed the wall cloud's whole bowl).
static void AddDeck(const std::vector<CellRecord>& cell, const XPLMWeatherInfo_t& w, double lat, double lon, double elev) {
    XPLMWeatherInfo_t rw = w;
    const CellRecord& r = cell[0];
    const bool mesh = WallParticlesWanted();
    const float lower = mesh ? Tune("wallmesh.deck_lower", 0) : Tune("wall.xp_lower", 220);
    for (int i = 0; i < XPLM_NUM_CLOUD_LAYERS; ++i) {
        if (i < int(r.layers.size())) {
            const CellLayer& L = r.layers[i];
            rw.cloud_layers[i].cloud_type = L.type;
            rw.cloud_layers[i].coverage = std::clamp(Tune("wall.xp_cover", 1.0f), 0.0f, 1.0f);
            rw.cloud_layers[i].alt_base = float(elev + L.base - (i == 0 ? lower : 0.0f));
            rw.cloud_layers[i].alt_top = float(elev + L.top);
        } else {
            rw.cloud_layers[i].coverage = 0;
        }
    }
    rw.precip_rate = 0;
    rw.radius_nm = mesh ? Tune("wallmesh.deck_nm", 2.5f) : Tune("wall.xp_nm", 0.7f);
    WxPut(lat, lon, elev, rw);
}

// Turn the layout toward the storm's heading. X-Plane's own blend copes with small changes but not a big swing
// of the layout (a 60 deg turn left a thin fragmented remnant with high bases until a regenerate, 2026-12-02).
// So a big turn is applied at once and regenerated like a fresh start; smaller turns step the layout a little
// per send (the re-send check keeps sending while it lags the storm's heading).
static float StepHeading(float sent, float want, bool initial) {
    const float diff = std::remainder(want - sent, 360.0f);
    if (initial || sent < 0) return want;
    if (std::fabs(diff) >= Tune("wx.turn_regen_deg", 30) && !gState.radarMode) {  // radar motion wobbles: step instead
        sWxInitial = true;  // immediate + regenerate
        char tb[120];
        std::snprintf(tb, sizeof tb, "Storm sky: turned %.0f deg, applying at once and regenerating", diff);
        Log(tb);
        return want;
    }
    const float step = Tune("wx.turn_step_deg", 10);
    return std::fmod(sent + std::clamp(diff, -step, step) + 360.0f, 360.0f);
}

// Finish a weather update. "Apply at once" (updateImmediately) makes X-Plane rebuild its whole cloud field and
// reload its real weather: a 15-25 s freeze (2026-12-05, Log.txt). Scenario / live: only the first send of a
// session (that start freezes anyway); every later change blends in over X-Plane's own 1-2 min, and X-Plane's
// regenerate command is never used. The preview (a Debug tool) keeps both for its big jumps and turns.
static bool sWxFirst = true;  // the next send is the first of this session
static void WxEnd() {
    if (sForceImmediate) {
        sForceImmediate = false;
        WxFlush(1);
        Log("Storm sky: applied at once (scenario start) - X-Plane rebuilds its clouds");
        if (sNotice) {
            sNotice = 2, sNoticeSent = sNoticeLastFrame = WallS();
            sNoticeStallEnd = sWxOpenMs >= 2000.0f ? sNoticeSent : 0;  // the freeze happened inside the send itself
        }
        sWxFirst = false;
        sWxInitial = false;
        sWxActive = true;
        sWxMoveT = 0;
        return;
    }
    // Scenario / live start (2026-12-07): an immediate first send right after Play Scenario's new flight raced
    // X-Plane's own real-weather load (it re-fetched and re-read its weather files just after) and X-Plane went on
    // drawing its real-weather clouds - a high deck, no tower, the wall cloud hanging far below - although its
    // weather data held our storms. A regenerate a few minutes later drew them. So the first send of a feed session
    // goes in without "apply now", and one regenerate follows after wx.start_regen_s, once X-Plane holds the storms
    // (still a single freeze at the start). wx.start_regen 0: the old immediate first send.
    if (sWxInitial && sWxFirst && gState.feedMode && Tune("wx.start_regen", 1) > 0.5f) {
        WxFlush(0);
        char b[160];
        if (sStartApplyNow) {
            sApplyNowIn = Tune("wx.start_regen_s", 20);
            std::snprintf(b, sizeof b, "Storm sky: first send of the session; sending again with apply now in %.0f s so X-Plane draws the storms",
                          sApplyNowIn);
        } else {
            sRegenIn = Tune("wx.start_regen_s", 20);
            std::snprintf(b, sizeof b, "Storm sky: first send of the session; regenerating X-Plane's weather in %.0f s so it draws the storms",
                          sRegenIn);
        }
        Log(b);
        sWxFirst = false;
        sWxInitial = false;
        sWxActive = true;
        sWxMoveT = 0;
        return;
    }
    const bool now = sWxInitial && (sWxFirst || !gState.feedMode || Tune("wx.mid_immediate", 0) > 0.5f);
    WxFlush(now ? 1 : 0);
    if (now) {
        Log(sWxFirst ? "Storm sky: initial setup, applied immediately" : "Storm sky: applied immediately");
        if (!gState.feedMode && Tune("wx.regen", 1) > 0.5f) sRegenIn = Tune("wx.regen_delay", 3.0f);
    } else if (sWxInitial) {
        Log("Storm sky: sent without a rebuild (X-Plane blends it in, no freeze)");
    }
    sWxFirst = false;
    sWxInitial = false;
    sWxActive = true;
    sWxMoveT = 0;
}

static void WxApply() {
    double lat, lon, elev;
    MotionWxCentre(lat, lon, elev);
    {
        double e;
        MotionStormGeo(sSentLat, sSentLon, e);
    }
    sSentHdg = StepHeading(sSentHdg, MotionHeadingTo(), sWxInitial);
    XPLMWeatherInfo_t w = BaseInfo(lat, lon, elev);
    std::vector<CellRecord> cell = LoadCell();
    sWxOut.clear();
    if (sSingleCell) w.radius_nm = Tune("wx.single_radius_nm", 5);
    if (cell.empty() || sSingleCell) {
        WxPut(lat, lon, elev, w);  // fallback: one uniform cell
    } else {
        AddCell(cell, w, lat, lon, elev, sSentHdg, 0);
        if (Tune("wall.xp", 1) > 0.5f || WallParticlesWanted()) {
            double dLat, dLon, dElev;  // over the tornado itself (with the same lead), not the storm centre
            MotionWxCentre(dLat, dLon, dElev, true);
            AddDeck(cell, w, dLat, dLon, elev);
        }
    }
    WxEnd();
    if (sWxQuiet) {
        char mb[120];
        std::snprintf(mb, sizeof mb, "Storm sky: moved, re-sent at %.4f, %.4f, layout heading %03.0f (open %.1f ms)", lat,
                      lon, sSentHdg, sWxOpenMs);
        Log(mb);
        sWxQuiet = false;
        return;
    }
    if (Tune("wx.check", 0) > 0.5f) sWxCheck = 20.0f;  // diagnostic: its weather read costs a re-read of X-Plane's files
    char buf[160];
    if (cell.empty() || sSingleCell)
        std::snprintf(buf, sizeof buf, "Storm sky set: one uniform cell, radius %.0f nm (open %.1f ms)", w.radius_nm, sWxOpenMs);
    else
        std::snprintf(buf, sizeof buf, "Storm sky set: storm cell from %d weather reports (open %.1f ms)", int(cell.size()), sWxOpenMs);
    Log(buf);
}

// Feed mode: one update holding every storm's cell. The nearest wx.full_storms get the full cell, the rest a
// lite one (radar mode: the next wx.lite_storms lite, the rest a one-report mini cell); at most wx.max_reports
// in all; storms beyond wx.max_range_km (radar mode: the radar weather range) are left out.
static double WxRangeKm() { return gState.radarMode ? RadarWeatherRangeNm() * 1.852 : Tune("wx.max_range_km", 200); }
static size_t sSentStorms = 0;
static std::vector<int> sSentIds;  // storms in the last send
static void WxApplyFeed() {
    std::vector<CellRecord> cell = LoadCell();
    std::vector<Storm>& storms = StormList();
    double aLat, aLon, aElev;
    AircraftGeo(aLat, aLon, aElev);
    std::vector<Storm*> order;
    for (Storm& s : storms)
        if (!s.noCloud) order.push_back(&s);  // (historical: a storm made for a path next to another storm has no cloud)
    // Who gets the full cells first: storms with a tornado warning or a tornado down, then the focused storm
    // (the camera's), then the rest by distance from the aircraft (2026-12-03: a warned storm 137 km out had
    // ~25 nearer storms ahead of it and got only a one-report mini cell)
    const int focusId = StormsFocused() >= 0 ? storms[size_t(StormsFocused())].id : -1;
    auto rank = [&](const Storm* s) {
        const bool tor = s->stage == TorStage::Touchdown || s->stage == TorStage::OnGround || s->stage == TorStage::RopeOut;
        return s->warned || tor ? 0 : s->id == focusId ? 1 : 2;
    };
    std::sort(order.begin(), order.end(), [&](const Storm* a, const Storm* b) {
        if (rank(a) != rank(b)) return rank(a) < rank(b);
        return DistKm(aLat, aLon, a->lat, a->lon) < DistKm(aLat, aLon, b->lat, b->lon);
    });
    const int fullN = int(Tune("wx.full_storms", 3)), maxReports = int(Tune("wx.max_reports", 60));
    const double maxKm = WxRangeKm();
    const int liteN = gState.radarMode ? int(Tune("wx.lite_storms", 3)) : 1 << 20;
    // A storm that appears mid-session is not built by X-Plane's own blend (2026-12-02: its reports arrived,
    // no cloud formed until a regenerate). So a new storm makes the send immediate and regenerates
    // (radar mode: within the regenerate limits; otherwise it waits in sPendingRegen).
    std::vector<int> ids;  // every storm in range, sent or not (one left out by the budget is not "new" each time)
    std::vector<int> fresh;
    double freshKm = 1e9;
    for (const Storm* s : order) {
        const double dk = DistKm(aLat, aLon, s->lat, s->lon);
        if (dk > maxKm) continue;
        ids.push_back(s->id);
        if (!sWxInitial && std::find(sSentIds.begin(), sSentIds.end(), s->id) == sSentIds.end()) {
            fresh.push_back(s->id);
            freshKm = std::min(freshKm, dk);
        }
    }
    if (!fresh.empty()) {
        char nb[200];
        const double since = sElapsed - sLastRegen;
        const bool allowed = !gState.radarMode || since >= Tune("wx.regen_min_s", 900) ||
                             (freshKm <= Tune("wx.regen_near_km", 75) && since >= Tune("wx.regen_near_min_s", 180));
        if (allowed) {
            std::snprintf(nb, sizeof nb, "Storm sky: %zu new storm%s (nearest S%d, %.0f km)",
                          fresh.size(), fresh.size() == 1 ? "" : "s", fresh.front(), freshKm);
            sWxInitial = true;
            sPendingRegen.clear();
        } else {
            for (int id : fresh) sPendingRegen.insert(id);
            const double wait = Tune("wx.regen_min_s", 900) - since;
            std::snprintf(nb, sizeof nb, "Storm sky: %zu new storm%s (nearest %.0f km) sent, drawn at the next regenerate (in %.0f min)",
                          fresh.size(), fresh.size() == 1 ? "" : "s", freshKm, std::max(0.0, wait / 60.0));
        }
        Log(nb);
    }
    const bool initial = sWxInitial;
    int reports = 0, full = 0, lite = 0, mini = 0, sent = 0, skipped = 0;
    // every storm's led centre first, so anvil reports can keep clear of the other towers
    auto ledCentre = [&](const Storm& s, double& la, double& lo) {
        const double lead = s.speedKt * 0.514444 * FeedRate() * Tune("wx.move_lead_s", 90);
        const double to = std::fmod(s.dirFrom + 180.0, 360.0) * 3.14159265 / 180.0;
        la = s.lat;
        lo = s.lon;
        OffsetLatLon(la, lo, lead * std::sin(to), lead * std::cos(to));
    };
    std::vector<LatLon> centres;
    for (const Storm* s : order) {
        double la, lo;
        ledCentre(*s, la, lo);
        centres.push_back({la, lo});
    }
    sWxOut.clear();
    for (size_t i = 0; i < order.size() && !cell.empty(); ++i) {
        Storm& s = *order[i];
        s.wxSent = false;
        if (DistKm(aLat, aLon, s.lat, s.lon) > maxKm) continue;
        const bool isFull = int(i) < fullN;
        const int level = isFull ? 0 : int(i) < fullN + liteN ? 1 : 2;
        const int need = level == 0 ? int(cell.size()) + 1 : level == 1 ? 6 : 1;
        if (reports + need > maxReports) continue;
        const float hdg = float(std::fmod(s.dirFrom + 180.0f, 360.0f));
        s.wxHdg = StepHeading(s.wxHdg, hdg, initial);
        // lead: about X-Plane's blend time of travel ahead (scenario speed-up included)
        const double lead = s.speedKt * 0.514444 * FeedRate() * Tune("wx.move_lead_s", 90);
        const double to = hdg * 3.14159265 / 180.0;
        double cLat = s.lat, cLon = s.lon, tLat = s.torLat, tLon = s.torLon;
        OffsetLatLon(cLat, cLon, lead * std::sin(to), lead * std::cos(to));
        OffsetLatLon(tLat, tLon, lead * std::sin(to), lead * std::cos(to));
        XPLMWeatherInfo_t w;
        auto bc = sBaseCache.find(s.id);
        // XPLMGetWeatherAtLocation makes X-Plane re-read its weather files (~1 s, 2026-12-05): each storm's base
        // weather (temperature, wind, pressure; our clouds replace X-Plane's) is reused for wx.base_s
        if (bc != sBaseCache.end() && sElapsed - bc->second.first < Tune("wx.base_s", 600)) {
            w = bc->second.second;
        } else {
            w = BaseInfo(cLat, cLon, s.elev);
            sBaseCache[s.id] = {sElapsed, w};
        }
        // radar storms: rain follows the radar's reflectivity (rain rate grows ~10x per 16 dBZ), so X-Plane's
        // NEXRAD shows red cores where the real radar did; radar.precip_ref_mul at radar.precip_ref_dbz
        float precipMul = 1.0f;
        if (s.radarId && s.maxDbz > 0)
            precipMul = std::clamp(Tune("radar.precip_ref_mul", 2.5f) *
                                       std::pow(10.0f, (s.maxDbz - Tune("radar.precip_ref_dbz", 60)) / 16.0f),
                                   Tune("radar.precip_min_mul", 0.2f), Tune("radar.precip_max_mul", 3.0f));
        if (sMaxRain) precipMul = 1000.0f;  // clamped to 1.0 per report: the cell's rainy reports at maximum
        reports += AddCell(cell, w, cLat, cLon, s.elev, s.wxHdg, level, &centres, &skipped, precipMul);
        if (level < 2) {  // the deck over the tornado (a mini cell is only the tower)
            AddDeck(cell, w, tLat, tLon, s.elev);
            ++reports;
        }
        s.wxFull = isFull;
        s.wxSent = true;
        s.wxLat = cLat;
        s.wxLon = cLon;
        s.wxCoreNm = cell[0].radiusNm * Tune("wx.radius_scale", 1.0f);
        (level == 0 ? full : level == 1 ? lite : mini)++;
        ++sent;
    }
    if (sent == 0) {  // nothing to show yet: clear, and keep the next real send an initial (immediate) one
        WxFlush(0);
        sWxActive = true;
        sWxMoveT = 0;
    } else {
        WxEnd();
        if (Tune("wx.check", 0) > 0.5f) sWxCheck = 25.0f;  // diagnostic: log what X-Plane holds at the focused storm
    }
    for (auto it = sBaseCache.begin(); it != sBaseCache.end();)  // storms long gone
        it = sElapsed - it->second.first > 1800 ? sBaseCache.erase(it) : std::next(it);
    sSentStorms = gState.radarMode ? ids.size() : storms.size();
    sSentIds = ids;
    char buf[220];
    std::snprintf(buf, sizeof buf,
                  "Storm sky: %d storm%s sent (%d full, %d lite, %d mini), %d reports, %d anvil reports left out (open %.1f ms)",
                  sent, sent == 1 ? "" : "s", full, lite, mini, reports, skipped, sWxOpenMs);
    Log(buf);
    sWxQuiet = false;
}

static void WxClear() {
    sWxOut.clear();
    WxFlush(0);  // non-incremental with no records = remove everything we set (blends out)
    sWxActive = false;
    sWxCheck = -1;
    Log("Storm sky removed (fades out at X-Plane's next weather recalculation)");
}

static bool  sActive = false, sCam = false, sAuto = false;
static float sAz = 170.0f;     // heading from the tornado toward the camera (deg, 180 = camera south of it)
static float sDist = 4300.0f;  // m from look-at point
static float sAgl = 2.0f;      // camera height above ground (m)
static float sLookUp = 0.0f;   // extra height of the look-at point (m), for the whole-storm view
static int   sView = ViewChaser;
static XPLMProbeRef sProbe = nullptr;
static bool  sViewAfterArt = false;

static XPLMDataRef Dref(const char* n) { return XPLMFindDataRef(n); }

static double GroundAt(double x, double z, double yHint) {
    if (!sProbe) sProbe = XPLMCreateProbe(xplm_ProbeY);
    XPLMProbeInfo_t info{};
    info.structSize = sizeof info;
    if (XPLMProbeTerrainXYZ(sProbe, float(x), float(yHint), float(z), &info) == xplm_ProbeHitTerrain)
        return info.locationY;
    return yHint;
}

static int CamFunc(XPLMCameraPosition_t* pos, int losing, void*) {
    if (losing || !pos) {
        sCam = false;
        return 0;
    }
    double tx, ty, tz;
    if (TornadoExists()) {
        TornadoTargetLocal(tx, ty, tz);
    } else {  // feed mode before the first storm: look at the aircraft
        tx = XPLMGetDatad(Dref("sim/flightmodel/position/local_x"));
        ty = XPLMGetDatad(Dref("sim/flightmodel/position/local_y"));
        tz = XPLMGetDatad(Dref("sim/flightmodel/position/local_z"));
    }
    ty += sLookUp;
    double az = sAz * 3.14159265 / 180.0;
    double cx = tx + std::sin(az) * sDist;
    double cz = tz - std::cos(az) * sDist;
    double cy = GroundAt(cx, cz, ty) + sAgl;
    double dx = tx - cx, dy = ty - cy, dz = tz - cz;
    pos->x = float(cx);
    pos->y = float(cy);
    pos->z = float(cz);
    pos->heading = float(std::atan2(dx, -dz) * 180.0 / 3.14159265);
    pos->pitch = float(std::atan2(dy, std::hypot(dx, dz)) * 180.0 / 3.14159265);
    pos->roll = 0;
    pos->zoom = 1;
    return 1;
}

static void TakeCamera() {
    XPLMControlCamera(xplm_ControlCameraForever, CamFunc, nullptr);
    sCam = true;
}
// false: this session leaves X-Plane's camera alone (Go Live, Radar Station) until a view is asked for
static bool sWantCam = true;
static void ApplyView(View v);

bool PreviewActive() { return sActive; }
bool PreviewAutoOrbit() { return sAuto; }

void PreviewSetView(View v) {  // a view asked for by the user: the camera follows from now on
    sWantCam = true;
    ApplyView(v);
}
static void ApplyView(View v) {
    sView = v;
    sLookUp = 0;
    switch (v) {
        case ViewChaser: sAz = 170; sDist = 4300; sAgl = 2; break;
        case ViewAircraft: sAz = 270; sDist = 6000; sAgl = 610; break;  // 2,000 ft AGL
        case ViewClose: sAz = 210; sDist = std::max(700.0f, TornadoSizeHint() * 2.2f + 300.0f); sAgl = 215; break;
        case ViewStorm:  // far enough back to frame the whole cumulonimbus
            sAz = Tune("view.storm_az", 200);
            sDist = Tune("view.storm_dist", 30000);
            sAgl = Tune("view.storm_agl", 1500);
            sLookUp = Tune("view.storm_look_up", 3500);
            break;
    }
    if (sActive && !sCam && sWantCam) TakeCamera();
}

// Wind test (flight effects): the preview tornado test.dist_m ahead of the nose, coming straight at the aircraft at
// speedKt (Debug window speed button; test.speed_kt by default).
void PreviewWindTest(float speedKt) {
    if (gState.feedMode) FeedModeStop();
    if (!ArtEnsureLoaded()) {
        Log("Wind test not started: art failed to load");
        return;
    }
    const double x = XPLMGetDatad(Dref("sim/flightmodel/position/local_x"));
    const double y = XPLMGetDatad(Dref("sim/flightmodel/position/local_y"));
    const double z = XPLMGetDatad(Dref("sim/flightmodel/position/local_z"));
    const float hdg = XPLMGetDataf(Dref("sim/flightmodel/position/psi"));
    const double psi = hdg * 3.14159265 / 180.0, dist = Tune("test.dist_m", 2000);
    const double px = x + std::sin(psi) * dist, pz = z - std::cos(psi) * dist;
    double lat, lon, alt;
    XPLMLocalToWorld(px, GroundAt(px, pz, y), pz, &lat, &lon, &alt);
    TornadoPlaceAt(lat, lon, alt);
    MotionReset();                   // the storm starts again from the new spot
    gState.moveDirFrom = std::fmod(hdg + 360.0f, 360.0f);  // it comes from straight ahead of the nose...
    gState.moveKt = speedKt;                               // ...toward the aircraft (0: it stays put)
    gState.moveOn = true;
    if (sActive) {
        PreviewStormJumped();
    } else {
        PreviewStart();
    }
    char b[160];
    std::snprintf(b, sizeof b, "Wind test: tornado %.1f km ahead (heading %03.0f), coming at you at %.0f kt",
                  dist / 1000.0, hdg, gState.moveKt);
    Log(b);
}

void PreviewStart(bool camera) {
    if (sActive) return;
    sWantCam = camera;
    if (!ArtEnsureLoaded()) {
        Log("Preview not started: art failed to load");
        return;
    }
    if (!gState.feedMode && !TornadoExists()) {
        double x = XPLMGetDatad(Dref("sim/flightmodel/position/local_x"));
        double y = XPLMGetDatad(Dref("sim/flightmodel/position/local_y"));
        double z = XPLMGetDatad(Dref("sim/flightmodel/position/local_z"));
        double psi = XPLMGetDataf(Dref("sim/flightmodel/position/psi")) * 3.14159265 / 180.0;
        double px = x + std::sin(psi) * 4000.0, pz = z - std::cos(psi) * 4000.0;  // 4 km ahead of the nose
        double gy = GroundAt(px, pz, y);
        double lat, lon, alt;
        XPLMLocalToWorld(px, gy, pz, &lat, &lon, &alt);
        TornadoPlaceAt(lat, lon, alt);
    }
    sActive = true;
    sWxInitial = true;  // first weather send of this session may apply immediately
    sWxFirst = true;
    sWxWantClear = false;  // a clear queued by a stop just before (restart): this session's send replaces it anyway
    sSentStorms = 0;
    sSentIds.clear();
    sPendingRegen.clear();
    sLastRegen = -1e9;
    sWxMoveT = 0;
    sViewAfterArt = ArtLiveDir().empty();  // objects load asynchronously; the tornado appears when they arrive
    if (gState.stormSky) sWxWantSet = true;
    ApplyView(static_cast<View>(sView));
    if (sWantCam) TakeCamera();
    Log(sWantCam ? "Preview started" : "Preview started (camera left alone)");
}

void PreviewStop() {
    if (sCam) XPLMDontControlCamera();
    sCam = false;
    sActive = false;
    sAuto = false;
    sWxWantSet = false;
    if (sWxActive) sWxWantClear = true;
    TornadoRemoveAll();
    MotionReset();
    if (sProbe) XPLMDestroyProbe(sProbe);
    sProbe = nullptr;
    sRegenIn = -1;
    sMaxRain = false;
    sStartApplyNow = false;
    sApplyNowIn = -1;
    sForceImmediate = false;
    NoticeHide();
    Log("Preview stopped");
}

void PreviewReleaseCamera() {
    if (sCam) XPLMDontControlCamera();
    sCam = false;
}

void PreviewOrbit(float deg) { sAz = std::fmod(sAz + deg + 360.0f, 360.0f); if (sActive && !sCam) TakeCamera(); }
void PreviewZoom(float f) { sDist = std::clamp(sDist * f, 150.0f, 80000.0f); if (sActive && !sCam) TakeCamera(); }
void PreviewRaise(float m) { sAgl = std::clamp(sAgl + m, 2.0f, 12000.0f); if (sActive && !sCam) TakeCamera(); }
void PreviewToggleAutoOrbit() { sAuto = !sAuto; if (sActive && !sCam) TakeCamera(); }

void PreviewUpdate(float dt) {
    if (sActive && sAuto && sCam) sAz = std::fmod(sAz + 4.0f * dt + 360.0f, 360.0f);
    // The storm cell comes from the loaded art (storm_cell.txt): wait for the first async load.
    // Never open a weather update while one of our objects is loading (see WxFlush): wait for it.
    static bool waiting = false;
    static float waitS = 0;
    const bool loading = (sWxWantSet || sWxWantClear) && (ArtLoading() || TornadoCardsLoading());
    if (loading) {
        if (!waiting) Log("Storm sky: waiting for an object to finish loading before updating the weather");
        waiting = true;
        waitS += dt;
    } else if (waiting) {
        char wb[100];
        std::snprintf(wb, sizeof wb, "Storm sky: loading done after %.1f s, updating the weather", waitS);
        Log(wb);
        waiting = false;
        waitS = 0;
    }
    if (!loading && sWxWantSet && !ArtLiveDir().empty()) {
        sWxWantSet = false;
        if (sActive && gState.feedMode) WxApplyFeed();
        else if (sActive && TornadoExists()) WxApply();
    }
    if (!loading && sWxWantClear) {
        sWxWantClear = false;
        if (sWxActive) WxClear();
    }
    if (sWxCheck > 0 && (sWxCheck -= dt) <= 0) WxReport();
    // Send the storm's weather again every wx.move_min_s (90 s, about X-Plane's blend time) while it has
    // moved at least wx.move_resend_m or its layout lags its heading by wx.move_resend_deg (turns step
    // wx.turn_step_deg per send). Faster re-sends restart X-Plane's blend before it finishes: at 60 kt with
    // 39 s re-sends the drawn cloud trailed the tornado until the forward edge reached it (2026-12-02).
    if (gState.feedMode) {
        // feed: every 90 s (X-Plane's blend time) while there are storms; a little sooner when storms come
        // or go; and while any storm's layout still lags its heading
        if (sActive && gState.stormSky && !sWxWantSet) {
            sWxMoveT += dt;
            const auto& st = StormList();
            bool lag = false;
            for (const Storm& s : st)
                if (s.wxHdg >= 0 && std::fabs(std::remainder(std::fmod(s.dirFrom + 180.0f, 360.0f) - s.wxHdg, 360.0f)) >=
                                        Tune("wx.move_resend_deg", 2))
                    lag = true;
            size_t count = st.size();
            if (gState.radarMode) {  // only storms in the weather range count
                double aLat, aLon, aElev;
                AircraftGeo(aLat, aLon, aElev);
                count = 0;
                for (const Storm& s : st)
                    if (DistKm(aLat, aLon, s.lat, s.lon) <= WxRangeKm()) ++count;
            }
            const bool changed = count != sSentStorms;
            if ((sWxMoveT >= Tune("wx.move_min_s", 90) && (!st.empty() || lag)) ||
                (changed && sWxMoveT >= Tune("wx.change_min_s", 20))) {
                sWxQuiet = true;
                sWxWantSet = true;
            }
        }
    } else if (sActive && sWxActive && gState.stormSky && !sWxWantSet) {
        sWxMoveT += dt;
        double la, lo, e;
        MotionStormGeo(la, lo, e);
        const double moved = std::hypot((la - sSentLat) * 111320.0,
                                        (lo - sSentLon) * 111320.0 * std::cos(la * 3.14159265 / 180.0));
        const float turn = std::fabs(std::remainder(MotionHeadingTo() - sSentHdg, 360.0f));
        if (sWxMoveT >= Tune("wx.move_min_s", 90) &&
            (moved >= Tune("wx.move_resend_m", 300) || turn >= Tune("wx.move_resend_deg", 2))) {
            sWxQuiet = true;
            sWxWantSet = true;
        }
    }
    sElapsed += dt;
    // storms that waited for a regenerate: when the slot opens (or a near one's shorter slot), send at once
    if (!sPendingRegen.empty() && sActive && gState.feedMode && !sWxWantSet) {
        const double since = sElapsed - sLastRegen;
        double nearKm = 1e9;
        double aLat, aLon, aElev;
        AircraftGeo(aLat, aLon, aElev);
        for (const Storm& s : StormList())
            if (sPendingRegen.count(s.id)) nearKm = std::min(nearKm, DistKm(aLat, aLon, s.lat, s.lon));
        if (nearKm > 1e8) {
            sPendingRegen.clear();  // they are gone
        } else if (since >= Tune("wx.regen_min_s", 900) ||
                   (nearKm <= Tune("wx.regen_near_km", 75) && since >= Tune("wx.regen_near_min_s", 180))) {
            char pb[140];
            std::snprintf(pb, sizeof pb, "Storm sky: regenerating for %zu waiting storm%s (nearest %.0f km)", sPendingRegen.size(),
                          sPendingRegen.size() == 1 ? "" : "s", nearKm);
            Log(pb);
            sPendingRegen.clear();
            sWxInitial = true;
            sWxQuiet = false;
            sWxWantSet = true;
        }
    }
    if (sApplyNowIn > 0 && sApplyNowIn - dt <= 1.0f && !sNotice) {  // the box goes up 1 s before the send
        RebuildNoticeShow(true);
        sNotice = 1;
    }
    if (sApplyNowIn > 0 && (sApplyNowIn -= dt) <= 0 && sWxActive) {  // a scenario's apply-now start
        sForceImmediate = true;
        sWxWantSet = true;
    }
    if (sNotice == 2) {  // after the send: hide 1 s after X-Plane's freeze, or after 15 s without one
        const double now = WallS();
        if (now - sNoticeLastFrame >= 2.0) sNoticeStallEnd = now;
        sNoticeLastFrame = now;
        if ((sNoticeStallEnd > 0 && now - sNoticeStallEnd >= 1.0) || now - sNoticeSent >= 15.0) NoticeHide();
    }
    if (sRegenIn > 0 && (sRegenIn -= dt) <= 0 && sWxActive) {
        sLastRegen = sElapsed;
        if (XPLMCommandRef c = XPLMFindCommand("sim/operation/regen_weather")) {
            Log("Storm sky: regenerating X-Plane's weather so the drawn clouds pick up the storm");
            XPLMCommandOnce(c);
        }
    }
}

void PreviewStormSkyChanged() {
    if (!sActive) return;
    if (gState.stormSky) sWxWantSet = true;
    else if (sWxActive) sWxWantClear = true;
}

void PreviewSetSingleCell(bool on) {
    sSingleCell = on;
    Log(on ? "Storm sky: one big Cb report" : "Storm sky: 39-report cell");
    if (sActive && gState.stormSky) sWxWantSet = true;
}

void PreviewSetStartApplyNow(bool on) {
    sStartApplyNow = on;
    if (on) Log("Storm sky: this scenario's start applies the storms at once (weather.json)");
}

void PreviewSetMaxRain(bool on) {
    if (sMaxRain == on) return;
    sMaxRain = on;
    if (on) Log("Storm sky: maximum rain for every storm (quick start)");
    if (sActive && gState.stormSky) sWxWantSet = true;
}

void PreviewStormJumped() {  // a new place: apply at once (and regenerate) like a fresh start
    if (!sActive || !gState.stormSky) return;
    sWxInitial = true;
    sWxQuiet = false;
    sWxWantSet = true;
}

// A new aircraft or flight while a scenario or live mode runs (it keeps running): X-Plane may have reloaded its own
// weather, so the storms go in again the way a session starts - sent, then one regenerate after wx.start_regen_s
// once X-Plane holds them (see WxEnd: an immediate send right after a new flight raced X-Plane's weather load).
void PreviewFlightReloaded() {
    if (!sActive || !gState.stormSky) return;
    sWxInitial = true;
    sWxFirst = true;
    sWxQuiet = false;
    sSentStorms = 0;
    sSentIds.clear();
    sPendingRegen.clear();
    sLastRegen = -1e9;
    sRegenIn = -1;
    sApplyNowIn = -1;
    sForceImmediate = false;
    NoticeHide();
    sWxMoveT = 0;
    sWxWantSet = true;
    Log("Storm sky: new aircraft / flight - sending the storms again");
}

void PreviewResendStorm() {
    if (sActive && gState.stormSky) sWxWantSet = true;
}

void PreviewArtReloaded() {  // re-send the storm cell so live edits to storm_cell.txt show up
    if (sActive && gState.stormSky) sWxWantSet = true;
    if (sActive && sViewAfterArt) {  // first load: camera presets use view.* values from tornado.cfg
        sViewAfterArt = false;
        ApplyView(static_cast<View>(sView));
    }
}

// Plugin disable. Weather calls belong only in the pre-flight-loop callback (XPLMWeather.h), and
// our flight loop is gone by now, so no weather call is made here. "Stop preview" is the normal
// way out and clears the storm from the flight loop; if the plugin is disabled mid-preview, say so.
void PreviewShutdown() {
    const bool wxLeft = sWxActive;
    PreviewStop();
    sWxWantClear = false;
    if (wxLeft)
        Log("Plugin disabled during the preview: the storm's weather reports were not removed (the SDK only "
            "allows weather calls from the flight loop). Stop the preview before disabling TornadoXP.");
}

std::string PreviewDescribe() {
    if (!sActive) return "Preview off";
    if (!sCam) return "Camera released (use X-Plane's own views)";
    char buf[160];
    std::snprintf(buf, sizeof buf, "Camera %.1f km out, bearing %03.0f, %.0f ft AGL%s", sDist / 1000.0f,
                  std::fmod(sAz + 180.0f, 360.0f), sAgl * 3.281f, sAuto ? ", orbiting" : "");
    return buf;
}

}  // namespace tx

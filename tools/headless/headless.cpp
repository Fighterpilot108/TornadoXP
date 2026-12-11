// tornadoxp_headless: runs the plugin's real feed / radar / outlook gate / storms / brain code on a historical
// scenario WITHOUT X-Plane, so changes can be checked in seconds. X-Plane's functions are replaced by stand-ins
// (clock and aircraft datarefs, a flat terrain probe); the 3-D tornado, weather and camera modules by stubs that
// only count what they are asked to do.
//
//   tornadoxp_headless <repo> <scenario> <start ISO> <end ISO> <aircraft lat> <lon> [key=value ...] [--seeds N]
// key=value override tornado.cfg (e.g. brain.mode=1 brain.gate_min_prob=0.10). Scenarios replay their damage paths
// (historical) like the plugin; brain.scenario_dice=1 rolls brain.mode's dice instead. Writes <repo>/build/headless.log
// (every plugin log line, stamped with the sim time) and prints a summary; --seeds N then replays every brain
// decision of the run with N other dice in both modes for statistics.
#include "tornadoxp.h"
#include "brain.h"

#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"
#include "XPLMScenery.h"
#include "XPLMSound.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

// ---------------------------------------------------------------- harness state
static double gT = 0;                  // sim time, unix UTC
static double gAcLat = 0, gAcLon = 0;
static std::FILE* gLog = nullptr;
// Model of the plugin's weather sends (preview.cpp, which needs X-Plane): when X-Plane's weather would be rebuilt
// (sim/operation/regen_weather: a 15-25 s freeze with real weather). Same rules: a send every wx.move_min_s while
// there are storms (sooner when the count changes), a storm new to the sends rebuilds only within the limits
// (wx.regen_min_s, or wx.regen_near_km within wx.regen_near_min_s), otherwise it waits; PreviewStormJumped rebuilds.
struct WxModel {
    bool wantSet = true, initial = true;
    double moveT = 0, lastRegen = -1e9, elapsed = 0;
    std::set<int> sent, pending;
    size_t sentCount = 0;
    std::string why = "start";
    std::map<std::string, int> byWhy;
    std::vector<double> times;
} gWx;

static std::map<std::string, float> gTune;
struct Counters {
    int spawnedGate = 0, spawnedWarn = 0, warnStorm = 0, gateHeldMax = 0, decisions = 0, yes = 0, no = 0, upgraded = 0;
    int touchdown = 0, already = 0, ropeWarnEnd = 0, ropeLife = 0, endedBefore = 0, lateOver = 0, regens = 0;
    int stronger = 0, weaker = 0, cycleRolls = 0, cycleYes = 0, cycleScheduled = 0;
    int ef[6] = {};
} gC;
static std::vector<std::pair<tx::BrainIn, tx::BrainOut>> gDecisions;

static std::string HHMM(double t) {
    long long s = (long long)std::floor(t);
    s = ((s % 86400) + 86400) % 86400;
    char b[16];
    std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld", s / 3600, (s / 60) % 60, s % 60);
    return b;
}

// ---------------------------------------------------------------- what the plugin's other modules provide
namespace tx {
UserSettings gSettings;  // the plugin's user settings (settings.cpp is not part of the harness)
std::string gPluginDir, gSystemDir;
State gState;
void Log(const std::string& m) {
    if (gLog) std::fprintf(gLog, "%s %s\n", HHMM(gT).c_str(), m.c_str());
    auto has = [&](const char* s) { return m.find(s) != std::string::npos; };
    if (has("Radar: new severe storm")) (has("spawned by tornado warning") ? gC.spawnedWarn : gC.spawnedGate)++;
    if (has("Feed: TOR") && has("-> new storm")) gC.warnStorm++;
    if (m.rfind("Gate: ", 0) == 0) {
        const int n = std::atoi(m.c_str() + 6);
        if (n > gC.gateHeldMax) gC.gateHeldMax = n;
    }
    if (m.rfind("Brain:", 0) == 0) {
        if (has("mode: ")) {
            gC.decisions++;
            if (has("(upgraded)")) gC.upgraded++;
            if (has("no tornado")) gC.no++;
            else if (has("-> tornado")) {
                gC.yes++;
                const size_t p = m.find("peak EF");
                if (p != std::string::npos) gC.ef[std::clamp(m[p + 7] - '0', 0, 5)]++;
            }
        }
        if (has("ended before its tornado")) gC.endedBefore++;
        if (has(" strengthening: now")) gC.stronger++;
        if (has(" weakening: now")) gC.weaker++;
        if (has("next cycle roll")) gC.cycleScheduled++;
        if (has(" cycle ") && has(" of TOR ")) { gC.cycleRolls++; if (has("-> tornado")) gC.cycleYes++; }
        if (has("life is over")) gC.ropeLife++;
        if (has("already over when we joined")) gC.lateOver++;
    }
    if (has("tornado touching down")) gC.touchdown++;
    if (has("tornado already on the ground")) gC.already++;
    if (has("warnings ended -> rope-out")) gC.ropeWarnEnd++;
}
float Tune(const std::string& key, float def) {
    auto it = gTune.find(key);
    return it == gTune.end() ? def : it->second;
}
void SetTune(const std::string& key, float v) { gTune[key] = v; }
const char* ShapeName(Shape s) { return s == Rope ? "Rope" : s == Cone ? "Cone" : "Wedge"; }

// motion.cpp
void AircraftGeo(double& lat, double& lon, double& elev) { lat = gAcLat; lon = gAcLon; elev = 300; }
// preview.cpp
bool PreviewActive() { return false; }
void PreviewStart(bool) {}
void PreviewStop() {}
void PreviewStormJumped() { gC.regens++; gWx.initial = true; gWx.wantSet = true; gWx.why = "warning moved a storm"; }
void PreviewResendStorm() { gWx.wantSet = true; }
// sender.cpp (live mode only)
bool LiveFeedStart(double, double) { return false; }
void LiveFeedStop() {}
void LiveFeedEnsure(float) {}
void RadarWinShow() {}
bool RadarWinPendingStart() { return false; }
// tornado.cpp: remember a little per tornado
struct FakeTw { Shape shape = Rope; int ef = 0; };
static std::map<int, FakeTw> sTw;
static int sNextTw = 1;
int TwCreate(double, double, double, Shape shape, int ef, int, const std::string&) {
    sTw[sNextTw] = {shape, ef};
    return sNextTw++;
}
void TwRemove(int id) { sTw.erase(id); }
bool TwExists(int id) { return sTw.count(id) > 0; }
Shape TwShape(int id) { return sTw.count(id) ? sTw[id].shape : Rope; }
int TwEf(int id) { return sTw.count(id) ? sTw[id].ef : 0; }
void TwSetEf(int id, int ef) { if (sTw.count(id)) sTw[id].ef = ef; }
void TwStartTransition(int id, Shape, Shape to) { if (sTw.count(id)) sTw[id].shape = to; }
bool TwInTransition(int) { return false; }
void TwStartBirth(int) {}
void TwStartDeath(int) {}
void TwSetGone(int) {}
void TwSetWall(int, bool, bool) {}
bool TwLifeBusy(int) { return false; }
void TwMoveTo(int, double, double, double, float, float) {}
const char* TwTierName(int) { return "off"; }
void TornadoSelect(int) {}
void TornadoRemoveAll() { sTw.clear(); }
}  // namespace tx

// ---------------------------------------------------------------- X-Plane stand-ins
struct FakeRef { std::string name; };
static std::map<std::string, FakeRef*> gRefs;
XPLMDataRef XPLMFindDataRef(const char* name) {
    auto& r = gRefs[name];
    if (!r) r = new FakeRef{name};
    return r;
}
static double RefValue(XPLMDataRef ref) {
    const std::string& n = static_cast<FakeRef*>(ref)->name;
    const double day = std::floor(gT / 86400.0);
    if (n == "sim/time/zulu_time_sec" || n == "sim/time/local_time_sec") return gT - day * 86400.0;
    if (n == "sim/time/local_date_days") {  // days since 1 January of the sim year
        std::time_t tt = std::time_t(gT);
        std::tm g{};
        gmtime_s(&g, &tt);
        return g.tm_yday;
    }
    if (n == "sim/flightmodel/position/latitude") return gAcLat;
    if (n == "sim/flightmodel/position/longitude") return gAcLon;
    if (n == "sim/flightmodel/position/elevation") return 300;
    return 0;  // y_agl and anything else
}
float XPLMGetDataf(XPLMDataRef r) { return float(RefValue(r)); }
double XPLMGetDatad(XPLMDataRef r) { return RefValue(r); }
int XPLMGetDatai(XPLMDataRef r) { return int(RefValue(r)); }
XPLMProbeRef XPLMCreateProbe(XPLMProbeType) { return reinterpret_cast<XPLMProbeRef>(1); }
void XPLMDestroyProbe(XPLMProbeRef) {}
XPLMProbeResult XPLMProbeTerrainXYZ(XPLMProbeRef, float, float, float, XPLMProbeInfo_t*) { return xplm_ProbeMissed; }
void XPLMWorldToLocal(double lat, double lon, double alt, double* x, double* y, double* z) { *x = lon; *y = alt; *z = lat; }
void XPLMLocalToWorld(double x, double y, double z, double* lat, double* lon, double* alt) { *lat = z; *lon = x; *alt = y; }

// weather radio: a clip "plays" until its length has passed in sim time, then the completion callback runs
struct FakeSound { XPLMPCMComplete_f cb = nullptr; void* ref = nullptr; double end = 0; bool live = false; };
static FakeSound gSound;
static int gRadioReads = 0;
FMOD_CHANNEL* XPLMPlayPCMOnBus(void*, uint32_t bytes, FMOD_SOUND_FORMAT, int hz, int ch, int, XPLMAudioBus,
                               XPLMPCMComplete_f cb, void* ref) {
    gSound = {cb, ref, gT + double(bytes) / 2.0 / std::max(1, hz * ch), true};
    ++gRadioReads;
    return reinterpret_cast<FMOD_CHANNEL*>(&gSound);
}
FMOD_RESULT XPLMStopAudio(FMOD_CHANNEL*) {
    if (gSound.live) { gSound.live = false; if (gSound.cb) gSound.cb(gSound.ref, FMOD_RESULT(0)); }
    return FMOD_RESULT(0);
}
FMOD_RESULT XPLMSetAudioVolume(FMOD_CHANNEL*, float) { return FMOD_RESULT(0); }
static void SoundTick() {
    if (gSound.live && gT >= gSound.end) { gSound.live = false; if (gSound.cb) gSound.cb(gSound.ref, FMOD_RESULT(0)); }
}

// ---------------------------------------------------------------- run
static double ParseIsoArg(const std::string& s) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    std::sscanf(s.c_str(), "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi);
    std::tm t{};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = mi;
    return double(_mkgmtime(&t));
}

static void LoadCfg(const fs::path& p) {
    std::ifstream in(p);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string k;
        float v;
        if (ls >> k >> v) gTune[k] = v;
    }
}

int main(int argc, char** argv) {
    if (argc < 7) {
        std::printf("usage: tornadoxp_headless <repo> <scenario> <start ISO> <end ISO> <lat> <lon> [key=value ...] [--seeds N]\n");
        return 1;
    }
    const fs::path repo = fs::u8path(argv[1]);
    const std::string scen = argv[2];
    const double t0 = ParseIsoArg(argv[3]), t1 = ParseIsoArg(argv[4]);
    gAcLat = std::atof(argv[5]);
    gAcLon = std::atof(argv[6]);
    int seeds = 0;
    std::string trackPath;
    LoadCfg(repo / "art" / "tornado.cfg");
    for (int i = 7; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--seeds" && i + 1 < argc) {
            seeds = std::atoi(argv[++i]);
            continue;
        }
        if (a == "--track" && i + 1 < argc) {  // storm states every 30 sim-s, for tools/vizscen.py
            trackPath = argv[++i];
            continue;
        }
        const size_t eq = a.find('=');
        if (eq != std::string::npos) gTune[a.substr(0, eq)] = float(std::atof(a.c_str() + eq + 1));
    }
    tx::gPluginDir = repo.u8string();
    tx::gSystemDir = repo.u8string();
    fs::create_directories(repo / "build");
    gLog = std::fopen((repo / "build" / "headless.log").u8string().c_str(), "w");
    tx::gBrainTap = [](const tx::BrainIn& in, const tx::BrainOut& out) { gDecisions.push_back({in, out}); };

    gT = t0;
    const auto wall0 = std::chrono::steady_clock::now();
    tx::gSettings.radioRangeNm = int(tx::Tune("radio.range_nm", 100));  // radio.range_nm=0: every warning
    tx::RadioInit();
    if (!tx::ScenarioModeStart(scen)) {
        std::printf("could not start scenario %s (see build/headless.log)\n", scen.c_str());
        return 2;
    }
    const float dt = 1.0f;
    int maxStorms = 0, maxDown = 0;
    FILE* track = trackPath.empty() ? nullptr : std::fopen(trackPath.c_str(), "w");
    if (track) std::fprintf(track, "t,id,lat,lon,torLat,torLon,stage,ef,peak,shape,warned,radarId,latched,pending,torAt,warnKey\n");
    auto wxStep = [&](float dtS) {
        WxModel& m = gWx;
        m.elapsed += dtS;
        m.moveT += dtS;
        const double rangeKm = tx::RadarWeatherRangeNm() * 1.852, since = m.elapsed - m.lastRegen;
        const auto& st = tx::StormList();
        std::vector<std::pair<int, double>> in;
        for (const tx::Storm& s : st) {
            const double d = tx::DistKm(gAcLat, gAcLon, s.lat, s.lon);
            if (d <= rangeKm) in.push_back({s.id, d});
        }
        if (!m.wantSet && ((m.moveT >= tx::Tune("wx.move_min_s", 90) && !st.empty()) ||
                           (in.size() != m.sentCount && m.moveT >= tx::Tune("wx.change_min_s", 20))))
            m.wantSet = true;
        if (!m.pending.empty() && !m.wantSet) {
            double nearKm = 1e9;
            for (const tx::Storm& s : st)
                if (m.pending.count(s.id)) nearKm = std::min(nearKm, tx::DistKm(gAcLat, gAcLon, s.lat, s.lon));
            if (nearKm > 1e8) m.pending.clear();
            else if (since >= tx::Tune("wx.regen_min_s", 900) || (nearKm <= tx::Tune("wx.regen_near_km", 75) && since >= tx::Tune("wx.regen_near_min_s", 180)))
                m.pending.clear(), m.initial = true, m.wantSet = true, m.why = "storms that waited";
        }
        if (!m.wantSet) return;
        double freshKm = 1e9;
        std::vector<int> fresh;
        for (const auto& q : in)
            if (!m.initial && !m.sent.count(q.first)) fresh.push_back(q.first), freshKm = std::min(freshKm, q.second);
        if (!fresh.empty()) {
            const bool allowed = since >= tx::Tune("wx.regen_min_s", 900) ||
                                 (freshKm <= tx::Tune("wx.regen_near_km", 75) && since >= tx::Tune("wx.regen_near_min_s", 180));
            if (allowed) m.initial = true, m.pending.clear(), m.why = freshKm <= tx::Tune("wx.regen_near_km", 75) ? "new storm near you" : "new storm";
            else for (int id : fresh) m.pending.insert(id);
        }
        if (m.initial) {
            m.byWhy[m.why]++;
            m.times.push_back(gT);
            m.lastRegen = m.elapsed;
            tx::Log("WX REBUILD (freeze): " + m.why);
        }
        m.sent.clear();
        for (const auto& q : in) m.sent.insert(q.first);
        m.sentCount = in.size();
        m.moveT = 0, m.initial = false, m.wantSet = false, m.why = "";
    };
    for (; gT <= t1; gT += dt) {
        tx::FeedPoll(dt);
        tx::StormsUpdate(dt);
        wxStep(dt);
        tx::RadioUpdate(dt);
        SoundTick();
        while (!tx::RadarIdle()) std::this_thread::sleep_for(std::chrono::milliseconds(1));  // let the scan finish
        int down = 0;
        for (const tx::Storm& s : tx::StormList())
            if (s.stage == tx::TorStage::Touchdown || s.stage == tx::TorStage::OnGround || s.stage == tx::TorStage::RopeOut) ++down;
        if (track && std::fmod(gT - t0, 30.0) < 0.5)
            for (const tx::Storm& s : tx::StormList())
                std::fprintf(track, "%.0f,%d,%.4f,%.4f,%.4f,%.4f,%d,%d,%d,%d,%d,%d,%d,%d,%.0f,%s\n", gT, s.id, s.lat, s.lon,
                             s.torLat, s.torLon, int(s.stage), s.ef, s.peakEf, int(s.shape), s.warned ? 1 : 0, s.radarId,
                             s.latched ? 1 : 0, s.torPending ? 1 : 0, s.torPending ? s.torAt : 0.0, s.warnKey.c_str());
        maxStorms = std::max(maxStorms, int(tx::StormList().size()));
        maxDown = std::max(maxDown, down);
    }
    if (track) std::fclose(track);
    tx::RadarStop();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    if (gLog) std::fclose(gLog);

    std::printf("Headless run %s %s-%s UTC, aircraft %.3f, %.3f, %s mode, gate %s (min %.0f%%, buffer %.0f km): %.1f s\n",
                scen.c_str(), HHMM(t0).c_str(), HHMM(t1).c_str(), gAcLat, gAcLon,
                (tx::Tune("brain.scenario_dice", 0) > 0.5f ? tx::BrainModeName(int(std::lround(tx::Tune("brain.mode", 0)))) : "historical"), tx::Tune("brain.gate", 1) > 0.5f ? "on" : "off",
                tx::Tune("brain.gate_min_prob", 0.02f) * 100, tx::Tune("brain.gate_buffer_km", 10), secs);
    std::printf("  storms: %d spawned by the gate, %d spawned by a warning outside it, %d made from warnings (no radar storm);"
                " at most %d at once; gate held back up to %d\n",
                gC.spawnedGate, gC.spawnedWarn, gC.warnStorm, maxStorms, gC.gateHeldMax);
    std::printf("  brain: %d decisions (%d upgrades): %d tornado, %d none; peak EF0-5: %d %d %d %d %d %d\n", gC.decisions,
                gC.upgraded, gC.yes, gC.no, gC.ef[0], gC.ef[1], gC.ef[2], gC.ef[3], gC.ef[4], gC.ef[5]);
    std::printf("  tornadoes: %d touched down, %d joined already on the ground, %d over before we joined, %d warnings ended first;"
                " rope-outs: %d life over, %d warning ended; at most %d down at once; %d cloud rebuilds asked\n",
                gC.touchdown, gC.already, gC.lateOver, gC.endedBefore, gC.ropeLife, gC.ropeWarnEnd, maxDown, gC.regens);
    std::printf("  life curve: %d strengthening steps, %d weakening steps; cyclic storms: %d re-rolls scheduled, %d rolled, %d gave a new tornado\n",
                gC.stronger, gC.weaker, gC.cycleScheduled, gC.cycleRolls, gC.cycleYes);
    std::printf("  weather radio (range %s): %d readings\n", tx::RadioRangeLabel().c_str(), gRadioReads);
    {
        std::string why;
        for (const auto& kv : gWx.byWhy) why += (why.empty() ? "" : ", ") + std::to_string(kv.second) + " " + kv.first;
        const double hours = (t1 - t0) / 3600.0;
        const int afterStart = int(gWx.times.size()) - (gWx.byWhy.count("start") ? gWx.byWhy.at("start") : 0);
        std::printf("  X-Plane weather rebuilds (freezes): %zu (%s); after the start %d in %.1f h = %.2f per hour\n", gWx.times.size(),
                    why.c_str(), afterStart, hours, afterStart / std::max(0.1, hours));
    }
    std::printf("  log: %s\n", (repo / "build" / "headless.log").u8string().c_str());

    if (seeds > 0 && !gDecisions.empty()) {
        // the run's first decision per warning, replayed with other dice
        std::map<std::string, tx::BrainIn> first;
        for (auto& d : gDecisions)
            if (!first.count(d.first.key) && d.first.key.find('#') == std::string::npos) first[d.first.key] = d.first;
        for (int mode = 0; mode < tx::kBrainModes; ++mode) {
            double nTor = 0, life = 0, lifeN = 0;
            double ef[6] = {};
            int minT = 1 << 30, maxT = 0;
            for (int s = 1; s <= seeds; ++s) {
                int n = 0;
                for (auto& kv : first) {
                    const tx::BrainOut o = tx::BrainDecide(kv.second, mode, unsigned(s));
                    if (!o.tornado) continue;
                    ++n;
                    ef[o.peakEf]++;
                    life += o.lifeS / 60.0;
                    lifeN++;
                }
                nTor += n;
                minT = std::min(minT, n);
                maxT = std::max(maxT, n);
            }
            const double tot = std::max(1.0, ef[0] + ef[1] + ef[2] + ef[3] + ef[4] + ef[5]);
            std::printf("  %s, %d dice sets over the run's %zu warnings: tornadoes %.1f on average (%d..%d); peak EF0-5 %.0f%% %.0f%% %.0f%% %.0f%% %.0f%% %.1f%%; mean life %.1f min\n",
                        tx::BrainModeName(mode), seeds, first.size(), nTor / seeds, minT, maxT, 100 * ef[0] / tot,
                        100 * ef[1] / tot, 100 * ef[2] / tot, 100 * ef[3] / tot, 100 * ef[4] / tot, 100 * ef[5] / tot,
                        life / std::max(1.0, lifeN));
        }
    }
    return 0;
}

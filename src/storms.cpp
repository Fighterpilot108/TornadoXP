// TornadoXP - storms tracked from the warning feed, and where their tornadoes are.
//
// The feed only says what is active now (like the live feed will), so storms are tracked incrementally:
//  * every warning (office + event number) belongs to one storm. A new warning joins the storm whose
//    extrapolated position at the warning's TIME...MOT...LOC is within warn.chain_km, else it starts a
//    new storm (re-issued warnings downstream carry no storm id);
//  * a storm's position is its latest TIME...MOT...LOC extrapolated to feed time. A newer update that
//    puts it elsewhere is blended in over feed.blend_s (no jump); beyond feed.snap_km it snaps;
//  * when its last warning ends the storm keeps moving for feed.grace_s (its cloud stays), then goes.
// THE BRAIN (brain.cpp, docs/PLAN_brain.md) decides each warning: tornado or not, when it touches down, its peak
// EF (shape: EF0-1 rope, EF2-4 cone, EF5 wedge) and how long it lives. Rope-out when its life is over or when
// the storm's warnings end. Radar storms spawn only inside the SPC tornado outlook area (the gate, SyncRadar).
// Every storm has its own 3-D tornado (tornado.cpp decides how much of it is drawn by camera distance); the
// focused storm's tornado is the selected one (cameras, preview window buttons).
#include "tornadoxp.h"
#include "brain.h"

#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"
#include "XPLMScenery.h"

#include "json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>

namespace tx {

namespace {
constexpr double kPi = 3.14159265358979;

std::vector<Storm> sStorms;
std::map<std::string, int> sKeyStorm;           // warning key -> storm id
float sRadarWaitS = 0;                          // radar mode: how long warnings have waited for the radar catch-up
bool sRadarWaitLogged = false;
std::map<std::string, FeedWarning> sActiveLast;  // active warnings last update (for "ended" polygons)
std::vector<EndedPoly> sEnded;
int sNextId = 1;
int sFocusId = -1;
XPLMProbeRef sProbe = nullptr;
std::mt19937 sRng(4242);
// radar mode (docs/PLAN_radar_scenario.md R4-R6)
std::vector<RadarStorm> sSnap;
double sSnapT = 0;
bool sForceSync = true;  // take the latest radar snapshot again (after the storms were cleared)

void Extrapolate(const Storm& s, double t, double& lat, double& lon) {
    lat = s.refLat;
    lon = s.refLon;
    const double d = s.speedKt * 0.514444 * (t - s.refTime), to = (s.dirFrom + 180.0) * kPi / 180.0;
    OffsetLatLon(lat, lon, d * std::sin(to), d * std::cos(to));
}

// a radar storm now: its last radar position moved along its radar motion
void RadarExtrapolate(const Storm& s, double t, double& lat, double& lon) {
    const double mins = (t - s.radT) / 60.0;
    lat = s.radLat + s.radVn * mins / 111.32;
    lon = s.radLon + s.radVe * mins / (111.32 * std::cos(s.radLat * kPi / 180.0));
}

void MotionFromRadar(Storm& s) {
    const float kmMin = std::hypot(s.radVe, s.radVn);
    if (kmMin < 0.05f) return;  // nearly still: keep the last direction
    s.speedKt = kmMin * 60.0f / 1.852f;
    s.dirFrom = float(std::fmod(std::atan2(-s.radVe, -s.radVn) * 180.0 / kPi + 360.0, 360.0));
}

bool Carries(const Storm& s) { return s.warned || !(s.stage == TorStage::Lifted || s.stage == TorStage::None); }

double GroundElev(double lat, double lon, double prev) {
    if (!sProbe) sProbe = XPLMCreateProbe(xplm_ProbeY);
    double x, y, z;
    XPLMWorldToLocal(lat, lon, prev, &x, &y, &z);
    XPLMProbeInfo_t info{};
    info.structSize = sizeof info;
    if (XPLMProbeTerrainXYZ(sProbe, float(x), float(y), float(z), &info) != xplm_ProbeHitTerrain) return prev;
    double la, lo, alt;
    XPLMLocalToWorld(x, info.locationY, z, &la, &lo, &alt);
    return alt;
}

// shapes by EF (user, 2026-12-02; 2026-12-10: EF4 is a cone, only EF5 a wedge): EF0-1 rope, EF2-4 cone, EF5 wedge
Shape ShapeForEf(int ef) { return ef <= 1 ? Rope : ef <= 4 ? Cone : Wedge; }

// how strongly a warning is worded: 0 radar indicated, +1 tagged (observed ...), +1 considerable / PDS,
// +1 catastrophic / emergency. A warning is decided again when its level rises (an update upgrades it).
int TagLevel(const FeedWarning& w) {
    int l = BrainTagged(w.tornadoTag, w.damageTag, w.pds, w.emergency) ? 1 : 0;
    if (w.damageTag == "CONSIDERABLE" || w.pds) ++l;
    if (w.damageTag == "CATASTROPHIC" || w.emergency) ++l;
    return l;
}

float BirthS() { return Tune("life.descent_s", 40) + 3.0f + Tune("life.handoff_s", 6); }
float RopeOutS() { return Tune("life.handoff_s", 6) + Tune("life.ropeout_s", 40); }
float LiftS() { return Tune("life.lift_s", 25); }

Storm* Find(int id) {
    for (Storm& s : sStorms)
        if (s.id == id) return &s;
    return nullptr;
}

void StartTornado(Storm& s, double now, double warnedSince) {
    s.pathKm = 0;
    s.track.clear();
    s.trackT = 0;
    s.morphT = 0;
    s.stageT = 0;
    s.groundSince = now;
    s.outsideS = 0;
    s.outsideLogged = false;
    if (now - warnedSince > Tune("feed.late_s", 120)) {  // joined late: already on the ground
        s.stage = TorStage::OnGround;
        s.shape = s.target;
        s.groundSince = warnedSince;
    } else {
        s.stage = TorStage::Touchdown;  // born as a rope, grows to its target afterwards
        s.shape = Rope;
    }
    char b[160];
    std::snprintf(b, sizeof b, "Feed: S%d tornado %s (%s EF%d)", s.id,
                  s.stage == TorStage::Touchdown ? "touching down" : "already on the ground", ShapeName(s.target), s.ef);
    Log(b);
}

void UpdateStage(Storm& s, float dt) {
    const float morphS = std::max(5.0f, Tune("morph.seconds", 60));
    switch (s.stage) {
        case TorStage::Touchdown:
            s.stageT += dt;
            if (s.stageT >= BirthS()) { s.stage = TorStage::OnGround; s.stageT = 0; }
            break;
        case TorStage::OnGround:
            if (s.shape != s.target) {
                s.morphT += dt / morphS;
                if (s.morphT >= 1.0f) { s.shape = Shape(int(s.shape) + (s.target > s.shape ? 1 : -1)); s.morphT = 0; }
            } else {
                s.morphT = 0;
            }
            break;
        case TorStage::RopeOut:  // a cone or wedge shrinks to a rope first, then ropes out and lifts
            if (s.shape != Rope) {
                s.morphT += dt / morphS;
                if (s.morphT >= 1.0f) { s.shape = Shape(int(s.shape) - 1); s.morphT = 0; }
            } else {
                s.stageT += dt;
                if (s.stageT >= RopeOutS() + LiftS()) {
                    s.stage = TorStage::Lifted;
                    char b[80];
                    std::snprintf(b, sizeof b, "Feed: S%d tornado has lifted", s.id);
                    Log(b);
                }
            }
            break;
        default: break;
    }
}

bool OnGround(const Storm& s) {
    return (s.stage == TorStage::Touchdown && s.stageT > Tune("life.descent_s", 40)) || s.stage == TorStage::OnGround ||
           (s.stage == TorStage::RopeOut && !(s.shape == Rope && s.stageT > RopeOutS()));
}

// 0..1 through rope-out and lift (drives the base's curl to the left-rear)
float DyingFrac(const Storm& s) {
    if (s.stage == TorStage::Lifted) return 1.0f;
    if (s.stage != TorStage::RopeOut || s.shape != Rope) return 0.0f;
    return std::clamp(s.stageT / (RopeOutS() + LiftS()), 0.0f, 1.0f);
}

// The user's dice mode (live mode): realistic, boosted or max. Scenarios always use historical (user 2026-12-10).
int BrainModeNow() {
    const int m = gState.brainMode >= 0 ? gState.brainMode : int(std::lround(Tune("brain.mode", 0)));
    return m >= kBrainRealistic && m <= kBrainMax ? m : int(kBrainRealistic);
}
// a historical scenario is playing (not live mode); brain.scenario_dice 1 (testing, tools/vizscen.py) rolls brain.mode's
// dice there instead of replaying the damage paths
static bool InScenario() { return gState.radarMode && !FeedLive(); }
static bool ScenarioDice() { return Tune("brain.scenario_dice", 0) > 0.5f; }

// ---- Historical brain mode: a scenario's surveyed damage paths (damage.json, tools/dat_tracks.py) make the
// tornadoes. Each path's tornado touches down at the path's start time, moves along the path at the survey's pace,
// takes the rating of the stretch it is on (the strongest within hist.ef_window_km) and ropes out so that it lifts at
// the path's end. It is given to the storm nearest the path (warned storms first, within hist.host_km); with none
// there (or that storm busy with another tornado) a storm is made for it - without a cloud of its own when another
// storm is close enough to cover it. The dice are not used; warnings still place and latch storms.
struct HistPt { double lat = 0, lon = 0, km = 0; int ef = 0; };
struct HistPath {
    std::string id;
    int rating = 0;
    double b = 0, e = 0;
    std::vector<HistPt> pts;
    int storm = -1;     // storm id carrying it (-1: not started)
    bool done = false;  // over (or over before we joined)
};
std::vector<HistPath> sHist;

bool HistOn() { return InScenario() && !sHist.empty() && !ScenarioDice(); }
// the dice: live mode (and the plain feed) use the user's mode; in a scenario they only decide what the damage paths
// do not cover (Debug Add storm / Test warning, a scenario without damage.json), as realistic
int DiceMode() { return InScenario() && !ScenarioDice() ? int(kBrainRealistic) : BrainModeNow(); }

double HistTotalKm(const HistPath& p) { return p.pts.back().km; }
// where the tornado is on its path at time t (start / end outside the path's times)
double HistKmAt(const HistPath& p, double t) { return HistTotalKm(p) * std::clamp((t - p.b) / std::max(1.0, p.e - p.b), 0.0, 1.0); }
void HistPos(const HistPath& p, double km, double& lat, double& lon) {
    size_t k = 0;
    while (k + 2 < p.pts.size() && p.pts[k + 1].km < km) ++k;
    const HistPt &a = p.pts[k], &b = p.pts[k + 1];
    const double f = b.km > a.km ? std::clamp((km - a.km) / (b.km - a.km), 0.0, 1.0) : 0.0;
    lat = a.lat + (b.lat - a.lat) * f;
    lon = a.lon + (b.lon - a.lon) * f;
}
int HistEf(const HistPath& p, double km) {
    const double w = Tune("hist.ef_window_km", 1.0f);
    int e = 0;
    for (size_t k = 0; k + 1 < p.pts.size(); ++k)
        if (p.pts[k + 1].km >= km - w && p.pts[k].km <= km + w) e = std::max(e, p.pts[k].ef);
    return std::clamp(e, 0, 5);
}

double IsoSec(const std::string& s) {
    int y, mo, d, h, mi, se;
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (double(era) * 146097 + doe - 719468) * 86400.0 + h * 3600.0 + mi * 60.0 + se;
}

void HistLoad(const std::filesystem::path& file) {
    sHist.clear();
    std::ifstream f(file, std::ios::binary);
    if (!f) return;
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    JVal j;
    if (!JParser(text).Parse(j)) {
        Log("Historical: damage.json is unreadable");
        return;
    }
    for (const JVal& k : j["tracks"].a) {
        HistPath p;
        p.id = k["id"].str();
        p.rating = int(k["rating"].num());
        p.b = IsoSec(k["start"].str());
        p.e = IsoSec(k["end"].str());
        for (const JVal& q : k["path"].a) {
            HistPt pt;
            pt.lat = q[size_t(0)].num(), pt.lon = q[size_t(1)].num(), pt.ef = int(q[size_t(2)].num());
            if (!p.pts.empty()) pt.km = p.pts.back().km + DistKm(p.pts.back().lat, p.pts.back().lon, pt.lat, pt.lon);
            p.pts.push_back(pt);
        }
        if (p.pts.size() >= 2 && p.e > p.b) sHist.push_back(std::move(p));
    }
    std::sort(sHist.begin(), sHist.end(), [](const HistPath& a, const HistPath& b) { return a.b < b.b; });
    char b[120];
    std::snprintf(b, sizeof b, "Historical: %zu surveyed damage paths in this scenario", sHist.size());
    Log(b);
}
unsigned BrainSeedNow() { return unsigned(Tune("brain.seed", 0)) + unsigned(gState.brainSeedAdd); }

// Decide one warning (or a cyclic re-roll) and log it.
BrainOut Decide(const Storm& s, const BrainIn& in, double now, const char* what) {
    const BrainOut o = BrainDecide(in, DiceMode(), BrainSeedNow());
    char ol[48], b[320];
    if (in.haveOutlook) std::snprintf(ol, sizeof ol, "%.0f%%%s", in.prob * 100.0f, in.cig ? (" CIG" + std::to_string(in.cig)).c_str() : "");
    else std::snprintf(ol, sizeof ol, "no outlook");
    std::snprintf(b, sizeof b, "Brain: S%d %s: %s, %s%s%s, %s mode: %s", s.id, what, ol, in.tornadoTag.c_str(),
                  in.damageTag.empty() ? "" : ", ", in.damageTag.c_str(), BrainModeName(DiceMode()), o.Describe().c_str());
    Log(b);
    (void)now;
    return o;
}

void Schedule(Storm& s, const BrainOut& o, double torAt) {
    s.torPending = true;
    s.torAt = torAt;
    s.torEnd = torAt + o.lifeS;
    s.peakEf = o.peakEf;
    s.ef = std::min(o.peakEf, 1);  // touches down as a rope, grows along the life curve
    s.target = ShapeForEf(s.ef);
    s.nextCycleT = 0;
}

// Life curve (Phase 3): from touchdown it strengthens to its peak by brain.ramp_frac of its life, holds until
// brain.weaken_frac, then weakens back to a rope (EF1 at most) for the rope-out at the end.
int CurveEf(const Storm& s, double now) {
    const double life = std::max(1.0, s.torEnd - s.torAt);
    const double f = std::clamp((now - s.torAt) / life, 0.0, 1.0);
    const double ramp = std::clamp(double(Tune("brain.ramp_frac", 0.33f)), 0.01, 0.95);
    const double weak = std::clamp(double(Tune("brain.weaken_frac", 0.75f)), ramp, 0.99);
    const double lo = std::min(s.peakEf, 1);
    double e;
    if (f < ramp) e = lo + (s.peakEf - lo) * f / ramp;
    else if (f < weak) e = s.peakEf;
    else e = s.peakEf + (lo - s.peakEf) * (f - weak) / (1.0 - weak);
    return std::clamp(int(std::floor(e + 0.5)), 0, 5);
}

// The brain (docs/PLAN_brain.md): every warning of a warned storm is decided once (again if an update upgrades its
// wording). A yes schedules a touchdown (torAt) and an end of life (torEnd); the warning ending ropes it out sooner.
// A warning re-issued downstream while the storm's tornado is down (or coming) continues that tornado. After a
// lift, a still-warned storm may cycle: a re-roll after brain.cycle_min_min .. cycle_max_min, odds x brain.cycle_mul
// per cycle, at most brain.cycle_max.
void BrainStep(Storm& s, const std::map<std::string, FeedWarning>& active, double now) {
    const FeedWarning* latest = nullptr;
    for (const auto& kv : active) {
        auto ks = sKeyStorm.find(kv.first);
        if (ks == sKeyStorm.end() || ks->second != s.id) continue;
        const FeedWarning& w = kv.second;
        if (!latest || w.issue > latest->issue) latest = &w;
        const int level = TagLevel(w);
        auto it = s.decided.find(w.key);
        if (it != s.decided.end() && it->second >= level) continue;
        const bool upgrade = it != s.decided.end();
        s.decided[w.key] = level;
        const bool down = s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround;
        // a new warning on a storm whose tornado is down (or coming) continues it - unless it is tagged (observed,
        // considerable, catastrophic, PDS, emergency): then its floor and "down now" apply as for an upgrade
        const bool tagged = BrainTagged(w.tornadoTag, w.damageTag, w.pds, w.emergency);
        if ((down || s.torPending) && !upgrade && !tagged) {
            char b[160];
            std::snprintf(b, sizeof b, "Brain: S%d TOR %s continues its tornado", s.id, w.key.c_str());
            Log(b);
            continue;
        }
        BrainIn in;
        in.key = w.key;
        in.tornadoTag = w.tornadoTag;
        in.damageTag = w.damageTag;
        in.pds = w.pds;
        in.emergency = w.emergency;
        if (w.testProb >= 0) {  // Debug "Test warning": a fixed SPC tornado probability
            in.haveOutlook = true;
            in.prob = w.testProb;
            in.cig = 0;
        } else {
            in.haveOutlook = OutlookAt(s.lat, s.lon, now, in.prob, in.cig);
        }
        in.speedKt = w.speedKt;
        const BrainOut o = Decide(s, in, now, ("TOR " + w.key + (upgrade ? " (upgraded)" : "")).c_str());
        if (!o.tornado) continue;
        if (down || s.torPending) {  // on the ground or coming anyway: a stronger floor raises its peak
            if (s.torPending && w.tornadoTag == "OBSERVED") s.torAt = std::min(s.torAt, now);  // observed: down now
            // a raised peak, or a tagged warning (observed: the tornado is going on) takes the new decision's life
            // (path for that EF, at least its minimum) from now, or from the touchdown still to come
            const double end = std::max(s.torEnd, std::max(now, s.torAt) + double(o.lifeS));
            if (o.peakEf > s.peakEf || end > s.torEnd + 1.0) {
                char b[160];
                std::snprintf(b, sizeof b, "Brain: S%d %s EF%d -> EF%d, life to %.0f min", s.id,
                              o.peakEf > s.peakEf ? "peak raised" : "warning keeps it going, peak", s.peakEf,
                              std::max(s.peakEf, o.peakEf), (end - s.torAt) / 60.0);
                Log(b);
                s.peakEf = std::max(s.peakEf, o.peakEf);
                s.torEnd = end;
            }
            continue;
        }
        Schedule(s, o, upgrade ? now : w.issue + o.delayS);
    }
    if (s.torPending && now >= s.torAt) {
        s.torPending = false;
        if (now >= s.torEnd && DiceMode() == kBrainMax) {
            // max mode promises a tornado for every warning: one whose life ran out before we joined (a late
            // update of an old warning) starts now, with its whole life
            const double life = s.torEnd - s.torAt;
            s.torAt = now;
            s.torEnd = now + life;
            char b[140];
            std::snprintf(b, sizeof b, "Brain: S%d its tornado's life (%.0f min) was over before we joined - max mode: it starts now", s.id,
                          life / 60.0);
            Log(b);
            s.ef = CurveEf(s, now);
            s.target = ShapeForEf(s.ef);
            StartTornado(s, now, now);
        } else if (now >= s.torEnd) {
            char b[120];
            std::snprintf(b, sizeof b, "Brain: S%d its tornado's life (%.0f min) was already over when we joined", s.id,
                          (s.torEnd - s.torAt) / 60.0);
            Log(b);
        } else {
            s.ef = CurveEf(s, now);  // joining late: already part way up its curve
            s.target = ShapeForEf(s.ef);
            StartTornado(s, now, s.torAt);
        }
    }
    const bool down = s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround;
    if (down && s.torEnd > s.torAt) {
        int e = CurveEf(s, now);
        // a longer life (raised peak, a new tagged warning) puts it earlier on its curve: it does not weaken
        // for that before the curve's weakening part
        const double f = (now - s.torAt) / std::max(1.0, s.torEnd - s.torAt);
        if (e < s.ef && f < Tune("brain.weaken_frac", 0.75f)) e = s.ef;
        if (e != s.ef) {
            char b[120];
            std::snprintf(b, sizeof b, "Brain: S%d %s: now EF%d (%s), peak EF%d", s.id, e > s.ef ? "strengthening" : "weakening",
                          e, ShapeName(ShapeForEf(e)), s.peakEf);
            Log(b);
            s.ef = e;
            s.target = ShapeForEf(e);
        }
    }
    if (down && s.torEnd > 0 && now >= s.torEnd) {
        s.stage = TorStage::RopeOut;
        s.stageT = 0;
        s.morphT = 0;
        char b[100];
        std::snprintf(b, sizeof b, "Brain: S%d tornado's life is over -> rope-out (warning still active)", s.id);
        Log(b);
    }
    // cyclic storms: lifted, still warned, nothing coming
    if (s.stage == TorStage::Lifted && !s.torPending && latest && s.cycles < int(Tune("brain.cycle_max", 3))) {
        if (s.nextCycleT == 0) {
            std::mt19937 rng(unsigned(std::hash<std::string>()(latest->key + "#gap" + std::to_string(s.cycles))) + BrainSeedNow());
            const float a = Tune("brain.cycle_min_min", 10), bmax = Tune("brain.cycle_max_min", 25);
            s.nextCycleT = now + (a + (bmax - a) * std::uniform_real_distribution<float>(0, 1)(rng)) * 60.0;
            char b[140];
            std::snprintf(b, sizeof b, "Brain: S%d still warned after its tornado lifted: next cycle roll at %s", s.id,
                          HhMmZ(s.nextCycleT).c_str());
            Log(b);
        } else if (now >= s.nextCycleT) {
            ++s.cycles;
            s.nextCycleT = 0;
            BrainIn in;  // a new tornado from the same storm: rolled like a radar-indicated warning, lower odds
            in.key = latest->key + "#cycle" + std::to_string(s.cycles);
            in.tornadoTag = "RADAR INDICATED";
            if (latest->testProb >= 0) {
                in.haveOutlook = true;
                in.prob = latest->testProb;
                in.cig = 0;
            } else {
                in.haveOutlook = OutlookAt(s.lat, s.lon, now, in.prob, in.cig);
            }
            in.speedKt = latest->speedKt;
            in.chanceMul = std::pow(Tune("brain.cycle_mul", 0.6f), float(s.cycles));
            const BrainOut o = Decide(s, in, now, ("cycle " + std::to_string(s.cycles) + " of TOR " + latest->key).c_str());
            if (o.tornado) Schedule(s, o, now + o.delayS);
        }
    }
}

// Historical mode, once per update: start the paths whose time has come, drive the ones under way.
void HistStep(double now, double aLat, double aLon) {
    if (!HistOn()) return;
    const float morphS = std::max(5.0f, Tune("morph.seconds", 60));
    const double descent = Tune("life.descent_s", 40);
    char b[260];
    for (size_t i = 0; i < sHist.size(); ++i) {
        HistPath& p = sHist[i];
        if (p.done) continue;
        if (p.storm >= 0) {
            Storm* s = Find(p.storm);
            if (!s || s->hist != int(i)) {
                p.done = true;
                std::snprintf(b, sizeof b, "Historical: %s is over (its storm has gone)", p.id.c_str());
                Log(b);
                continue;
            }
            const double km = HistKmAt(p, now);
            const bool down = s->stage == TorStage::Touchdown || s->stage == TorStage::OnGround;
            const int e = HistEf(p, km);
            if (down && e != s->ef) {
                std::snprintf(b, sizeof b, "Historical: S%d %s: now EF%d (%s) at %.1f of %.1f km", s->id, p.id.c_str(), e,
                              ShapeName(ShapeForEf(e)), km, HistTotalKm(p));
                Log(b);
                s->ef = e;
                s->target = ShapeForEf(e);
            }
            // rope out in time to lift at the path's end: shrink to a rope (one morph per shape step), then rope out
            const double ropeAt = p.e - RopeOutS() - double(int(s->shape) - int(Rope)) * morphS;
            if (down && now >= std::max(ropeAt, p.b)) {
                s->stage = TorStage::RopeOut;
                s->stageT = 0;
                s->morphT = 0;
                std::snprintf(b, sizeof b, "Historical: S%d %s nears the end of its path -> rope-out", s->id, p.id.c_str());
                Log(b);
            }
            if (s->stage == TorStage::Lifted || s->stage == TorStage::None) {
                p.done = true;
                s->hist = -1;
                s->corrE = s->histE, s->corrN = s->histN, s->corrAge = 0;  // back to its own track, blended
                s->histE = s->histN = 0;
                std::snprintf(b, sizeof b, "Historical: S%d %s has lifted (path %.1f km)", s->id, p.id.c_str(), HistTotalKm(p));
                Log(b);
            }
            continue;
        }
        if (now < p.b - descent) continue;  // touches down at the path's start time (its base reaches the ground then)
        if (now >= p.e) {
            p.done = true;
            std::snprintf(b, sizeof b, "Historical: %s was over before we joined", p.id.c_str());
            Log(b);
            continue;
        }
        double la, lo;
        HistPos(p, HistKmAt(p, now), la, lo);
        // its storm: the nearest free one within hist.host_km, a warned one first
        Storm* host = nullptr;
        double best = 1e9;
        const double hostKm = Tune("hist.host_km", 15);
        for (Storm& s : sStorms) {
            const bool busy = s.hist >= 0 || s.torPending || !(s.stage == TorStage::None || s.stage == TorStage::Lifted);
            if (busy) continue;
            const double d = DistKm(la, lo, s.lat, s.lon);
            if (d > hostKm) continue;
            const double score = d - (s.warned ? hostKm : 0.0);
            if (score < best) best = score, host = &s;
        }
        if (!host) {
            Storm s;
            s.id = sNextId++;
            // it moves the way the tornado goes, start to end, at the path's average pace
            const HistPt &a = p.pts.front(), &z = p.pts.back();
            const double n = (z.lat - a.lat) * 111.32, e = (z.lon - a.lon) * 111.32 * std::cos(a.lat * kPi / 180.0);
            s.refTime = p.b, s.refLat = a.lat, s.refLon = a.lon;
            s.dirFrom = float(std::fmod(std::atan2(-e, -n) * 180.0 / kPi + 360.0, 360.0));
            s.speedKt = float(HistTotalKm(p) / std::max(60.0, p.e - p.b) * 3600.0 / 1.852);
            s.refProduct = "damage path " + p.id;
            Extrapolate(s, now, s.lat, s.lon);
            double nearKm = 1e9;
            for (const Storm& o : sStorms) nearKm = std::min(nearKm, DistKm(o.lat, o.lon, la, lo));
            s.noCloud = nearKm <= Tune("hist.cover_km", 20);
            double aElev = 0, x, y;
            AircraftGeo(x, y, aElev);
            s.elev = GroundElev(la, lo, aElev - XPLMGetDataf(XPLMFindDataRef("sim/flightmodel/position/y_agl")));
            s.torLat = la, s.torLon = lo;
            sStorms.push_back(s);
            host = &sStorms.back();
            std::snprintf(b, sizeof b, "Historical: %s has no free storm within %.0f km - storm S%d made for it%s", p.id.c_str(), hostKm,
                          host->id, host->noCloud ? " (no cloud of its own: a storm is close by)" : "");
            Log(b);
        } else {
            std::snprintf(b, sizeof b, "Historical: %s -> storm S%d%s, %.1f km from the path", p.id.c_str(), host->id,
                          host->warned ? " (warned)" : "", DistKm(la, lo, host->lat, host->lon));
            Log(b);
        }
        Storm& s = *host;
        p.storm = s.id;
        s.hist = int(i);
        s.torAt = p.b;
        s.torEnd = p.e;
        s.peakEf = p.rating;
        s.ef = HistEf(p, HistKmAt(p, now));
        s.target = ShapeForEf(s.ef);
        s.offE = s.offN = 0;
        StartTornado(s, now, p.b);  // joined after the touchdown: already on the ground
        // its cloud must be over it: a storm centre more than hist.max_off_km away is pulled toward the path (each
        // update, below); a big pull near you rebuilds the weather now, like a warning's latch
        const double off = DistKm(la, lo, s.lat, s.lon), pull = off - Tune("hist.max_off_km", 5);
        if (pull > 0) {
            if (DistKm(aLat, aLon, la, lo) <= Tune("wx.regen_near_km", 75) && pull > Tune("wx.latch_regen_km", 15)) PreviewStormJumped();
            else PreviewResendStorm();
        }
        std::snprintf(b, sizeof b, "Historical: S%d %s (%s %s, %.1f km, %02d:%02dZ-%02d:%02dZ), %.0f nm from you", s.id, p.id.c_str(),
                      ("EF" + std::to_string(p.rating)).c_str(), ShapeName(ShapeForEf(p.rating)), HistTotalKm(p),
                      int(std::fmod(p.b, 86400.0) / 3600), int(std::fmod(p.b, 3600.0) / 60), int(std::fmod(p.e, 86400.0) / 3600),
                      int(std::fmod(p.e, 3600.0) / 60), DistKm(aLat, aLon, la, lo) / 1.852);
        Log(b);
        const Storm* f = Find(sFocusId);
        if (!f || f->stage == TorStage::None || f->stage == TorStage::Lifted) sFocusId = s.id;  // the camera goes to it
    }
}

void Wander(Storm& s, float dt) {
    s.tgtT -= dt;
    if (s.tgtT <= 0) {
        std::uniform_real_distribution<float> U(-1.0f, 1.0f);
        const float R = Tune("drift.radius", 150);
        do { s.tgtE = U(sRng); s.tgtN = U(sRng); } while (s.tgtE * s.tgtE + s.tgtN * s.tgtN > 1.0f);
        s.tgtE *= R;
        s.tgtN *= R;
        s.tgtT = Tune("drift.period_s", 40) * (0.6f + 0.8f * (U(sRng) * 0.5f + 0.5f));
    }
    const float curl = Tune("drift.ropeout_m", 600) * DyingFrac(s);
    const float leftRear = float((s.dirFrom + 180.0 - 135.0) * kPi / 180.0);
    const float wantE = s.tgtE + curl * std::sin(leftRear), wantN = s.tgtN + curl * std::cos(leftRear);
    const float k = 1.0f - std::exp(-dt / std::max(1.0f, Tune("drift.lag_s", 20)));
    s.offE += (wantE - s.offE) * k;
    s.offN += (wantN - s.offN) * k;
}

// A newer product for storm s: move its reference, blending the jump out (or snapping if it is big).
void NewReference(Storm& s, const FeedWarning& w, double now) {
    const bool had = !s.refProduct.empty();
    const double oldLat = s.lat, oldLon = s.lon;
    s.refProduct = w.productId;
    s.refTime = w.tmlTime;
    s.refLat = w.tmlLat;
    s.refLon = w.tmlLon;
    s.dirFrom = w.dirFrom;
    s.speedKt = w.speedKt;
    if (!had) return;
    double nLat, nLon;
    Extrapolate(s, now, nLat, nLon);
    const double dn = (oldLat - nLat) * 111320.0, de = (oldLon - nLon) * 111320.0 * std::cos(nLat * kPi / 180.0);
    const double d = std::hypot(dn, de);
    char b[200];
    if (d > Tune("feed.snap_km", 6) * 1000.0) {
        s.corrE = s.corrN = 0;
        std::snprintf(b, sizeof b, "Feed: S%d update %s moved it %.1f km: snapped", s.id, w.productId.c_str(), d / 1000.0);
        PreviewStormJumped();  // weather follows at once
    } else {
        s.corrE = de;
        s.corrN = dn;
        s.corrAge = 0;
        std::snprintf(b, sizeof b, "Feed: S%d update %s (%s), correction %.2f km blended out, now from %03.0f at %.0f kt",
                      s.id, w.productId.c_str(), w.status.c_str(), d / 1000.0, s.dirFrom, s.speedKt);
    }
    Log(b);
}

// ---- outlook gate (docs/PLAN_brain.md G1-G4): a radar storm becomes a storm only inside the SPC tornado area of at
// least brain.gate_min_prob (2%) or within brain.gate_buffer_km (10) of it; with no outlook in force, only warned
// storms spawn (through the warning fallback). Storms already spawned stay until they decay.
int sGateHeld = 0, sGateHeldLogged = -1;
double sGateLogT = -1e18;

bool GateAllows(const RadarStorm& r, double now, std::string& why) {
    char b[80];
    if (Tune("brain.gate", 1) < 0.5f) {
        why = "gate off";
        return true;
    }
    const float minP = Tune("brain.gate_min_prob", 0.02f);
    const float d = OutlookDistKm(r.lat, r.lon, now, minP);
    if (d < 0) return false;  // no outlook in force, or no area that strong today
    if (d > Tune("brain.gate_buffer_km", 10)) return false;
    float p;
    int cig;
    OutlookAt(r.lat, r.lon, now, p, cig);
    if (d == 0) std::snprintf(b, sizeof b, "in the %.0f%% tornado area", p * 100.0f);
    else std::snprintf(b, sizeof b, "%.0f km outside the %.0f%% tornado area", d, minP * 100.0f);
    why = b;
    return true;
}

const Storm* FindRadarStorm(int radarId) {
    for (const Storm& s : sStorms)
        if (s.radarId == radarId) return &s;
    return nullptr;
}

// A radar storm becomes one of our storms (gate passed, or a warning fell on it).
Storm& AddRadarStorm(const RadarStorm& r, double now, double aLat, double aLon, const char* why) {
    Storm s;
    s.id = sNextId++;
    s.radarId = r.id;
    s.radT = r.t;
    s.radLat = r.lat;
    s.radLon = r.lon;
    s.radVe = r.ve;
    s.radVn = r.vn;
    s.maxDbz = r.maxDbz;
    s.topKm = r.topKm;
    s.meshMm = r.meshMm;
    s.rot = r.rot;
    s.rotLat = r.rotLat;
    s.rotLon = r.rotLon;
    MotionFromRadar(s);
    RadarExtrapolate(s, now, s.lat, s.lon);
    s.torLat = s.lat;
    s.torLon = s.lon;
    double aElev2 = 0, la, lo;
    AircraftGeo(la, lo, aElev2);
    s.elev = GroundElev(s.lat, s.lon, aElev2 - XPLMGetDataf(XPLMFindDataRef("sim/flightmodel/position/y_agl")));
    char b[300];
    std::snprintf(b, sizeof b, "Radar: new severe storm S%d at %.3f, %.3f, %.0f nm from you: %.0f dBZ, tops %.1f km, hail %.0f mm, rotation %.0f, from %03.0f at %.0f kt (%s)",
                  s.id, s.lat, s.lon, DistKm(aLat, aLon, s.lat, s.lon) / 1.852, s.maxDbz, s.topKm, s.meshMm, s.rot, s.dirFrom, s.speedKt, why);
    Log(b);
    sStorms.push_back(s);
    return sStorms.back();
}

// Radar mode: the newest snapshot of radar storms. Known ones get their new position (the jump is blended out
// like a warning update), new ones become storms if the outlook gate lets them, ones radar lost are kept only while
// they carry a tornado.
void SyncRadar(double now, double aLat, double aLon) {
    if (!RadarSnapshot(sSnap, sSnapT, !sForceSync)) return;
    sForceSync = false;
    std::map<int, const RadarStorm*> byId;
    for (const RadarStorm& r : sSnap) byId[r.id] = &r;
    std::set<int> known;
    char b[240];
    for (Storm& s : sStorms) {
        if (!s.radarId) continue;
        auto it = byId.find(s.radarId);
        if (it == byId.end()) {
            if (!s.radarLost) {
                s.radarLost = true;
                std::snprintf(b, sizeof b, "Radar: S%d no longer tracked%s", s.id, Carries(s) ? " (kept: it carries a tornado / warning)" : "");
                Log(b);
            }
            continue;
        }
        known.insert(s.radarId);
        const RadarStorm& r = *it->second;
        s.radarLost = false;
        s.radT = r.t;
        s.radLat = r.lat;
        s.radLon = r.lon;
        s.radVe = r.ve;
        s.radVn = r.vn;
        s.maxDbz = r.maxDbz;
        s.topKm = r.topKm;
        s.meshMm = r.meshMm;
        s.rot = r.rot;
        s.rotLat = r.rotLat;
        s.rotLon = r.rotLon;
        if (s.latched) continue;  // the warning places it (radar still tracks it for when the warning ends)
        MotionFromRadar(s);
        double nLat, nLon;
        RadarExtrapolate(s, now, nLat, nLon);
        const double dn = (s.lat - nLat) * 111320.0, de = (s.lon - nLon) * 111320.0 * std::cos(nLat * kPi / 180.0);
        if (std::hypot(dn, de) > Tune("feed.snap_km", 6) * 1000.0) {
            s.corrE = s.corrN = 0;
        } else {
            s.corrE = de;
            s.corrN = dn;
            s.corrAge = 0;
        }
    }
    int held = 0;
    for (const RadarStorm& r : sSnap) {
        if (known.count(r.id)) continue;
        std::string why;
        if (GateAllows(r, now, why)) AddRadarStorm(r, now, aLat, aLon, why.c_str());
        else ++held;
    }
    // a summary now and then while the gate holds storms back
    sGateHeld = held;
    if (held != sGateHeldLogged && now - sGateLogT > 60.0) {
        sGateHeldLogged = held;
        sGateLogT = now;
        std::snprintf(b, sizeof b, "Gate: %d radar storm%s held back (%s)", held, held == 1 ? "" : "s",
                      OutlookAreas(now) ? "outside the tornado outlook area + buffer" : "no outlook: only warned storms spawn");
        Log(b);
    }
}

// A storm's 3-D tornado (tornado.cpp) follows the storm: made on first sight (joining a stage already under
// way), then driven through its stages, grown or shrunk toward the target shape and EF, and moved.
// Wall cloud rule (user, 2026-12-03): a wall cloud forms only for a storm with an active tornado warning. It
// stays while that storm's tornado is down or roping out (rope-out starts when the warning ends) and thins out
// once the tornado has lifted and no warning is active.
bool WantsWall(const Storm& s) {
    return s.warned || s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround || s.stage == TorStage::RopeOut;
}

void DriveTwister(Storm& s) {
    if (s.tw < 0 || !TwExists(s.tw)) {
        char lb[16];
        std::snprintf(lb, sizeof lb, "S%d", s.id);
        s.tw = TwCreate(s.torLat, s.torLon, s.elev, s.shape, s.ef, 7 + s.id * 131, lb);
        TwSetWall(s.tw, WantsWall(s), true);  // made without a wall cloud unless the storm is warned
        if (s.stage == TorStage::Touchdown) TwStartBirth(s.tw);
        else if (s.stage == TorStage::RopeOut) TwStartDeath(s.tw);
        else if (s.stage == TorStage::Lifted || s.stage == TorStage::None) TwSetGone(s.tw);
        s.twStage = s.stage;
    } else if (s.stage != s.twStage) {
        if (s.stage == TorStage::Touchdown) TwStartBirth(s.tw);
        else if (s.stage == TorStage::RopeOut) TwStartDeath(s.tw);
        s.twStage = s.stage;
    }
    if (s.stage == TorStage::OnGround && !TwInTransition(s.tw) && !TwLifeBusy(s.tw)) {
        const Shape cur = TwShape(s.tw);
        if (TwEf(s.tw) != s.ef) TwSetEf(s.tw, s.ef);
        else if (cur != s.target) TwStartTransition(s.tw, cur, Shape(int(cur) + (s.target > cur ? 1 : -1)));
    }
    TwSetWall(s.tw, WantsWall(s));
    TwMoveTo(s.tw, s.torLat, s.torLon, s.elev, s.offE, s.offN);
}
}  // namespace

int StormsGateHeld() { return gState.radarMode ? sGateHeld : 0; }

const char* StageName(const Storm& s) {
    switch (s.stage) {
        case TorStage::Touchdown: return "touching down";
        case TorStage::OnGround:
            return s.shape == s.target ? "on the ground" : s.target > s.shape ? "growing" : "shrinking";
        case TorStage::RopeOut:
            return s.shape != Rope ? "shrinking" : s.stageT < RopeOutS() ? "roping out" : "lifting";
        case TorStage::Lifted: return "lifted";
        default: return "no tornado";
    }
}

// Quiet start (user, 2026-12-11): for the first seconds of a scenario (sirens: siren.start_delay_s, the weather radio:
// radio.start_delay_s, both 45) neither sounds, so the start (the weather rebuild and its freeze) settles first.
// Counted in sim frame time from the scenario's start; live mode is never quiet.
static double sScenRunS = 0;
bool ScenarioStartQuiet(float seconds) { return gState.feedMode && InScenario() && sScenRunS < seconds; }

void StormsUpdate(float dt) {
    if (!gState.feedMode || !FeedRunning()) return;
    sScenRunS += dt;
    if (FeedTakeRestart()) {  // storms placed on the old clock would jump along their tracks: start over
        Log("Feed: storms cleared for the new scenario");
        StormsClear();
        TornadoRemoveAll();
        if (gState.radarMode) RadarForget();
        PreviewStormJumped();
    }
    const double now = FeedNow();
    const auto& W = FeedWarnings();
    if (gState.radarMode) {
        double aLat, aLon, aElev;
        AircraftGeo(aLat, aLon, aElev);
        std::set<int> hold;  // storms carrying a tornado or a warning are not ended by the tracker (R6)
        for (const Storm& s : sStorms)
            if (s.radarId && Carries(s)) hold.insert(s.radarId);
        RadarUpdate(now, aLat, aLon, hold, dt);
        SyncRadar(now, aLat, aLon);
    }

    // --- attach active warnings to storms (new storms for warnings that fit none)
    // Radar mode: while the radar is still catching up (start, time jump) its storms do not exist yet, and a warning
    // matched now would miss them and get a storm made from the warning alone. Wait for the catch-up, at most
    // warn.radar_wait_s (the live helper needs a minute or two for its first scans; a broken radar never blocks).
    bool waitRadar = false;
    if (gState.radarMode && !RadarReady()) {
        sRadarWaitS += dt;
        waitRadar = sRadarWaitS < Tune("warn.radar_wait_s", 240);
        if (!waitRadar && !sRadarWaitLogged) {
            Log("Feed: radar still not ready - warnings are matched without it");
            sRadarWaitLogged = true;
        }
    } else {
        if (sRadarWaitS > 0 && gState.radarMode) {
            char b[96];
            std::snprintf(b, sizeof b, "Feed: radar ready after %.0f s - matching warnings to its storms", sRadarWaitS);
            Log(b);
        }
        sRadarWaitS = 0;
        sRadarWaitLogged = false;
    }
    std::map<std::string, FeedWarning> activeNow;
    for (const FeedWarning& w : W) {
        if (!w.haveMotion || !w.Active(now)) continue;
        activeNow[w.key] = w;
        if (sKeyStorm.count(w.key) || waitRadar) continue;
        // a storm made from an earlier warning whose tornado is down (or coming) right at this warning's storm
        // location: the new warning is downstream of the same tornado and continues it (chain below) - it must not
        // go to a nearby radar storm instead (20 June 2025: the Enderlin tornado, FGF #15 -> #16)
        bool chainTornado = false;
        for (const Storm& s : sStorms) {
            if (s.radarId) continue;
            const bool live = s.torPending || s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround;
            if (!live) continue;
            double la, lo;
            Extrapolate(s, w.tmlTime, la, lo);
            if (DistKm(la, lo, w.tmlLat, w.tmlLon) < Tune("warn.chain_km", 12)) chainTornado = true;
        }
        if (gState.radarMode && !chainTornado) {
            // R6: the radar storm nearest the warning's own storm location (moved along its motion to now),
            // within radar.warn_km, or one inside the polygon
            double pLat = w.tmlLat, pLon = w.tmlLon;
            const double d = w.speedKt * 0.514444 * (now - w.tmlTime), to = (w.dirFrom + 180.0) * kPi / 180.0;
            OffsetLatLon(pLat, pLon, d * std::sin(to), d * std::cos(to));
            // a radar storm at (la, lo) matches this warning: within radar.warn_km of the warning's storm location,
            // or inside the polygon, or within radar.warn_far_km if it lies behind that location along the motion -
            // the tracked rain core trails the circulation at the leading edge (11 June 2026: 8 of 9 such misses).
            // radar.warn_far_dir: -1 behind, 1 ahead, 0 either. Used for spawned storms and the G2 fallback alike.
            auto matches = [&](double la, double lo, double dk) {
                if (dk <= Tune("radar.warn_km", 20) || PointInPoly(la, lo, w.poly)) return true;
                if (dk > Tune("radar.warn_far_km", 30)) return false;
                const double n = (la - pLat) * 111.32;
                const double e = (lo - pLon) * 111.32 * std::cos(pLat * kPi / 180.0);
                const double along = e * std::sin(to) + n * std::cos(to);
                const float dirSign = Tune("radar.warn_far_dir", -1);
                return dirSign == 0 || along * dirSign >= 0;
            };
            const Storm* rs = nullptr;
            double rd = 1e9;
            for (const Storm& s : sStorms) {
                if (!s.radarId) continue;
                const double dk = DistKm(pLat, pLon, s.lat, s.lon);
                if (!matches(s.lat, s.lon, dk)) continue;
                if (s.latched && dk > Tune("radar.relatch_km", 8)) continue;  // it holds another warning's circulation
                if (dk < rd) {
                    rd = dk;
                    rs = &s;
                }
            }
            char rb[220];
            if (!rs) {
                // G2 fallback: a radar storm the gate held back (outside the outlook, or no outlook) - spawn it now
                const RadarStorm* best = nullptr;
                double bd = 1e9;
                for (const RadarStorm& r : sSnap) {
                    if (FindRadarStorm(r.id)) continue;
                    const double dk = DistKm(pLat, pLon, r.lat, r.lon);
                    if (!matches(r.lat, r.lon, dk)) continue;
                    if (dk < bd) {
                        bd = dk;
                        best = &r;
                    }
                }
                if (best) {
                    double aLat, aLon, aElev;
                    AircraftGeo(aLat, aLon, aElev);
                    const std::string why = "spawned by tornado warning " + w.key + (OutlookAreas(now) ? " outside the outlook gate" : ", no outlook");
                    rs = &AddRadarStorm(*best, now, aLat, aLon, why.c_str());
                    rd = bd;
                }
            }
            if (rs) {
                sKeyStorm[w.key] = rs->id;
                std::snprintf(rb, sizeof rb, "Feed: TOR %s %s -> radar storm S%d (%.1f km from the warning's storm location)",
                              w.key.c_str(), w.status.c_str(), rs->id, rd);
                Log(rb);
                const Storm* f = Find(sFocusId);
                if (!f || f->stage == TorStage::None) sFocusId = rs->id;  // the camera goes to the first tornado
                continue;
            }
            std::snprintf(rb, sizeof rb, "Feed: TOR %s: no radar storm near it (a miss) - storm made from the warning", w.key.c_str());
            Log(rb);
        }
        int best = -1;
        double bestD = Tune("warn.chain_km", 12);
        for (const Storm& s : sStorms) {
            if (s.radarId) continue;  // radar storms are matched above
            double la, lo;
            Extrapolate(s, w.tmlTime, la, lo);
            const double d = DistKm(la, lo, w.tmlLat, w.tmlLon);
            if (d < bestD) { bestD = d; best = s.id; }
        }
        char b[200];
        if (best < 0) {
            Storm s;
            s.id = sNextId++;
            s.firstIssue = w.issue;
            double aLat, aLon, aElev;
            AircraftGeo(aLat, aLon, aElev);
            s.elev = aElev - XPLMGetDataf(XPLMFindDataRef("sim/flightmodel/position/y_agl"));  // ground near us
            s.refProduct.clear();
            NewReference(s, w, now);
            Extrapolate(s, now, s.lat, s.lon);
            s.torLat = s.lat;
            s.torLon = s.lon;
            s.elev = GroundElev(s.lat, s.lon, s.elev);
            sStorms.push_back(s);
            best = s.id;
            std::snprintf(b, sizeof b, "Feed: TOR %s %s -> new storm S%d at %.3f, %.3f, from %03.0f at %.0f kt",
                          w.key.c_str(), w.status.c_str(), best, s.lat, s.lon, s.dirFrom, s.speedKt);
        } else {
            std::snprintf(b, sizeof b, "Feed: TOR %s continues S%d (%.1f km from its track)", w.key.c_str(), best, bestD);
        }
        Log(b);
        sKeyStorm[w.key] = best;
        if (sFocusId < 0) sFocusId = best;
    }

    // --- warnings that ended since last time: keep their polygon a while (grey on the map)
    for (const auto& kv : sActiveLast)
        if (!activeNow.count(kv.first)) {
            sEnded.push_back({kv.second.poly, now});
            auto it = sKeyStorm.find(kv.first);
            char b[160];
            std::snprintf(b, sizeof b, "Feed: TOR %s ended (S%d)", kv.first.c_str(), it == sKeyStorm.end() ? 0 : it->second);
            Log(b);
        }
    sActiveLast = activeNow;
    sEnded.erase(std::remove_if(sEnded.begin(), sEnded.end(),
                                [&](const EndedPoly& e) { return now - e.endedAt > Tune("map.ended_s", 600); }),
                 sEnded.end());

    double aLat, aLon, aElev;
    AircraftGeo(aLat, aLon, aElev);
    HistStep(now, aLat, aLon);
    const auto& truth = FeedTruth();
    const float blend = std::max(1.0f, Tune("feed.blend_s", 90));
    for (Storm& s : sStorms) {
        // the storm's warnings now: the latest product is its reference; the wording sets the tornado
        const FeedWarning* ref = nullptr;
        double warnedSince = now;
        for (const auto& kv : activeNow) {
            auto it = sKeyStorm.find(kv.first);
            if (it == sKeyStorm.end() || it->second != s.id) continue;
            const FeedWarning& w = kv.second;
            if (!ref || w.tmlTime > ref->tmlTime || (w.tmlTime == ref->tmlTime && w.polyBegin > ref->polyBegin)) ref = &w;
            warnedSince = std::min(warnedSince, w.issue);
        }
        const bool warned = ref != nullptr;
        if (ref) {
            if (s.radarId && !s.latched) {
                // the warning latches the radar storm onto it (user's rule, 2026-12-03): the storm moves to the
                // warning's own storm location at once, so the tornado is under the storm and inside the polygon
                const double oLat = s.lat, oLon = s.lon;
                s.latched = true;
                s.refProduct.clear();
                NewReference(s, *ref, now);  // first reference: no blend
                s.corrE = s.corrN = 0;
                s.ancE = s.ancN = 0;
                double nLat, nLon;
                Extrapolate(s, now, nLat, nLon);
                double aLat2, aLon2, aElev2;
                AircraftGeo(aLat2, aLon2, aElev2);
                const double dAc = DistKm(aLat2, aLon2, nLat, nLon);
                char lb[200];
                std::snprintf(lb, sizeof lb, "Feed: S%d latches onto TOR %s: moved %.1f km to the warning's storm location (%.0f km from you)",
                              s.id, ref->key.c_str(), DistKm(oLat, oLon, nLat, nLon), dAc);
                Log(lb);
                // Rebuild X-Plane's weather at once only for a big move near you: a rebuild with real weather makes
                // X-Plane re-read its weather files (a 15-25 s freeze, 2026-12-05). A small shift of a storm already
                // drawn is left to X-Plane's own blend (1-2 min); the tornado and wall cloud move at once anyway.
                // A storm not drawn yet is handled by the new-storm rule of the weather send.
                const double moved = DistKm(oLat, oLon, nLat, nLon);
                if (dAc <= Tune("wx.regen_near_km", 75) && moved > Tune("wx.latch_regen_km", 15)) PreviewStormJumped();
                else PreviewResendStorm();
            } else if (ref->productId != s.refProduct && ref->tmlTime >= s.refTime) {
                NewReference(s, *ref, now);
            }
            s.warnKey = ref->key;
            s.eventId = ref->eventId;
            s.expire = 0;
            for (const auto& kv : activeNow) {  // latest end among its warnings
                auto it = sKeyStorm.find(kv.first);
                if (it != sKeyStorm.end() && it->second == s.id) s.expire = std::max(s.expire, kv.second.expire);
            }
            s.tornadoTag = ref->tornadoTag;
            s.damageTag = ref->damageTag;
            s.pds = ref->pds;
            s.emergency = ref->emergency;
        }
        (void)warnedSince;
        // historical: the damage paths make the tornadoes; a Debug Add storm / Test warning (MAN.*) still rolls the dice
        const bool manual = s.warnKey.rfind("MAN.", 0) == 0 && s.hist < 0;
        if (warned && (!HistOn() || manual)) BrainStep(s, activeNow, now);
        if (!warned && s.warned) {
            s.endedAt = now;
            if (s.torPending) {
                s.torPending = false;
                char b[100];
                std::snprintf(b, sizeof b, "Brain: S%d warning ended before its tornado touched down", s.id);
                Log(b);
            }
            if ((s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround) && s.hist < 0) {  // a path's tornado keeps going
                s.stage = TorStage::RopeOut;
                s.stageT = 0;
                s.morphT = 0;
                char b[80];
                std::snprintf(b, sizeof b, "Feed: S%d warnings ended -> rope-out", s.id);
                Log(b);
            }
        }
        s.warned = warned;
        if (s.latched && !warned && (s.stage == TorStage::None || s.stage == TorStage::Lifted)) {
            s.latched = false;
            char ub[160];
            if (!s.radarLost) {  // glide back to where radar has it
                MotionFromRadar(s);
                double nLat, nLon;
                RadarExtrapolate(s, now, nLat, nLon);
                s.corrE = (s.lon - nLon) * 111320.0 * std::cos(nLat * kPi / 180.0);
                s.corrN = (s.lat - nLat) * 111320.0;
                s.corrAge = 0;
                std::snprintf(ub, sizeof ub, "Feed: S%d released by its warning: back to its radar position (%.1f km, over %.0f s)", s.id,
                              DistKm(s.lat, s.lon, nLat, nLon), Tune("feed.blend_s", 90));
            } else {
                std::snprintf(ub, sizeof ub, "Feed: S%d released by its warning (radar lost it: it goes)", s.id);
            }
            Log(ub);
        }

        // --- where it is now
        s.corrAge += dt;
        const double f = std::max(0.0, 1.0 - s.corrAge / blend);
        if (s.radarId && !s.latched) RadarExtrapolate(s, now, s.lat, s.lon);
        else Extrapolate(s, now, s.lat, s.lon);
        OffsetLatLon(s.lat, s.lon, s.corrE * f, s.corrN * f);
        if (s.radarId && !s.latched) {
            // an unwarned radar storm: its wall cloud sits at the radar's rotation if there is one near the core
            // (a warned storm is latched: the warning places it and its tornado); the anchor moves smoothly
            float tE = 0, tN = 0;
            bool have = false;
            const double maxM = Tune("radar.tor_max_km", 10) * 1000.0;
            const double cosl = std::cos(s.lat * kPi / 180.0);
            if (!s.radarLost && s.rot >= Tune("radar.tor_rot", 8)) {
                const double mins = (now - s.radT) / 60.0;
                const double rl = s.rotLat + s.radVn * mins / 111.32, ro = s.rotLon + s.radVe * mins / (111.32 * cosl);
                tE = float((ro - s.lon) * 111320.0 * cosl);
                tN = float((rl - s.lat) * 111320.0);
                have = std::hypot(tE, tN) <= maxM;
            }
            if (!have) tE = tN = 0;
            const float k = 1.0f - std::exp(-dt / std::max(1.0f, Tune("radar.anchor_s", 30)));
            s.ancE += (tE - s.ancE) * k;
            s.ancN += (tN - s.ancN) * k;
        }
        s.corrKm = float(std::hypot(s.corrE, s.corrN) * f / 1000.0);
        s.elev = GroundElev(s.lat, s.lon, s.elev);
        UpdateStage(s, dt);
        Wander(s, dt);
        const double pLat = s.torLat, pLon = s.torLon;
        s.torLat = s.lat;
        s.torLon = s.lon;
        OffsetLatLon(s.torLat, s.torLon, s.ancE + s.offE, s.ancN + s.offN);
        if (s.hist >= 0 && s.hist < int(sHist.size())) {  // historical: exactly on its surveyed path
            const HistPath& hp = sHist[size_t(s.hist)];
            HistPos(hp, HistKmAt(hp, now), s.torLat, s.torLon);
            // keep the storm's centre (worked out afresh above) within hist.max_off_km of it: cloud and tornado together
            const double cLat = s.lat, cLon = s.lon;
            const double dKm = DistKm(cLat, cLon, s.torLat, s.torLon), maxKm = Tune("hist.max_off_km", 5);
            s.histE = s.histN = 0;
            if (dKm > maxKm) {
                const double k = 1.0 - maxKm / dKm, cosl = std::cos(cLat * kPi / 180.0);
                s.histE = float((s.torLon - cLon) * 111320.0 * cosl * k);
                s.histN = float((s.torLat - cLat) * 111320.0 * k);
            }
            OffsetLatLon(s.lat, s.lon, s.histE, s.histN);
        }
        if (OnGround(s)) {
            s.pathKm += float(DistKm(pLat, pLon, s.torLat, s.torLon));
            if (s.track.empty() || now - s.trackT >= Tune("map.track_s", 30)) {
                s.track.push_back({s.torLat, s.torLon});
                s.trackT = now;
                if (s.track.size() > 600) s.track.erase(s.track.begin());
            }
        }
        // inside its warning polygon?
        bool in = !warned;
        for (const auto& kv : activeNow) {
            auto it = sKeyStorm.find(kv.first);
            if (it != sKeyStorm.end() && it->second == s.id && PointInPoly(s.torLat, s.torLon, kv.second.poly)) in = true;
        }
        s.inside = in;
        s.outsideS = in ? 0.0f : s.outsideS + dt;
        if (s.outsideS > 60.0f && !s.outsideLogged) {
            s.outsideLogged = true;
            char b[100];
            std::snprintf(b, sizeof b, "Feed: S%d tornado has been outside its warning polygon for 60 s", s.id);
            Log(b);
        }
        // simulator truth (test feeds): nearest true storm
        s.truthKm = -1;
        for (const TruthStorm& t : truth) {
            const float d = float(DistKm(t.lat, t.lon, s.lat, s.lon));
            if (d < 30.0f && (s.truthKm < 0 || d < s.truthKm)) s.truthKm = d;
        }
    }

    // --- storms whose warnings ended long enough ago go away (their cloud blends out)
    const float grace = Tune("feed.grace_s", 900);
    for (size_t i = 0; i < sStorms.size();) {
        const Storm& s = sStorms[i];
        bool remove;
        char b[120];
        if (s.radarId && !s.radarLost) {
            remove = false;  // radar keeps it
        } else if (s.radarId) {
            remove = !Carries(s) && (s.endedAt == 0 || now - s.endedAt > Tune("radar.lost_grace_s", 120));
            std::snprintf(b, sizeof b, "Radar: S%d removed (radar lost it, nothing on the ground)", s.id);
        } else {
            remove = !Carries(s) && now - s.endedAt > grace;
            std::snprintf(b, sizeof b, "Feed: S%d removed (no warning for %.0f min)", s.id, (now - s.endedAt) / 60.0);
        }
        if (remove) {
            Log(b);
            if (s.id == sFocusId) sFocusId = -1;
            if (s.tw >= 0) TwRemove(s.tw);
            sStorms.erase(sStorms.begin() + i);
        } else {
            ++i;
        }
    }
    if (sFocusId < 0 && !sStorms.empty()) {
        sFocusId = sStorms.front().id;
        double best = 1e9;
        for (const Storm& s : sStorms)  // the nearest storm
            if (DistKm(aLat, aLon, s.lat, s.lon) < best) {
                best = DistKm(aLat, aLon, s.lat, s.lon);
                sFocusId = s.id;
            }
    }
    for (Storm& s : sStorms) {
        // radar mode: many storms; a 3-D tornado object only for a warned storm, one that has had a tornado, and
        // the focused one (the camera's anchor; without a warning it draws nothing: no wall cloud, no funnel)
        bool want = true;
        if (gState.radarMode) want = s.warned || s.stage != TorStage::None || s.id == sFocusId;
        if (want) DriveTwister(s);
        else if (s.tw >= 0) {
            TwRemove(s.tw);
            s.tw = -1;
        }
    }
    const Storm* f = Find(sFocusId);
    TornadoSelect(f ? f->tw : -1);
}

void StormsClear() {
    for (const Storm& s : sStorms)
        if (s.tw >= 0) TwRemove(s.tw);
    sStorms.clear();
    sKeyStorm.clear();
    sActiveLast.clear();
    sEnded.clear();
    sRadarWaitS = 0;
    sRadarWaitLogged = false;
    sNextId = 1;
    sFocusId = -1;
    sForceSync = true;
    for (HistPath& p : sHist) p.storm = -1, p.done = false;  // the paths start again on the new clock
    if (sProbe) XPLMDestroyProbe(sProbe);
    sProbe = nullptr;
}

std::vector<Storm>& StormList() { return sStorms; }
const std::vector<EndedPoly>& StormsEndedPolys() { return sEnded; }

int StormsFocused() {
    for (size_t i = 0; i < sStorms.size(); ++i)
        if (sStorms[i].id == sFocusId) return int(i);
    return -1;
}

// storms to step through: radar mode in order of distance from the aircraft
static std::vector<const Storm*> FocusOrder(bool tornadoesOnly) {
    std::vector<const Storm*> v;
    for (const Storm& s : sStorms)
        if (!tornadoesOnly || (s.stage != TorStage::None && s.stage != TorStage::Lifted)) v.push_back(&s);
    if (gState.radarMode) {
        double aLat, aLon, aElev;
        AircraftGeo(aLat, aLon, aElev);
        std::sort(v.begin(), v.end(), [&](const Storm* a, const Storm* b) {
            return DistKm(aLat, aLon, a->lat, a->lon) < DistKm(aLat, aLon, b->lat, b->lon);
        });
    }
    return v;
}

static void FocusStep(int dir, bool tornadoesOnly) {
    const std::vector<const Storm*> v = FocusOrder(tornadoesOnly);
    if (v.empty()) return;
    int i = -1;
    for (size_t k = 0; k < v.size(); ++k)
        if (v[k]->id == sFocusId) i = int(k);
    const int n = int(v.size());
    i = i < 0 ? 0 : (i + dir + n) % n;
    sFocusId = v[size_t(i)]->id;
    TornadoSelect(v[size_t(i)]->tw);  // a storm without a 3-D tornado gets one next frame
}

void StormsFocusStep(int dir) { FocusStep(dir, false); }
int StormsHistoricalPaths() { return HistOn() ? int(sHist.size()) : 0; }
void StormsFocusTornado(int dir) { FocusStep(dir, true); }

bool ScenarioModeStart(const std::string& name, bool camera) {
    if (gState.feedMode) FeedModeStop();
    else if (PreviewActive()) PreviewStop();
    StormsClear();
    const std::string dir = (std::filesystem::path(gPluginDir) / "scenarios" / std::filesystem::u8path(name)).u8string();
    HistLoad(std::filesystem::u8path(dir) / "damage.json");
    sScenRunS = 0;  // the quiet start counts from here
    if (!FeedStartScenario(dir)) return false;
    if (!RadarStart(dir)) {
        FeedStop();
        return false;
    }
    gState.feedMode = true;
    gState.radarMode = true;
    PreviewStart(camera);
    return true;
}

bool LiveModeStart(bool camera) {
    // live mode shows real warnings: the disclaimer must be acknowledged first (Radar Station shows it)
    if (gSettings.ackVersion < kDisclaimerVersion) {
        Log("Feed: Go live blocked - acknowledge the disclaimer in the Radar Station first");
        RadarWinShow();
        return false;
    }
    // live mode plays the live data on X-Plane's clock: X-Plane must be on the real date and time (the Radar Station
    // greys Go Live out and says so; this also covers the command, the Debug window and a spawn's live restart)
    double off = 0;
    if (!XPlaneOnRealTime(&off)) {
        char b[240];
        std::snprintf(b, sizeof b, "Feed: Go live blocked - X-Plane's date and time are %+.0f min from real time: switch X-Plane to "
                      "the real date and time (Always track real date and time)", off / 60.0);
        Log(b);
        RadarWinShow();
        return false;
    }
    if (gState.feedMode) FeedModeStop();
    else if (PreviewActive()) PreviewStop();
    StormsClear();
    sHist.clear();  // live mode: no damage paths (historical rolls the dice as realistic)
    double aLat, aLon, aElev;
    AircraftGeo(aLat, aLon, aElev);
    const std::string dir = (std::filesystem::path(gPluginDir) / "live").u8string();
    if (!LiveFeedStart(aLat, aLon)) return false;
    FeedStartLive(dir);
    if (!RadarStart(dir, true)) {
        FeedStop();
        LiveFeedStop();
        return false;
    }
    gState.feedMode = true;
    gState.radarMode = true;
    PreviewStart(camera);
    return true;
}

void FeedModeStart() {
    if (PreviewActive()) PreviewStop();
    StormsClear();
    gState.feedMode = true;
    FeedStart();
    PreviewStart();
}

void FeedModeStop() {
    if (!gState.feedMode) return;
    PreviewStop();
    FeedStop();
    RadarStop();
    LiveFeedStop();
    StormsClear();
    sHist.clear();
    gState.feedMode = false;
    gState.radarMode = false;
    Log("Feed: stopped");
}

}  // namespace tx

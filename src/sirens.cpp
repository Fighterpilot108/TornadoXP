// TornadoXP - outdoor warning sirens (user 2026-12-05). Entirely offline.
// - where: sirens/sirens_us.txt (tools/sirens_build.py): OpenStreetMap sirens + sirens generated from X-Plane's
//   street network (none within 3 miles of an OSM siren); loaded once, indexed on a 0.25 deg grid
// - which: every siren.scan_s the sirens within siren.load_mi (20 miles) of the camera are kept in a working set; a
//   siren is ON while an active tornado warning polygon covers it (feed mode), or - Debug window "Siren preview" -
//   while it is within siren.preview_nm (3 nm) of the camera
// - when: a siren that turns on starts after a random 0..siren.stagger_s delay (towns don't sound in lockstep), plays
//   its program (sounds/siren.wav, user 2026-12-05: three wind-up / wail / wind-down cycles, the third with a 1-minute
//   wail, outdoor echo over all; 167.5 s), then repeats the program every siren.repeat_s
//   (+0..siren.repeat_jitter_s) while it stays on; turning off lets the current cycle finish
// - sound: only sirens within siren.range_mi (3 miles) of the camera play, the siren.max nearest; a siren coming into
//   range mid-cycle joins at the right point of its cycle (the buffer is played from that offset). 3-D on X-Plane's
//   exterior environment bus (X-Plane muffles it in the cockpit); FMOD's distance fade off, level ours:
//   ~1/distance from siren.full_m, fading out over the last siren.fade_m of the range, x siren.volume
// Tuning (tornado.cfg): siren.enabled, siren.volume, siren.range_mi, siren.fade_m, siren.full_m, siren.rolloff,
// siren.load_mi, siren.scan_s, siren.stagger_s, siren.repeat_s, siren.repeat_jitter_s, siren.max, siren.height_m,
// siren.preview_nm, siren.bus.
#include "tornadoxp.h"

#include "XPLMCamera.h"
#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"
#include "XPLMScenery.h"
#include "XPLMSound.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace tx {
namespace {
constexpr double kMile = 1609.344;
constexpr int kMaxCh = 12;

struct Siren {
    float lat, lon;
    char src;  // o OpenStreetMap, x generated from X-Plane's streets, a airport (runway over 5,000 ft)
};
std::vector<Siren> sSirens;
std::unordered_map<long long, std::vector<int>> sGrid;  // 0.25 deg cells
bool sLoadTried = false, sLoaded = false;
std::vector<int16_t> sPcm;
int sFs = 0;
double sCycleS = 0;

struct SirenState {
    bool on = false;            // covered by a warning (or the preview)
    double nextStart = -1;      // when the next cycle starts (-1: none scheduled)
    double cycleStart = -1e9;   // when the current / last cycle started
    double x = 0, y = 0, z = 0; // local position (refreshed every scan and when a sound starts)
    double dist = 1e30;         // from the camera, m
    bool haveY = false;
};
std::map<int, SirenState> sNear;  // working set: sirens within siren.load_mi

struct Ch {
    FMOD_CHANNEL* ch = nullptr;
    int siren = -1;
    float vol = 0;
};
Ch sCh[kMaxCh];

bool sOn = true, sPreview = false;
double sNow = 0, sScanT = 1e9;
std::mt19937 sRng(12345);
XPLMProbeRef sProbe = nullptr;
XPLMDataRef sPaused = nullptr;
std::string sDesc = "Sirens: not loaded yet";
int sCovered = 0;
double sNearestM = -1;     // camera to the nearest siren (horizontal), -1 none within siren.load_mi
char sNearestSrc = 'x';

long long Cell(double lat, double lon) {
    return (long long)std::floor((lat + 90) * 4) * 10000LL + (long long)std::floor((lon + 180) * 4);
}

bool EnsureLoaded() {
    if (sLoadTried) return sLoaded;
    sLoadTried = true;
    const std::filesystem::path dir(gPluginDir);
    std::ifstream f(dir / "sirens" / "sirens_us.txt");
    if (!f) {
        Log("Sirens: sirens/sirens_us.txt not found - no sirens");
        return false;
    }
    std::string line;
    int nOsm = 0, nAirport = 0;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        Siren s{};
        std::string src;
        if (!(ss >> s.lat >> s.lon >> src)) continue;
        s.src = src.empty() ? 'x' : src[0];
        nOsm += s.src == 'o';
        nAirport += s.src == 'a';
        sGrid[Cell(s.lat, s.lon)].push_back(int(sSirens.size()));
        sSirens.push_back(s);
    }
    if (!LoadPcm16Wav((dir / "sounds" / "siren.wav").string(), sPcm, sFs) || sPcm.empty()) {
        Log("Sirens: sounds/siren.wav missing or not mono PCM16 - no sirens");
        sSirens.clear();
        return false;
    }
    sCycleS = double(sPcm.size()) / sFs;
    sLoaded = true;
    char b[160];
    std::snprintf(b, sizeof b, "Sirens: %d loaded (%d OpenStreetMap, %d generated, %d airports), %.1f s cycle", int(sSirens.size()),
                  nOsm, int(sSirens.size()) - nOsm - nAirport, nAirport, sCycleS);
    Log(b);
    return true;
}

void OnDone(void* ref, FMOD_RESULT) {  // main thread, once per sound
    Ch* c = static_cast<Ch*>(ref);
    c->ch = nullptr;
    c->siren = -1;
    c->vol = 0;
}

void StopCh(Ch& c) {
    if (c.ch) XPLMStopAudio(c.ch);  // the callback clears it
    c.ch = nullptr;
    c.siren = -1;
    c.vol = 0;
}

bool Covered(const Siren& s) {
    if (!gState.feedMode) return false;
    const double now = FeedNow();
    for (const FeedWarning& w : FeedWarnings()) {
        if (!w.Active(now) || w.poly.size() < 3) continue;
        if (PointInPoly(s.lat, s.lon, w.poly)) return true;
    }
    return false;
}

double GroundY(double x, double y, double z) {
    if (!sProbe) sProbe = XPLMCreateProbe(xplm_ProbeY);
    XPLMProbeInfo_t pi{};
    pi.structSize = sizeof pi;
    if (XPLMProbeTerrainXYZ(sProbe, float(x), float(y), float(z), &pi) == xplm_ProbeHitTerrain) return pi.locationY;
    return y;
}

void Scan(const XPLMCameraPosition_t& cam) {
    double clat, clon, calt;
    XPLMLocalToWorld(cam.x, cam.y, cam.z, &clat, &clon, &calt);
    const double loadM = Tune("siren.load_mi", 20) * kMile;
    const double previewM = Tune("siren.preview_nm", 3) * 1852.0;
    const double dLat = loadM / 110570.0, dLon = loadM / (111320.0 * std::max(0.1, std::cos(clat * 3.14159265 / 180)));
    std::map<int, bool> seen;
    sNearestM = -1;
    for (long long r = (long long)std::floor((clat - dLat + 90) * 4); r <= (long long)std::floor((clat + dLat + 90) * 4); ++r)
        for (long long c = (long long)std::floor((clon - dLon + 180) * 4); c <= (long long)std::floor((clon + dLon + 180) * 4); ++c) {
            auto it = sGrid.find(r * 10000LL + c);
            if (it == sGrid.end()) continue;
            for (int i : it->second) {
                const Siren& s = sSirens[i];
                double x, y, z;
                XPLMWorldToLocal(s.lat, s.lon, calt, &x, &y, &z);
                const double dh = std::hypot(x - cam.x, z - cam.z);
                if (dh > loadM) continue;
                seen[i] = true;
                if (sNearestM < 0 || dh < sNearestM) {
                    sNearestM = dh;
                    sNearestSrc = s.src;
                }
                SirenState& st = sNear[i];
                st.x = x;
                st.z = z;
                if (!st.haveY) st.y = cam.y;  // until a sound starts and the ground is probed
                // a scenario's first siren.start_delay_s are quiet (then the covered sirens start, staggered)
                const bool on = (Covered(s) && !ScenarioStartQuiet(Tune("siren.start_delay_s", 45))) || (sPreview && dh <= previewM);
                if (on && !st.on) {
                    std::uniform_real_distribution<double> u(0, std::max(0.0f, Tune("siren.stagger_s", 8)));
                    st.nextStart = sNow + u(sRng);
                } else if (!on && st.on) {
                    st.nextStart = -1;  // the current cycle finishes
                }
                st.on = on;
            }
        }
    // drop sirens that left the working set (their sound stops)
    for (auto it = sNear.begin(); it != sNear.end();) {
        if (!seen.count(it->first)) {
            for (Ch& c : sCh)
                if (c.siren == it->first) StopCh(c);
            it = sNear.erase(it);
        } else {
            ++it;
        }
    }
}
}  // namespace

void SirensSetOn(bool on) {
    sOn = on;
    Log(std::string("Sirens ") + (on ? "on" : "off"));
}
bool SirensOn() { return sOn; }
void SirensSetPreview(bool on) {
    sPreview = on;
    sScanT = 1e9;  // rescan now
    Log(std::string("Siren preview ") + (on ? "ON: sirens within " + std::to_string(int(Tune("siren.preview_nm", 3))) +
                                                  " nm of the camera sound"
                                            : "off"));
}
bool SirensPreview() { return sPreview; }
std::string SirensDescribe() { return sDesc; }

void SirensShutdown() {
    for (Ch& c : sCh) StopCh(c);
    sNear.clear();
}

void SirensUpdate(float dt) {
    sNow += dt;
    if (!sOn || Tune("siren.enabled", 1) < 0.5f) {
        for (Ch& c : sCh)
            if (c.ch) StopCh(c);
        for (auto& kv : sNear) kv.second.on = false, kv.second.nextStart = -1;
        sDesc = "Sirens off";
        return;
    }
    if (!gState.feedMode && !sPreview) {  // nothing can turn a siren on: keep idle (current cycles finish)
        for (auto& kv : sNear) kv.second.on = false, kv.second.nextStart = -1;
    }
    if (!EnsureLoaded()) {
        sDesc = "Sirens: no siren data";
        return;
    }
    if (!sPaused) sPaused = XPLMFindDataRef("sim/time/paused");
    XPLMCameraPosition_t cam;
    XPLMReadCameraPosition(&cam);
    sScanT += dt;
    if (sScanT >= std::max(0.5f, Tune("siren.scan_s", 2))) {  // always: the nearest-siren readout
        sScanT = 0;
        Scan(cam);
    }

    // cycles: start / repeat
    const double repeat = std::max(0.0f, Tune("siren.repeat_s", 240));
    std::uniform_real_distribution<double> jit(0, std::max(0.0f, Tune("siren.repeat_jitter_s", 40)));
    int sounding = 0;
    sCovered = 0;
    for (auto& kv : sNear) {
        SirenState& st = kv.second;
        sCovered += st.on;
        if (st.nextStart >= 0 && sNow >= st.nextStart) {
            st.cycleStart = sNow;
            st.nextStart = st.on ? sNow + sCycleS + repeat + jit(sRng) : -1;
        }
        const double ph = sNow - st.cycleStart;
        st.dist = 1e30;
        if (ph >= 0 && ph < sCycleS) {
            ++sounding;
            st.dist = std::sqrt((st.x - cam.x) * (st.x - cam.x) + (st.y - cam.y) * (st.y - cam.y) + (st.z - cam.z) * (st.z - cam.z));
        }
    }

    // which sirens get a sound: the nearest sounding ones in range
    const double range = std::max(100.0, Tune("siren.range_mi", 3) * kMile);
    std::vector<std::pair<double, int>> cand;
    for (auto& kv : sNear)
        if (kv.second.dist <= range) cand.push_back({kv.second.dist, kv.first});
    std::sort(cand.begin(), cand.end());
    const int maxN = std::clamp(int(Tune("siren.max", 6)), 0, kMaxCh);
    if (int(cand.size()) > maxN) cand.resize(maxN);
    for (Ch& c : sCh) {  // stop sounds no longer wanted
        if (!c.ch) continue;
        bool want = false;
        for (auto& p : cand) want |= p.second == c.siren;
        if (!want) StopCh(c);
    }
    const XPLMAudioBus bus = XPLMAudioBus(int(Tune("siren.bus", float(xplm_AudioExteriorEnvironment))));
    const double fadeM = std::clamp(double(Tune("siren.fade_m", 800)), 1.0, range);
    const double fullM = std::max(1.0f, Tune("siren.full_m", 150));
    const double rolloff = Tune("siren.rolloff", 1.0f);
    const double master = std::max(0.0f, Tune("siren.volume", 3.0f)) * gSettings.masterVol / 100.0 * gSettings.sirenVol / 100.0;
    const bool paused = sPaused && XPLMGetDatai(sPaused);
    const double a = 1.0 - std::exp(-double(dt) / 0.3);
    int playing = 0;
    for (auto& p : cand) {
        SirenState& st = sNear[p.second];
        Ch* c = nullptr;
        for (Ch& k : sCh)
            if (k.ch && k.siren == p.second) c = &k;
        if (!c) {  // start it at the right point of its cycle
            for (Ch& k : sCh)
                if (!k.ch) {
                    c = &k;
                    break;
                }
            if (!c) continue;
            const size_t off = std::min(sPcm.size() - 1, size_t(std::max(0.0, sNow - st.cycleStart) * sFs));
            if (sPcm.size() - off < size_t(sFs / 2)) continue;  // under half a second left: not worth it
            if (!st.haveY) {
                st.y = GroundY(st.x, st.y, st.z);
                st.haveY = true;
            }
            c->siren = p.second;
            c->vol = 0;
            c->ch = XPLMPlayPCMOnBus(sPcm.data() + off, uint32_t((sPcm.size() - off) * sizeof(int16_t)),
                                     FMOD_SOUND_FORMAT_PCM16, sFs, 1, 0, bus, OnDone, c);
            if (!c->ch) {
                c->siren = -1;
                continue;
            }
            XPLMSetAudioVolume(c->ch, 0);
            XPLMSetAudioFadeDistance(c->ch, 100000.0f, 100001.0f);  // no FMOD distance fade: the level is ours
        }
        ++playing;
        const double d = p.first;
        const double edge = std::clamp((range - d) / fadeM, 0.0, 1.0);
        const double level = paused ? 0.0 : master * std::pow(fullM / std::max(d, fullM), rolloff) * edge * edge * (3 - 2 * edge);
        c->vol += float((level - c->vol) * a);
        FMOD_VECTOR pos = {float(st.x), float(st.y + Tune("siren.height_m", 15)), float(st.z)}, vel = {0, 0, 0};
        XPLMSetAudioPosition(c->ch, &pos, &vel);
        XPLMSetAudioVolume(c->ch, c->vol);
    }
    char b[200];
    char nb[64];
    if (sNearestM < 0) std::snprintf(nb, sizeof nb, "none within %.0f mi", Tune("siren.load_mi", 20));
    else std::snprintf(nb, sizeof nb, "%.2f mi (%s)", sNearestM / kMile, sNearestSrc == 'o' ? "OSM" : sNearestSrc == 'a' ? "airport" : "generated");
    std::snprintf(b, sizeof b, "Sirens: nearest %s; %d within %.0f mi, %d on, %d sounding, %d heard%s", nb,
                  int(sNear.size()), Tune("siren.load_mi", 20), sCovered, sounding, playing, sPreview ? " (preview)" : "");
    sDesc = b;
}

}  // namespace tx

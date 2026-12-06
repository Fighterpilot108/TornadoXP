// TornadoXP - the tornado's roar (user 2026-12-05).
// - the sound: our own synthesized roar (voicetest/roar_synth.py, "roar A": seed 1, gust 2 dB, no flutter), in three
//   distance versions made from the same noise - sounds/roar_0km.wav, roar_3km.wav, roar_6km.wav (air absorption
//   over 0 / 3 / 6 km) - so they blend into each other without a seam; mono PCM16, loop seamlessly
// - each tornado on the ground near the camera plays all three as looping 3-D sounds at its base (+sound.height_m) on
//   X-Plane's exterior environment bus, so X-Plane muffles it inside the cockpit by itself; FMOD's own distance fade
//   is pushed out of the way (min distance 100 km) and the level is ours:
//     nothing beyond sound.range_m (6 km), fading in over the outer sound.fade_m, then ~1/distance
//     (sound.rolloff) up to full at sound.full_m; x strength by EF (sound.ef_min at EF0 .. 1 at EF5) x the
//     touchdown / rope-out ramp x sound.volume
//   the three versions cross-fade by distance (equal power); no sound delay (user: the roar is uniform)
// - the sound.max nearest tornadoes play (3 channels each)
// Tuning (tornado.cfg): sound.enabled, sound.volume, sound.range_m, sound.fade_m, sound.full_m, sound.rolloff,
// sound.ef_min, sound.height_m, sound.max, sound.bus.
#include "tornadoxp.h"

#include "XPLMCamera.h"
#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"
#include "XPLMSound.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace tx {
namespace {
constexpr int kVersions = 3;
constexpr double kVersionM[kVersions] = {0, 3000, 6000};  // distance each version was made for
constexpr int kSlots = 4;

struct Pcm {
    std::vector<int16_t> s;
    int fs = 0;
};
Pcm sPcm[kVersions];
bool sLoaded = false, sLoadTried = false;

struct Slot {
    int id = 0;              // tornado (storm id; -1 the preview tornado; 0 free)
    FMOD_CHANNEL* ch[kVersions] = {};
    float vol[kVersions] = {};
    bool seen = false;
};
Slot sSlot[kSlots];

bool sOn = true;
std::string sDesc = "Roar: no tornado in range";
XPLMDataRef sPaused = nullptr, sY = nullptr, sAgl = nullptr;

bool LoadWav(const std::filesystem::path& p, Pcm& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(d.data() + 8, "WAVE", 4)) return false;
    int ch = 0, bits = 0, fmt = 0;
    size_t i = 12;
    while (i + 8 <= d.size()) {
        uint32_t len;
        std::memcpy(&len, d.data() + i + 4, 4);
        const char* body = d.data() + i + 8;
        if (i + 8 + len > d.size()) len = uint32_t(d.size() - i - 8);
        if (!std::memcmp(d.data() + i, "fmt ", 4) && len >= 16) {
            uint16_t v;
            std::memcpy(&v, body, 2); fmt = v;
            std::memcpy(&v, body + 2, 2); ch = v;
            uint32_t r;
            std::memcpy(&r, body + 4, 4); out.fs = int(r);
            std::memcpy(&v, body + 14, 2); bits = v;
        } else if (!std::memcmp(d.data() + i, "data", 4)) {
            if (fmt != 1 || ch != 1 || bits != 16) return false;
            out.s.resize(len / 2);
            std::memcpy(out.s.data(), body, out.s.size() * 2);
            return !out.s.empty() && out.fs > 0;
        }
        i += 8 + len + (len & 1);
    }
    return false;
}

bool EnsureLoaded() {
    if (sLoadTried) return sLoaded;
    sLoadTried = true;
    const char* names[kVersions] = {"roar_0km.wav", "roar_3km.wav", "roar_6km.wav"};
    for (int v = 0; v < kVersions; ++v) {
        const auto p = std::filesystem::path(gPluginDir) / "sounds" / names[v];
        if (!LoadWav(p, sPcm[v])) {
            Log(std::string("Roar: could not load ") + p.string() + " (mono PCM16 WAV expected) - no tornado sound");
            return false;
        }
    }
    sLoaded = true;
    Log("Roar: sounds loaded (" + std::to_string(sPcm[0].s.size() / sPcm[0].fs) + " s loops)");
    return true;
}

void OnDone(void* ref, FMOD_RESULT) { *static_cast<FMOD_CHANNEL**>(ref) = nullptr; }  // main thread, once per sound

void StopSlot(Slot& s) {
    for (int v = 0; v < kVersions; ++v)
        if (s.ch[v]) XPLMStopAudio(s.ch[v]);  // the callback clears ch[v]
    for (int v = 0; v < kVersions; ++v) {
        s.ch[v] = nullptr;
        s.vol[v] = 0;
    }
    s.id = 0;
}

bool StartSlot(Slot& s, int id) {
    s.id = id;
    const XPLMAudioBus bus = XPLMAudioBus(int(Tune("sound.bus", float(xplm_AudioExteriorEnvironment))));
    for (int v = 0; v < kVersions; ++v) {
        Pcm& p = sPcm[v];
        s.ch[v] = XPLMPlayPCMOnBus(p.s.data(), uint32_t(p.s.size() * sizeof(int16_t)), FMOD_SOUND_FORMAT_PCM16, p.fs, 1,
                                   1, bus, OnDone, &s.ch[v]);
        s.vol[v] = 0;
        if (!s.ch[v]) {
            Log("Roar: X-Plane could not start the sound");
            StopSlot(s);
            return false;
        }
        XPLMSetAudioVolume(s.ch[v], 0);
        XPLMSetAudioFadeDistance(s.ch[v], 100000.0f, 100001.0f);  // no FMOD distance fade: the level is ours
    }
    return true;
}

// 0..1: louder while the funnel comes down, quieter while it ropes out (like the winds, flight.cpp)
double StageK(const Storm& s) {
    switch (s.stage) {
        case TorStage::Touchdown: return std::clamp(s.stageT / std::max(1.0f, Tune("life.descent_s", 40)), 0.0f, 1.0f);
        case TorStage::OnGround: return 1;
        case TorStage::RopeOut:
            if (s.shape != Rope) return 1;
            return 1.0 - std::clamp(double(s.stageT) / std::max(1.0f, Tune("life.handoff_s", 6) + Tune("life.ropeout_s", 40)), 0.0, 1.0);
        default: return 0;
    }
}

struct Src {
    int id;
    double x, y, z, dist;
    double gain;  // EF x stage
};
}  // namespace

bool LoadPcm16Wav(const std::string& path, std::vector<int16_t>& samples, int& fs) {
    Pcm p;
    if (!LoadWav(std::filesystem::path(path), p)) return false;
    samples = std::move(p.s);
    fs = p.fs;
    return true;
}

void RoarSetOn(bool on) {
    sOn = on;
    Log(std::string("Roar ") + (on ? "on" : "off"));
}
bool RoarOn() { return sOn; }
std::string RoarDescribe() { return sDesc; }

void RoarShutdown() {
    for (Slot& s : sSlot) StopSlot(s);
}

void RoarUpdate(float dt) {
    std::vector<Src> srcs;
    const bool want = sOn && Tune("sound.enabled", 1) >= 0.5f;
    if (want && EnsureLoaded()) {
        if (!sPaused) {
            sPaused = XPLMFindDataRef("sim/time/paused");
            sY = XPLMFindDataRef("sim/flightmodel/position/local_y");
            sAgl = XPLMFindDataRef("sim/flightmodel/position/y_agl");
        }
        XPLMCameraPosition_t cam;
        XPLMReadCameraPosition(&cam);
        const double range = std::max(100.0f, Tune("sound.range_m", 6000));
        const double efMin = std::clamp(Tune("sound.ef_min", 0.45f), 0.0f, 1.0f);
        const double up = Tune("sound.height_m", 150);
        // ground under the aircraft: close enough for where the sound comes from
        const double groundY = (sY && sAgl) ? XPLMGetDatad(sY) - XPLMGetDataf(sAgl) : cam.y;
        auto add = [&](int id, double lat, double lon, double groundElev, bool useElev, int ef, double k) {
            if (k <= 0) return;
            double x, y, z;
            XPLMWorldToLocal(lat, lon, useElev ? groundElev : 0, &x, &y, &z);
            if (!useElev) y = groundY;
            y += up;
            const double d = std::sqrt((x - cam.x) * (x - cam.x) + (y - cam.y) * (y - cam.y) + (z - cam.z) * (z - cam.z));
            if (d > range) return;
            srcs.push_back({id, x, y, z, d, (efMin + (1 - efMin) * std::clamp(ef, 0, 5) / 5.0) * k});
        };
        if (gState.feedMode) {
            for (const Storm& s : StormList()) {
                // the brain's stage, or the drawn funnel if more of it is down (one made by hand in the Debug window)
                double k = StageK(s);
                int ef = s.ef;
                if (s.tw >= 0 && TwExists(s.tw) && TwGroundK(s.tw) > k) k = TwGroundK(s.tw), ef = TwEf(s.tw);
                add(s.id, s.torLat, s.torLon, 0, false, ef, k);
            }
        } else if (PreviewActive() && TornadoExists()) {
            double lat, lon, elev;
            TornadoGeo(lat, lon, elev);
            add(-1, lat, lon, elev, true, TornadoEf(), 1);
        }
        std::sort(srcs.begin(), srcs.end(), [](const Src& a, const Src& b) { return a.dist < b.dist; });
        const int maxN = std::clamp(int(Tune("sound.max", 2)), 0, kSlots);
        if (int(srcs.size()) > maxN) srcs.resize(maxN);
    }

    // match sounds to tornadoes: keep the ones still wanted, stop the rest, start new ones
    for (Slot& s : sSlot) s.seen = false;
    for (const Src& src : srcs)
        for (Slot& s : sSlot)
            if (s.id == src.id) s.seen = true;
    for (Slot& s : sSlot)
        if (s.id && !s.seen) StopSlot(s);
    const bool paused = sPaused && XPLMGetDatai(sPaused);
    const double range = std::max(100.0f, Tune("sound.range_m", 6000));
    const double fadeM = std::clamp(double(Tune("sound.fade_m", 1000)), 1.0, range);
    const double fullM = std::max(1.0f, Tune("sound.full_m", 400));
    const double rolloff = Tune("sound.rolloff", 1.0f);
    const double master = std::max(0.0f, Tune("sound.volume", 4.0f)) * gSettings.masterVol / 100.0 * gSettings.roarVol / 100.0;
    const double a = 1.0 - std::exp(-double(dt) / 0.3);  // volume smoothing (no zipper noise)
    char b[160];
    sDesc = srcs.empty() ? "Roar: no tornado in range" : "";
    for (const Src& src : srcs) {
        Slot* slot = nullptr;
        for (Slot& s : sSlot)
            if (s.id == src.id) slot = &s;
        if (!slot) {
            for (Slot& s : sSlot)
                if (!s.id) {
                    slot = &s;
                    break;
                }
            if (!slot || !StartSlot(*slot, src.id)) continue;
            Log("Roar: tornado " + (src.id < 0 ? std::string("(preview)") : "S" + std::to_string(src.id)) + " in earshot, " +
                std::to_string(int(src.dist)) + " m");
        }
        // level: fade in at the edge of the range, then ~1/distance up to full
        const double edge = std::clamp((range - src.dist) / fadeM, 0.0, 1.0);
        const double distG = std::pow(fullM / std::max(src.dist, fullM), rolloff);
        const double level = paused ? 0.0 : master * src.gain * distG * edge * edge * (3 - 2 * edge);
        // tone: equal-power cross-fade between the two distance versions around this distance
        double w[kVersions] = {};
        const double dd = std::clamp(src.dist, kVersionM[0], kVersionM[kVersions - 1]);
        for (int v = 0; v + 1 < kVersions; ++v)
            if (dd <= kVersionM[v + 1]) {
                const double t = (dd - kVersionM[v]) / (kVersionM[v + 1] - kVersionM[v]);
                w[v] = std::cos(t * 1.5707963);
                w[v + 1] = std::sin(t * 1.5707963);
                break;
            }
        FMOD_VECTOR pos = {float(src.x), float(src.y), float(src.z)}, vel = {0, 0, 0};
        for (int v = 0; v < kVersions; ++v) {
            if (!slot->ch[v]) continue;
            slot->vol[v] += float((level * w[v] - slot->vol[v]) * a);
            XPLMSetAudioPosition(slot->ch[v], &pos, &vel);
            XPLMSetAudioVolume(slot->ch[v], slot->vol[v]);
        }
        if (sDesc.empty()) {
            std::snprintf(b, sizeof b, "Roar: %s %.1f km, level %.2f", src.id < 0 ? "preview tornado" : ("S" + std::to_string(src.id)).c_str(),
                          src.dist / 1000.0, level);
            sDesc = b;
        }
    }
    if (srcs.size() > 1) sDesc += " (+" + std::to_string(srcs.size() - 1) + " more)";
}

}  // namespace tx

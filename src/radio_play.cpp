// TornadoXP - the weather radio in the sim: tornado warnings near the aircraft, read aloud like NOAA Weather Radio.
//
// Each warning heard for the first time (a new warning, or one already in force when we tune in) is read with the
// alert header (sound-alike bursts + two-tone, src/radio: never a decodable SAME message, nothing near 1050 Hz) and
// the end-of-message bursts; an upgrade of its wording (observed, considerable, catastrophic, PDS, emergency) is read
// without them. Plain updates (SVS) are not read.
//   - range: warnings whose polygon is within radio.range_nm (100) of the aircraft; the Feed window cycles
//     25 / 50 / 100 / 150 / 250 nm / every warning
//   - a queue, in order of danger then issue time; a reading is never cut off (radio.interrupt 1: an emergency or
//     catastrophic warning does cut in); queued warnings that ended are dropped, updated ones read in their newest form
//   - audio made on a worker thread (Windows speech, ~0.5 s), played on X-Plane's UI bus (radio.bus) through the
//     SDK's XPLMPlayPCMOnBus; nothing is written to disk
// Tuning (tornado.cfg): radio.enabled, radio.range_nm, radio.header, radio.eom, radio.interrupt, radio.volume,
// radio.bus, radio.voice_pct, radio.static_pct, radio.rate, radio.tone_s, radio.queue_max.
#include "tornadoxp.h"

#include "XPLMSound.h"

// TX_RADIO_FAKE (offline harness): silent clips as long as a reading would be, no speech engine
#if defined(_WIN32) && !defined(TX_RADIO_FAKE)
#define TX_RADIO_REAL 1
#include "nwr_radio.h"
#endif
#if defined(TX_RADIO_REAL) || defined(TX_RADIO_FAKE)
#define TX_RADIO_ANY 1
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace tx {
namespace {
constexpr double kPi = 3.14159265358979323846;

struct Item {
    std::string pid, key, label;
    bool header = false;
    int prio = 0;
    double issue = 0;
};
struct Clip {
    std::vector<int16_t> pcm;
    int fs = 22050;
    std::string label, err;
};

bool sOn = true, sInitDone = false, sFeedWas = false, sReplayReq = false, sWarnedOs = false;
int sRangeIdx = -1;  // -1: radio.range_nm from tornado.cfg
const float kRanges[] = {25, 50, 100, 150, 250, 0};  // 0 = every warning
std::set<std::string> sHeard;        // product ids already taken in
std::map<std::string, int> sLevel;   // warning key -> tag rank already read
std::vector<Item> sQueue;
std::future<std::shared_ptr<Clip>> sRender;
bool sRendering = false;
bool sDropRender = false;  // Stop pressed while a reading was being made: do not play it
Item sRenderItem, sPlayingItem;
std::shared_ptr<Clip> sPlaying, sLast;
FMOD_CHANNEL* sChan = nullptr;
double sLastNow = 0;
float sScanT = 1e9f;

// observed 1, considerable / PDS 2, catastrophic / emergency 4
int Rank(const FeedWarning& w) {
    return (w.tornadoTag == "OBSERVED" ? 1 : 0) + (w.damageTag == "CONSIDERABLE" || w.pds ? 2 : 0) +
           (w.damageTag == "CATASTROPHIC" || w.emergency ? 4 : 0);
}
std::string Label(const FeedWarning& w) {
    std::string s = w.wfo + " " + WarnNum(w);
    if (w.emergency) s += " tornado emergency";
    else if (w.damageTag == "CATASTROPHIC") s += " catastrophic";
    else if (w.damageTag == "CONSIDERABLE") s += " considerable";
    if (w.tornadoTag == "OBSERVED") s += ", observed";
    return s;
}
float RangeNm() { return sRangeIdx < 0 ? float(gSettings.radioRangeNm) : kRanges[sRangeIdx]; }  // 0 = every warning
float Volume() { return std::clamp(Tune("radio.volume", 1.0f) * gSettings.masterVol / 100.0f * gSettings.radioVol / 100.0f, 0.0f, 1.0f); }

// aircraft to the warning polygon in nm (0 inside)
double DistNm(double aLat, double aLon, const std::vector<LatLon>& poly) {
    if (poly.empty()) return 1e9;
    const double kx = std::cos(aLat * kPi / 180.0) * 60.0;
    auto X = [&](const LatLon& p) { return (p.second - aLon) * kx; };
    auto Y = [&](const LatLon& p) { return (p.first - aLat) * 60.0; };
    bool inside = false;
    double best = 1e9;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const double xi = X(poly[i]), yi = Y(poly[i]), xj = X(poly[j]), yj = Y(poly[j]);
        if ((yi > 0) != (yj > 0) && 0 < (xj - xi) * (0 - yi) / (yj - yi) + xi) inside = !inside;
        const double dx = xj - xi, dy = yj - yi, l2 = dx * dx + dy * dy;
        const double t = l2 > 0 ? std::clamp(-(xi * dx + yi * dy) / l2, 0.0, 1.0) : 0.0;
        best = std::min(best, std::hypot(xi + t * dx, yi + t * dy));
    }
    return inside ? 0.0 : best;
}

const FeedWarning* ActiveWarning(const std::string& key, double now) {
    for (const FeedWarning& w : FeedWarnings())
        if (w.key == key && w.Active(now)) return &w;
    return nullptr;
}

void StopAudio() {
    if (sChan) XPLMStopAudio(sChan);  // the completion callback clears sChan
}

void Reset() {
    StopAudio();
    sQueue.clear();
    sHeard.clear();
    sLevel.clear();
    sScanT = 1e9f;
}

void OnDone(void*, FMOD_RESULT) {  // main thread, once per sound (also after XPLMStopAudio)
    sChan = nullptr;
    if (sPlaying) sLast = sPlaying;
    sPlaying.reset();
}

bool Play(const std::shared_ptr<Clip>& c) {
    if (!c || c->pcm.empty()) return false;
    sPlaying = c;
    sChan = XPLMPlayPCMOnBus(c->pcm.data(), uint32_t(c->pcm.size() * sizeof(int16_t)), FMOD_SOUND_FORMAT_PCM16, c->fs, 1, 0,
                             XPLMAudioBus(int(Tune("radio.bus", float(xplm_AudioUI)))), OnDone, nullptr);
    if (!sChan) {  // the callback has already run with the error
        sPlaying.reset();
        Log("Radio: X-Plane could not play the audio");
        return false;
    }
    XPLMSetAudioVolume(sChan, Volume());
    return true;
}

// new warnings and upgrades in range -> the queue
void Scan(double now) {
    double aLat, aLon, aElev;
    AircraftGeo(aLat, aLon, aElev);
    const float range = RangeNm();
    for (const FeedWarning& w : FeedWarnings()) {
        if (!w.Active(now) || w.productId.empty() || sHeard.count(w.productId)) continue;
        const double d = DistNm(aLat, aLon, w.poly);
        if (range > 0 && d > range) continue;  // not taken in: read if a later product comes in range
        sHeard.insert(w.productId);
        const int r = Rank(w);
        auto lv = sLevel.find(w.key);
        const bool first = lv == sLevel.end(), upgrade = !first && r > lv->second;
        if (!first && !upgrade) continue;  // a plain update of a warning already read
        sLevel[w.key] = first ? r : std::max(r, lv->second);
        Item it;
        it.pid = w.productId;
        it.key = w.key;
        it.label = Label(w);
        it.header = first && Tune("radio.header", 1) > 0.5f;
        it.prio = r * 2 + (first ? 1 : 0);
        it.issue = w.issue;
        auto q = std::find_if(sQueue.begin(), sQueue.end(), [&](const Item& x) { return x.key == w.key; });
        char b[200];
        if (q != sQueue.end()) {  // still waiting: read it once, in its newest form
            it.header = it.header || q->header;
            it.prio = std::max(it.prio, q->prio);
            *q = it;
            std::snprintf(b, sizeof b, "Radio: %s updated while waiting", it.label.c_str());
        } else {
            sQueue.push_back(it);
            std::snprintf(b, sizeof b, "Radio: queued %s (%s, %.0f nm away)", it.label.c_str(),
                          first ? "new to the radio" : "upgrade", d);
        }
        Log(b);
    }
    std::stable_sort(sQueue.begin(), sQueue.end(),
                     [](const Item& a, const Item& b) { return a.prio != b.prio ? a.prio > b.prio : a.issue < b.issue; });
    const size_t cap = size_t(std::max(1.0f, Tune("radio.queue_max", 8)));
    while (sQueue.size() > cap) {
        Log("Radio: queue full, dropped " + sQueue.back().label);
        sQueue.pop_back();
    }
}

#ifdef TX_RADIO_ANY
// the next queued warning still in force -> audio on a worker thread
void StartNext(double now) {
    while (!sQueue.empty()) {
        Item it = sQueue.front();
        sQueue.erase(sQueue.begin());
        const FeedWarning* w = ActiveWarning(it.key, now);
        if (!w) {
            Log("Radio: " + it.label + " ended before its turn, not read");
            continue;
        }
        const std::string text = FeedProductText(w->productId);  // its newest product
        if (text.empty()) {
            Log("Radio: no text for " + w->productId + ", not read");
            continue;
        }
#ifdef TX_RADIO_FAKE
        const bool hdr = it.header;
        sRenderItem = it;
        sRenderItem.label = Label(*w);
        const std::string label = sRenderItem.label;
        sRender = std::async(std::launch::async, [text, hdr, label]() {
            auto c = std::make_shared<Clip>();
            c->label = label;
            c->fs = 1000;  // 1 sample per ms
            size_t words = 0;
            for (size_t i = 1; i < text.size(); ++i) words += text[i] == ' ' && text[i - 1] != ' ';
            const double secs = words / 2.6 * 0.55 + (hdr ? 16.0 : 2.0);  // ~ the spoken part + header/EOM
            c->pcm.assign(size_t(secs * 1000), 0);
            return c;
        });
        sRendering = true;
        return;
#else
        nwr::Options opt;
        opt.header = it.header ? nwr::Header::NearReal : nwr::Header::Off;
        opt.endOfMessage = Tune("radio.eom", 1) > 0.5f;
        opt.voicePct = Tune("radio.voice_pct", 35);
        opt.staticPct = Tune("radio.static_pct", 100);
        opt.speechRate = int(Tune("radio.rate", 1));
        opt.toneSeconds = std::clamp(Tune("radio.tone_s", 8), 1.0f, 25.0f);
        opt.sampleRate = 22050;
        sRenderItem = it;
        sRenderItem.label = Label(*w);
        const std::string label = sRenderItem.label;
        sRender = std::async(std::launch::async, [text, opt, label]() {
            auto c = std::make_shared<Clip>();
            c->label = label;
            c->fs = opt.sampleRate;
            std::vector<float> f;
            std::string script, info;
            if (!nwr::RenderPcm(text, opt, f, script, info, c->err)) return c;
            c->pcm.resize(f.size());
            for (size_t i = 0; i < f.size(); ++i) c->pcm[i] = int16_t(std::lround(std::clamp(f[i], -1.0f, 1.0f) * 32767.0f));
            return c;
        });
        sRendering = true;
        return;
#endif
    }
}
#endif
}  // namespace

void RadioInit() {
    sOn = Tune("radio.enabled", 1) > 0.5f;
    sInitDone = true;
}

void RadioShutdown() {
    StopAudio();
    if (sRendering && sRender.valid()) sRender.wait();
    sRendering = false;
    sQueue.clear();
    sPlaying.reset();
    sLast.reset();
}

void RadioUpdate(float dt) {
    if (!sInitDone) return;
#ifndef TX_RADIO_ANY
    if (!sWarnedOs) {
        Log("Radio: the weather radio needs Windows speech for now (not available on this system)");
        sWarnedOs = true;
    }
    (void)dt;
    return;
#else
    (void)sWarnedOs;
    if (!FeedRunning()) {
        if (sFeedWas) Reset();
        sFeedWas = false;
        return;
    }
    sFeedWas = true;
    const double now = FeedNow();
    if (now < sLastNow - 60) Reset();  // the scenario clock went back: start over
    sLastNow = now;
    if (sChan) XPLMSetAudioVolume(sChan, Volume());  // follows the Settings sliders while reading
    if (!sOn) return;
    sScanT += dt;
    if (sScanT >= 1.0f) {
        sScanT = 0;
        Scan(now);
    }
    // a finished rendering: play it, if its warning is still in force
    if (sRendering && sRender.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        sRendering = false;
        std::shared_ptr<Clip> c = sRender.get();
        const bool dropped = sDropRender;
        sDropRender = false;
        if (dropped) {
            Log("Radio: " + sRenderItem.label + " not read (stopped)");
        } else if (!c || c->pcm.empty()) {
            Log("Radio: could not make the audio for " + sRenderItem.label + (c ? ": " + c->err : std::string()));
        } else if (!ActiveWarning(sRenderItem.key, now)) {
            Log("Radio: " + sRenderItem.label + " ended before its turn, not read");
        } else if (Play(c)) {
            sPlayingItem = sRenderItem;
            Log("Radio: reading " + c->label + (sQueue.empty() ? "" : " (" + std::to_string(sQueue.size()) + " waiting)"));
        }
    }
    // an emergency cuts in only if asked to (real stations finish the message first)
    if (sPlaying && sChan && Tune("radio.interrupt", 0) > 0.5f && !sQueue.empty() && sQueue.front().prio >= 8 &&
        sPlayingItem.prio < 8) {
        Log("Radio: " + sQueue.front().label + " cuts in");
        StopAudio();
    }
    if (!sPlaying && !sRendering) {
        if (sReplayReq && sLast) {
            sReplayReq = false;
            if (Play(sLast)) Log("Radio: reading again " + sLast->label);
        } else if (!sQueue.empty() && !ScenarioStartQuiet(Tune("radio.start_delay_s", 45))) {  // a scenario's quiet start
            StartNext(now);
        }
    }
#endif
}

void RadioSetOn(bool on) {
    if (on == sOn) return;
    sOn = on;
    Reset();  // on: warnings in force in range are read from now; off: silence at once
    Log(on ? "Radio: on" : "Radio: off");
}
bool RadioOn() { return sOn; }
void RadioSkip() {
    if (sChan) {
        Log("Radio: skipped " + sPlayingItem.label);
        StopAudio();
    }
}
// Radar Station "Stop": silence now and drop what is waiting; warnings already taken in are not read again,
// new warnings (and upgrades) still are
void RadioStop() {
    if (!sChan && sQueue.empty() && !sRendering) return;
    Log("Radio: stopped" + std::string(sQueue.empty() ? "" : ", " + std::to_string(sQueue.size()) + " waiting dropped"));
    sQueue.clear();
    if (sRendering) sDropRender = true;
    StopAudio();
}
std::string RadioPlayingKey() { return sPlaying ? sPlayingItem.key : sRendering ? sRenderItem.key : std::string(); }
void RadioReplay() {
    if (!sLast) return;
    sReplayReq = true;
    StopAudio();  // whatever plays now gives way
}
void RadioUseSettingsRange() {
    sRangeIdx = -1;  // gSettings.radioRangeNm from now on
    sScanT = 1e9f;   // look again at once with the (maybe new) range
}
void RadioCycleRange() {
    sRangeIdx = (sRangeIdx + 1) % int(sizeof kRanges / sizeof kRanges[0]);
    sScanT = 1e9f;  // look again now with the new range
    Log("Radio: range " + RadioRangeLabel());
}
std::string RadioRangeLabel() {
    const float r = RangeNm();
    return r > 0 ? std::to_string(int(r)) + " nm" : "all warnings";
}
std::string RadioDescribe() {
    if (!sOn) return "Radio off";
    std::string s;
    if (sPlaying) s = "Reading " + sPlaying->label;
    else if (sRendering) s = "Tuning in " + sRenderItem.label;
    else s = "Listening";
    if (!sQueue.empty()) s += ", " + std::to_string(sQueue.size()) + " waiting";
    return s;
}

}  // namespace tx

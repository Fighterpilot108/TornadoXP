// TornadoXP - storms from radar in the sim (docs/PLAN_radar_scenario.md, Phase 3c).
//
// A historical scenario's radar scans (<plugin>/scenarios/<name>/radar/) are revealed as X-Plane's UTC clock
// passes their times. A worker thread decodes each scan and runs the storm finder and tracker (stormfind.cpp,
// the same code as the offline report), then publishes a snapshot of the active storms; storms.cpp turns them
// into storms. The worker makes no X-Plane calls (the SDK is main-thread only); its messages are logged by the
// main thread. Nothing here touches the network.
#include "json.h"
#include "stormfind.h"
#include "tornadoxp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace tx {

namespace {

struct Product {
    radar::Encoding enc;
    int nx = 0, ny = 0;
    double latN = 0, lonW = 0, dLat = 0, dLon = 0;
    std::vector<std::pair<double, std::string>> frames;  // time, file
};

using Products = std::map<std::string, Product>;

struct Job {
    std::shared_ptr<const Products> prod;  // the index as it was when queued (live mode replaces it)
    std::vector<int> scans;  // indices into prod's reflectivity frames, in order
    bool reset = false;
    double acLat = 0, acLon = 0;
    std::set<int> hold;
    int gen = 0;  // RadarForget generation it was queued in (older ones are not published)
};

fs::path sDir;
std::shared_ptr<const Products> sProd;  // main thread swaps it; jobs keep their own reference
bool sLive = false;                     // live mode: index.json changes (the live feed helper)
float sIndexT = 0;
fs::file_time_type sIndexStamp{};
radar::FinderParams sParams;
std::unique_ptr<radar::Tracker> sTracker;  // worker only
std::thread sThread;
std::mutex sMx;
std::condition_variable sCv;
std::deque<Job> sJobs;
bool sQuit = false;
std::atomic<bool> sBusy{false};
// published by the worker
std::vector<RadarStorm> sSnap;
double sSnapT = 0;
bool sSnapNew = false;
bool sCatchUp = true;   // until the first catch-up (start / time jump) has published its storms (sMx)
int sGen = 0;
std::atomic<int> sCatchDone{0}, sCatchTotal{0};  // progress of the catch-up job (Radar Station's loading bar)
bool sCatchFailed = false;  // a catch-up read no scan at all (files gone): redo it when the index changes (sMx)
std::vector<std::string> sMsgs;
// main thread
bool sRunning = false;
double sQueuedT = -1;     // time of the last scan handed to the worker (-1 none)
double sLastSim = 0;
bool sWaitIndex = false;  // the last catch-up read nothing: no new job until the index changes (live) or a retry
float sWaitT = 0;         // scenario: seconds waited since then (retried after radar.retry_s, or at a time jump)
std::string sStatus = "Radar off";
int sActive = 0;

double ParseIso(const std::string& s) {
    int y, mo, d, h, mi, se;
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (double(era) * 146097 + doe - 719468) * 86400.0 + h * 3600.0 + mi * 60.0 + se;
}

std::string ReadText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

const std::pair<double, std::string>* Nearest(const Products& prod, const char* name, double t) {
    auto it = prod.find(name);
    if (it == prod.end()) return nullptr;
    const std::pair<double, std::string>* best = nullptr;
    for (const auto& fr : it->second.frames)
        if (std::fabs(fr.first - t) <= 150 && (!best || std::fabs(fr.first - t) < std::fabs(best->first - t))) best = &fr;
    return best;
}

void Worker() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lk(sMx);
            sCv.wait(lk, [] { return sQuit || !sJobs.empty(); });
            if (sQuit) return;
            job = std::move(sJobs.front());
            sJobs.pop_front();
            sBusy = true;
        }
        std::vector<std::string> msgs;
        if (job.reset || !sTracker) sTracker = std::make_unique<radar::Tracker>(sParams);
        const Products& prod = *job.prod;
        const Product& refl = prod.at("refl");
        double lastT = 0;
        sCatchDone = 0;
        sCatchTotal = int(job.scans.size());
        for (int idx : job.scans) {
            ++sCatchDone;
            {
                std::lock_guard<std::mutex> lk(sMx);
                if (sQuit) break;  // stopping: do not finish a long catch-up
            }
            if (idx < 0 || size_t(idx) >= refl.frames.size()) continue;
            const auto& rf = refl.frames[size_t(idx)];
            std::map<std::string, std::unique_ptr<radar::Frame>> frames;
            bool ok = true;
            for (const char* name : {"refl", "echotop", "precipflag", "mesh", "azshear"}) {
                const auto* fr = std::string(name) == "refl" ? &rf : Nearest(prod, name, rf.first);
                if (!fr) continue;
                const Product& pi = prod.at(name);
                auto f = std::make_unique<radar::Frame>();
                std::string err;
                if (!radar::LoadFrame((sDir / "radar" / fs::u8path(fr->second)).u8string(), pi.enc, pi.nx, pi.ny, pi.latN,
                                      pi.lonW, pi.dLat, pi.dLon, *f, err)) {
                    msgs.push_back("Radar: " + err);
                    if (std::string(name) == "refl") ok = false;
                    continue;
                }
                frames[name] = std::move(f);
            }
            if (!ok) continue;
            radar::Scan scan;
            scan.t = rf.first;
            scan.refl = frames["refl"].get();
            auto get = [&](const char* n) { return frames.count(n) ? frames[n].get() : nullptr; };
            scan.top = get("echotop");
            scan.flag = get("precipflag");
            scan.mesh = get("mesh");
            scan.shear = get("azshear");
            const std::vector<radar::Cell> cells = radar::FindCells(scan, sParams, job.acLat, job.acLon);
            for (radar::Track& k : sTracker->Tracks()) k.hold = job.hold.count(k.id) > 0;
            sTracker->Update(scan.t, cells);
            lastT = scan.t;
        }
        std::vector<RadarStorm> snap;
        for (const radar::Track& k : sTracker->Tracks()) {
            if (k.state != radar::Track::Active) continue;
            RadarStorm r;
            r.id = k.id;
            r.t = k.t;
            r.lat = k.lat;
            r.lon = k.lon;
            r.ve = k.ve;
            r.vn = k.vn;
            r.maxDbz = k.cell.maxDbz;
            r.topKm = k.cell.topKm;
            r.meshMm = k.cell.meshMm;
            r.rot = k.matched ? k.cell.rot : 0.0f;
            r.rotLat = k.cell.rotLat;
            r.rotLon = k.cell.rotLon;
            r.severe = k.cell.severe;
            r.matched = k.matched;
            r.ageMin = float((k.t - k.spawnT) / 60.0);
            snap.push_back(r);
        }
        std::lock_guard<std::mutex> lk(sMx);
        if (lastT > 0 && job.gen == sGen) {
            sSnap.swap(snap);
            sSnapT = lastT;
            sSnapNew = true;
            sCatchUp = false;
        } else if (lastT <= 0 && job.reset && job.gen == sGen) {
            // nothing readable: show "waiting" instead of a finished-looking d / n, and retry on the next index
            sCatchDone = 0;
            sCatchTotal = 0;
            sCatchFailed = true;
        }
        for (auto& m : msgs) sMsgs.push_back(std::move(m));
        sBusy = false;
    }
}

// FinderParams from tornado.cfg (radar.<key>), so the rules can be tuned live like everything else
void ParamsFromTuning() {
    static const char* keys[] = {"cellDbz", "mergeKm", "severeDbz", "severeTopKm", "strongDbz", "hailMm", "rotation",
                                 "rotSearchKm", "minConvective", "spawnScans", "decayScans", "keepDbz", "keepTopKm",
                                 "trackMergeKm", "holdLostScans", "matchKm", "motionWindowMin", "trackRangeNm",
                                 "weatherRangeNm"};
    sParams = radar::FinderParams{};
    for (const char* k : keys) {
        float v = Tune(std::string("radar.") + k, -99999.0f);
        if (sLive) v = Tune(std::string("live.") + k, v);  // live runs: cool-season overrides (live.severeTopKm)
        if (v > -99998.0f) sParams.Set(k, v);
    }
}
}  // namespace

// radar/index.json -> a products snapshot (nullptr: unreadable or no reflectivity frames)
static std::shared_ptr<const Products> LoadIndex(std::string& err) {
    tx::JVal idx;
    if (!tx::JParser(ReadText(sDir / "radar" / "index.json")).Parse(idx)) {
        err = "no radar/index.json";
        return nullptr;
    }
    auto prod = std::make_shared<Products>();
    for (const auto& kv : idx["products"].o) {
        Product pi;
        if (!radar::EncodingFor(kv.second["mrms"].str(), pi.enc)) continue;
        pi.enc.scale = float(kv.second["encoding"]["scale"].num(pi.enc.scale));
        pi.enc.offset = float(kv.second["encoding"]["offset"].num(pi.enc.offset));
        const tx::JVal& g = kv.second["grid"];
        pi.nx = int(g["nx"].num());
        pi.ny = int(g["ny"].num());
        pi.latN = g["lat_n"].num();
        pi.lonW = g["lon_w"].num();
        pi.dLat = g["dlat"].num();
        pi.dLon = g["dlon"].num();
        for (const tx::JVal& f : kv.second["frames"].a) pi.frames.push_back({ParseIso(f["t"].str()), f["file"].str()});
        (*prod)[kv.first] = pi;
    }
    if (!prod->count("refl") || prod->at("refl").frames.empty()) {
        err = "no reflectivity frames yet";
        return nullptr;
    }
    return prod;
}

bool RadarStart(const std::string& scenarioDir, bool live) {
    RadarStop();
    sDir = fs::u8path(scenarioDir);
    sLive = live;
    sIndexT = 0;
    std::error_code ec;
    sIndexStamp = fs::last_write_time(sDir / "radar" / "index.json", ec);
    std::string err;
    if (live) {
        // the index on disk may be a previous session's (another area, files about to be deleted): wait until the
        // helper writes its own (at once when it resumes the same area, else after its first catch-up). The helper
        // is started just before this: an index written in the last few seconds is already its own.
        if (!ec && fs::file_time_type::clock::now() - sIndexStamp < std::chrono::seconds(10)) sIndexStamp = {};
        sProd.reset();
        err = "waiting for the live feed helper";
    } else {
        sProd = LoadIndex(err);
    }
    sWaitIndex = false;
    sWaitT = 0;
    sCatchFailed = false;
    if (!sProd && !live) {
        sStatus = "Radar: " + err + " in the scenario";
        Log(sStatus);
        return false;
    }
    ParamsFromTuning();
    Log("Radar: storm finder settings\n" + sParams.Describe());
    sQuit = false;
    sJobs.clear();
    sSnap.clear();
    sSnapNew = false;
    sCatchUp = true;
    sQueuedT = -1;
    sLastSim = 0;
    sTracker.reset();
    sThread = std::thread(Worker);
    sRunning = true;
    char b[160];
    if (sProd) {
        const auto& fr = sProd->at("refl").frames;
        std::snprintf(b, sizeof b, "Radar%s: %zu scans %s-%s", live ? " (live)" : "", fr.size(), HhMmZ(fr.front().first).c_str(),
                      HhMmZ(fr.back().first).c_str());
    } else {
        std::snprintf(b, sizeof b, "Radar (live): waiting for the first scans (%s)", err.c_str());
    }
    sStatus = b;
    Log(sStatus);
    return true;
}

void RadarStop() {
    if (sThread.joinable()) {
        {
            std::lock_guard<std::mutex> lk(sMx);
            sQuit = true;
            sJobs.clear();
        }
        sCv.notify_all();
        sThread.join();
    }
    sTracker.reset();
    sSnap.clear();
    sProd.reset();
    sRunning = false;
    sStatus = "Radar off";
}

bool RadarRunning() { return sRunning; }
bool RadarIdle() {  // no scan being worked on or waiting (the offline harness waits for this)
    std::lock_guard<std::mutex> lk(sMx);
    return !sBusy && sJobs.empty();
}

bool RadarCatchUpProgress(int& done, int& total) {  // while the start-up / time-jump catch-up runs
    std::lock_guard<std::mutex> lk(sMx);
    if (!sRunning || !sCatchUp) return false;
    done = sCatchDone, total = sCatchTotal;
    return true;
}
bool RadarReady() {  // storms of the current catch-up are published (warnings can be matched to them)
    std::lock_guard<std::mutex> lk(sMx);
    return sRunning && sProd && !sCatchUp;
}

std::vector<std::string> ScenarioList() {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(fs::u8path(gPluginDir) / "scenarios", ec))
        if (e.is_directory() && fs::exists(e.path() / "radar" / "index.json")) out.push_back(e.path().filename().u8string());
    std::sort(out.begin(), out.end());
    return out;
}

void RadarUpdate(double simT, double acLat, double acLon, const std::set<int>& hold, float dt) {
    if (!sRunning) return;
    {
        std::lock_guard<std::mutex> lk(sMx);
        for (const std::string& m : sMsgs) Log(m);
        sMsgs.clear();
        if (sCatchFailed) {
            sCatchFailed = false;
            sWaitIndex = true;
            sWaitT = 0;
            Log(sLive ? "Radar: none of the catch-up scans could be read - waiting for a new radar index"
                      : "Radar: none of the catch-up scans could be read - trying again shortly");
        }
    }
    if (sWaitIndex && !sLive) {
        // a scenario's index never changes on its own: retry after a while (files may have been copied in since)
        // or at once when the sim time jumps (other scans)
        sWaitT += dt;
        const bool jumped = sLastSim > 0 && (simT < sLastSim - 60 || simT > sLastSim + 1800);
        if (jumped || sWaitT >= Tune("radar.retry_s", 30)) {
            std::string err;
            if (auto p = LoadIndex(err)) sProd = p;
            sWaitIndex = false;
            sQueuedT = -1;  // a reset catch-up
        }
    }
    if (sLive) {  // the live feed helper rewrote the index: new scans (and old ones pruned)
        sIndexT += dt;
        if (sIndexT >= Tune("live.poll_s", 5)) {
            sIndexT = 0;
            std::error_code ec;
            const auto st = fs::last_write_time(sDir / "radar" / "index.json", ec);
            if (!ec && st != sIndexStamp) {
                std::string err;
                if (auto p = LoadIndex(err)) {
                    const bool first = !sProd;
                    sProd = p;
                    sIndexStamp = st;
                    if (sWaitIndex) sQueuedT = -1;  // redo the catch-up from scratch on the new scans
                    sWaitIndex = false;
                    if (first) Log("Radar (live): first scans arrived");
                }
            }
        }
    }
    if (!sProd || sWaitIndex) return;
    {
        std::lock_guard<std::mutex> lk(sMx);
        if (sBusy || !sJobs.empty()) return;  // one job at a time
    }
    const auto& frames = sProd->at("refl").frames;
    int idx = -1;
    for (size_t i = 0; i < frames.size() && frames[i].first <= simT; ++i) idx = int(i);
    Job job;
    job.prod = sProd;
    job.acLat = acLat;
    job.acLon = acLon;
    job.hold = hold;
    {
        std::lock_guard<std::mutex> lk(sMx);
        job.gen = sGen;
    }
    const bool jumped = sLastSim > 0 && (simT < sLastSim - 60 || simT > sLastSim + 1800);
    sLastSim = simT;
    if (idx < 0) {
        sQueuedT = -1;
        return;
    }
    const double tIdx = frames[size_t(idx)].first;
    if (jumped || sQueuedT < 0 || tIdx < sQueuedT) {
        // a new start or a time jump: rebuild the storms from the last 30 minutes of scans
        job.reset = true;
        for (int i = std::max(0, idx - int(Tune("radar.catchup_scans", 15))); i <= idx; ++i) job.scans.push_back(i);
        char b[120];
        std::snprintf(b, sizeof b, "Radar: %s at %s, catching up on %zu scans", sQueuedT < 0 ? "starting" : "sim time jumped",
                      HhMmZ(simT).c_str(), job.scans.size());
        Log(b);
        std::lock_guard<std::mutex> lk(sMx);
        sCatchUp = true;
    } else if (tIdx > sQueuedT) {
        for (int i = 0; i <= idx; ++i)
            if (frames[size_t(i)].first > sQueuedT) job.scans.push_back(i);
    } else {
        return;
    }
    sQueuedT = tIdx;
    {
        std::lock_guard<std::mutex> lk(sMx);
        sJobs.push_back(std::move(job));
    }
    sCv.notify_one();
}

bool RadarSnapshot(std::vector<RadarStorm>& out, double& scanT, bool onlyNew) {
    std::lock_guard<std::mutex> lk(sMx);
    if (onlyNew && !sSnapNew) return false;
    out = sSnap;
    scanT = sSnapT;
    sSnapNew = false;
    sActive = int(sSnap.size());
    return true;
}

float RadarWeatherRangeNm() { return sParams.weatherRangeNm; }

bool RadarReflAt(double t, RadarReflInfo& out) {  // main thread (sProd is swapped there)
    if (!sRunning || !sProd || !sProd->count("refl")) return false;
    const Product& p = sProd->at("refl");
    const std::pair<double, std::string>* best = nullptr;
    for (const auto& f : p.frames)
        if (f.first <= t + 1) best = &f;
    if (!best) return false;
    out.path = (sDir / "radar" / fs::u8path(best->second)).u8string();
    out.t = best->first;
    out.nx = p.nx;
    out.ny = p.ny;
    out.latN = p.latN;
    out.lonW = p.lonW;
    out.dLat = p.dLat;
    out.dLon = p.dLon;
    out.scale = p.enc.scale;
    out.offset = p.enc.offset;
    return true;
}

void RadarForget() {  // the storms were cleared (time jump): drop the old snapshot; the catch-up brings the new one
    std::lock_guard<std::mutex> lk(sMx);
    sSnap.clear();
    sSnapNew = false;
    ++sGen;
}

std::string RadarDescribe() {
    if (!sRunning || !sProd) return sStatus;
    char b[200];
    std::snprintf(b, sizeof b, "Radar scan %s: %d storms tracked (to %.0f nm)%s", sSnapT > 0 ? HhMmZ(sSnapT).c_str() : "none yet",
                  sActive, sParams.trackRangeNm, sBusy ? ", reading..." : "");
    return b;
}

}  // namespace tx

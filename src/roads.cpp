// TornadoXP - roads under the tornadoes (power flashes).
//
// X-Plane's own road network is read from the Global Scenery tile (DSF) under each tornado, on a worker thread
// (dsfroads.cpp unpacks and parses it; ~1 s per tile). Only roads are kept: DSF road subtypes 4..149 (roads.net:
// subtype N = ROAD_TYPE N*100+variant; 1-3 are junction stubs, 151-154 railways, 220 power lines - power lines only
// with flash.powerlines 1). Segments go into a grid of ~500 m cells so the per-frame crossing test is cheap.
//
// Limits: Global Scenery only (custom scenery / ortho overlays with their own roads are not read); bezier road
// curves are taken as straight lines between their points.
#include "tornadoxp.h"
#include "dsfroads.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;

namespace tx {

namespace {
constexpr double kCell = 0.005;  // grid cell, degrees (~550 m north-south)

struct Tile {
    int lat = 0, lon = 0;
    bool ok = false;
    std::vector<RoadSeg> segs;
    std::unordered_map<int64_t, std::vector<int>> grid;  // cell -> segment indices
    int64_t Key(int cy, int cx) const { return int64_t(cy) * 100000 + cx; }
    void Index() {
        for (int i = 0; i < int(segs.size()); ++i) {
            const RoadSeg& s = segs[i];
            const int y0 = int(std::floor((std::min(s.lat1, s.lat2) - lat) / kCell));
            const int y1 = int(std::floor((std::max(s.lat1, s.lat2) - lat) / kCell));
            const int x0 = int(std::floor((std::min(s.lon1, s.lon2) - lon) / kCell));
            const int x1 = int(std::floor((std::max(s.lon1, s.lon2) - lon) / kCell));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) grid[Key(y, x)].push_back(i);
        }
    }
};

int TileKey(int lat, int lon) { return (lat + 90) * 1000 + (lon + 180); }

std::mutex sMx;
std::condition_variable sCv;
std::thread sWorker;
bool sStop = false;
std::deque<std::pair<int, int>> sQueue;               // tiles to load (lat, lon)
std::set<int> sAsked;                                 // queued or loaded (never asked twice)
std::map<int, std::shared_ptr<const Tile>> sTiles;    // loaded
bool sPowerlines = false;                             // power lines count (read by the worker at load time)
std::vector<std::string> sLogQ;                       // worker's log lines, logged by RoadsPoll
std::map<int, double> sLastUse;                       // tile -> last RoadsCrossing on it (s, steady clock)
double sNextGc = 0;

double Now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string TilePath(int lat, int lon) {
    char dir[16], file[24];
    const int dlat = int(std::floor(lat / 10.0)) * 10, dlon = int(std::floor(lon / 10.0)) * 10;
    std::snprintf(dir, sizeof dir, "%+03d%+04d", dlat, dlon);
    std::snprintf(file, sizeof file, "%+03d%+04d.dsf", lat, lon);
    return (fs::u8path(gSystemDir) / "Global Scenery" / "X-Plane 12 Global Scenery" / "Earth nav data" / dir / file)
        .u8string();
}

void Worker() {
    for (;;) {
        std::pair<int, int> job;
        bool power;
        {
            std::unique_lock<std::mutex> lk(sMx);
            sCv.wait(lk, [] { return sStop || !sQueue.empty(); });
            if (sStop) return;
            job = sQueue.front();
            sQueue.pop_front();
            power = sPowerlines;
        }
        auto t = std::make_shared<Tile>();
        t->lat = job.first;
        t->lon = job.second;
        const std::string path = TilePath(job.first, job.second);
        char head[64];
        std::snprintf(head, sizeof head, "Roads: tile %+03d%+04d: ", job.first, job.second);
        std::string msg;
        if (!fs::exists(fs::u8path(path))) {
            msg = std::string(head) + "no Global Scenery file (no roads there)";
        } else {
            DsfRoads r;
            std::string err;
            if (ReadDsfRoads(path, r, err)) {
                for (const RoadSeg& s : r.segs)
                    if ((s.subtype >= 4 && s.subtype < 150) || (power && s.subtype == 220)) t->segs.push_back(s);
                t->Index();
                t->ok = true;
                msg = std::string(head) + std::to_string(t->segs.size()) + " road segments (of " +
                      std::to_string(r.segs.size()) + " network segments)" + (power ? ", power lines included" : "");
            } else {
                msg = std::string(head) + "could not read: " + err;
            }
        }
        std::lock_guard<std::mutex> lk(sMx);
        if (sStop) return;
        sTiles[TileKey(t->lat, t->lon)] = t;
        sLogQ.push_back(msg);  // X-Plane calls stay on the main thread: RoadsPoll logs it
    }
}
}  // namespace

void RoadsInit() {
    std::lock_guard<std::mutex> lk(sMx);
    if (sWorker.joinable()) return;
    sStop = false;
    sWorker = std::thread(Worker);
}

void RoadsShutdown() {
    {
        std::lock_guard<std::mutex> lk(sMx);
        sStop = true;
    }
    sCv.notify_all();
    if (sWorker.joinable()) sWorker.join();
    std::lock_guard<std::mutex> lk(sMx);
    sQueue.clear();
    sAsked.clear();
    sTiles.clear();
    sLogQ.clear();
    sLastUse.clear();
}

// Main thread, every frame: pass on the worker's log lines; a change of flash.powerlines reloads the tiles.
void RoadsPoll() {
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lk(sMx);
        lines.swap(sLogQ);
        const bool p = Tune("flash.powerlines", 0) > 0.5f;
        if (p != sPowerlines) {
            sPowerlines = p;
            for (auto& [k, t] : sTiles) sQueue.emplace_back(t->lat, t->lon);
            sTiles.clear();
        }
        // free tiles no tornado has used for roads.keep_s (they load again if one comes back)
        const double now = Now();
        if (now >= sNextGc) {
            sNextGc = now + 10.0;
            const double keep = Tune("roads.keep_s", 120);
            for (auto it = sLastUse.begin(); it != sLastUse.end();) {
                if (now - it->second > keep) {
                    sTiles.erase(it->first);
                    sAsked.erase(it->first);
                    char b[64];
                    std::snprintf(b, sizeof b, "Roads: tile %+03d%+04d freed (unused)", it->first / 1000 - 90,
                                  it->first % 1000 - 180);
                    lines.push_back(b);
                    it = sLastUse.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    if (!lines.empty()) sCv.notify_all();
    for (auto& l : lines) Log(l);
}

// Did the path a -> b cross a road? Returns the crossing nearest a, and the road's direction (unit, east/north).
// Tiles load on first use (false until the tile is in).
bool RoadsCrossing(double lat1, double lon1, double lat2, double lon2, double& cLat, double& cLon, float& dirE,
                   float& dirN, int& subtype) {
    const int tl = int(std::floor(lat2)), tn = int(std::floor(lon2));
    std::shared_ptr<const Tile> tile;
    {
        std::lock_guard<std::mutex> lk(sMx);
        const int key = TileKey(tl, tn);
        sLastUse[key] = Now();
        if (sAsked.insert(key).second) {
            sQueue.emplace_back(tl, tn);
            sCv.notify_all();
        }
        auto it = sTiles.find(key);
        if (it != sTiles.end()) tile = it->second;
    }
    if (!tile || !tile->ok) return false;
    // local planar metres around the path (fine for a few hundred metres)
    const double kx = 111320.0 * std::cos(lat1 * 3.14159265358979 / 180.0), ky = 110540.0;
    const double ax = 0, ay = 0, bx = (lon2 - lon1) * kx, by = (lat2 - lat1) * ky;
    const int y0 = int(std::floor((std::min(lat1, lat2) - tl) / kCell)), y1 = int(std::floor((std::max(lat1, lat2) - tl) / kCell));
    const int x0 = int(std::floor((std::min(lon1, lon2) - tn) / kCell)), x1 = int(std::floor((std::max(lon1, lon2) - tn) / kCell));
    double best = 2.0;
    std::set<int> seen;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            auto it = tile->grid.find(tile->Key(y, x));
            if (it == tile->grid.end()) continue;
            for (int i : it->second) {
                if (!seen.insert(i).second) continue;
                const RoadSeg& s = tile->segs[i];
                const double cx = (s.lon1 - lon1) * kx, cy = (s.lat1 - lat1) * ky;
                const double dx = (s.lon2 - lon1) * kx - cx, dy = (s.lat2 - lat1) * ky - cy;
                const double rx = bx - ax, ry = by - ay;
                const double den = rx * dy - ry * dx;
                if (std::fabs(den) < 1e-9) continue;  // parallel
                const double t = ((cx - ax) * dy - (cy - ay) * dx) / den;  // along the path
                const double u = ((cx - ax) * ry - (cy - ay) * rx) / den;  // along the road segment
                if (t < 0 || t > 1 || u < 0 || u > 1 || t >= best) continue;
                best = t;
                cLat = lat1 + (lat2 - lat1) * t;
                cLon = lon1 + (lon2 - lon1) * t;
                const double len = std::hypot(dx, dy);
                dirE = float(dx / len);
                dirN = float(dy / len);
                subtype = s.subtype;
            }
        }
    return best <= 1.0;
}

}  // namespace tx

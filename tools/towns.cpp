// TornadoXP - find towns in X-Plane's Global Scenery from its street network (X-Plane has no town list).
// A town = where local streets are dense: road length of local street types per km^2 on a grid of cell_deg cells;
// cells at or above min_density (km/km^2) are "town" cells, 8-connected cells join into one town (across tile edges
// too). Rural section-line roads are ~1.2 km/km^2, a town's street grid ~10-20.
//
//   tornadoxp_towns <Earth nav data dir> <out.json> [lat0 lat1 lon0 lon1] [key=value ...]
//     cell_deg=0.005  min_density=7  min_km=3 (smallest town: street km)  threads=8
// Output: {"towns":[[lat,lon,area_km2,street_km,cells,[[siren lat,lon],...]],...], ...}; siren_km=40: one generated siren per this many street km
#include "dsfroads.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using namespace tx;

namespace {
bool IsLocalStreet(int st) { return st >= 50 && st <= 66; }  // roads.net types 5001..6805: local streets / one-way
double SegKm(const RoadSeg& s) {
    const double k = std::cos((s.lat1 + s.lat2) * 0.5 * 3.14159265358979 / 180.0);
    const double dx = (s.lon2 - s.lon1) * 111.32 * k, dy = (s.lat2 - s.lat1) * 110.57;
    return std::sqrt(dx * dx + dy * dy);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: tornadoxp_towns <Earth nav data dir> <out.json> [lat0 lat1 lon0 lon1] [key=value]\n");
        return 2;
    }
    double lat0 = 24, lat1 = 50, lon0 = -125, lon1 = -66;
    std::map<std::string, double> opt = {{"cell_deg", 0.005}, {"min_density", 7}, {"min_km", 3}, {"threads", 8}, {"siren_km", 40}};
    int pos = 0;
    for (int i = 3; i < argc; ++i) {
        std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq != std::string::npos) {
            opt[a.substr(0, eq)] = std::atof(a.c_str() + eq + 1);
            continue;
        }
        const double v = std::atof(a.c_str());
        if (pos == 0) lat0 = v;
        else if (pos == 1) lat1 = v;
        else if (pos == 2) lon0 = v;
        else if (pos == 3) lon1 = v;
        ++pos;
    }
    const double cell = opt["cell_deg"];

    // tiles in the box
    std::vector<fs::path> tiles;
    for (int la = int(std::floor(lat0)); la < int(std::ceil(lat1)); ++la)
        for (int lo = int(std::floor(lon0)); lo < int(std::ceil(lon1)); ++lo) {
            char dir[16], name[16];
            const int dla = int(std::floor(la / 10.0)) * 10, dlo = int(std::floor(lo / 10.0)) * 10;
            std::snprintf(dir, sizeof dir, "%+03d%+04d", dla, dlo);
            std::snprintf(name, sizeof name, "%+03d%+04d.dsf", la, lo);
            const fs::path p = fs::path(argv[1]) / dir / name;
            if (fs::exists(p)) tiles.push_back(p);
        }
    std::fprintf(stderr, "%zu tiles\n", tiles.size());

    // street km per cell (key = row * 1e6 + col, rows/cols from -90/-180)
    std::unordered_map<long long, double> km;
    std::mutex mu;
    std::atomic<size_t> next{0}, done{0};
    std::atomic<long long> segsAll{0};
    auto work = [&]() {
        for (;;) {
            const size_t i = next++;
            if (i >= tiles.size()) return;
            DsfRoads r;
            std::string err;
            if (!ReadDsfRoads(tiles[i].string(), r, err)) {
                std::fprintf(stderr, "  %s: %s\n", tiles[i].filename().string().c_str(), err.c_str());
                ++done;
                continue;
            }
            std::unordered_map<long long, double> local;
            for (const RoadSeg& s : r.segs) {
                if (!IsLocalStreet(s.subtype)) continue;
                const double mla = (s.lat1 + s.lat2) * 0.5, mlo = (s.lon1 + s.lon2) * 0.5;
                const long long row = (long long)std::floor((mla + 90) / cell), col = (long long)std::floor((mlo + 180) / cell);
                local[row * 1000000LL + col] += SegKm(s);
            }
            segsAll += (long long)r.segs.size();
            {
                std::lock_guard<std::mutex> lk(mu);
                for (auto& kv : local) km[kv.first] += kv.second;
            }
            const size_t d = ++done;
            if (d % 50 == 0) std::fprintf(stderr, "  %zu / %zu tiles\n", d, tiles.size());
        }
    };
    std::vector<std::thread> th;
    for (int t = 0; t < std::max(1, int(opt["threads"])); ++t) th.emplace_back(work);
    for (auto& t : th) t.join();

    // town cells, then 8-connected groups
    const double minD = opt["min_density"];
    std::unordered_map<long long, int> town;  // cell -> group (-1 not yet)
    for (auto& kv : km) {
        const long long row = kv.first / 1000000LL;
        const double lat = row * cell - 90 + cell / 2;
        const double area = (cell * 110.57) * (cell * 111.32 * std::cos(lat * 3.14159265358979 / 180));
        if (kv.second / area >= minD) town[kv.first] = -1;
    }
    struct T { double sLat = 0, sLon = 0, w = 0, area = 0, km = 0; int cells = 0; std::vector<std::pair<double, double>> pts; std::vector<std::pair<double, double>> sir; };
    std::vector<T> groups;
    for (auto& kv : town) {
        if (kv.second >= 0) continue;
        const int g = int(groups.size());
        groups.push_back({});
        std::vector<long long> stack{kv.first};
        kv.second = g;
        while (!stack.empty()) {
            const long long c = stack.back();
            stack.pop_back();
            const long long row = c / 1000000LL, col = c % 1000000LL;
            const double lat = row * cell - 90 + cell / 2, lon = col * cell - 180 + cell / 2;
            const double area = (cell * 110.57) * (cell * 111.32 * std::cos(lat * 3.14159265358979 / 180));
            const double k = km[c];
            T& t = groups[g];
            t.sLat += lat * k;
            t.sLon += lon * k;
            t.w += k;
            t.area += area;
            t.km += k;
            ++t.cells;
            t.pts.push_back({lat, lon});
            for (int dr = -1; dr <= 1; ++dr)
                for (int dc = -1; dc <= 1; ++dc) {
                    const long long n = (row + dr) * 1000000LL + (col + dc);
                    auto it = town.find(n);
                    if (it != town.end() && it->second < 0) {
                        it->second = g;
                        stack.push_back(n);
                    }
                }
        }
    }
    // generated sirens: one per siren_km of streets (at least one), spread over the town's cells by farthest-point
    // sampling from the cell nearest the street-weighted centre
    const double sirenKm = opt.count("siren_km") ? opt["siren_km"] : 40.0;
    std::vector<T> keep;
    for (T& t : groups) {
        if (t.km < opt["min_km"]) continue;
        const double cla = t.sLat / t.w, clo = t.sLon / t.w, kc = std::cos(cla * 3.14159265358979 / 180);
        auto d2 = [&](const std::pair<double, double>& a, const std::pair<double, double>& b) {
            const double dy = a.first - b.first, dx = (a.second - b.second) * kc;
            return dx * dx + dy * dy;
        };
        const int n = std::max(1, int(std::lround(t.km / sirenKm)));
        size_t first = 0;
        for (size_t i = 1; i < t.pts.size(); ++i)
            if (d2(t.pts[i], {cla, clo}) < d2(t.pts[first], {cla, clo})) first = i;
        std::vector<double> best(t.pts.size(), 1e30);
        size_t pick = first;
        for (int s = 0; s < n && s < int(t.pts.size()); ++s) {
            t.sir.push_back(t.pts[pick]);
            for (size_t i = 0; i < t.pts.size(); ++i) best[i] = std::min(best[i], d2(t.pts[i], t.pts[pick]));
            pick = size_t(std::max_element(best.begin(), best.end()) - best.begin());
        }
        keep.push_back(t);
    }
    std::sort(keep.begin(), keep.end(), [](const T& a, const T& b) { return a.km > b.km; });
    FILE* f = std::fopen(argv[2], "wb");
    if (!f) return 1;
    std::fprintf(f, "{\"cell_deg\":%g,\"min_density\":%g,\"min_km\":%g,\"tiles\":%zu,\"towns\":[", cell, minD, opt["min_km"], tiles.size());
    for (size_t i = 0; i < keep.size(); ++i) {
        const T& t = keep[i];
        std::fprintf(f, "%s[%.5f,%.5f,%.2f,%.1f,%d,[", i ? "," : "", t.sLat / t.w, t.sLon / t.w, t.area, t.km, t.cells);
        for (size_t s = 0; s < t.sir.size(); ++s) std::fprintf(f, "%s[%.5f,%.5f]", s ? "," : "", t.sir[s].first, t.sir[s].second);
        std::fprintf(f, "]]");
    }
    std::fprintf(f, "]}\n");
    std::fclose(f);
    std::fprintf(stderr, "%lld segments, %zu town cells, %zu groups, %zu towns >= %g street km -> %s\n", (long long)segsAll,
                 town.size(), groups.size(), keep.size(), opt["min_km"], argv[2]);
    return 0;
}

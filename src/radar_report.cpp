// tornadoxp_radar.exe report - the offline "training" run (docs/PLAN_radar_scenario.md, R7).
//
// Runs the storm finder and tracker (stormfind.cpp, the same code the plugin will use) over every radar scan
// of a scenario, matches each tornado warning to the storm inside its polygon, and writes:
//   report.txt            lead times, misses, extra storms, flicker, load (storms in range, regenerates)
//   report_tracks.csv     every storm at every scan
//   radar/looks_storms/   quicklooks every 30 min with the storms drawn on
// Nothing here touches the network or X-Plane.
#include "json.h"
#include "stormfind.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace tx::radar;

namespace {

constexpr double kPi = 3.14159265358979;

double ParseIso(const std::string& s) {  // "2026-04-17T18:00:39Z" -> seconds since 1970
    int y, mo, d, h, mi, se;
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const double days = double(era) * 146097 + doe - 719468;
    return days * 86400.0 + h * 3600.0 + mi * 60.0 + se;
}

std::string HhMm(double t) {
    const long s = long(std::fmod(t, 86400.0));
    char b[16];
    std::snprintf(b, sizeof b, "%02ld:%02ld", s / 3600, (s / 60) % 60);
    return b;
}

std::string ReadText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

struct ProductInfo {
    Encoding enc;
    int nx = 0, ny = 0;
    double latN = 0, lonW = 0, dLat = 0, dLon = 0;
    std::vector<std::pair<double, std::string>> frames;  // time, file
};

using Ring = std::vector<std::pair<double, double>>;  // lat, lon

struct WProduct {
    std::string status, pid;
    double begin = 0, end = 0;
    std::vector<Ring> rings;
    double locLat = 0, locLon = 0, locT = 0;  // the warning's TIME...MOT...LOC: where NWS put the storm, and when
    float dirFrom = 0, kt = 0;
    bool haveLoc = false;
    // the storm location moved along the warning's motion to time t
    void LocAt(double t, double& lat, double& lon) const {
        const double km = kt * 1.852 * (t - locT) / 3600.0, to = (dirFrom + 180.0) * kPi / 180.0;
        lat = locLat + km * std::cos(to) / 111.32;
        lon = locLon + km * std::sin(to) / (111.32 * std::cos(locLat * kPi / 180.0));
    }
    std::string tag, damage;
};

struct Event {
    std::string wfo;
    int id = 0;
    std::vector<WProduct> products;
    double start = 0, stop = 0;
    // results
    int firstTrack = 0;       // storm matched at the first scan of the warning
    int lastTrack = 0;        // storm matched at the last scan (kept while it still fits: continuity)
    double firstMatchT = -1;  // first scan with an active storm in the polygon
    bool candidateAtStart = false;
    std::set<int> tracks;     // every storm matched during the warning
    int scans = 0, gaps = 0;
    double leadMin = 0;       // warning time - spawn time of its storm (minutes)
    double locKm = -1;        // storm centre to the warning's TIME...MOT...LOC point at the first match
    double acNm = 0;          // warning location from the aircraft
    bool removedUnder = false;
    std::string loc;
};

bool InRing(const Ring& r, double lat, double lon) {
    bool in = false;
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
        const double yi = r[i].first, xi = r[i].second, yj = r[j].first, xj = r[j].second;
        if (((yi > lat) != (yj > lat)) && (lon < (xj - xi) * (lat - yi) / (yj - yi) + xi)) in = !in;
    }
    return in;
}

bool InProduct(const WProduct& w, double lat, double lon) {
    for (const Ring& r : w.rings)
        if (InRing(r, lat, lon)) return true;
    return false;
}

struct Canvas {
    int w = 0, h = 0;
    double latN = 0, lonW = 0, dLat = 0, dLon = 0;
    std::vector<uint8_t> rgb;
    void Px(int x, int y, const uint8_t* c) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        std::copy(c, c + 3, &rgb[(size_t(y) * w + x) * 3]);
    }
    void ToPx(double lat, double lon, int& x, int& y) const {
        x = int(std::lround((lon - lonW) / dLon));
        y = int(std::lround((latN - lat) / dLat));
    }
    void Line(int x0, int y0, int x1, int y1, const uint8_t* c, int thick = 2) {
        int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
        for (int guard = 0; guard < 20000; ++guard) {
            for (int k = 0; k < thick; ++k) {
                Px(x0 + k, y0, c);
                Px(x0, y0 + k, c);
            }
            if (x0 == x1 && y0 == y1) break;
            const int e2 = 2 * e;
            if (e2 >= dy) { e += dy; x0 += sx; }
            if (e2 <= dx) { e += dx; y0 += sy; }
        }
    }
    void Circle(int cx, int cy, int r, const uint8_t* c) {
        for (int a = 0; a < 64; ++a) {
            const double t0 = a * 2 * kPi / 64, t1 = (a + 1) * 2 * kPi / 64;
            Line(cx + int(r * std::cos(t0)), cy + int(r * std::sin(t0)), cx + int(r * std::cos(t1)), cy + int(r * std::sin(t1)), c);
        }
    }
};

}  // namespace

int ReportMain(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: report <scenario dir> <aircraft lat> <aircraft lon> [key=value ...]\n");
        return 2;
    }
    const fs::path dir = fs::u8path(argv[2]);
    const double acLat = std::atof(argv[3]), acLon = std::atof(argv[4]);
    FinderParams p;
    float locMatchKm = 20;  // a warning takes the storm within this of its own storm location
    for (int i = 5; i < argc; ++i) {
        const std::string kv = argv[i];
        const size_t eq = kv.find('=');
        if (eq != std::string::npos && kv.substr(0, eq) == "locMatchKm") {
            locMatchKm = float(std::atof(kv.c_str() + eq + 1));
            continue;
        }
        if (eq == std::string::npos || !p.Set(kv.substr(0, eq), float(std::atof(kv.c_str() + eq + 1)))) {
            std::fprintf(stderr, "unknown setting %s\n", argv[i]);
            return 2;
        }
    }
    // ---- radar index
    tx::JVal idx;
    if (!tx::JParser(ReadText(dir / "radar" / "index.json")).Parse(idx)) {
        std::fprintf(stderr, "cannot read radar/index.json\n");
        return 1;
    }
    std::map<std::string, ProductInfo> prod;
    for (const auto& kv : idx["products"].o) {
        ProductInfo pi;
        const tx::JVal& e = kv.second["encoding"];
        if (!EncodingFor(kv.second["mrms"].str(), pi.enc)) continue;
        pi.enc.scale = float(e["scale"].num(pi.enc.scale));
        pi.enc.offset = float(e["offset"].num(pi.enc.offset));
        const tx::JVal& g = kv.second["grid"];
        pi.nx = int(g["nx"].num());
        pi.ny = int(g["ny"].num());
        pi.latN = g["lat_n"].num();
        pi.lonW = g["lon_w"].num();
        pi.dLat = g["dlat"].num();
        pi.dLon = g["dlon"].num();
        for (const tx::JVal& f : kv.second["frames"].a) pi.frames.push_back({ParseIso(f["t"].str()), f["file"].str()});
        prod[kv.first] = pi;
    }
    if (!prod.count("refl")) {
        std::fprintf(stderr, "the scenario has no reflectivity frames\n");
        return 1;
    }
    // ---- warnings
    tx::JVal gj;
    if (!tx::JParser(ReadText(dir / "warnings" / "events.geojson")).Parse(gj)) {
        std::fprintf(stderr, "cannot read warnings/events.geojson\n");
        return 1;
    }
    std::map<std::string, Event> events;
    for (const tx::JVal& f : gj["features"].a) {
        const tx::JVal& pr = f["properties"];
        const std::string key = pr["wfo"].str() + " #" + std::to_string(int(pr["eventid"].num()));
        Event& ev = events[key];
        ev.wfo = pr["wfo"].str();
        ev.id = int(pr["eventid"].num());
        if (ev.loc.empty()) ev.loc = pr["locations"].str();
        WProduct w;
        w.status = pr["status"].str();
        w.pid = pr["product_id"].str();
        w.begin = ParseIso(pr["polygon_begin"].str());
        w.end = ParseIso(pr["polygon_end"].str());
        w.tag = pr["tornadotag"].str();
        w.damage = pr["damagetag"].str();
        for (const tx::JVal& poly : f["geometry"]["coordinates"].a) {
            Ring r;
            for (const tx::JVal& q : poly[size_t(0)].a) r.push_back({q[size_t(1)].num(), q[size_t(0)].num()});
            if (r.size() >= 3) w.rings.push_back(r);
        }
        const tx::JVal& m = pr["motion"]["points"];
        if (m.size() > 0) {
            w.locLat = m[size_t(0)][size_t(0)].num();
            w.locLon = m[size_t(0)][size_t(1)].num();
            w.dirFrom = float(pr["motion"]["dir_from"].num());
            w.kt = float(pr["motion"]["kt"].num());
            const std::string hhmm = pr["motion"]["time"].str("0000");
            const double day = std::floor(w.begin / 86400.0) * 86400.0;
            w.locT = day + std::atoi(hhmm.substr(0, 2).c_str()) * 3600.0 + std::atoi(hhmm.substr(2, 2).c_str()) * 60.0;
            if (w.locT > w.begin + 6 * 3600.0) w.locT -= 86400.0;
            w.haveLoc = true;
        }
        ev.products.push_back(w);
    }
    for (auto& kv : events) {
        Event& ev = kv.second;
        std::sort(ev.products.begin(), ev.products.end(), [](const WProduct& a, const WProduct& b) { return a.begin < b.begin; });
        ev.start = ev.products.front().begin;
        ev.stop = ev.start;
        for (const WProduct& w : ev.products) ev.stop = std::max(ev.stop, (w.status == "CAN" || w.status == "EXP") ? w.begin : w.end);
        const WProduct& f0 = ev.products.front();
        if (f0.haveLoc) ev.acNm = DistKm(acLat, acLon, f0.locLat, f0.locLon) / 1.852;
    }
    // ---- run
    const ProductInfo& refl = prod["refl"];
    auto nearest = [&](const char* name, double t) -> const std::pair<double, std::string>* {
        auto it = prod.find(name);
        if (it == prod.end()) return nullptr;
        const std::pair<double, std::string>* best = nullptr;
        for (const auto& fr : it->second.frames)
            if (std::fabs(fr.first - t) <= 150 && (!best || std::fabs(fr.first - t) < std::fabs(best->first - t))) best = &fr;
        return best;
    };
    Tracker tracker(p);
    std::ofstream csv(dir / "report_tracks.csv");
    csv << "time,id,state,lat,lon,max_dbz,top_km,mesh_mm,rot,area_km2,dir_from,speed_kt,near,severe,ac_nm\n";
    const double wxKm = p.weatherRangeNm * 1.852;
    struct Load { double t; int active, inWx, spawnsWx; };
    std::vector<Load> load;
    std::vector<double> spawnTimesWx;
    int doubleScans = 0, doublePairs = 0;
    std::map<int, std::set<std::string>> trackEvents;  // storm -> warnings it carried
    fs::create_directories(dir / "radar" / "looks_storms");
    double nextLook = refl.frames.empty() ? 0 : refl.frames.front().first;
    std::string err;
    const uint8_t white[3] = {255, 255, 255}, yellow[3] = {255, 255, 0}, grey[3] = {150, 150, 150},
                  magenta[3] = {255, 0, 255}, cyan[3] = {0, 255, 255};
    for (const auto& rf : refl.frames) {
        const double t = rf.first;
        std::map<std::string, std::unique_ptr<Frame>> frames;
        for (const char* name : {"refl", "echotop", "precipflag", "mesh", "azshear"}) {
            const auto* fr = std::string(name) == "refl" ? &rf : nearest(name, t);
            if (!fr) continue;
            const ProductInfo& pi = prod[name];
            auto f = std::make_unique<Frame>();
            if (!LoadFrame((dir / "radar" / fs::u8path(fr->second)).u8string(), pi.enc, pi.nx, pi.ny, pi.latN, pi.lonW, pi.dLat,
                           pi.dLon, *f, err)) {
                std::fprintf(stderr, "%s\n", err.c_str());
                return 1;
            }
            frames[name] = std::move(f);
        }
        Scan scan;
        scan.t = t;
        scan.refl = frames["refl"].get();
        scan.top = frames.count("echotop") ? frames["echotop"].get() : nullptr;
        scan.flag = frames.count("precipflag") ? frames["precipflag"].get() : nullptr;
        scan.mesh = frames.count("mesh") ? frames["mesh"].get() : nullptr;
        scan.shear = frames.count("azshear") ? frames["azshear"].get() : nullptr;
        const std::vector<Cell> cells = FindCells(scan, p, acLat, acLon);
        tracker.Update(t, cells);
        for (Track& k : tracker.Tracks()) k.hold = false;  // set again below for storms carrying a warning now
        std::vector<Track>& tracks = tracker.Tracks();
        // load and doubles
        Load L{t, 0, 0, 0};
        std::vector<const Track*> act;
        for (const Track& k : tracks) {
            if (k.state != Track::Active) continue;
            act.push_back(&k);
            ++L.active;
            const bool inWx = DistKm(acLat, acLon, k.lat, k.lon) <= wxKm;
            if (inWx) ++L.inWx;
            if (k.spawnT == t && inWx) {
                ++L.spawnsWx;
                spawnTimesWx.push_back(t);
            }
        }
        int pairsNow = 0;
        for (size_t i = 0; i < act.size(); ++i)
            for (size_t j = i + 1; j < act.size(); ++j)
                if (DistKm(act[i]->lat, act[i]->lon, act[j]->lat, act[j]->lon) < 8.0) ++pairsNow;
        if (pairsNow) {
            ++doubleScans;
            doublePairs += pairsNow;
        }
        load.push_back(L);
        for (const Track& k : tracks) {
            if (k.state == Track::Dead && k.endT != t) continue;
            if (!k.matched && k.state == Track::Candidate) continue;
            char b[300];
            std::snprintf(b, sizeof b, "%s,%d,%s,%.4f,%.4f,%.1f,%.1f,%.1f,%.1f,%.0f,%.0f,%.0f,%d,%d,%.0f\n", HhMm(t).c_str(), k.id,
                          k.state == Track::Active ? "active" : k.state == Track::Dead ? "ended" : "candidate", k.lat, k.lon,
                          k.cell.maxDbz, k.cell.topKm, k.cell.meshMm, k.cell.rot, k.cell.areaKm2, k.DirFrom(), k.SpeedKt(),
                          k.cell.nearSevere, k.cell.severe, DistKm(acLat, acLon, k.lat, k.lon) / 1.852);
            csv << b;
        }
        // warnings active now -> the storm in the polygon
        for (auto& kv : events) {
            Event& ev = kv.second;
            if (t < ev.start - 60 || t >= ev.stop) continue;
            const WProduct* cur = nullptr;
            for (const WProduct& w : ev.products)
                if (w.begin <= t + 60) cur = &w;
            if (!cur) cur = &ev.products.front();
            // R6: the storm nearest the warning's own storm location (moved along its motion to now), within
            // locMatchKm or inside the polygon; the storm that already carries the warning keeps it while it fits
            const Track* best = nullptr;
            bool cand = false;
            double bestD = 1e9;
            double plat = 0, plon = 0;
            if (cur->haveLoc) cur->LocAt(t, plat, plon);
            for (const Track& k : tracks) {
                if (k.state == Track::Dead) continue;
                const double d = cur->haveLoc ? DistKm(plat, plon, k.lat, k.lon) : 0.0;
                const bool inPoly = InProduct(*cur, k.lat, k.lon);
                const bool sticky = k.id == ev.lastTrack && d <= locMatchKm * 1.5;
                if (!(inPoly || (cur->haveLoc && d <= locMatchKm) || sticky)) continue;
                if (k.state == Track::Candidate) {
                    cand = true;
                    continue;
                }
                const double score = sticky ? -1.0 : cur->haveLoc ? d : -double(k.cell.maxDbz + 2.0f * k.cell.rot);
                if (!best || score < bestD) {
                    best = &k;
                    bestD = score;
                }
            }
            ++ev.scans;
            if (ev.scans == 1) ev.candidateAtStart = cand && !best;
            if (!best) {
                ++ev.gaps;
                continue;
            }
            if (ev.firstMatchT < 0) {
                ev.firstMatchT = t;
                ev.firstTrack = ev.scans == 1 ? best->id : 0;
                ev.leadMin = (ev.start - best->spawnT) / 60.0;
                if (cur->haveLoc) ev.locKm = DistKm(best->lat, best->lon, plat, plon);
            }
            ev.tracks.insert(best->id);
            ev.lastTrack = best->id;
            const_cast<Track*>(best)->hold = true;  // R6: a warned storm is not removed while the warning is on
            trackEvents[best->id].insert(kv.first);
        }
        // a storm carrying a warning ended while the warning was still on
        for (const Track& k : tracks)
            if (k.state == Track::Dead && k.endT == t)
                for (const std::string& e : trackEvents[k.id])
                    if (t < events[e].stop - 60) events[e].removedUnder = true;
        // quicklook every 30 minutes
        if (t >= nextLook - 1) {
            nextLook += 1800;
            const Frame& f = *scan.refl;
            Canvas cv;
            cv.w = f.nx;
            cv.h = f.ny;
            cv.latN = f.latN;
            cv.lonW = f.lonW;
            cv.dLat = f.dLat;
            cv.dLon = f.dLon;
            cv.rgb.assign(size_t(cv.w) * cv.h * 3, 40);
            for (size_t i = 0; i < f.px.size(); ++i)
                if (f.px[i]) DbzColour(Decode(f.enc, f.px[i]), &cv.rgb[i * 3]);
            for (const auto& kv : events)
                if (t >= kv.second.start - 60 && t < kv.second.stop) {
                    const WProduct* cur = &kv.second.products.front();
                    for (const WProduct& w : kv.second.products)
                        if (w.begin <= t + 60) cur = &w;
                    for (const Ring& r : cur->rings)
                        for (size_t i = 0; i < r.size(); ++i) {
                            int x0, y0, x1, y1;
                            cv.ToPx(r[i].first, r[i].second, x0, y0);
                            cv.ToPx(r[(i + 1) % r.size()].first, r[(i + 1) % r.size()].second, x1, y1);
                            cv.Line(x0, y0, x1, y1, white);
                        }
                }
            int ax, ay;
            cv.ToPx(acLat, acLon, ax, ay);
            cv.Line(ax - 8, ay, ax + 8, ay, cyan);
            cv.Line(ax, ay - 8, ax, ay + 8, cyan);
            const double pxPerKm = 1.0 / (f.dLat * 111.32);
            cv.Circle(ax, ay, int(wxKm * pxPerKm), cyan);  // weather range
            for (const Track& k : tracks) {
                if (k.state == Track::Dead) continue;
                int x, y;
                cv.ToPx(k.lat, k.lon, x, y);
                if (k.state == Track::Candidate) {
                    if (k.matched && k.cell.maxDbz >= p.nearDbz - 5) cv.Circle(x, y, 3, grey);
                    continue;
                }
                cv.Circle(x, y, 9, yellow);
                const double lead = 20.0;  // minutes of motion
                int x1, y1;
                cv.ToPx(k.lat + k.vn * lead / 111.32, k.lon + k.ve * lead / (111.32 * std::cos(k.lat * kPi / 180.0)), x1, y1);
                cv.Line(x, y, x1, y1, yellow);
                if (k.cell.rot >= p.rotation) {
                    int rx, ry;
                    cv.ToPx(k.cell.rotLat, k.cell.rotLon, rx, ry);
                    cv.Line(rx - 5, ry - 5, rx + 5, ry + 5, magenta);
                    cv.Line(rx - 5, ry + 5, rx + 5, ry - 5, magenta);
                }
            }
            std::string name = "look_" + HhMm(t).erase(2, 1) + ".png";
            WritePngRgb((dir / "radar" / "looks_storms" / name).u8string(), cv.w, cv.h, cv.rgb.data(), err);
        }
    }
    // ---- results
    const std::vector<Track>& tracks = tracker.Tracks();
    const double tEnd = refl.frames.empty() ? 0 : refl.frames.back().first;
    std::ostringstream o;
    char b[400];
    o << "TornadoXP storm finder report - " << dir.filename().u8string() << "\n";
    std::snprintf(b, sizeof b, "Aircraft at %.3f, %.3f. %zu radar scans %s-%sZ.\n\n", acLat, acLon, refl.frames.size(),
                  HhMm(refl.frames.front().first).c_str(), HhMm(tEnd).c_str());
    o << b << "Settings:\n" << p.Describe() << "\nwarnings take the storm within " << locMatchKm
      << " km of their own storm location (TIME...MOT...LOC, moved along its motion), else one in the polygon\n\n";
    // warnings
    int nIn = 0, lead = 0, late = 0, miss = 0, cand = 0, multi = 0, removed = 0, lead10 = 0;
    std::vector<double> leads, locs;
    std::vector<const Event*> evs;
    for (const auto& kv : events) evs.push_back(&kv.second);
    std::sort(evs.begin(), evs.end(), [](const Event* a, const Event* b) { return a->start < b->start; });
    std::ostringstream rows;
    for (const Event* ev : evs) {
        const bool in = ev->acNm <= p.weatherRangeNm;
        std::string res;
        if (ev->firstMatchT < 0) res = ev->candidateAtStart ? "MISS (cell seen, not spawned)" : "MISS";
        else if (ev->firstTrack) {
            std::snprintf(b, sizeof b, "storm %d, lead %+.0f min", ev->firstTrack, ev->leadMin);
            res = b;
        } else {
            std::snprintf(b, sizeof b, "LATE: storm %d after %.0f min", *ev->tracks.begin(), (ev->firstMatchT - ev->start) / 60.0);
            res = b;
        }
        if (in) {
            ++nIn;
            if (ev->firstMatchT < 0) {
                ++miss;
                if (ev->candidateAtStart) ++cand;
            } else if (ev->firstTrack) {
                ++lead;
                leads.push_back(ev->leadMin);
                if (ev->leadMin >= 10) ++lead10;
            } else {
                ++late;
            }
            if (ev->tracks.size() > 1) ++multi;
            if (ev->removedUnder) ++removed;
            if (ev->locKm >= 0) locs.push_back(ev->locKm);
        }
        std::snprintf(b, sizeof b, "  %s %s #%-3d %4.0f nm %s  %-36s storms %-2zu gaps %2d/%-2d loc %4.1f km%s  %s\n",
                      HhMm(ev->start).c_str(), ev->wfo.c_str(), ev->id, ev->acNm, in ? " " : "*", res.c_str(),
                      ev->tracks.size(), ev->gaps, ev->scans, ev->locKm, ev->removedUnder ? " ENDED-UNDER" : "",
                      ev->loc.substr(0, 40).c_str());
        rows << b;
    }
    auto median = [](std::vector<double> v) {
        if (v.empty()) return 0.0;
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    o << "WARNINGS (headline numbers: the " << nIn << " warnings within the " << int(p.weatherRangeNm) << " nm weather range)\n";
    std::snprintf(b, sizeof b,
                  "  storm already there at the warning: %d (%.0f%%), median lead %.0f min, %d with 10+ min\n"
                  "  storm only later: %d   missed: %d (of which %d had a cell that never spawned)\n"
                  "  warnings that switched storms: %d   storm ended while still warned: %d\n"
                  "  storm centre to the warning's own storm location: median %.1f km\n\n",
                  lead, nIn ? 100.0 * lead / nIn : 0.0, median(leads), lead10, late, miss, cand, multi, removed, median(locs));
    o << b << "  time  office      range    result                               storms gaps    loc       counties\n"
      << rows.str() << "  (* = outside the weather range; storms = how many different storms carried the warning;"
                       " gaps = scans without a storm in the polygon)\n\n";
    // storms
    int spawned = 0, spawnedWx = 0, extra = 0, neverSevere = 0, flicker = 0, respawn = 0;
    std::vector<double> lifes;
    std::ostringstream extras;
    for (const Track& k : tracks) {
        if (k.spawnT < 0) continue;
        ++spawned;
        double la = k.hist.front().lat, lo = k.hist.front().lon;
        for (const TrackPoint& h : k.hist)
            if (h.t <= k.spawnT) {
                la = h.lat;
                lo = h.lon;
            }
        const bool inWx = DistKm(acLat, acLon, la, lo) <= wxKm;
        if (!inWx) continue;
        ++spawnedWx;
        const double life = ((k.endT > 0 ? k.endT : tEnd) - k.spawnT) / 60.0;
        lifes.push_back(life);
        if (k.severeT < 0) ++neverSevere;
        if (k.endT > 0 && life < 12) ++flicker;
        for (const Track& o2 : tracks)
            if (o2.id != k.id && o2.endT > 0 && k.spawnT - o2.endT >= 0 && k.spawnT - o2.endT <= 720 &&
                DistKm(o2.lat, o2.lon, la, lo) < 10) {
                ++respawn;
                break;
            }
        if (!trackEvents.count(k.id)) {
            ++extra;
            if (extra <= 40) {
                std::snprintf(b, sizeof b, "  storm %-4d %s-%s  %4.0f nm  peak %2.0f dBZ, hail %3.0f mm, rotation %4.1f%s\n", k.id,
                              HhMm(k.spawnT).c_str(), k.endT > 0 ? HhMm(k.endT).c_str() : "end ", DistKm(acLat, acLon, la, lo) / 1.852,
                              k.peakDbz, k.peakMesh, k.peakRot, k.severeT < 0 ? "  (never severe)" : "");
                extras << b;
            }
        }
    }
    o << "STORMS (spawned within the weather range)\n";
    std::snprintf(b, sizeof b,
                  "  spawned: %d (all ranges: %d); never reached severe: %d\n"
                  "  carried a tornado warning: %d   extra (never warned): %d\n"
                  "  lifetime median %.0f min; short-lived (< 12 min): %d; re-spawned where one just ended: %d\n"
                  "  scans with two storms closer than 8 km: %d (%d pairs)\n\n",
                  spawnedWx, spawned, neverSevere, spawnedWx - extra, extra, median(lifes), flicker, respawn, doubleScans,
                  doublePairs);
    o << b << "Extra storms (first 40):\n" << extras.str() << "\n";
    // load
    o << "LOAD (storms spawned within the weather range = X-Plane regenerates if each new storm needs one)\n";
    std::map<int, std::pair<int, int>> perHour;  // hour -> spawns, max storms
    for (const Load& L : load) {
        const int h = int(std::fmod(L.t, 86400.0) / 3600);
        perHour[h].first += L.spawnsWx;
        perHour[h].second = std::max(perHour[h].second, L.inWx);
    }
    std::map<int, int> regens;  // with at most one regenerate per 5 minutes
    double last = -1e9;
    std::sort(spawnTimesWx.begin(), spawnTimesWx.end());
    for (double t : spawnTimesWx)
        if (t - last >= p.regenMin * 60.0) {
            last = t;
            ++regens[int(std::fmod(t, 86400.0) / 3600)];
        }
    for (const auto& kv : perHour) {
        std::snprintf(b, sizeof b, "  %02d Z: new storms %3d, regenerates (1 per %2.0f min max) %2d, most storms at once %2d%s\n",
                      kv.first, kv.second.first, p.regenMin, regens[kv.first], kv.second.second,
                      kv.second.second > 6 ? "  (more than 3 full + 3 lite: report budget gets tight)" : "");
        o << b;
    }
    o << "\nQuicklooks with storms: radar/looks_storms/ (yellow circle + 20 min motion line = storm; magenta x = rotation;"
         " grey dot = cell not spawned; white = warning; cyan = aircraft and weather range)\n";
    std::ofstream(dir / "report.txt") << o.str();
    std::fputs(o.str().c_str(), stdout);
    return 0;
}

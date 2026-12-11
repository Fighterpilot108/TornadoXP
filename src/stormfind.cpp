// TornadoXP - storm finder and tracker on radar frames. No X-Plane SDK (see stormfind.h).
#include "stormfind.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace tx::radar {

namespace {
constexpr double kPi = 3.14159265358979;
constexpr double kKmPerDeg = 111.32;

using Pix = std::vector<int>;  // pixel indices into the reflectivity frame

// Connected areas (8-neighbour) of pixels in `region` with value >= level; areas below minPx are dropped.
std::vector<Pix> Components(const Frame& f, const std::vector<float>& dbz, const Pix& region, float level, int minPx,
                            std::vector<int>& mark, int& stamp) {
    std::vector<Pix> out;
    ++stamp;
    const int inRegion = stamp;
    for (int i : region)
        if (dbz[i] >= level) mark[i] = inRegion;
    ++stamp;
    const int done = stamp;
    Pix stack;
    for (int seed : region) {
        if (mark[seed] != inRegion) continue;
        Pix comp;
        stack.assign(1, seed);
        mark[seed] = done;
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            comp.push_back(i);
            const int c = i % f.nx, r = i / f.nx;
            for (int dr = -1; dr <= 1; ++dr)
                for (int dc = -1; dc <= 1; ++dc) {
                    const int cc = c + dc, rr = r + dr;
                    if ((dr || dc) && cc >= 0 && rr >= 0 && cc < f.nx && rr < f.ny) {
                        const int j = rr * f.nx + cc;
                        if (mark[j] == inRegion) {
                            mark[j] = done;
                            stack.push_back(j);
                        }
                    }
                }
        }
        if (int(comp.size()) >= minPx) out.push_back(std::move(comp));
    }
    return out;
}

// Split an area into cores: if it holds two or more separate cores at the next level, each core is a cell.
void Split(const Frame& f, const std::vector<float>& dbz, const Pix& region, float level, const FinderParams& p,
           int minPx, std::vector<int>& mark, int& stamp, std::vector<Pix>& cells) {
    const float next = level + p.splitStep;
    if (next > p.splitMax) {
        cells.push_back(region);
        return;
    }
    std::vector<Pix> subs = Components(f, dbz, region, next, minPx, mark, stamp);
    if (subs.size() >= 2) {
        for (const Pix& s : subs) Split(f, dbz, s, next, p, minPx, mark, stamp, cells);
        return;
    }
    if (subs.size() == 1) {  // one core: look deeper, but keep this (larger) footprint unless it splits further
        std::vector<Pix> inner;
        Split(f, dbz, subs[0], next, p, minPx, mark, stamp, inner);
        if (inner.size() >= 2) {
            for (Pix& s : inner) cells.push_back(std::move(s));
            return;
        }
    }
    cells.push_back(region);
}
}  // namespace

double DistKm(double lat1, double lon1, double lat2, double lon2) {
    const double dy = (lat2 - lat1) * kKmPerDeg;
    const double dx = (lon2 - lon1) * kKmPerDeg * std::cos((lat1 + lat2) * 0.5 * kPi / 180.0);
    return std::sqrt(dx * dx + dy * dy);
}

bool FinderParams::Set(const std::string& k, float v) {
    struct E { const char* name; float* f; int* i; };
    const E table[] = {
        {"cellDbz", &cellDbz, nullptr}, {"mergeKm", &mergeKm, nullptr}, {"splitStep", &splitStep, nullptr}, {"splitMax", &splitMax, nullptr},
        {"minAreaKm2", &minAreaKm2, nullptr}, {"nearDbz", &nearDbz, nullptr}, {"nearTopKm", &nearTopKm, nullptr},
        {"severeDbz", &severeDbz, nullptr}, {"severeTopKm", &severeTopKm, nullptr}, {"strongDbz", &strongDbz, nullptr},
        {"hailMm", &hailMm, nullptr}, {"rotation", &rotation, nullptr}, {"rotSearchKm", &rotSearchKm, nullptr},
        {"minConvective", &minConvective, nullptr}, {"spawnOnNear", nullptr, &spawnOnNear},
        {"spawnScans", nullptr, &spawnScans}, {"decayScans", nullptr, &decayScans}, {"loseScans", nullptr, &loseScans}, {"keepDbz", &keepDbz, nullptr}, {"trackMergeKm", &trackMergeKm, nullptr}, {"holdLostScans", nullptr, &holdLostScans}, {"keepTopKm", &keepTopKm, nullptr}, {"matchKm", &matchKm, nullptr},
        {"matchKmPerMin", &matchKmPerMin, nullptr}, {"motionWindowMin", &motionWindowMin, nullptr},
        {"maxSpeedKmMin", &maxSpeedKmMin, nullptr}, {"neighbourKm", &neighbourKm, nullptr},
        {"trackRangeNm", &trackRangeNm, nullptr}, {"weatherRangeNm", &weatherRangeNm, nullptr}, {"regenMin", &regenMin, nullptr},
    };
    for (const E& e : table)
        if (k == e.name) {
            if (e.f) *e.f = v;
            else *e.i = int(std::lround(v));
            return true;
        }
    return false;
}

std::string FinderParams::Describe() const {
    char b[900];
    std::snprintf(b, sizeof b,
                  "cells: >= %.0f dBZ, split every %.0f dBZ up to %.0f, min %.0f km2, cores within %.0f km merged\n"
                  "near severe: core >= %.0f dBZ and top >= %.1f km; spawn on near severe: %s\n"
                  "severe: core >= %.0f dBZ, top >= %.1f km, and core >= %.0f dBZ or hail >= %.0f mm or rotation >= %.1f "
                  "(0.001/s, within %.0f km)\n"
                  "convective share >= %.2f; spawn after %d scans, remove after %d weak/lost scans "
                  "(candidates dropped after %d lost); kept while >= %.0f dBZ and top >= %.1f km\n"
                  "tracking: match %.0f km + %.1f km/min, motion over %.0f min, max %.1f km/min, neighbours %.0f km\n"
                  "ranges: tracking %.0f nm, weather %.0f nm",
                  cellDbz, splitStep, splitMax, minAreaKm2, mergeKm, nearDbz, nearTopKm, spawnOnNear ? "yes" : "no", severeDbz,
                  severeTopKm, strongDbz, hailMm, rotation, rotSearchKm, minConvective, spawnScans, decayScans, loseScans, keepDbz, keepTopKm, matchKm,
                  matchKmPerMin, motionWindowMin, maxSpeedKmMin, neighbourKm, trackRangeNm, weatherRangeNm);
    return b;
}

// Every core of a scan, measured and classified, in the order found, before the aircraft range and the merge.
std::vector<Cell> FindCores(const Scan& s, const FinderParams& p) {
    std::vector<Cell> out;
    if (!s.refl) return out;
    const Frame& f = *s.refl;
    const size_t n = size_t(f.nx) * f.ny;
    std::vector<float> dbz(n);
    Pix all;
    for (size_t i = 0; i < n; ++i) {
        dbz[i] = f.px[i] ? Decode(f.enc, f.px[i]) : -99.0f;
        if (dbz[i] >= p.cellDbz) all.push_back(int(i));
    }
    const double midLat = f.latN - f.ny * f.dLat * 0.5;
    const double pxKm2 = (f.dLat * kKmPerDeg) * (f.dLon * kKmPerDeg * std::cos(midLat * kPi / 180.0));
    const int minPx = std::max(1, int(p.minAreaKm2 / pxKm2 + 0.5));
    std::vector<int> mark(n, 0);
    int stamp = 0;
    std::vector<Pix> areas = Components(f, dbz, all, p.cellDbz, minPx, mark, stamp), cores;
    for (const Pix& a : areas) Split(f, dbz, a, p.cellDbz, p, minPx, mark, stamp, cores);
    for (const Pix& core : cores) {
        Cell c;
        double w = 0, la = 0, lo = 0;
        int conv = 0, flagged = 0;
        int cmin = f.nx, cmax = 0, rmin = f.ny, rmax = 0;
        for (int i : core) {
            const int col = i % f.nx, row = i / f.nx;
            const double plat = f.Lat(row), plon = f.Lon(col);
            const double wi = std::max(0.5, double(dbz[i]) - (p.cellDbz - 5));
            w += wi;
            la += wi * plat;
            lo += wi * plon;
            c.maxDbz = std::max(c.maxDbz, dbz[i]);
            if (s.top) c.topKm = std::max(c.topKm, s.top->ValAt(plat, plon));
            if (s.mesh) c.meshMm = std::max(c.meshMm, s.mesh->ValAt(plat, plon));
            if (s.flag) {
                const float code = s.flag->ValAt(plat, plon);
                if (code != kMissing) {
                    ++flagged;
                    if (code == 6 || code == 7 || code == 96) ++conv;
                }
            }
            cmin = std::min(cmin, col);
            cmax = std::max(cmax, col);
            rmin = std::min(rmin, row);
            rmax = std::max(rmax, row);
        }
        c.lat = la / w;
        c.lon = lo / w;
        c.areaKm2 = float(core.size() * pxKm2);
        c.convFrac = flagged ? float(conv) / flagged : 1.0f;  // no precip type data: do not block
        // rotation: strongest positive shear within rotSearchKm of the core's footprint, over >= 30 dBZ echo
        if (s.shear) {
            const Frame& g = *s.shear;
            const double padLat = p.rotSearchKm / kKmPerDeg, padLon = padLat / std::cos(c.lat * kPi / 180.0);
            int c0, r0, c1, r1;
            g.Index(f.Lat(rmin) + padLat, f.Lon(cmin) - padLon, c0, r0);
            g.Index(f.Lat(rmax) - padLat, f.Lon(cmax) + padLon, c1, r1);
            c0 = std::max(c0, 0);
            r0 = std::max(r0, 0);
            c1 = std::min(c1, g.nx - 1);
            r1 = std::min(r1, g.ny - 1);
            for (int r = r0; r <= r1; ++r)
                for (int col = c0; col <= c1; ++col) {
                    const uint8_t b = g.px[size_t(r) * g.nx + col];
                    if (!b) continue;
                    const float v = Decode(g.enc, b);
                    if (v <= c.rot) continue;
                    const double glat = g.Lat(r), glon = g.Lon(col);
                    if (f.ValAt(glat, glon) < 30.0f) continue;
                    c.rot = v;
                    c.rotLat = glat;
                    c.rotLon = glon;
                }
        }
        // no echo-top data (scenarios before MRMS's archive: reflectivity only): estimate the 18 dBZ top from the
        // core's reflectivity, about 4 km at 30 dBZ to 14.5 km at 65 dBZ (a 50 dBZ core: 10 km, past severeTopKm; a
        // 45 dBZ core: 8.5 km, past keepTopKm), so the reflectivity thresholds decide
        if (!s.top) c.topKm = std::clamp(4.0f + (c.maxDbz - 30.0f) * 0.3f, 2.0f, 15.0f);
        const bool convective = c.convFrac >= p.minConvective;
        c.nearSevere = convective && c.maxDbz >= p.nearDbz && c.topKm >= p.nearTopKm;
        c.severe = convective && c.maxDbz >= p.severeDbz && c.topKm >= p.severeTopKm &&
                   (c.maxDbz >= p.strongDbz || c.meshMm >= p.hailMm || c.rot >= p.rotation);
        out.push_back(c);
    }
    return out;
}

// The cores within the aircraft's tracking range, merged into storms (a baked scenario stores the cores and does
// only this step in the sim, so it finds exactly what the live finder finds).
std::vector<Cell> MergeCells(const std::vector<Cell>& cores, const FinderParams& p, double acLat, double acLon) {
    const double rangeKm = p.trackRangeNm * 1.852;
    std::vector<Cell> out;
    for (const Cell& c : cores)
        if (DistKm(acLat, acLon, c.lat, c.lon) <= rangeKm) out.push_back(c);
    // merge cores closer than mergeKm: the strongest (rotation, then reflectivity) keeps its position
    std::sort(out.begin(), out.end(), [](const Cell& a, const Cell& b) {
        return a.maxDbz + 2.0f * a.rot > b.maxDbz + 2.0f * b.rot;
    });
    std::vector<Cell> merged;
    for (const Cell& c : out) {
        Cell* host = nullptr;
        for (Cell& m : merged)
            if (DistKm(m.lat, m.lon, c.lat, c.lon) < p.mergeKm) {
                host = &m;
                break;
            }
        if (!host) {
            merged.push_back(c);
            continue;
        }
        host->areaKm2 += c.areaKm2;
        host->topKm = std::max(host->topKm, c.topKm);
        host->meshMm = std::max(host->meshMm, c.meshMm);
        host->convFrac = std::max(host->convFrac, c.convFrac);
        if (c.rot > host->rot) {
            host->rot = c.rot;
            host->rotLat = c.rotLat;
            host->rotLon = c.rotLon;
        }
        host->nearSevere = host->nearSevere || c.nearSevere;
        host->severe = host->severe || c.severe;
    }
    return merged;
}

std::vector<Cell> FindCells(const Scan& s, const FinderParams& p, double acLat, double acLon) {
    return MergeCells(FindCores(s, p), p, acLat, acLon);
}

double Track::DirFrom() const {
    const double to = std::atan2(ve, vn) * 180.0 / kPi;
    return std::fmod(to + 180.0 + 360.0, 360.0);
}

float Track::SpeedKt() const { return float(std::hypot(ve, vn) * 60.0 / 1.852); }

void Tracker::Predict(const Track& k, double t, double& lat, double& lon) {
    const double mins = (t - k.t) / 60.0;
    lat = k.lat + k.vn * mins / kKmPerDeg;
    lon = k.lon + k.ve * mins / (kKmPerDeg * std::cos(k.lat * kPi / 180.0));
}

void Tracker::Update(double t, const std::vector<Cell>& cells) {
    // match live tracks to cells: nearest predicted position first
    struct Pair { double d; size_t k, c; };
    std::vector<Pair> pairs;
    for (size_t k = 0; k < tracks_.size(); ++k) {
        Track& tr = tracks_[k];
        tr.matched = false;
        if (tr.state == Track::Dead) continue;
        double plat, plon;
        Predict(tr, t, plat, plon);
        const double gate = p_.matchKm + p_.matchKmPerMin * (t - tr.t) / 60.0;
        for (size_t c = 0; c < cells.size(); ++c) {
            const double d = DistKm(plat, plon, cells[c].lat, cells[c].lon);
            if (d <= gate) pairs.push_back({d, k, c});
        }
    }
    std::sort(pairs.begin(), pairs.end(), [&](const Pair& a, const Pair& b) {
        // an established (active) storm keeps its cell over a newcomer at almost the same distance
        const double pa = a.d - (tracks_[a.k].state == Track::Active ? 2.0 : 0.0);
        const double pb = b.d - (tracks_[b.k].state == Track::Active ? 2.0 : 0.0);
        return pa < pb;
    });
    std::vector<int> cellTrack(cells.size(), -1);
    for (const Pair& pr : pairs) {
        if (tracks_[pr.k].matched || cellTrack[pr.c] >= 0) continue;
        tracks_[pr.k].matched = true;
        cellTrack[pr.c] = int(pr.k);
    }
    // update matched tracks
    for (size_t c = 0; c < cells.size(); ++c) {
        if (cellTrack[c] < 0) continue;
        Track& tr = tracks_[size_t(cellTrack[c])];
        const Cell& cell = cells[c];
        tr.cell = cell;
        tr.lat = cell.lat;
        tr.lon = cell.lon;
        tr.t = t;
        tr.hist.push_back({t, cell.lat, cell.lon});
        // motion: least squares over the last motionWindowMin minutes
        std::vector<TrackPoint> w;
        for (const TrackPoint& h : tr.hist)
            if (t - h.t <= p_.motionWindowMin * 60.0) w.push_back(h);
        if (w.size() >= 3 && w.back().t - w.front().t >= 360.0) {
            double st = 0, sx = 0, sy = 0, stt = 0, stx = 0, sty = 0;
            const double cosl = std::cos(cell.lat * kPi / 180.0);
            for (const TrackPoint& h : w) {
                const double tm = (h.t - t) / 60.0, x = (h.lon - cell.lon) * kKmPerDeg * cosl, y = (h.lat - cell.lat) * kKmPerDeg;
                st += tm; sx += x; sy += y; stt += tm * tm; stx += tm * x; sty += tm * y;
            }
            const double nn = double(w.size()), den = nn * stt - st * st;
            if (den > 1e-9) {
                float ve = float((nn * stx - st * sx) / den), vn = float((nn * sty - st * sy) / den);
                const float sp = std::hypot(ve, vn);
                if (sp > p_.maxSpeedKmMin) {
                    ve *= p_.maxSpeedKmMin / sp;
                    vn *= p_.maxSpeedKmMin / sp;
                }
                tr.ve = ve;
                tr.vn = vn;
            }
        }
        tr.peakDbz = std::max(tr.peakDbz, cell.maxDbz);
        tr.peakRot = std::max(tr.peakRot, cell.rot);
        tr.peakMesh = std::max(tr.peakMesh, cell.meshMm);
        // hysteresis: spawning needs the spawn level; an active storm is kept while it is still a real thunderstorm
        const bool spawnLevel = p_.spawnOnNear ? (cell.nearSevere || cell.severe) : cell.severe;
        const bool keepLevel = cell.maxDbz >= p_.keepDbz && cell.topKm >= p_.keepTopKm;
        const bool level = tr.state == Track::Active ? keepLevel : spawnLevel;
        tr.missScans = 0;
        if (level) {
            ++tr.goodScans;
            tr.weakScans = 0;
        } else {
            tr.goodScans = 0;
            ++tr.weakScans;
        }
        if (cell.severe && tr.severeT < 0) tr.severeT = t;
        if (tr.state == Track::Candidate && tr.goodScans >= p_.spawnScans) {
            tr.state = Track::Active;
            tr.spawnT = t;
        }
    }
    // tracks without a cell: carry on along their motion; end after decayScans
    for (Track& tr : tracks_) {
        if (tr.state == Track::Dead || tr.matched) continue;
        Predict(tr, t, tr.lat, tr.lon);
        tr.t = t;
        tr.goodScans = 0;
        ++tr.missScans;
    }
    // two active storms that drift together become one: the older keeps going (and keeps its warning)
    for (Track& a : tracks_) {
        if (a.state != Track::Active) continue;
        for (Track& b : tracks_) {
            if (&a == &b || b.state != Track::Active || b.spawnT < a.spawnT || (b.spawnT == a.spawnT && b.id < a.id)) continue;
            if (DistKm(a.lat, a.lon, b.lat, b.lon) >= p_.trackMergeKm) continue;
            if (b.hold && !a.hold) {  // the one carrying a warning stays, even if it is the younger
                a.state = Track::Dead;
                a.endT = t;
                a.mergedInto = b.id;
                if (!b.matched && a.matched) {
                    b.cell = a.cell;
                    b.lat = a.lat;
                    b.lon = a.lon;
                    b.matched = true;
                    b.missScans = 0;
                }
                break;
            }
            b.state = Track::Dead;
            b.endT = t;
            b.mergedInto = a.id;
            if (!a.matched && b.matched) {  // the survivor takes over the cell
                a.cell = b.cell;
                a.lat = b.lat;
                a.lon = b.lon;
                a.matched = true;
                a.missScans = 0;
            }
        }
    }
    // an active storm ends when radar loses it or it stays weak; a candidate only when radar loses it
    for (Track& tr : tracks_) {
        if (tr.state == Track::Dead) continue;
        // held (it carries a tornado / an active warning): it is not ended for being weak, and only after
        // holdLostScans without any radar cell (it coasts along its motion meanwhile)
        if (tr.hold && tr.state == Track::Active) {
            if (tr.missScans >= p_.holdLostScans) {
                tr.state = Track::Dead;
                tr.endT = t;
            }
            continue;
        }
        const bool end = tr.state == Track::Active ? (tr.missScans >= p_.decayScans || tr.weakScans >= p_.decayScans)
                                                    : tr.missScans >= p_.loseScans;
        if (end) {
            tr.state = Track::Dead;
            tr.endT = t;
        }
    }
    // new tracks for unmatched cells; motion from the neighbouring active storms
    for (size_t c = 0; c < cells.size(); ++c) {
        if (cellTrack[c] >= 0) continue;
        const Cell& cell = cells[c];
        Track tr;
        tr.id = nextId_++;
        tr.lat = cell.lat;
        tr.lon = cell.lon;
        tr.t = tr.bornT = t;
        tr.cell = cell;
        tr.hist.push_back({t, cell.lat, cell.lon});
        double sw = 0, ve = 0, vn = 0, best = 1e9;
        for (const Track& o : tracks_) {
            if (o.state == Track::Dead || o.hist.size() < 3) continue;
            const double d = DistKm(o.lat, o.lon, cell.lat, cell.lon);
            if (d > p_.neighbourKm) continue;
            const double wgt = 1.0 / (1.0 + d);
            sw += wgt;
            ve += wgt * o.ve;
            vn += wgt * o.vn;
            if (d < 15.0 && d < best) {
                best = d;
                tr.parent = o.id;
            }
        }
        if (sw > 0) {
            tr.ve = float(ve / sw);
            tr.vn = float(vn / sw);
        }
        const bool level = p_.spawnOnNear ? (cell.nearSevere || cell.severe) : cell.severe;
        tr.goodScans = level ? 1 : 0;
        tr.weakScans = level ? 0 : 1;
        tr.peakDbz = cell.maxDbz;
        tr.peakRot = cell.rot;
        tr.peakMesh = cell.meshMm;
        if (cell.severe) tr.severeT = t;
        if (tr.goodScans >= p_.spawnScans) {
            tr.state = Track::Active;
            tr.spawnT = t;
        }
        tracks_.push_back(std::move(tr));
    }
}

bool LoadFrame(const std::string& png, const Encoding& enc, int nx, int ny, double latN, double lonW, double dLat,
               double dLon, Frame& f, std::string& err) {
    int w = 0, h = 0;
    if (!ReadPng8(png, w, h, f.px, err)) return false;
    if (w != nx || h != ny) {
        err = "frame size does not match the index: " + png;
        return false;
    }
    f.nx = nx;
    f.ny = ny;
    f.latN = latN;
    f.lonW = lonW;
    f.dLat = dLat;
    f.dLon = dLon;
    f.enc = enc;
    return true;
}

}  // namespace tx::radar

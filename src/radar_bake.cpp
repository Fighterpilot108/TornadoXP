// tornadoxp_radar.exe bake - turn a full scenario (all radar products, ~70-170 MB) into the small one that ships.
//
//   bake <full scenario dir> <out scenario dir> [--every N] [--shrink F] [key=value ...]
//
// Writes into <out>:
//   radar/cells.json   the storm finder's cores for EVERY radar scan over the whole scenario area, before the
//                      aircraft range and the merge (the plugin does both, exactly as the live finder does). The plugin's tracker runs on these
//                      exactly as it runs on cells found live, so warnings, holds, the outlook gate and the brain
//                      all behave as before. Finder settings (key=value, as in "report") are fixed at bake time.
//   radar/index.json   reflectivity only, for the radar pictures: every Nth scan (default 2), each pixel the
//                      strongest of F x F source pixels (default 2: 0.02 deg, about 2 km)
//   radar/refl/*.png   those frames
//   everything else from the full scenario (warnings/, outlook.json, scenario.json, damage.json, summary.txt), but
//   not the other radar products, the quicklooks or the offline report.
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
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace tx::radar;

namespace {

double ParseIsoB(const std::string& s) {
    int y, mo, d, h, mi, se;
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (double(era) * 146097 + doe - 719468) * 86400.0 + h * 3600.0 + mi * 60.0 + se;
}

std::string ReadTextB(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

struct BFrame {
    double t = 0;
    std::string iso, file;
};

struct BProduct {
    std::string mrms;
    Encoding enc;
    int nx = 0, ny = 0;
    double latN = 0, lonW = 0, dLat = 0, dLon = 0;
    std::vector<BFrame> frames;
};

std::string Num(double v, int dec) {
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", dec, v);
    std::string s = b;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s == "-0" ? "0" : s;
}

}  // namespace

int BakeMain(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: bake <full scenario dir> <out scenario dir> [--every N] [--shrink F] [key=value ...]\n");
        return 2;
    }
    const fs::path src = fs::u8path(argv[2]), out = fs::u8path(argv[3]);
    int every = 2, shrink = 2;
    FinderParams p;
    for (int i = 4; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--every" && i + 1 < argc) { every = std::max(1, std::atoi(argv[++i])); continue; }
        if (a == "--shrink" && i + 1 < argc) { shrink = std::max(1, std::atoi(argv[++i])); continue; }
        const size_t eq = a.find('=');
        if (eq == std::string::npos || !p.Set(a.substr(0, eq), float(std::atof(a.c_str() + eq + 1)))) {
            std::fprintf(stderr, "unknown setting %s\n", a.c_str());
            return 2;
        }
    }
    std::error_code ec;
    if (fs::equivalent(src, out, ec)) {
        std::fprintf(stderr, "the out dir must not be the full scenario\n");
        return 2;
    }
    // ---- index
    tx::JVal idx;
    if (!tx::JParser(ReadTextB(src / "radar" / "index.json")).Parse(idx)) {
        std::fprintf(stderr, "cannot read %s\n", (src / "radar" / "index.json").u8string().c_str());
        return 1;
    }
    std::map<std::string, BProduct> prod;
    for (const auto& kv : idx["products"].o) {
        BProduct pi;
        pi.mrms = kv.second["mrms"].str();
        if (!EncodingFor(pi.mrms, pi.enc)) continue;
        pi.enc.scale = float(kv.second["encoding"]["scale"].num(pi.enc.scale));
        pi.enc.offset = float(kv.second["encoding"]["offset"].num(pi.enc.offset));
        const tx::JVal& g = kv.second["grid"];
        pi.nx = int(g["nx"].num());
        pi.ny = int(g["ny"].num());
        pi.latN = g["lat_n"].num();
        pi.lonW = g["lon_w"].num();
        pi.dLat = g["dlat"].num();
        pi.dLon = g["dlon"].num();
        for (const tx::JVal& f : kv.second["frames"].a) pi.frames.push_back({ParseIsoB(f["t"].str()), f["t"].str(), f["file"].str()});
        prod[kv.first] = pi;
    }
    if (!prod.count("refl") || prod["refl"].frames.empty()) {
        std::fprintf(stderr, "the scenario has no reflectivity frames\n");
        return 1;
    }
    for (const char* need : {"echotop", "precipflag", "mesh", "azshear"})
        if (!prod.count(need)) std::fprintf(stderr, "note: no %s frames - cells are found without them\n", need);
    auto nearest = [&](const char* name, double t) -> const BFrame* {
        auto it = prod.find(name);
        if (it == prod.end()) return nullptr;
        const BFrame* best = nullptr;
        for (const auto& fr : it->second.frames)
            if (std::fabs(fr.t - t) <= 150 && (!best || std::fabs(fr.t - t) < std::fabs(best->t - t))) best = &fr;
        return best;
    };
    // ---- out dir: start clean (only what this run writes ends up in it)
    fs::remove_all(out, ec);
    fs::create_directories(out / "radar" / "refl", ec);
    if (ec) {
        std::fprintf(stderr, "cannot create %s: %s\n", out.u8string().c_str(), ec.message().c_str());
        return 1;
    }
    const BProduct& refl = prod["refl"];
    const int snx = (refl.nx + shrink - 1) / shrink, sny = (refl.ny + shrink - 1) / shrink;
    std::vector<uint8_t> small(size_t(snx) * sny);
    std::string cellsJson = "{\"version\":1,\n\"note\":\"storm finder cores (unmerged) per radar scan, whole scenario area (tools: "
                            "tornadoxp_radar bake). c = [lat, lon, area_km2, max_dbz, top_km, mesh_mm, rot, conv_frac, "
                            "rot_lat, rot_lon, flags (1 near severe, 2 severe)]\",\n\"scans\":[\n";
    std::string framesJson;
    size_t nCells = 0, nKept = 0;
    std::string err;
    for (size_t i = 0; i < refl.frames.size(); ++i) {
        const BFrame& rf = refl.frames[i];
        std::map<std::string, std::unique_ptr<Frame>> frames;
        bool ok = true;
        for (const char* name : {"refl", "echotop", "precipflag", "mesh", "azshear"}) {
            const BFrame* fr = std::string(name) == "refl" ? &rf : nearest(name, rf.t);
            if (!fr) continue;
            const BProduct& pi = prod[name];
            auto f = std::make_unique<Frame>();
            if (!LoadFrame((src / "radar" / fs::u8path(fr->file)).u8string(), pi.enc, pi.nx, pi.ny, pi.latN, pi.lonW, pi.dLat,
                           pi.dLon, *f, err)) {
                std::fprintf(stderr, "%s\n", err.c_str());
                if (std::string(name) == "refl") ok = false;
                continue;
            }
            frames[name] = std::move(f);
        }
        if (!ok) continue;
        Scan scan;
        scan.t = rf.t;
        scan.refl = frames["refl"].get();
        auto get = [&](const char* n) { return frames.count(n) ? frames[n].get() : nullptr; };
        scan.top = get("echotop");
        scan.flag = get("precipflag");
        scan.mesh = get("mesh");
        scan.shear = get("azshear");
        const std::vector<Cell> cells = FindCores(scan, p);  // unmerged: the plugin merges within its range
        nCells += cells.size();
        cellsJson += std::string(i ? ",\n" : "") + "{\"t\":" + Num(rf.t, 0) + ",\"iso\":\"" + rf.iso + "\",\"c\":[";
        for (size_t k = 0; k < cells.size(); ++k) {
            const Cell& c = cells[k];
            const int flags = (c.nearSevere ? 1 : 0) | (c.severe ? 2 : 0);
            cellsJson += std::string(k ? "," : "") + "[" + Num(c.lat, 6) + "," + Num(c.lon, 6) + "," + Num(c.areaKm2, 3) + "," +
                         Num(c.maxDbz, 2) + "," + Num(c.topKm, 4) + "," + Num(c.meshMm, 3) + "," + Num(c.rot, 3) + "," +
                         Num(c.convFrac, 5) + "," + Num(c.rot > 0 ? c.rotLat : 0, 6) + "," + Num(c.rot > 0 ? c.rotLon : 0, 6) +
                         "," + std::to_string(flags) + "]";
        }
        cellsJson += "]}";
        // the radar picture: every Nth scan, and always the last one
        if (i % size_t(every) != 0 && i + 1 != refl.frames.size()) continue;
        const Frame& f = *scan.refl;
        uint8_t mx = 0;
        for (int r = 0; r < sny; ++r)
            for (int c = 0; c < snx; ++c) {
                uint8_t m = 0;
                for (int dr = 0; dr < shrink; ++dr)
                    for (int dc = 0; dc < shrink; ++dc) {
                        const int rr = r * shrink + dr, cc = c * shrink + dc;
                        if (rr < f.ny && cc < f.nx) m = std::max(m, f.px[size_t(rr) * f.nx + cc]);
                    }
                small[size_t(r) * snx + c] = m;
                mx = std::max(mx, m);
            }
        const std::string name = "refl/" + fs::u8path(rf.file).filename().u8string();
        if (!WritePng8((out / "radar" / fs::u8path(name)).u8string(), snx, sny, small.data(), err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        ++nKept;
        framesJson += std::string(framesJson.empty() ? "" : ",\n") + "{\"t\":\"" + rf.iso + "\",\"file\":\"" + name +
                      "\",\"max\":" + Num(mx ? mx * refl.enc.scale + refl.enc.offset : 0, 1) + "}";
        if (nKept % 20 == 0) std::printf("  %zu/%zu scans\n", i + 1, refl.frames.size());
    }
    cellsJson += "\n]}\n";
    std::ofstream(out / "radar" / "cells.json", std::ios::binary) << cellsJson;
    // index.json: reflectivity only, the shrunk grid (pixel centres move to the middle of each F x F block)
    const double dLat = refl.dLat * shrink, dLon = refl.dLon * shrink;
    const double latN = refl.latN - (shrink - 1) * refl.dLat * 0.5, lonW = refl.lonW + (shrink - 1) * refl.dLon * 0.5;
    std::string ij = "{\"source\": " + std::string("\"") + idx["source"].str("NOAA MRMS archive (AWS Open Data, noaa-mrms-pds)") +
                     "\",\n\"note\": \"value = byte * scale + offset; byte 0 = nothing / no data. Rows north to south. "
                     "Baked: every " + std::to_string(every) + " scans, strongest of " + std::to_string(shrink) + "x" +
                     std::to_string(shrink) + " pixels; storms come from cells.json.\",\n";
    const tx::JVal& box = idx["box"];
    if (box.size() == 4)
        ij += "\"box\": [" + Num(box[size_t(0)].num(), 4) + ", " + Num(box[size_t(1)].num(), 4) + ", " + Num(box[size_t(2)].num(), 4) +
              ", " + Num(box[size_t(3)].num(), 4) + "],\n";
    ij += "\"products\": {\"refl\": {\"mrms\": \"" + refl.mrms + "\", \"encoding\": {\"scale\": " + Num(refl.enc.scale, 4) +
          ", \"offset\": " + Num(refl.enc.offset, 4) + ", \"unit\": \"dBZ\"}, \"grid\": {\"nx\": " + std::to_string(snx) +
          ", \"ny\": " + std::to_string(sny) + ", \"lat_n\": " + Num(latN, 5) + ", \"lon_w\": " + Num(lonW, 5) +
          ", \"dlat\": " + Num(dLat, 5) + ", \"dlon\": " + Num(dLon, 5) + "},\n\"frames\": [\n" + framesJson + "\n]}}}\n";
    std::ofstream(out / "radar" / "index.json", std::ios::binary) << ij;
    // the rest of the scenario
    for (const auto& e : fs::directory_iterator(src, ec)) {
        const std::string n = e.path().filename().u8string();
        if (n == "radar" || n == "report.txt" || n == "report_tracks.csv") continue;
        fs::copy(e.path(), out / n, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        if (ec) std::fprintf(stderr, "copy %s: %s\n", n.c_str(), ec.message().c_str());
    }
    std::printf("baked %s -> %s: %zu scans, %zu cells, %zu radar pictures (%dx%d)\n", src.u8string().c_str(),
                out.u8string().c_str(), refl.frames.size(), nCells, nKept, snx, sny);
    return 0;
}

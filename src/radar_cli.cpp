// tornadoxp_radar.exe - offline radar tool for TornadoXP scenarios (no X-Plane needed).
//   crop <in.grib2[.gz]> <out.png> <product> <latS> <latN> <lonW> <lonE>
//        one MRMS scan -> the scenario box as an 8-bit frame; prints a JSON line with the grid and stats
//   look <refl.png> <out.png> <latN> <lonW> <dLat> <dLon> [overlay.txt]
//        a coloured reflectivity quicklook; overlay lines: "P lat lon lat lon ..." (polygon outline),
//        "M lat lon" (marker), "C lat lon km" (range ring), "CROP lat lon halfKm scale" (cut out around a point
//        and enlarge)
//   report <scenario dir> <aircraft lat> <aircraft lon> [key=value ...]
//        runs the storm finder and tracker over every scan, matches the warnings, writes report.txt,
//        report_tracks.csv and radar/looks_storms/ (stormfind.h FinderParams keys tune it)
//   bake <full scenario dir> <out scenario dir> [--every N] [--shrink F] [key=value ...]
//        the small scenario that ships: storm finder cells for every scan (radar/cells.json) + a reduced
//        reflectivity loop for the radar pictures (see radar_bake.cpp)
// Used by tools/radarscen.py. Phase 3b adds the storm finder report (docs/PLAN_radar_scenario.md).
#include "radar.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace tx::radar;

int ReportMain(int argc, char** argv);  // radar_report.cpp
int BakeMain(int argc, char** argv);    // radar_bake.cpp

static int Crop(int argc, char** argv) {
    if (argc != 9) {
        std::fprintf(stderr, "usage: crop <in> <out.png> <product> <latS> <latN> <lonW> <lonE>\n");
        return 2;
    }
    std::vector<uint8_t> file;
    CropInfo c;
    std::string err;
    if (!ReadWholeFile(argv[2], file)) err = std::string("could not read ") + argv[2];
    else CropToPng(file, argv[4], std::atof(argv[5]), std::atof(argv[6]), std::atof(argv[7]), std::atof(argv[8]), argv[3], c, err);
    if (!err.empty()) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", err.c_str());
        return 1;
    }
    std::printf("{\"ok\":true,\"nx\":%d,\"ny\":%d,\"lat_n\":%.5f,\"lon_w\":%.5f,\"dlat\":%.5f,\"dlon\":%.5f,"
                "\"min\":%.4f,\"max\":%.4f,\"valid\":%zu,\"nonzero\":%zu,\"R\":%.3f,\"E\":%d,\"D\":%d,\"bits\":%d,"
                "\"full_nx\":%d,\"full_ny\":%d,\"scale\":%g,\"offset\":%g,\"unit\":\"%s\"}\n",
                c.nx, c.ny, c.latN, c.lonW, c.dLat, c.dLon, c.vmin, c.vmax, c.valid, c.nonzero, c.info.R, c.info.E,
                c.info.D, c.info.bits, c.info.fullNx, c.info.fullNy, c.enc.scale, c.enc.offset, c.enc.unit);
    return 0;
}

static int Look(int argc, char** argv) {
    if (argc < 8) {
        std::fprintf(stderr, "usage: look <refl.png> <out.png> <latN> <lonW> <dLat> <dLon> [overlay.txt]\n");
        return 2;
    }
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    std::string err;
    if (!ReadPng8(argv[2], w, h, px, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    Encoding enc;
    EncodingFor("MergedReflectivityQCComposite", enc);
    const double latN = std::atof(argv[4]), lonW = std::atof(argv[5]), dLat = std::atof(argv[6]), dLon = std::atof(argv[7]);
    std::vector<uint8_t> rgb(size_t(w) * h * 3);
    for (size_t i = 0; i < px.size(); ++i) {
        uint8_t* c = &rgb[i * 3];
        if (px[i]) DbzColour(Decode(enc, px[i]), c);
        else c[0] = c[1] = c[2] = 40;
    }
    auto plot = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        uint8_t* c = &rgb[(size_t(y) * w + x) * 3];
        c[0] = r;
        c[1] = g;
        c[2] = b;
    };
    auto toPx = [&](double lat, double lon, int& x, int& y) {
        x = int(std::lround((lon - lonW) / dLon));
        y = int(std::lround((latN - lat) / dLat));
    };
    auto line = [&](int x0, int y0, int x1, int y1) {  // Bresenham, 2 px wide
        int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
        for (;;) {
            plot(x0, y0, 255, 255, 255);
            plot(x0 + 1, y0, 255, 255, 255);
            if (x0 == x1 && y0 == y1) break;
            const int e2 = 2 * e;
            if (e2 >= dy) { e += dy; x0 += sx; }
            if (e2 <= dx) { e += dx; y0 += sy; }
        }
    };
    double cropLat = 0, cropLon = 0, cropKm = 0, cropScale = 1;
    if (argc >= 9) {
        std::ifstream f(argv[8]);
        std::string ln;
        while (std::getline(f, ln)) {
            std::istringstream ss(ln);
            std::string kind;
            ss >> kind;
            std::vector<double> v;
            double a;
            while (ss >> a) v.push_back(a);
            if (kind == "P" && v.size() >= 4) {
                for (size_t i = 0; i + 3 < v.size() + 2; i += 2) {
                    const size_t j = (i + 2) % v.size();
                    int x0, y0, x1, y1;
                    toPx(v[i], v[i + 1], x0, y0);
                    toPx(v[j], v[j + 1], x1, y1);
                    line(x0, y0, x1, y1);
                }
            } else if (kind == "CROP" && v.size() >= 4) {
                cropLat = v[0];
                cropLon = v[1];
                cropKm = v[2];
                cropScale = std::max(1.0, v[3]);
            } else if (kind == "C" && v.size() >= 3) {
                const double rLat = v[2] / 111.32, rLon = rLat / std::cos(v[0] * 3.14159265 / 180.0);
                for (int a = 0; a < 360; a += 2) {  // dotted ring
                    int x, y;
                    toPx(v[0] + rLat * std::cos(a * 3.14159265 / 180.0), v[1] + rLon * std::sin(a * 3.14159265 / 180.0), x, y);
                    plot(x, y, 0, 255, 255);
                    plot(x + 1, y, 0, 255, 255);
                }
            } else if (kind == "M" && v.size() >= 2) {
                int x, y;
                toPx(v[0], v[1], x, y);
                for (int k = -6; k <= 6; ++k) {
                    plot(x + k, y, 0, 255, 255);
                    plot(x, y + k, 0, 255, 255);
                    plot(x + k, y + 1, 0, 255, 255);
                    plot(x + 1, y + k, 0, 255, 255);
                }
            }
        }
    }
    if (cropKm > 0) {  // cut out a square around the point and enlarge it (nearest pixel)
        const double hLat = cropKm / 111.32, hLon = hLat / std::cos(cropLat * 3.14159265 / 180.0);
        int x0, y0, x1, y1;
        toPx(cropLat + hLat, cropLon - hLon, x0, y0);
        toPx(cropLat - hLat, cropLon + hLon, x1, y1);
        const int cw = x1 - x0 + 1, ch = y1 - y0 + 1, s = int(cropScale);
        std::vector<uint8_t> out(size_t(cw) * s * ch * s * 3, 0);
        for (int y = 0; y < ch * s; ++y)
            for (int x = 0; x < cw * s; ++x) {
                const int sx = x0 + x / s, sy = y0 + y / s;
                if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                std::copy_n(&rgb[(size_t(sy) * w + sx) * 3], 3, &out[(size_t(y) * cw * s + x) * 3]);
            }
        rgb.swap(out);
        w = cw * s;
        h = ch * s;
    }
    if (!WritePngRgb(argv[3], w, h, rgb.data(), err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "crop") return Crop(argc, argv);
    if (cmd == "look") return Look(argc, argv);
    if (cmd == "report") return ReportMain(argc, argv);
    if (cmd == "bake") return BakeMain(argc, argv);
    std::fprintf(stderr, "tornadoxp_radar: commands: crop, look, report, bake (see the top of src/radar_cli.cpp)\n");
    return 2;
}

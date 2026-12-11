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
//   cropn0q <n0q.png> <out.png> <x0> <y0> <dx> <dy> <latS> <latN> <lonW> <lonE>
//        one IEM NEXRAD base reflectivity mosaic (n0q, archived since 2010: scenarios before MRMS's AWS archive,
//        which starts 14 Oct 2020) -> the scenario box as a reflectivity frame like crop's: 2 x 2 pixels to one
//        (the strongest, so cores survive) on MRMS's 0.01 deg grid. x0 y0 dx dy: the image's world file (centre of
//        the top-left pixel and the pixel size). n0q: palette index = (dBZ + 32) * 2, the frames' own encoding.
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

// An 8-bit paletted PNG's palette indices (colour type 3, bit depth 8, not interlaced: IEM's n0q mosaics).
static bool ReadPngIndices(const std::vector<uint8_t>& f, int& w, int& h, std::vector<uint8_t>& px, std::string& err) {
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (f.size() < 8 || !std::equal(sig, sig + 8, f.begin())) return err = "not a PNG", false;
    auto u32 = [&](size_t i) { return uint32_t(f[i]) << 24 | uint32_t(f[i + 1]) << 16 | uint32_t(f[i + 2]) << 8 | f[i + 3]; };
    std::vector<uint8_t> z;
    int depth = 0, type = 0, interlace = 0;
    for (size_t i = 8; i + 12 <= f.size();) {
        const uint32_t len = u32(i);
        if (i + 12 + len > f.size()) return err = "truncated PNG", false;
        const std::string t(reinterpret_cast<const char*>(&f[i + 4]), 4);
        const uint8_t* d = &f[i + 8];
        if (t == "IHDR") w = int(u32(i + 8)), h = int(u32(i + 12)), depth = d[8], type = d[9], interlace = d[12];
        else if (t == "IDAT") z.insert(z.end(), d, d + len);
        else if (t == "IEND") break;
        i += 12 + len;
    }
    if (depth != 8 || type != 3 || interlace != 0 || w <= 0 || h <= 0)
        return err = "expected an 8-bit paletted PNG (depth " + std::to_string(depth) + ", type " + std::to_string(type) + ")", false;
    std::vector<uint8_t> raw;
    if (z.size() < 6 || !InflateRaw(z.data() + 2, z.size() - 2, raw)) return err = "PNG inflate failed", false;  // skip the zlib header
    const size_t stride = size_t(w);
    if (raw.size() < (stride + 1) * size_t(h)) return err = "PNG data too short", false;
    px.assign(stride * size_t(h), 0);
    for (int y = 0; y < h; ++y) {
        const uint8_t ft = raw[(stride + 1) * y];
        const uint8_t* src = &raw[(stride + 1) * y + 1];
        uint8_t* row = &px[stride * y];
        const uint8_t* up = y ? &px[stride * (y - 1)] : nullptr;
        for (size_t x = 0; x < stride; ++x) {
            const int a = x ? row[x - 1] : 0, b = up ? up[x] : 0, c = (x && up) ? up[x - 1] : 0;
            int v = src[x];
            switch (ft) {
                case 0: break;
                case 1: v += a; break;
                case 2: v += b; break;
                case 3: v += (a + b) / 2; break;
                case 4: {
                    const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                    v += (pa <= pb && pa <= pc) ? a : pb <= pc ? b : c;
                    break;
                }
                default: return err = "bad PNG filter", false;
            }
            row[x] = uint8_t(v);
        }
    }
    return true;
}

static int CropN0q(int argc, char** argv) {
    if (argc != 12) {
        std::fprintf(stderr, "usage: cropn0q <n0q.png> <out.png> <x0> <y0> <dx> <dy> <latS> <latN> <lonW> <lonE>\n");
        return 2;
    }
    const double x0 = std::atof(argv[4]), y0 = std::atof(argv[5]), dx = std::atof(argv[6]), dy = std::fabs(std::atof(argv[7]));
    const double latS = std::atof(argv[8]), latN = std::atof(argv[9]), lonW = std::atof(argv[10]), lonE = std::atof(argv[11]);
    std::vector<uint8_t> file, src;
    int w = 0, h = 0;
    std::string err;
    if (!ReadWholeFile(argv[2], file)) err = std::string("could not read ") + argv[2];
    else ReadPngIndices(file, w, h, src, err);
    if (err.empty() && (dx <= 0 || dy <= 0)) err = "bad world file";
    // source pixels inside the box (centres), in whole 2 x 2 blocks
    const int c0 = std::max(0, int(std::ceil((lonW - x0) / dx))), r0 = std::max(0, int(std::ceil((y0 - latN) / dy)));
    const int c1 = std::min(w - 1, int(std::floor((lonE - x0) / dx))), r1 = std::min(h - 1, int(std::floor((y0 - latS) / dy)));
    const int nx = (c1 - c0 + 1) / 2, ny = (r1 - r0 + 1) / 2;
    if (err.empty() && (nx < 1 || ny < 1)) err = "the box is outside the mosaic";
    if (!err.empty()) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", err.c_str());
        return 1;
    }
    Encoding enc;
    EncodingFor("MergedReflectivityQCComposite", enc);  // byte = (dBZ + 32) * 2: n0q's palette index as it is
    std::vector<uint8_t> px(size_t(nx) * ny, 0);
    float vmin = 1e9f, vmax = 0;
    size_t valid = 0, nonzero = 0;
    for (int r = 0; r < ny; ++r)
        for (int c = 0; c < nx; ++c) {
            uint8_t m = 0;
            for (int j = 0; j < 2; ++j)
                for (int i = 0; i < 2; ++i) m = std::max(m, src[size_t(r0 + 2 * r + j) * w + (c0 + 2 * c + i)]);
            if (m) ++valid;
            const float v = m ? Decode(enc, m) : kMissing;
            const uint8_t b = m ? Encode(enc, v) : 0;  // below 5 dBZ: nothing (as crop does)
            px[size_t(r) * nx + c] = b;
            if (b) {
                ++nonzero;
                vmin = std::min(vmin, v);
                vmax = std::max(vmax, v);
            }
        }
    if (!WritePng8(argv[3], nx, ny, px.data(), err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", err.c_str());
        return 1;
    }
    const double cLatN = y0 - (r0 + 0.5) * dy, cLonW = x0 + (c0 + 0.5) * dx;
    std::printf("{\"ok\":true,\"nx\":%d,\"ny\":%d,\"lat_n\":%.5f,\"lon_w\":%.5f,\"dlat\":%.5f,\"dlon\":%.5f,"
                "\"min\":%.4f,\"max\":%.4f,\"valid\":%zu,\"nonzero\":%zu,\"full_nx\":%d,\"full_ny\":%d,"
                "\"scale\":%g,\"offset\":%g,\"unit\":\"%s\"}\n",
                nx, ny, cLatN, cLonW, 2 * dy, 2 * dx, nonzero ? vmin : 0.0f, vmax, valid, nonzero, w, h, enc.scale, enc.offset,
                enc.unit);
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
    if (cmd == "cropn0q") return CropN0q(argc, argv);
    if (cmd == "look") return Look(argc, argv);
    if (cmd == "report") return ReportMain(argc, argv);
    if (cmd == "bake") return BakeMain(argc, argv);
    std::fprintf(stderr, "tornadoxp_radar: commands: crop, cropn0q, look, report, bake (see the top of src/radar_cli.cpp)\n");
    return 2;
}

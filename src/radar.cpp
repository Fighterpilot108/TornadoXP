// TornadoXP - radar data (MRMS GRIB2) and the scenario's radar frames. No X-Plane SDK (see radar.h).
#include "radar.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

namespace fs = std::filesystem;

namespace tx::radar {

namespace {

uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint16_t U16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
// GRIB2 signed numbers are sign-and-magnitude, not two's complement.
int32_t S32(const uint8_t* p) {
    const uint32_t u = U32(p);
    return (u & 0x80000000u) ? -int32_t(u & 0x7fffffffu) : int32_t(u);
}
int S16(const uint8_t* p) {
    const uint16_t u = U16(p);
    return (u & 0x8000u) ? -int(u & 0x7fffu) : int(u);
}
float F32(const uint8_t* p) {
    const uint32_t u = U32(p);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// gzip -> raw bytes (the deflate stream inside, decoded by stb_image's zlib).
bool Gunzip(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, std::string& err) {
    if (in.size() < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) {
        err = "not a gzip file";
        return false;
    }
    const uint8_t flg = in[3];
    size_t o = 10;
    if (flg & 4) o += 2 + (in[o] | in[o + 1] << 8);  // FEXTRA
    if (flg & 8) while (o < in.size() && in[o++]) {}  // FNAME
    if (flg & 16) while (o < in.size() && in[o++]) {}  // FCOMMENT
    if (flg & 2) o += 2;                              // FHCRC
    if (o >= in.size() - 8) {
        err = "bad gzip header";
        return false;
    }
    int outLen = 0;
    char* p = stbi_zlib_decode_noheader_malloc(reinterpret_cast<const char*>(in.data() + o), int(in.size() - o - 8), &outLen);
    if (!p) {
        err = "gzip data could not be inflated";
        return false;
    }
    out.assign(p, p + outLen);
    STBI_FREE(p);
    return true;
}

void ToFile(void* ctx, void* data, int size) {
    static_cast<std::vector<uint8_t>*>(ctx)->insert(static_cast<std::vector<uint8_t>*>(ctx)->end(),
                                                    static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
}

bool WriteBytes(const std::string& path, const std::vector<uint8_t>& b, std::string& err) {
    std::ofstream f(fs::u8path(path), std::ios::binary);
    if (!f || !f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()))) {
        err = "could not write " + path;
        return false;
    }
    return true;
}

}  // namespace

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& data) {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return false;
    data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool ReadGrib(const std::string& path, double latS, double latN, double lonW, double lonE, Grid& out,
              GribInfo& info, std::string& err) {
    std::vector<uint8_t> file;
    if (!ReadWholeFile(path, file)) {
        err = "could not read " + path;
        return false;
    }
    return ReadGribBytes(file, latS, latN, lonW, lonE, out, info, err);
}

bool InflateRaw(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
    int outLen = 0;
    char* p = stbi_zlib_decode_noheader_malloc(reinterpret_cast<const char*>(data), int(size), &outLen);
    if (!p) return false;
    out.assign(p, p + outLen);
    STBI_FREE(p);
    return true;
}

bool CropToPng(const std::vector<uint8_t>& grib, const std::string& product, double latS, double latN, double lonW,
               double lonE, const std::string& pngPath, CropInfo& ci, std::string& err) {
    Encoding enc;
    if (!EncodingFor(product, enc)) {
        err = "unknown product " + product;
        return false;
    }
    Grid g;
    if (!ReadGribBytes(grib, latS, latN, lonW, lonE, g, ci.info, err)) return false;
    std::vector<uint8_t> px(g.v.size());
    float vmin = 1e9f, vmax = -1e9f;
    size_t valid = 0, nonzero = 0;
    for (size_t i = 0; i < g.v.size(); ++i) {
        px[i] = Encode(enc, g.v[i]);
        if (g.v[i] != kMissing) {
            ++valid;
            vmin = std::min(vmin, g.v[i]);
            vmax = std::max(vmax, g.v[i]);
        }
        if (px[i]) ++nonzero;
    }
    if (!WritePng8(pngPath, g.nx, g.ny, px.data(), err)) return false;
    ci.nx = g.nx;
    ci.ny = g.ny;
    ci.latN = g.latN;
    ci.lonW = g.lonW;
    ci.dLat = g.dLat;
    ci.dLon = g.dLon;
    ci.vmin = valid ? vmin : 0.0f;
    ci.vmax = valid ? vmax : 0.0f;
    ci.valid = valid;
    ci.nonzero = nonzero;
    ci.enc = enc;
    return true;
}

bool NationalToPng(const std::vector<uint8_t>& grib, const std::string& product, int step, const std::string& pngPath,
                   CropInfo& ci, std::string& err) {
    Encoding enc;
    if (!EncodingFor(product, enc)) {
        err = "unknown product " + product;
        return false;
    }
    Grid g;
    if (!ReadGribBytes(grib, kNatLatS, kNatLatN, kNatLonW, kNatLonE, g, ci.info, err)) return false;
    step = std::max(1, step);
    const int nx = g.nx / step, ny = g.ny / step;
    if (nx < 1 || ny < 1) {
        err = "national grid too small";
        return false;
    }
    std::vector<uint8_t> px(size_t(nx) * ny, 0);
    for (int r = 0; r < ny; ++r)
        for (int c = 0; c < nx; ++c) {
            uint8_t m = 0;
            for (int j = 0; j < step; ++j)
                for (int i = 0; i < step; ++i) m = std::max(m, Encode(enc, g.At(c * step + i, r * step + j)));
            px[size_t(r) * nx + c] = m;
        }
    if (!WritePng8(pngPath, nx, ny, px.data(), err)) return false;
    ci.nx = nx, ci.ny = ny;
    ci.dLat = g.dLat * step, ci.dLon = g.dLon * step;
    ci.latN = g.latN - g.dLat * (step - 1) / 2.0;  // centre of the first block
    ci.lonW = g.lonW + g.dLon * (step - 1) / 2.0;
    ci.enc = enc;
    return true;
}

bool ReadGribBytes(const std::vector<uint8_t>& file, double latS, double latN, double lonW, double lonE, Grid& out,
                   GribInfo& info, std::string& err) {
    std::vector<uint8_t> raw;
    const std::vector<uint8_t>* g = &file;
    if (file.size() > 2 && file[0] == 0x1f && file[1] == 0x8b) {
        if (!Gunzip(file, raw, err)) return false;
        g = &raw;
    }
    const std::vector<uint8_t>& d = *g;
    if (d.size() < 16 || std::memcmp(d.data(), "GRIB", 4) != 0 || d[7] != 2) {
        err = "not a GRIB2 file";
        return false;
    }
    // grid (section 3) and packing (section 5)
    int ni = 0, nj = 0, scan = 0;
    double la1 = 0, lo1 = 0, di = 0, dj = 0;
    const uint8_t* png = nullptr;
    size_t pngLen = 0;
    bool haveGrid = false, havePack = false;
    for (size_t o = 16; o + 5 <= d.size();) {
        if (std::memcmp(&d[o], "7777", 4) == 0) break;
        const uint32_t len = U32(&d[o]);
        const int sec = d[o + 4];
        if (len < 5 || o + len > d.size()) {
            err = "truncated GRIB2 section";
            return false;
        }
        const uint8_t* s = &d[o];
        if (sec == 3) {
            if (U16(s + 12) != 0) {
                err = "grid is not a regular lat/lon grid (template 3.0)";
                return false;
            }
            ni = int(U32(s + 30));
            nj = int(U32(s + 34));
            const uint32_t basic = U32(s + 38), sub = U32(s + 42);
            const double unit = (basic == 0 || basic == 0xffffffffu || sub == 0 || sub == 0xffffffffu)
                                    ? 1e-6 : double(basic) / double(sub);
            la1 = S32(s + 46) * unit;
            lo1 = U32(s + 50) * unit;
            di = U32(s + 63) * unit;
            dj = U32(s + 67) * unit;
            scan = s[71];
            haveGrid = true;
        } else if (sec == 5) {
            if (U16(s + 9) != 41) {
                err = "data is not PNG-packed (template 5.41)";
                return false;
            }
            info.R = F32(s + 11);
            info.E = S16(s + 15);
            info.D = S16(s + 17);
            info.bits = s[19];
            havePack = true;
        } else if (sec == 6) {
            if (s[5] != 255) {
                err = "bitmaps are not supported";
                return false;
            }
        } else if (sec == 7) {
            png = s + 5;
            pngLen = len - 5;
        }
        o += len;
    }
    if (!haveGrid || !havePack || !png) {
        err = "GRIB2 file lacks a grid, packing or data section";
        return false;
    }
    if ((scan & 0x80) || (scan & 0x20)) {
        err = "unsupported scanning mode";
        return false;
    }
    info.fullNx = ni;
    info.fullNy = nj;
    int w = 0, h = 0, ch = 0;
    const bool is16 = stbi_is_16_bit_from_memory(png, int(pngLen)) != 0;
    std::vector<uint16_t> px;
    if (is16) {
        stbi_us* p = stbi_load_16_from_memory(png, int(pngLen), &w, &h, &ch, 1);
        if (!p) {
            err = std::string("PNG decode failed: ") + stbi_failure_reason();
            return false;
        }
        px.assign(p, p + size_t(w) * h);
        stbi_image_free(p);
    } else {
        stbi_uc* p = stbi_load_from_memory(png, int(pngLen), &w, &h, &ch, 1);
        if (!p) {
            err = std::string("PNG decode failed: ") + stbi_failure_reason();
            return false;
        }
        px.assign(p, p + size_t(w) * h);
        stbi_image_free(p);
    }
    if (w != ni || h != nj) {
        err = "PNG size does not match the grid";
        return false;
    }
    // crop: columns west -> east from lo1 (0..360), rows north -> south from la1 (scan bit 0x40 clear)
    const bool southFirst = (scan & 0x40) != 0;
    const auto lon360 = [](double lon) { return lon < 0 ? lon + 360.0 : lon; };
    int c0 = int(std::ceil((lon360(lonW) - lo1) / di - 1e-6)), c1 = int(std::floor((lon360(lonE) - lo1) / di + 1e-6));
    int r0, r1;
    if (!southFirst) {
        r0 = int(std::ceil((la1 - latN) / dj - 1e-6));
        r1 = int(std::floor((la1 - latS) / dj + 1e-6));
    } else {
        r0 = int(std::ceil((latS - la1) / dj - 1e-6));
        r1 = int(std::floor((latN - la1) / dj + 1e-6));
    }
    c0 = std::max(c0, 0);
    r0 = std::max(r0, 0);
    c1 = std::min(c1, ni - 1);
    r1 = std::min(r1, nj - 1);
    if (c1 < c0 || r1 < r0) {
        err = "the box is outside the grid";
        return false;
    }
    out.nx = c1 - c0 + 1;
    out.ny = r1 - r0 + 1;
    out.dLat = dj;
    out.dLon = di;
    double lonW0 = lo1 + c0 * di;
    if (lonW0 > 180) lonW0 -= 360;
    out.lonW = lonW0;
    out.latN = southFirst ? la1 + r1 * dj : la1 - r0 * dj;
    out.v.assign(size_t(out.nx) * out.ny, kMissing);
    const double e2 = std::ldexp(1.0, info.E), d10 = std::pow(10.0, info.D);
    for (int r = 0; r < out.ny; ++r) {
        const int srcRow = southFirst ? r1 - r : r0 + r;  // output rows always north -> south
        const uint16_t* src = &px[size_t(srcRow) * ni + c0];
        float* dst = &out.v[size_t(r) * out.nx];
        for (int c = 0; c < out.nx; ++c) {
            const float y = float((info.R + src[c] * e2) / d10);
            dst[c] = y < -90.0f ? kMissing : y;
        }
    }
    return true;
}

bool EncodingFor(const std::string& product, Encoding& enc) {
    struct Row { const char* prefix; float scale, offset; const char* unit; };
    static const Row rows[] = {
        {"MergedReflectivityQCComposite", 0.5f, -32.0f, "dBZ"},  // -31.5 .. 95.5 dBZ; below 5 dBZ = 0
        {"EchoTop_18", 0.1f, 0.0f, "km"},                        // 0.1 .. 25.5 km
        {"PrecipFlag", 1.0f, 0.0f, "code"},                      // 1 warm strat, 3 snow, 6 convective, 7 hail, 10 cool strat, 91/96 tropical
        {"MESH", 0.5f, 0.0f, "mm"},                              // 0.5 .. 127.5 mm hail
        {"MergedAzShear", 0.5f, -64.0f, "0.001/s"},              // MRMS gives whole 0.001/s on a 0.005 deg grid; byte 128 = 0
    };
    for (const Row& r : rows)
        if (product.rfind(r.prefix, 0) == 0) {
            enc.product = r.prefix;
            enc.scale = r.scale;
            enc.offset = r.offset;
            enc.unit = r.unit;
            return true;
        }
    return false;
}

uint8_t Encode(const Encoding& enc, float v) {
    if (v == kMissing) return 0;
    if (enc.product == "MergedReflectivityQCComposite" && v < 5.0f) return 0;  // drizzle and clutter: nothing
    if (enc.product == "MergedAzShear") {
        const long b = std::lround((v - enc.offset) / enc.scale);
        return uint8_t(std::clamp(b, 1L, 255L));
    }
    if (v <= 0.0f && enc.offset == 0.0f) return 0;
    const long b = std::lround((v - enc.offset) / enc.scale);
    return uint8_t(std::clamp(b, 1L, 255L));
}

bool WritePng8(const std::string& path, int w, int h, const uint8_t* px, std::string& err) {
    std::vector<uint8_t> b;
    if (!stbi_write_png_to_func(ToFile, &b, w, h, 1, px, w)) {
        err = "PNG encode failed";
        return false;
    }
    return WriteBytes(path, b, err);
}

bool WritePngRgb(const std::string& path, int w, int h, const uint8_t* rgb, std::string& err) {
    std::vector<uint8_t> b;
    if (!stbi_write_png_to_func(ToFile, &b, w, h, 3, rgb, w * 3)) {
        err = "PNG encode failed";
        return false;
    }
    return WriteBytes(path, b, err);
}

bool ReadPng8(const std::string& path, int& w, int& h, std::vector<uint8_t>& px, std::string& err) {
    std::vector<uint8_t> file;
    if (!ReadWholeFile(path, file)) {
        err = "could not read " + path;
        return false;
    }
    int ch = 0;
    stbi_uc* p = stbi_load_from_memory(file.data(), int(file.size()), &w, &h, &ch, 1);
    if (!p) {
        err = std::string("PNG decode failed: ") + stbi_failure_reason();
        return false;
    }
    px.assign(p, p + size_t(w) * h);
    stbi_image_free(p);
    return true;
}

// NWS-like reflectivity colours.
void DbzColour(float dbz, uint8_t* c) {
    struct Stop { float dbz; uint8_t r, g, b; };
    static const Stop s[] = {{5, 4, 233, 231},    {10, 1, 159, 244},   {15, 3, 0, 244},     {20, 2, 253, 2},
                             {25, 1, 197, 1},     {30, 0, 142, 0},     {35, 253, 248, 2},   {40, 229, 188, 0},
                             {45, 253, 149, 0},   {50, 253, 0, 0},     {55, 212, 0, 0},     {60, 188, 0, 0},
                             {65, 248, 0, 253},   {70, 152, 84, 198},  {75, 255, 255, 255}};
    int k = 0;
    while (k + 1 < int(sizeof s / sizeof s[0]) && dbz >= s[k + 1].dbz) ++k;
    c[0] = s[k].r;
    c[1] = s[k].g;
    c[2] = s[k].b;
}

}  // namespace tx::radar

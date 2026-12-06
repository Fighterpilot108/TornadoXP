// TornadoXP - radar data (MRMS GRIB2) and the scenario's radar frames.
//
// No X-Plane SDK in here: the same code runs in the plugin and in tools/tornadoxp_radar.exe (offline
// scenario building and, from Phase 3b, the storm finder report). See docs/PLAN_radar_scenario.md.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tx::radar {

// A regular lat/lon grid, rows from north to south, columns from west to east.
struct Grid {
    int nx = 0, ny = 0;
    double latN = 0, lonW = 0;      // centre of the first (north-west) cell; lon in -180..180
    double dLat = 0.01, dLon = 0.01;
    std::vector<float> v;           // nx * ny values; kMissing where there is no data
    float At(int col, int row) const { return v[size_t(row) * nx + col]; }
};
constexpr float kMissing = -999.0f;

// GRIB2 as MRMS writes it: grid template 3.0 (lat/lon), data template 5.41 (PNG), no bitmap.
// Reads .grib2 or .grib2.gz. The box (degrees, lon -180..180) limits what is kept; values below -90
// (MRMS's "missing" -999 and "no coverage" -99) become kMissing.
struct GribInfo { float R = 0; int E = 0, D = 0, bits = 0; int fullNx = 0, fullNy = 0; };
bool ReadGrib(const std::string& path, double latS, double latN, double lonW, double lonE, Grid& out,
              GribInfo& info, std::string& err);
bool ReadGribBytes(const std::vector<uint8_t>& file, double latS, double latN, double lonW, double lonE, Grid& out,
                   GribInfo& info, std::string& err);

// How each product is stored in a scenario frame: an 8-bit greyscale PNG, value = byte * scale + offset,
// byte 0 = no data / nothing there.
struct Encoding {
    std::string product;  // MRMS product name prefix, e.g. "MergedReflectivityQCComposite"
    float scale = 1, offset = 0;
    const char* unit = "";
};
bool EncodingFor(const std::string& product, Encoding& enc);
uint8_t Encode(const Encoding& enc, float value);
inline float Decode(const Encoding& enc, uint8_t b) { return b ? b * enc.scale + enc.offset : kMissing; }

// 8-bit greyscale PNG files.
bool WritePng8(const std::string& path, int w, int h, const uint8_t* px, std::string& err);
bool WritePngRgb(const std::string& path, int w, int h, const uint8_t* rgb, std::string& err);
bool ReadPng8(const std::string& path, int& w, int& h, std::vector<uint8_t>& px, std::string& err);

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& data);
// Raw deflate (no zlib/gzip header) -> bytes (stb's zlib): zip archive entries.
bool InflateRaw(const uint8_t* data, size_t size, std::vector<uint8_t>& out);

// One MRMS scan (.grib2 or .grib2.gz bytes) cropped to the box and written as a scenario frame PNG: what
// "tornadoxp_radar crop" does, and the live feed helper (tornadoxp_live) without a temp file.
struct CropInfo {
    int nx = 0, ny = 0;
    double latN = 0, lonW = 0, dLat = 0, dLon = 0;
    float vmin = 0, vmax = 0;
    size_t valid = 0, nonzero = 0;
    GribInfo info;
    Encoding enc;
};
bool CropToPng(const std::vector<uint8_t>& grib, const std::string& product, double latS, double latN, double lonW,
               double lonE, const std::string& pngPath, CropInfo& ci, std::string& err);

// The whole MRMS area (20-55 N, 130-60 W) as one frame, `step` x coarser (each cell = the strongest of its
// step x step block, so storm cores survive): the Radar Station's nationwide display in live mode.
constexpr double kNatLatS = 20.0, kNatLatN = 55.0, kNatLonW = -130.0, kNatLonE = -60.0;
bool NationalToPng(const std::vector<uint8_t>& grib, const std::string& product, int step, const std::string& pngPath,
                   CropInfo& ci, std::string& err);

// NWS-like reflectivity colour (RGB) for quicklooks.
void DbzColour(float dbz, uint8_t* rgb);

}  // namespace tx::radar

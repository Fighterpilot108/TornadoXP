// TornadoXP - storm finder and tracker on radar frames (docs/PLAN_radar_scenario.md, R4/R5).
//
// No X-Plane SDK: the same code runs in the plugin (Phase 3c) and in tornadoxp_radar.exe report (Phase 3b),
// so what the offline report measures is what the sim shows.
#pragma once

#include "radar.h"

#include <string>
#include <vector>

namespace tx::radar {

// One product's scan, as stored in a scenario (8-bit frame + how to read it).
struct Frame {
    int nx = 0, ny = 0;
    double latN = 0, lonW = 0, dLat = 0.01, dLon = 0.01;
    Encoding enc;
    std::vector<uint8_t> px;
    bool Index(double lat, double lon, int& c, int& r) const {
        c = int((lon - lonW) / dLon + 0.5);
        r = int((latN - lat) / dLat + 0.5);
        return c >= 0 && r >= 0 && c < nx && r < ny;
    }
    float ValAt(double lat, double lon) const {
        int c, r;
        return Index(lat, lon, c, r) ? Decode(enc, px[size_t(r) * nx + c]) : kMissing;
    }
    double Lat(int r) const { return latN - r * dLat; }
    double Lon(int c) const { return lonW + c * dLon; }
};

// One radar time: reflectivity is required, the rest may be missing (nullptr).
struct Scan {
    double t = 0;  // seconds since 1970 UTC
    const Frame* refl = nullptr;
    const Frame* top = nullptr;    // 18 dBZ echo top, km
    const Frame* flag = nullptr;   // precip type code
    const Frame* mesh = nullptr;   // hail, mm
    const Frame* shear = nullptr;  // 0-2 km azimuthal shear, 0.001/s
};

// Every number the finder and tracker use. Set() takes "key value" so the report can tune without a rebuild.
struct FinderParams {
    // cells: areas of composite reflectivity >= cellDbz, split at cellDbz + k * splitStep into separate cores
    float cellDbz = 45, splitStep = 5, splitMax = 65, minAreaKm2 = 12;
    // cores closer than mergeKm are one storm (a supercell often shows several cores): the strongest leads
    float mergeKm = 15;
    // near severe (the storm is spawned early, so it is built before it matters)
    float nearDbz = 55, nearTopKm = 10;  // (only used with spawnOnNear 1)
    // severe: core >= severeDbz, top >= severeTopKm, and one of: core >= strongDbz, hail >= hailMm,
    // rotation >= rotation (0.001/s, within rotSearchKm of the core and over >= 30 dBZ)
    // User rule 2026-12-03: a storm spawns at core >= 50 dBZ with tops >= 30,000 ft, nothing else needed
    // (strongDbz = severeDbz makes the one-of condition always true). Was 55 / 11 km / 60, tuned on 17 April 2026;
    // radar.strongDbz 60 in tornado.cfg brings the hail/rotation/60 dBZ requirement back.
    float severeDbz = 50, severeTopKm = 9.144f, strongDbz = 50, hailMm = 25, rotation = 10, rotSearchKm = 8;
    float minConvective = 0.15f;  // share of the cell flagged convective/hail; stratiform rain is never a storm
    int spawnOnNear = 0;          // 1: spawn at "near severe"; 0: only when severe (tuned 2026-12-03)
    int spawnScans = 2, decayScans = 5;  // a weak or lost active storm ends after decayScans
    int loseScans = 2;                   // a candidate (not yet spawned) without a cell is dropped after this
    float keepDbz = 45, keepTopKm = 7;   // an active storm stays while its core is at least this (hysteresis)
    float trackMergeKm = 8;              // two active storms closer than this become one (the older stays)
    int holdLostScans = 10;              // a held storm ends only after this many scans without any radar cell
    // tracking
    float matchKm = 15, matchKmPerMin = 0.5f, motionWindowMin = 16, maxSpeedKmMin = 2.4f, neighbourKm = 80;
    // ranges from the aircraft (nm)
    float trackRangeNm = 250, weatherRangeNm = 150;
    float regenMin = 15;  // at most one X-Plane weather regenerate per this many minutes (new storms wait)
    bool Set(const std::string& key, float value);
    std::string Describe() const;
};

struct Cell {
    double lat = 0, lon = 0;  // reflectivity-weighted centre of the core
    float areaKm2 = 0, maxDbz = 0, topKm = 0, meshMm = 0, rot = 0, convFrac = 0;
    double rotLat = 0, rotLon = 0;  // strongest rotation near the core (rot > 0)
    bool nearSevere = false, severe = false;
};

// FindCells = MergeCells(FindCores(...)): the cores within trackRangeNm of the aircraft, merged into storms.
// A baked scenario stores FindCores' output and runs only MergeCells in the sim.
std::vector<Cell> FindCells(const Scan& scan, const FinderParams& p, double acLat, double acLon);
std::vector<Cell> FindCores(const Scan& scan, const FinderParams& p);
std::vector<Cell> MergeCells(const std::vector<Cell>& cores, const FinderParams& p, double acLat, double acLon);

struct TrackPoint { double t, lat, lon; };

struct Track {
    enum State { Candidate, Active, Dead };
    int id = 0;
    State state = Candidate;
    double lat = 0, lon = 0, t = 0;  // last position (measured, or predicted on a missed scan)
    float ve = 0, vn = 0;            // motion, km per minute east / north
    int goodScans = 0;   // scans in a row at the spawn level
    int weakScans = 0;   // scans in a row matched but below the spawn level
    int missScans = 0;   // scans in a row without a radar cell
    double bornT = 0, spawnT = -1, severeT = -1, endT = -1;
    int parent = 0;                  // the track it split from (0 = none)
    int mergedInto = 0;              // ended by merging into this storm (0 = no)
    bool matched = false;            // matched a cell in the last update
    bool hold = false;               // set by the caller: carries a tornado / an active warning (kept, see holdLostScans)
    Cell cell;                       // last matched cell
    float peakDbz = 0, peakRot = 0, peakMesh = 0;
    std::vector<TrackPoint> hist;
    double DirFrom() const;          // degrees the storm moves from
    float SpeedKt() const;
};

class Tracker {
public:
    explicit Tracker(const FinderParams& p) : p_(p) {}
    // One radar time. Cells outside the tracking range must already be left out (FindCells does).
    void Update(double t, const std::vector<Cell>& cells);
    std::vector<Track>& Tracks() { return tracks_; }
    const std::vector<Track>& Tracks() const { return tracks_; }
    static void Predict(const Track& k, double t, double& lat, double& lon);

private:
    const FinderParams& p_;
    std::vector<Track> tracks_;
    int nextId_ = 1;
};

double DistKm(double lat1, double lon1, double lat2, double lon2);
bool LoadFrame(const std::string& png, const Encoding& enc, int nx, int ny, double latN, double lonW, double dLat,
               double dLon, Frame& f, std::string& err);

}  // namespace tx::radar

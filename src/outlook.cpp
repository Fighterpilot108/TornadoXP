// TornadoXP - SPC Day 1 tornado outlook areas (tools/outlook.py -> outlook.json; via IEM, never SPC/NOAA).
//
// The feed points us at its outlook.json (scenario folder, live/, or feed/ for the test sender) and we reload it when
// it changes. At any time the issuance "in force" is the newest one already issued whose valid period covers it.
// Areas are rings tested even-odd (holes subtract); a point's tornado probability is the highest probability area
// containing it, its CIG level the highest CIG area containing it.
#include "tornadoxp.h"
#include "json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace tx {

namespace {
struct Ring {
    std::vector<LatLon> pts;  // (lat, lon)
    double s = 90, n = -90, w = 180, e = -180;
};
struct Iss {
    double prodiss = 0, issue = 0, expire = 0;
    int cycle = -1;
    std::vector<OutlookArea> areas;
    std::vector<std::vector<Ring>> rings;  // per area, with bounding boxes
};
fs::path sFile;
fs::file_time_type sStamp{};
float sPollT = 0;
std::vector<Iss> sIss;
bool sLoaded = false;
std::string sStatus = "no outlook";

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool InRing(double lat, double lon, const Ring& r) {
    if (lat < r.s || lat > r.n || lon < r.w || lon > r.e) return false;
    bool in = false;
    const auto& p = r.pts;
    for (size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) {
        if ((p[i].first > lat) != (p[j].first > lat) &&
            lon < (p[j].second - p[i].second) * (lat - p[i].first) / (p[j].first - p[i].first) + p[i].second)
            in = !in;
    }
    return in;
}
bool InArea(double lat, double lon, const std::vector<Ring>& rings) {
    bool in = false;
    for (const Ring& r : rings)
        if (InRing(lat, lon, r)) in = !in;
    return in;
}
// km from a point to a ring's edge (flat-earth around the point: fine for tens of km)
double EdgeKm(double lat, double lon, const Ring& r) {
    const double kx = 111.32 * std::cos(lat * 3.14159265358979 / 180.0), ky = 110.54;
    double best = 1e9;
    const auto& p = r.pts;
    for (size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) {
        const double ax = (p[j].second - lon) * kx, ay = (p[j].first - lat) * ky;
        const double bx = (p[i].second - lon) * kx, by = (p[i].first - lat) * ky;
        const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
        const double t = l2 > 0 ? std::clamp(-(ax * dx + ay * dy) / l2, 0.0, 1.0) : 0.0;
        best = std::min(best, std::hypot(ax + t * dx, ay + t * dy));
    }
    return best;
}

void Load() {
    sIss.clear();
    sLoaded = false;
    JVal root;
    if (!JParser(ReadAll(sFile)).Parse(root)) {
        sStatus = "outlook: cannot read " + sFile.filename().u8string();
        Log("Outlook: cannot read " + sFile.u8string());
        return;
    }
    const JVal& list = root["issuances"];
    if (list.size() == 0 && root["outlooks"].size() > 0) {  // the old point format (test sender before 2026-12-04)
        sStatus = "outlook: old format (no areas)";
        Log("Outlook: " + sFile.u8string() + " has no areas (old point format)");
        return;
    }
    int nAreas = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        const JVal& ji = list[i];
        Iss is;
        is.prodiss = ji["prodiss"].num();
        is.issue = ji["issue"].num();
        is.expire = ji["expire"].num();
        is.cycle = int(ji["cycle"].num());
        const JVal& areas = ji["areas"];
        for (size_t a = 0; a < areas.size(); ++a) {
            OutlookArea oa;
            oa.threshold = areas[a]["threshold"].str();
            if (oa.threshold.rfind("CIG", 0) == 0) oa.cig = std::atoi(oa.threshold.c_str() + 3);
            else if (oa.threshold == "SIGN") oa.cig = 1;  // legacy hatching
            else oa.prob = float(std::atof(oa.threshold.c_str()));
            std::vector<Ring> rings;
            const JVal& jr = areas[a]["rings"];
            for (size_t r = 0; r < jr.size(); ++r) {
                Ring ring;
                for (size_t k = 0; k < jr[r].size(); ++k) {
                    const double lon = jr[r][k][size_t(0)].num(), lat = jr[r][k][size_t(1)].num();
                    ring.pts.push_back({lat, lon});
                    ring.s = std::min(ring.s, lat);
                    ring.n = std::max(ring.n, lat);
                    ring.w = std::min(ring.w, lon);
                    ring.e = std::max(ring.e, lon);
                }
                if (ring.pts.size() > 1 && ring.pts.front() == ring.pts.back()) ring.pts.pop_back();
                if (ring.pts.size() >= 3) {
                    oa.rings.push_back(ring.pts);
                    rings.push_back(std::move(ring));
                }
            }
            is.areas.push_back(std::move(oa));
            is.rings.push_back(std::move(rings));
            ++nAreas;
        }
        sIss.push_back(std::move(is));
    }
    std::sort(sIss.begin(), sIss.end(), [](const Iss& a, const Iss& b) { return a.prodiss < b.prodiss; });
    sLoaded = true;
    char b[200];
    std::snprintf(b, sizeof b, "Outlook: %zu issuances, %d tornado areas from %s", sIss.size(), nAreas,
                  sFile.filename().u8string().c_str());
    sStatus = b + 9;
    Log(b);
}

const Iss* InForce(double t) {
    const Iss* best = nullptr;
    for (const Iss& is : sIss)
        if (is.prodiss <= t && is.issue <= t && t < is.expire && (!best || is.prodiss > best->prodiss)) best = &is;
    return best;
}
}  // namespace

void OutlookUse(const std::string& path) {
    sFile = fs::u8path(path);
    sStamp = {};
    sPollT = 1e9f;
    sIss.clear();
    sLoaded = false;
    sStatus = "no outlook (" + sFile.filename().u8string() + " not found)";
}

void OutlookClear() {
    sFile.clear();
    sIss.clear();
    sLoaded = false;
    sStatus = "no outlook";
}

void OutlookPoll(float dt) {
    if (sFile.empty()) return;
    sPollT += dt;
    if (sPollT < 2.0f) return;
    sPollT = 0;
    std::error_code ec;
    if (!fs::exists(sFile, ec)) return;
    const auto st = fs::last_write_time(sFile, ec);
    if (ec || st == sStamp) return;
    sStamp = st;
    Load();
}

bool OutlookAt(double lat, double lon, double t, float& prob, int& cig) {
    prob = 0;
    cig = 0;
    const Iss* is = sLoaded ? InForce(t) : nullptr;
    if (!is) return false;
    for (size_t a = 0; a < is->areas.size(); ++a) {
        const OutlookArea& oa = is->areas[a];
        if (oa.prob <= prob && oa.cig <= cig) continue;
        if (!InArea(lat, lon, is->rings[a])) continue;
        prob = std::max(prob, oa.prob);
        cig = std::max(cig, oa.cig);
    }
    return true;
}

float OutlookDistKm(double lat, double lon, double t, float minProb) {
    const Iss* is = sLoaded ? InForce(t) : nullptr;
    if (!is) return -1;
    float best = -1;
    for (size_t a = 0; a < is->areas.size(); ++a) {
        if (is->areas[a].prob + 1e-4f < minProb) continue;
        if (InArea(lat, lon, is->rings[a])) return 0;
        for (const Ring& r : is->rings[a]) {
            const float d = float(EdgeKm(lat, lon, r));
            if (best < 0 || d < best) best = d;
        }
    }
    return best;
}

const std::vector<OutlookArea>* OutlookAreas(double t, double* prodiss) {
    const Iss* is = sLoaded ? InForce(t) : nullptr;
    if (!is) return nullptr;
    if (prodiss) *prodiss = is->prodiss;
    return &is->areas;
}

std::string OutlookDescribe(double t) {
    if (!sLoaded) return sStatus;
    const Iss* is = InForce(t);
    if (!is) return "Outlook: none valid at " + HhMmZ(t);
    float maxP = 0;
    int maxC = 0;
    for (const OutlookArea& a : is->areas) {
        maxP = std::max(maxP, a.prob);
        maxC = std::max(maxC, a.cig);
    }
    char b[120];
    std::snprintf(b, sizeof b, "Outlook issued %s: tornado up to %.0f%%%s", HhMmZ(is->prodiss).c_str(), maxP * 100.0f,
                  maxC ? (", CIG" + std::to_string(maxC)).c_str() : "");
    return b;
}

}  // namespace tx

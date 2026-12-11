// TornadoXP - warning feed reader.
//
// Reads <plugin>/feed/ (written by the developer-only tools/warnsim.py, not shipped) with what a live feed shows at
// that moment (later the live IEM feed fills the same folder, so the test and live paths share this code):
//   sbw.geojson          warnings active now: polygon, tags, status (NEW / CON / CAN), IEM geojson/sbw.py format
//   nwstext/<id>.txt     product texts; the TIME...MOT...LOC line gives the storm's position and motion
//   clock.json           test feeds: scenario time and speed-up (live: UTC)
//   truth.json           test feeds: where the storms really are (shown on the map, never used for placement)
// Files are polled by modification time; a file caught mid-write is simply read again at the next poll.
// Nothing here touches the network.
#include "json.h"
#include "tornadoxp.h"

#include "XPLMDataAccess.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace tx {

namespace {
constexpr double kPi = 3.14159265358979;

struct Motion { double time = 0, lat = 0, lon = 0; float dirFrom = 0, kt = 0; };

bool sRunning = false;
float sPollT = 0;
std::vector<FeedWarning> sWarn;
std::vector<FeedWarning> sCancel;  // scenario / live: warnings cancelled early, until their original end (display only)
std::vector<TruthStorm> sTruth;
std::map<std::string, Motion> sMotion;  // product id -> its TIME...MOT...LOC (read once)
std::map<std::string, fs::file_time_type> sStamp;
double sClockNow = 0, sClockWall = 0;
float sRate = 1;
bool sHaveClock = false, sSimulated = false;
bool sRestarted = false;
bool sStaleDropped = false;  // a stopped simulated feed's warnings are ignored  // the feed clock jumped (a new or restarted scenario): storms start over
std::string sStatus = "Feed off";
// Warnings added with "Add storm" (feed window): simulated in the plugin itself, merged into every read.
std::vector<FeedWarning> sManual;
int sManualN = 0;
std::mt19937 sManualRng(20261202);
std::map<std::string, std::string> sManualText;  // product id -> text made here (test warnings), for the radio

// Historical scenario (docs/PLAN_radar_scenario.md R2): real past warnings from <plugin>/scenarios/<name>/,
// revealed on X-Plane's own UTC clock (the sim shows that day's historical weather for the same date and time).
struct ScenProduct {
    FeedWarning w;
    double polyEnd = 0;
};
bool sScenario = false;
std::string sScenarioName;
std::vector<ScenProduct> sScen;
double sScenStart = 0, sScenEnd = 0, sScenYear0 = 0;  // window; 1 January 00Z of the scenario's year
double sScenLast = 0;
// The scenario window (user 2026-12-10): the first to the last radar scan of the scenario - the Radar Station's time
// slider (radar/index.json reflectivity scans within scenario.json start..end, 1 min either side). While a scenario
// runs, X-Plane's time must stay inside it (Settings: keep running on a new aircraft / flight); outside it, it stops.
double sWinB = 0, sWinE = 0;  // 0: unknown (no check)
bool sStopReq = false;        // the flight loop stops the scenario (FeedModeStop) - not from inside FeedPoll
std::string sStopMsg;         // why it stopped (Radar Station status bar until the next start)
// Live mode (Phase 4): the same scenario format in <plugin>/live/, kept up to date by the live feed helper
// (tools/tornadoxp_live, docs/PLAN_livefeed_cpp.md).
// events.geojson is re-read when it changes; status.json tells how fresh the feed is.
bool sLive = false;
fs::path sLiveDir;
fs::path sTextDir;  // the running feed's nwstext/ folder (the weather radio reads the product texts)
float sLiveT = 0;
double sLiveWall = 0, sLiveRadar = 0;  // the live helper's last write (wall clock) and newest radar scan
int sLiveTor = 0;
std::string sLiveErr;
bool sLiveWarnBackup = false;  // status.json warnings_source "backup": IEM down, warnings from Esri
std::string sLiveWarnErr;  // status.json warnings_error: the warnings source is failing (kept until it works again)
bool sClockWarned = false;

// X-Plane's UTC day of the year (0 = 1 January) and time of day: X-Plane gives the LOCAL date, and no year
void SimDayZulu(int& day, double& z) {
    static XPLMDataRef zt = XPLMFindDataRef("sim/time/zulu_time_sec"), lt = XPLMFindDataRef("sim/time/local_time_sec"),
                       ld = XPLMFindDataRef("sim/time/local_date_days");
    z = XPLMGetDataf(zt);
    const double l = XPLMGetDataf(lt);
    day = XPLMGetDatai(ld);
    if (z - l < -43200) ++day;  // UTC is already the next day
    else if (z - l > 43200) --day;
}

// X-Plane's UTC time (the year is the scenario's)
double SimUtc() {
    int day;
    double z;
    SimDayZulu(day, z);
    return sScenYear0 + day * 86400.0 + z;
}

void MergeManual() {
    sWarn.erase(std::remove_if(sWarn.begin(), sWarn.end(), [](const FeedWarning& w) { return w.wfo == "MAN"; }),
                sWarn.end());
    for (const FeedWarning& w : sManual) sWarn.push_back(w);
}

double WallNow() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

// "2026-05-12T21:34:00Z" -> unix seconds (UTC)
double ParseIso(const std::string& s) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) < 5) return 0;
    y -= mo <= 2;  // days from civil (Howard Hinnant)
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153u * unsigned(mo + (mo > 2 ? -3 : 9)) + 2u) / 5u + unsigned(d) - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const double days = double(era) * 146097.0 + double(doe) - 719468.0;
    return days * 86400.0 + h * 3600.0 + mi * 60.0 + se;
}

std::string ReadFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// "21 Jun 00:30Z"
std::string DayHhMmZ(double t) {
    static const char* kMon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::time_t ts = std::time_t(std::floor(t));
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &ts);
#else
    gmtime_r(&ts, &tm);
#endif
    char b[32];
    std::snprintf(b, sizeof b, "%d %s %02d:%02dZ", tm.tm_mday, kMon[std::clamp(tm.tm_mon, 0, 11)], tm.tm_hour, tm.tm_min);
    return b;
}

// the scenario window from its folder: first and last reflectivity scan inside scenario.json's start..end (+-1 min)
void LoadWindow(const fs::path& d) {
    sWinB = sWinE = 0;
    JVal sc, idx;
    const std::string st = ReadFile(d / "scenario.json"), it = ReadFile(d / "radar" / "index.json");
    if (st.empty() || it.empty() || !JParser(st).Parse(sc) || !JParser(it).Parse(idx)) {
        Log("Scenario: no scenario.json or radar index - X-Plane's time is not checked against the scenario");
        return;
    }
    const double b = ParseIso(sc["start"].str()), e = ParseIso(sc["end"].str());
    if (b <= 0 || e <= b) {
        Log("Scenario: scenario.json has no start / end - X-Plane's time is not checked against the scenario");
        return;
    }
    for (const JVal& f : idx["products"]["refl"]["frames"].a) {
        const double t = ParseIso(f["t"].str());
        if (t <= 0 || t < b - 60 || t > e + 60) continue;
        if (sWinB == 0 || t < sWinB) sWinB = t;
        sWinE = std::max(sWinE, t);
    }
    if (sWinE <= 0) {
        Log("Scenario: no radar scans inside the scenario - X-Plane's time is not checked against the scenario");
        return;
    }
    Log("Scenario: window " + DayHhMmZ(sWinB) + " - " + DayHhMmZ(sWinE) + " (first and last radar scan)");
}

// TIME...MOT...LOC 2134Z 246DEG 28KT 3910 9649   (lat/lon in hundredths of a degree, longitude west)
bool ParseMotion(const std::string& text, double issue, Motion& m) {
    const size_t at = text.find("TIME...MOT...LOC");
    if (at == std::string::npos) return false;
    std::istringstream ls(text.substr(at + 16, text.find('\n', at) - at - 16));
    std::string hhmm, deg, kt;
    long la = 0, lo = 0;
    if (!(ls >> hhmm >> deg >> kt >> la >> lo) || hhmm.size() < 4) return false;
    const int hh = std::atoi(hhmm.substr(0, 2).c_str()), mm = std::atoi(hhmm.substr(2, 2).c_str());
    // the time of day belongs to the day of the product (or the day before, just after 00Z)
    double t = std::floor(issue / 86400.0) * 86400.0 + hh * 3600.0 + mm * 60.0;
    if (t > issue + 3 * 3600.0) t -= 86400.0;
    if (t < issue - 21 * 3600.0) t += 86400.0;
    m.time = t;
    m.dirFrom = float(std::atof(deg.c_str()));
    m.kt = float(std::atof(kt.c_str()));
    m.lat = la / 100.0;
    m.lon = -lo / 100.0;  // positive west in the text (9649 = 96.49 W)
    return true;
}

bool Changed(const fs::path& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (ec) return false;
    auto it = sStamp.find(p.string());
    if (it != sStamp.end() && it->second == t) return false;
    sStamp[p.string()] = t;
    return true;
}
void Forget(const fs::path& p) { sStamp.erase(p.string()); }  // read failed: try again next poll

void ReadClock(const fs::path& dir) {
    const fs::path p = dir / "clock.json";
    if (!Changed(p)) return;
    JVal j;
    if (!JParser(ReadFile(p)).Parse(j)) { Forget(p); return; }
    const double before = FeedNow();
    const bool hadClock = sHaveClock;
    sClockNow = ParseIso(j["now"].str());
    sClockWall = j["wall"].num(WallNow());
    sRate = float(j["rate"].num(1));
    sSimulated = j["simulated"].truthy();
    sHaveClock = sClockNow > 0;
    // Feed time jumped (a sender started or restarted its scenario clock): keep "Add storm" warnings at the
    // same place in their life instead of suddenly in the future or the past.
    const double shift = FeedNow() - before;
    if (hadClock && std::fabs(shift) > Tune("feed.jump_s", 60)) {
        sRestarted = true;
        // product ids are office + minute: a restarted scenario reuses ids of the last run with other storms'
        // texts (S1 got the old run's storm 3 position, 2026-12-02). Forget them and read everything again.
        sMotion.clear();
        Forget(dir / "sbw.geojson");
        char b[120];
        std::snprintf(b, sizeof b, "Feed: clock jumped %+.0f min (new or restarted scenario)", shift / 60.0);
        Log(b);
    }
    if (std::fabs(shift) > 60.0)
        for (FeedWarning& w : sManual) {
            w.issue += shift;
            w.expire += shift;
            w.polyBegin += shift;
            w.tmlTime += shift;
        }
    if (std::fabs(shift) > 60.0 && !sManual.empty()) MergeManual();
}

void ReadTruth(const fs::path& dir) {
    const fs::path p = dir / "truth.json";
    if (!Changed(p)) return;
    JVal j;
    if (!JParser(ReadFile(p)).Parse(j)) { Forget(p); return; }
    sTruth.clear();
    const JVal& a = j["storms"];
    for (size_t i = 0; i < a.size(); ++i) {
        TruthStorm t;
        t.id = int(a[i]["storm"].num());
        t.lat = a[i]["lat"].num();
        t.lon = a[i]["lon"].num();
        t.dirFrom = float(a[i]["dir_from"].num());
        t.speedKt = float(a[i]["speed_kt"].num());
        sTruth.push_back(t);
    }
}

void ReadWarnings(const fs::path& dir) {
    const fs::path p = dir / "sbw.geojson";
    if (!Changed(p)) return;
    JVal root;
    if (!JParser(ReadFile(p)).Parse(root)) { Forget(p); return; }
    std::vector<FeedWarning> out;
    bool missingText = false;
    const JVal& feats = root["features"];
    for (size_t i = 0; i < feats.size(); ++i) {
        const JVal& pr = feats[i]["properties"];
        if (pr["phenomena"].str() != "TO" || pr["significance"].str() != "W") continue;
        FeedWarning w;
        w.wfo = pr["wfo"].str();
        w.eventId = int(pr["eventid"].num());
        w.status = pr["status"].str("NEW");
        w.productId = pr["product_id"].str();
        w.issue = ParseIso(pr["issue"].str());
        w.expire = ParseIso(pr["expire"].str());
        w.polyBegin = ParseIso(pr["polygon_begin"].str(pr["issue"].str()));
        w.tornadoTag = pr["tornadotag"].str("RADAR INDICATED");
        w.damageTag = pr["damagetag"].str("");
        w.pds = pr["is_pds"].truthy();
        w.emergency = pr["is_emergency"].truthy();
        const int year = int(pr["year"].num(1970 + int(w.issue / 31556952.0)));
        w.key = w.wfo + ".TO.W." + std::to_string(w.eventId) + "." + std::to_string(year);
        // MultiPolygon [[[ [lon,lat], ... ]]] or Polygon [[ [lon,lat], ... ]]
        const JVal& g = feats[i]["geometry"];
        const JVal& ring = g["type"].str() == "Polygon" ? g["coordinates"][size_t(0)] : g["coordinates"][size_t(0)][size_t(0)];
        for (size_t k = 0; k < ring.size(); ++k) w.poly.push_back({ring[k][size_t(1)].num(), ring[k][size_t(0)].num()});
        if (w.poly.size() > 1 && w.poly.front() == w.poly.back()) w.poly.pop_back();
        auto it = sMotion.find(w.productId);
        if (it == sMotion.end()) {
            Motion m;
            const std::string text = ReadFile(dir / "nwstext" / (w.productId + ".txt"));
            if (!text.empty() && ParseMotion(text, w.polyBegin > 0 ? w.polyBegin : w.issue, m))
                it = sMotion.emplace(w.productId, m).first;
            else if (text.empty()) missingText = true;
            else Log("Feed: no TIME...MOT...LOC in " + w.productId);
        }
        if (it != sMotion.end()) {
            w.haveMotion = true;
            w.tmlTime = it->second.time;
            w.tmlLat = it->second.lat;
            w.tmlLon = it->second.lon;
            w.dirFrom = it->second.dirFrom;
            w.speedKt = it->second.kt;
        }
        out.push_back(std::move(w));
    }
    if (missingText) Forget(p);  // a text not written yet: read the whole file again next poll
    sWarn.swap(out);
    MergeManual();
}
void ScenarioActive(double now) {
    std::map<std::string, const ScenProduct*> cur;  // warning key -> its product in force now
    for (const ScenProduct& p : sScen)
        if (p.w.polyBegin <= now && now < p.polyEnd) cur[p.w.key] = &p;
    sWarn.clear();
    sCancel.clear();
    for (const auto& kv : cur)
        if (kv.second->w.status == "CAN") sCancel.push_back(kv.second->w);  // until the time it would have ended
        else if (kv.second->w.status != "EXP") sWarn.push_back(kv.second->w);
    MergeManual();
}
}  // namespace

// ---------------------------------------------------------------- shared geometry helpers
double DistKm(double la1, double lo1, double la2, double lo2) {
    const double dn = (la1 - la2) * 111.32, de = (lo1 - lo2) * 111.32 * std::cos((la1 + la2) * 0.5 * kPi / 180.0);
    return std::hypot(dn, de);
}
float BearingDeg(double la1, double lo1, double la2, double lo2) {
    const double dn = la2 - la1, de = (lo2 - lo1) * std::cos((la1 + la2) * 0.5 * kPi / 180.0);
    return float(std::fmod(std::atan2(de, dn) * 180.0 / kPi + 360.0, 360.0));
}
bool PointInPoly(double lat, double lon, const std::vector<LatLon>& poly) {
    bool in = false;
    for (size_t i = 0, n = poly.size(); i < n; ++i) {
        const LatLon& a = poly[i];
        const LatLon& b = poly[(i + 1) % n];
        if ((a.first > lat) != (b.first > lat) && lon < (b.second - a.second) * (lat - a.first) / (b.first - a.first) + a.second)
            in = !in;
    }
    return in;
}
void OffsetLatLon(double& lat, double& lon, double eastM, double northM) {
    lat += northM / 111320.0;
    lon += eastM / (111320.0 * std::cos(lat * kPi / 180.0));
}
std::string HhMmZ(double t) {
    long long s = (long long)std::floor(t);
    s = ((s % 86400) + 86400) % 86400;
    char b[16];
    std::snprintf(b, sizeof b, "%02lld%02lldZ", s / 3600, (s / 60) % 60);
    return b;
}

// ---------------------------------------------------------------- feed
void FeedStart() {
    sRunning = true;
    sStopReq = false;
    sStopMsg.clear();
    sWinB = sWinE = 0;
    sPollT = 1e9f;  // read at once
    sWarn.clear();
    sCancel.clear();
    sTruth.clear();
    sMotion.clear();
    sStamp.clear();
    sHaveClock = false;
    sRestarted = false;
    sManual.clear();
    sManualText.clear();
    OutlookUse((fs::u8path(gPluginDir) / "feed" / "outlook.json").u8string());
    sTextDir = fs::u8path(gPluginDir) / "feed" / "nwstext";
    Log("Feed: reading " + (fs::path(gPluginDir) / "feed").string());
}

std::string FeedProductText(const std::string& productId) {
    if (productId.empty() || productId.find_first_of("/\\") != std::string::npos) return {};
    auto it = sManualText.find(productId);
    if (it != sManualText.end()) return it->second;
    return ReadFile(sTextDir / (productId + ".txt"));
}

namespace {
double Jan1(int yr) { return ParseIso(std::to_string(yr) + "-01-01T00:00:00Z"); }
int YearOf(double t) {
    int y = 1970 + int(t / 31556952.0);
    if (Jan1(y) > t) --y;
    if (Jan1(y + 1) <= t) ++y;
    return y;
}

// The end time in a product's VTEC line for this event ("/O.CON.KGSP.TO.W.0016.000000T0000Z-261207T0330Z/"), 0 if none
double VtecEnd(const std::string& text, const std::string& wfo, int eventId) {
    char tail[48];
    std::snprintf(tail, sizeof tail, ".K%s.TO.W.%04d.", wfo.c_str(), eventId);
    for (size_t p = text.find(tail); p != std::string::npos; p = text.find(tail, p + 1)) {
        const size_t dash = text.find('-', p);
        if (dash == std::string::npos || dash > p + std::strlen(tail) + 14) continue;
        int y, mo, d, h, mi;
        char z = 0;
        if (std::sscanf(text.c_str() + dash + 1, "%2d%2d%2dT%2d%2d%c", &y, &mo, &d, &h, &mi, &z) != 6 || z != 'Z' || y == 0) continue;
        char iso[32];
        std::snprintf(iso, sizeof iso, "20%02d-%02d-%02dT%02d:%02d:00Z", y, mo, d, h, mi);
        return ParseIso(iso);
    }
    return 0;
}

std::set<std::string> sLogCancels;  // cancellations already logged (events.geojson is re-read every update)
// Warnings cancelled early: IEM lists no CAN product for them; it cuts the warning's expire time (and its last
// polygon) to the cancel time instead. The product's own VTEC line still has the planned end, so expire well before
// that = cancelled. A closing CAN product is added (from the cancel time to the planned end): the warning stops, and
// the Radar Station draws it as cancelled until then. The backup source writes its own CAN products.
void AddCancels(const fs::path& textDir) {
    std::map<std::string, size_t> last;  // key -> its newest product
    for (size_t i = 0; i < sScen.size(); ++i) {
        auto it = last.find(sScen[i].w.key);
        if (it == last.end() || sScen[it->second].w.polyBegin <= sScen[i].w.polyBegin) last[sScen[i].w.key] = i;
    }
    std::vector<ScenProduct> add;
    for (const auto& kv : last) {
        const ScenProduct& p = sScen[kv.second];
        if (p.w.status == "CAN" || p.w.status == "EXP") continue;
        const double planned = VtecEnd(ReadFile(textDir / (p.w.productId + ".txt")), p.w.wfo, p.w.eventId);
        if (planned <= 0 || p.w.expire >= planned - 60 || p.polyEnd > p.w.expire + 60) continue;
        ScenProduct c = p;
        c.w.status = "CAN";
        c.w.polyBegin = p.polyEnd;
        c.polyEnd = planned;
        c.w.expire = planned;
        if (sLogCancels.insert(kv.first).second)
            Log("Feed: TOR " + kv.first + " was cancelled at " + HhMmZ(p.polyEnd) + " (planned until " + HhMmZ(planned) + ")");
        add.push_back(std::move(c));
    }
    for (ScenProduct& c : add) sScen.push_back(std::move(c));
}

// a scenario's warnings/events.geojson (radarscen.py / the live feed helper) -> sScen, sScenStart, sScenEnd
bool LoadEvents(const fs::path& file) {
    JVal root;
    if (!JParser(ReadFile(file)).Parse(root)) return false;
    sScen.clear();
    sScenStart = 1e18;
    sScenEnd = 0;
    const JVal& feats = root["features"];
    for (size_t i = 0; i < feats.size(); ++i) {
        const JVal& pr = feats[i]["properties"];
        if (pr["phenomena"].str() != "TO") continue;
        ScenProduct p;
        FeedWarning& w = p.w;
        w.wfo = pr["wfo"].str();
        w.eventId = int(pr["eventid"].num());
        w.status = pr["status"].str("NEW");
        w.productId = pr["product_id"].str();
        w.issue = ParseIso(pr["issue"].str());
        w.expire = ParseIso(pr["expire"].str());
        w.polyBegin = ParseIso(pr["polygon_begin"].str());
        p.polyEnd = ParseIso(pr["polygon_end"].str());
        w.tornadoTag = pr["tornadotag"].str("RADAR INDICATED");
        w.damageTag = pr["damagetag"].str("");
        w.pds = pr["is_pds"].truthy();
        w.emergency = pr["is_emergency"].truthy();
        w.area = pr["locations"].str("");
        const int year = 1970 + int(w.issue / 31556952.0);
        // live: IEM's copy of a warning the backup source had while IEM was down carries the backup number
        // (alias_eventid) - same key, so it stays the same warning for storms, radio and sirens (shown as IEM's #)
        const int alias = int(pr["alias_eventid"].num(0));
        w.key = w.wfo + ".TO.W." + std::to_string(alias > 0 ? alias : w.eventId) + "." + std::to_string(year);
        const JVal& g = feats[i]["geometry"];
        const JVal& ring = g["type"].str() == "Polygon" ? g["coordinates"][size_t(0)] : g["coordinates"][size_t(0)][size_t(0)];
        for (size_t k = 0; k < ring.size(); ++k) w.poly.push_back({ring[k][size_t(1)].num(), ring[k][size_t(0)].num()});
        if (w.poly.size() > 1 && w.poly.front() == w.poly.back()) w.poly.pop_back();
        const JVal& m = pr["motion"];
        if (m["points"].size() > 0) {
            const std::string hhmm = m["time"].str("0000");
            double t = std::floor(w.polyBegin / 86400.0) * 86400.0 + std::atoi(hhmm.substr(0, 2).c_str()) * 3600.0 +
                       std::atoi(hhmm.substr(2, 2).c_str()) * 60.0;
            if (t > w.polyBegin + 3 * 3600.0) t -= 86400.0;
            w.haveMotion = true;
            w.tmlTime = t;
            w.tmlLat = m["points"][size_t(0)][size_t(0)].num();
            w.tmlLon = m["points"][size_t(0)][size_t(1)].num();
            w.dirFrom = float(m["dir_from"].num());
            w.speedKt = float(m["kt"].num());
        }
        sScenStart = std::min(sScenStart, w.polyBegin);
        sScenEnd = std::max(sScenEnd, p.polyEnd);
        sScen.push_back(std::move(p));
    }
    AddCancels(file.parent_path() / "nwstext");
    return true;
}

// the live feed helper's status.json
void ReadLiveStatus() {
    const fs::path p = sLiveDir / "status.json";
    if (!Changed(p)) return;
    JVal j;
    if (!JParser(ReadFile(p)).Parse(j)) { Forget(p); return; }
    sLiveWall = j["wall"].num();
    sLiveRadar = j["radar_last"].str().empty() ? 0 : ParseIso(j["radar_last"].str());
    sLiveTor = int(j["tor_active"].num());
    const std::string err = j["error"].str();
    if (!err.empty() && err != sLiveErr) Log("Live feed error: " + err);
    sLiveErr = err;
    const std::string werr = j["warnings_error"].str();
    if (werr.empty() && !sLiveWarnErr.empty()) Log("Live feed: the warnings source works again");
    sLiveWarnErr = werr;
    const bool bk = j["warnings_source"].str() == "backup";
    if (bk != sLiveWarnBackup) Log(bk ? "Live feed: warnings now come from the BACKUP source (IEM unreachable)" : "Live feed: warnings from the main source (IEM) again");
    sLiveWarnBackup = bk;
}
}  // namespace

// Is X-Plane on the real date and time? Live mode plays the live data on X-Plane's clock, so it needs X-Plane within
// live.clock_tol_s of real time (X-Plane's "Always track real date and time", or the date and time set to now). X-Plane
// has no year: the closest of last, this and next year counts (New Year's Eve).
bool XPlaneOnRealTime(double* offSec) {
    int day;
    double z;
    SimDayZulu(day, z);
    const double real = WallNow();
    static double sJan[3] = {};  // 1 January of last, this and next year (cached: this runs every frame)
    if (!(sJan[1] <= real && real < sJan[2])) {
        const int y = YearOf(real);
        for (int k = 0; k < 3; ++k) sJan[k] = Jan1(y - 1 + k);
    }
    double off = 1e18;
    for (int k = 0; k < 3; ++k) {
        const double d = sJan[k] + day * 86400.0 + z - real;
        if (std::fabs(d) < std::fabs(off)) off = d;
    }
    if (offSec) *offSec = off;
    return std::fabs(off) <= Tune("live.clock_tol_s", 600);
}

bool FeedStartLive(const std::string& dir) {
    FeedStart();
    sScen.clear();
    sLive = true;
    sLiveDir = fs::u8path(dir);
    sTextDir = sLiveDir / "warnings" / "nwstext";
    OutlookUse((sLiveDir / "outlook.json").u8string());
    sLiveT = 1e9f;
    sLiveWall = sLiveRadar = 0;
    sLiveTor = 0;
    sLiveErr.clear();
    sLiveWarnErr.clear();
    sLiveWarnBackup = false;
    sClockWarned = false;
    sScenStart = sScenEnd = 0;
    sScenYear0 = Jan1(YearOf(WallNow()));  // X-Plane gives only the day of the year: live = this year
    sScenario = true;
    sScenarioName = "LIVE";
    sScenLast = 0;
    Log("Live: reading " + sLiveDir.string() + " (the live feed helper keeps it up to date)");
    return true;
}

bool FeedLive() { return sRunning && sLive; }
bool FeedLiveWarningsDown() { return sRunning && sLive && !sLiveWarnErr.empty(); }
bool FeedLiveWarningsBackup() { return sRunning && sLive && sLiveWarnBackup && sLiveWarnErr.empty(); }
std::string WarnNum(const FeedWarning& w) {  // "#12", or "(backup)" for the backup source's own numbers
    return w.eventId >= 90000 ? std::string("(backup)") : "#" + std::to_string(w.eventId);
}

bool FeedStartScenario(const std::string& dir) {
    FeedStart();
    sScen.clear();
    sLive = false;
    const fs::path d = fs::u8path(dir);
    sTextDir = d / "warnings" / "nwstext";
    if (!LoadEvents(d / "warnings" / "events.geojson")) {
        Log("Scenario: cannot read " + (d / "warnings" / "events.geojson").string());
        sRunning = false;
        return false;
    }
    // the scenario's year starts the X-Plane date (X-Plane only gives the day of the year)
    sScenYear0 = Jan1(YearOf(sScenStart));
    LoadWindow(d);
    OutlookUse((d / "outlook.json").u8string());
    sScenario = true;
    sScenarioName = d.filename().u8string();
    sHaveClock = false;
    sScenLast = 0;
    char b[200];
    std::snprintf(b, sizeof b, "Scenario %s: %zu warning products, %s to %s (historical, replayed on X-Plane's clock)",
                  sScenarioName.c_str(), sScen.size(), HhMmZ(sScenStart).c_str(), HhMmZ(sScenEnd).c_str());
    Log(b);
    return true;
}

bool FeedScenario() { return sRunning && sScenario; }
std::string FeedScenarioName() { return sScenarioName; }
double FeedScenarioStart() { return sScenStart; }

void FeedStop() {
    sScenario = false;
    sLive = false;
    sScen.clear();
    sRunning = false;
    sManual.clear();
    sManualText.clear();
    sWarn.clear();
    sCancel.clear();
    sTruth.clear();
    sStatus = "Feed off";
    OutlookClear();
}

bool FeedRunning() { return sRunning; }
bool FeedTakeStopRequest() {
    const bool r = sStopReq;
    sStopReq = false;
    return r;
}
std::string FeedStopMessage() { return sStopMsg; }
bool FeedTakeRestart() {
    const bool r = sRestarted;
    sRestarted = false;
    return r;
}

// A simulated tornado warning made here (no sender needed): a storm 25-55 km from the aircraft, clear of the
// others, moving north-east; each one gets the next wording, so the shapes and EFs take turns.
void FeedAddManualStorm() {
    if (!sRunning) return;
    const double now = FeedNow();
    double aLat, aLon, aElev;
    AircraftGeo(aLat, aLon, aElev);
    std::uniform_real_distribution<double> U(0.0, 1.0);
    double lat = aLat, lon = aLon;
    for (int tryN = 0; tryN < 40; ++tryN) {
        const double b = U(sManualRng) * 2 * kPi, d = (25 + 30 * U(sManualRng)) * 1000.0;
        lat = aLat;
        lon = aLon;
        OffsetLatLon(lat, lon, d * std::sin(b), d * std::cos(b));
        bool clear = true;
        for (const Storm& s : StormList())
            if (DistKm(lat, lon, s.lat, s.lon) < Tune("feed.manual_gap_km", 30)) clear = false;
        if (clear) break;
    }
    static const char* kTor[4] = {"RADAR INDICATED", "OBSERVED", "OBSERVED", "OBSERVED"};
    static const char* kDmg[4] = {"", "", "CONSIDERABLE", "CATASTROPHIC"};
    const int k = sManualN % 4;
    FeedWarning w;
    ++sManualN;
    w.wfo = "MAN";
    w.eventId = sManualN;
    w.status = "NEW";
    w.productId = "manual-" + std::to_string(sManualN);
    w.issue = w.polyBegin = now;
    w.expire = now + Tune("feed.manual_min", 40) * 60.0;
    w.tornadoTag = kTor[k];
    w.damageTag = kDmg[k];
    w.pds = k == 2;
    w.emergency = k == 3;
    w.key = "MAN.TO.W." + std::to_string(sManualN) + ".manual";
    w.haveMotion = true;
    w.tmlTime = now;
    w.tmlLat = lat;
    w.tmlLon = lon;
    w.dirFrom = float(220 + 40 * U(sManualRng));
    w.speedKt = float(25 + 15 * U(sManualRng));
    // NWS-style polygon: narrow behind the storm, widening along its path to the warning's end
    const double h = (w.dirFrom + 180.0) * kPi / 180.0, ux = std::sin(h), uy = std::cos(h), px = uy, py = -ux;
    const double travel = w.speedKt * 1852.0 * (w.expire - now) / 3600.0;
    const double back = 4000, wb = 5000, front = travel + 6000, wf = 9000 + 0.18 * travel;
    const double corners[4][2] = {{-back, -wb}, {-back, wb}, {front, wf * 1.15}, {front, -wf * 0.85}};
    for (const auto& c : corners) {
        double la = lat, lo = lon;
        OffsetLatLon(la, lo, c[0] * ux + c[1] * px, c[0] * uy + c[1] * py);
        w.poly.push_back({la, lo});
    }
    sManual.push_back(w);
    MergeManual();
    char b[200];
    std::snprintf(b, sizeof b, "Feed: added a manual warning MAN.%04d at %.3f, %.3f (%.0f km from you), from %03.0f at %.0f kt, %s%s%s",
                  sManualN, lat, lon, DistKm(aLat, aLon, lat, lon), w.dirFrom, w.speedKt, w.tornadoTag.c_str(),
                  w.damageTag.empty() ? "" : ", ", w.damageTag.c_str());
    Log(b);
}

// Debug "Test warning" (user 2026-12-05): a tornado warning whose polygon is centred on the aircraft, with an
// observed tornado test.warn_storm_km upwind coming straight at it, so everything fires: storm + tornado (the brain
// picks its strength from an SPC tornado probability of test.warn_prob, default 5%), weather radio (a product text is
// made here, clearly marked as a TornadoXP test), sirens under the polygon, roar, winds.
void FeedAddTestWarning() {
    if (!sRunning) return;
    const double now = FeedNow();
    double aLat, aLon, aElev;
    AircraftGeo(aLat, aLon, aElev);
    ++sManualN;
    FeedWarning w;
    w.wfo = "MAN";
    w.eventId = sManualN;
    w.status = "NEW";
    w.productId = "test-" + std::to_string(sManualN);
    w.issue = w.polyBegin = now;
    w.expire = now + Tune("test.warn_min", 45) * 60.0;
    w.tornadoTag = "OBSERVED";
    w.key = "MAN.TO.W." + std::to_string(sManualN) + ".test";
    w.testProb = std::clamp(Tune("test.warn_prob", 0.05f), 0.0f, 1.0f);
    w.dirFrom = Tune("test.warn_from", 240);
    w.speedKt = Tune("test.warn_kt", 30);
    // the storm: upwind of the aircraft, moving at it
    const double h = (w.dirFrom + 180.0) * kPi / 180.0, ux = std::sin(h), uy = std::cos(h), px = uy, py = -ux;
    const double up = Tune("test.warn_storm_km", 6) * 1000.0;
    double sLat = aLat, sLon = aLon;
    OffsetLatLon(sLat, sLon, -up * ux, -up * uy);
    w.haveMotion = true;
    w.tmlTime = now;
    w.tmlLat = sLat;
    w.tmlLon = sLon;
    // polygon centred on the aircraft, long along the motion, a little wider ahead
    const double half = Tune("test.warn_len_km", 24) * 500.0, wid = Tune("test.warn_wid_km", 14) * 500.0;
    const double corners[4][2] = {{-half, -wid * 0.8}, {-half, wid * 0.8}, {half, wid * 1.2}, {half, -wid * 1.2}};
    for (const auto& c : corners) {
        double la = aLat, lo = aLon;
        OffsetLatLon(la, lo, c[0] * ux + c[1] * px, c[0] * uy + c[1] * py);
        w.poly.push_back({la, lo});
    }
    // the product text the radio reads (NWS layout; spoken part ends before "&&")
    static const char* kDir[16] = {"north", "north northeast", "northeast", "east northeast", "east", "east southeast",
                                   "southeast", "south southeast", "south", "south southwest", "southwest",
                                   "west southwest", "west", "west northwest", "northwest", "north northwest"};
    auto dirName = [&](double deg) { return kDir[int(std::floor(std::fmod(deg + 360.0 + 11.25, 360.0) / 22.5)) % 16]; };
    const double miles = up / 1609.344;
    const int mph = int(std::lround(w.speedKt * 1.15078));
    const std::string until = HhMmZ(w.expire), at = HhMmZ(now);
    auto hhmm = [](const std::string& z) { return z.substr(0, 4); };
    char txt[2400];
    std::snprintf(txt, sizeof txt,
                  "BULLETIN - EAS ACTIVATION REQUESTED\nTornado Warning\nTornadoXP Test Office\n\n"
                  "The National Weather Service in TornadoXP Test Office has issued a\n\n"
                  "* Tornado Warning for...\n  The area around your aircraft.\n\n"
                  "* Until %s UTC.\n\n"
                  "* At %s UTC, a confirmed tornado was located %.0f miles %s of your aircraft, moving %s at %d mph.\n\n"
                  "  HAZARD...Damaging tornado.\n\n"
                  "  SOURCE...Weather spotters confirmed tornado.\n\n"
                  "  IMPACT...Flying debris will be dangerous to those caught without shelter. Mobile homes will be "
                  "damaged or destroyed. Damage to roofs, windows, and vehicles will occur. Tree damage is likely.\n\n"
                  "PRECAUTIONARY/PREPAREDNESS ACTIONS...\n\n"
                  "To repeat, a tornado is on the ground. TAKE COVER NOW! Move to a basement or an interior room on the "
                  "lowest floor of a sturdy building. Avoid windows.\n\n"
                  "This is a TornadoXP test warning. It is not a real warning.\n\n&&\n",
                  hhmm(until).c_str(), hhmm(at).c_str(), std::max(1.0, std::round(miles)), dirName(w.dirFrom),
                  dirName(w.dirFrom + 180.0), mph);
    sManualText[w.productId] = txt;
    sManual.push_back(w);
    MergeManual();
    char b[220];
    std::snprintf(b, sizeof b, "Feed: TEST WARNING MAN.%04d on the aircraft (%.3f, %.3f): observed tornado %.0f km %s, "
                  "from %03.0f at %.0f kt, SPC tornado probability %.0f%% for the brain, until %s",
                  sManualN, aLat, aLon, up / 1000.0, dirName(w.dirFrom), w.dirFrom, w.speedKt, w.testProb * 100.0,
                  until.c_str());
    Log(b);
}

void FeedPoll(float dt) {
    if (!sRunning) return;
    OutlookPoll(dt);
    if (sScenario) {
        const double now = SimUtc();
        // a scenario runs while X-Plane's time is inside its window (a little either side: the clock of a new flight);
        // not while Play Scenario / Spawn aircraft loads its flight (it restarts the feed itself)
        if (!sLive && gSettings.keepOnReload && sWinE > 0 && !sStopReq && !RadarWinPendingStart()) {
            const double tol = Tune("scen.window_tol_s", 120);
            if (now < sWinB - tol || now > sWinE + tol) {
                // played past the end (no jump) or moved outside it
                const bool over = now > sWinE + tol && sScenLast > 0 && sScenLast <= sWinE + tol && now - sScenLast < 60;
                char b[260];
                if (over)
                    std::snprintf(b, sizeof b, "Scenario over: its last radar scan was %s. Press Play Scenario to start again.",
                                  DayHhMmZ(sWinE).c_str());
                else
                    std::snprintf(b, sizeof b, "Scenario stopped: X-Plane is at %s, outside %s - %s. Press Play Scenario to restart.", DayHhMmZ(now).c_str(), DayHhMmZ(sWinB).c_str(),
                                  DayHhMmZ(sWinE).c_str());
                sStopMsg = b;
                sStopReq = true;
                Log("Scenario " + sScenarioName + ": " + b);
                return;
            }
        }
        // the sim's time jumped (the user set another time): storms start over. Checked every frame, so it is the
        // same frame the radar notices it (one rebuild, not two)
        const bool jumped = sScenLast > 0 && (now < sScenLast - 60 || now > sScenLast + 1800);
        if (jumped) {
            sRestarted = true;
            char b[120];
            std::snprintf(b, sizeof b, "Scenario: X-Plane time jumped %+.0f min", (now - sScenLast) / 60.0);
            Log(b);
        }
        sScenLast = now;
        if (sLive) {
            LiveFeedEnsure(dt);
            sLiveT += dt;
            if (sLiveT >= Tune("live.poll_s", 5)) {
                sLiveT = 0;
                ReadLiveStatus();
                const fs::path ev = sLiveDir / "warnings" / "events.geojson";
                if (Changed(ev)) {
                    const size_t before = sScen.size();
                    if (LoadEvents(ev)) {
                        char b[120];
                        std::snprintf(b, sizeof b, "Live: %zu tornado warning products (was %zu)", sScen.size(), before);
                        if (sScen.size() != before) Log(b);
                        sPollT = 1e9f;  // apply at once
                    } else {
                        Forget(ev);
                    }
                }
                const double off = now - WallNow();
                if (std::fabs(off) > Tune("live.clock_tol_s", 600)) {
                    if (!sClockWarned) {
                        char b[200];
                        std::snprintf(b, sizeof b, "Live: X-Plane's clock is %+.0f min from real time (sim %s, real %s): set the date and time to now",
                                      off / 60.0, HhMmZ(now).c_str(), HhMmZ(WallNow()).c_str());
                        Log(b);
                    }
                    sClockWarned = true;
                } else {
                    sClockWarned = false;
                }
            }
        }
        sPollT += dt;
        if (!jumped && sPollT < Tune("feed.poll_s", 2.0f)) return;
        sPollT = 0;
        ScenarioActive(now);
        return;
    }
    sPollT += dt;
    if (sPollT < Tune("feed.poll_s", 2.0f)) return;
    sPollT = 0;
    const fs::path dir = fs::path(gPluginDir) / "feed";
    ReadClock(dir);
    ReadWarnings(dir);
    ReadTruth(dir);
    // A simulated feed nobody updates any more (the sender was stopped, or files left from an earlier run):
    // its warnings are withdrawn, so stale storms don't come back. "Add storm" warnings stay.
    const bool stale = sHaveClock && sSimulated && WallNow() - sClockWall > Tune("feed.ignore_stale_s", 120);
    if (stale && !sStaleDropped) {
        Log("Feed: simulated feed not updated for 2 min (sender stopped?): its warnings are ignored");
        sTruth.clear();
    }
    if (stale) {
        sWarn.clear();
        MergeManual();
    }
    if (!stale && sStaleDropped) Forget(dir / "sbw.geojson");  // the sender is back: read its warnings again
    sStaleDropped = stale;
}

double FeedNow() {
    if (sScenario) return SimUtc();
    if (sHaveClock) return sClockNow + sRate * (WallNow() - sClockWall);
    return WallNow();
}
float FeedRate() { return sHaveClock ? sRate : 1.0f; }
const std::vector<FeedWarning>& FeedWarnings() { return sWarn; }
const std::vector<FeedWarning>& FeedCancelledWarnings() { return sCancel; }
const std::vector<TruthStorm>& FeedTruth() { return sTruth; }

std::string FeedDescribe() {
    if (!sRunning) return "Feed off";
    if (sScenario) {
        const double now = SimUtc();
        int active = 0;
        for (const FeedWarning& w : sWarn)
            if (w.Active(now)) ++active;
        char buf[240];
        if (sLive) {
            const double off = now - WallNow(), age = sLiveWall > 0 ? WallNow() - sLiveWall : -1;
            std::string health;
            if (sLiveWall <= 0) health = " - waiting for the live feed helper";
            else if (age > Tune("live.stale_s", 180)) health = " - live feed helper STOPPED?";
            else if (!sLiveErr.empty()) health = " - feed error (see Log.txt)";
            if (std::fabs(off) > Tune("live.clock_tol_s", 600))
                std::snprintf(buf, sizeof buf, "LIVE: X-Plane clock is %+.0f min off real time - set it to now%s", off / 60.0, health.c_str());
            else
                std::snprintf(buf, sizeof buf, "LIVE %s, %d tornado warning%s, radar %s%s", HhMmZ(now).c_str(), active,
                              active == 1 ? "" : "s", sLiveRadar > 0 ? HhMmZ(sLiveRadar).c_str() : "none yet", health.c_str());
            return buf;
        }
        if (now < sScenStart - 6 * 3600.0 || now > sScenEnd + 6 * 3600.0)
            std::snprintf(buf, sizeof buf, "Scenario %s: X-Plane is at %s on another day - set the date and time", sScenarioName.c_str(),
                          HhMmZ(now).c_str());
        else
            std::snprintf(buf, sizeof buf, "Scenario %s (historical) %s, %d warning%s", sScenarioName.c_str(), HhMmZ(now).c_str(),
                          active, active == 1 ? "" : "s");
        return buf;
    }
    if (!sHaveClock && sManual.empty()) return "Feed: waiting for Add storm / Test warning";
    const float age = sHaveClock ? float(WallNow() - sClockWall) : 0.0f;
    const double now = FeedNow();
    int active = 0;
    for (const FeedWarning& w : sWarn)
        if (w.Active(now)) ++active;
    char buf[200];
    std::snprintf(buf, sizeof buf, "Feed %s %s x%g, %d warning%s%s", sSimulated || !sHaveClock ? "(simulated)" : "",
                  HhMmZ(now).c_str(), FeedRate(), active, active == 1 ? "" : "s",
                  age > Tune("feed.stale_s", 60) ? " - STALE: sender stopped?" : "");
    return buf;
}

}  // namespace tx

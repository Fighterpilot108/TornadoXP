// tornadoxp_live - TornadoXP's live feed helper (replaces tools/livefeed.py; docs/PLAN_livefeed_cpp.md).
//
//   tornadoxp_live --lat 31.23 --lon -94.75 [--range-nm 250] [--out <dir>] [--radar-s 30] [--warn-s 60]
//                  [--outlook-s 1800] [--backfill-min 36] [--keep-h 2] [--parent-pid N] [--now ISO] [--once]
//
// Keeps <out> (the plugin's live/ folder) up to date, in the historical-scenario format, so the plugin's scenario
// code plays it on X-Plane's clock: radar/index.json + radar/<product>/*.png (NOAA MRMS, AWS Open Data),
// warnings/events.geojson + warnings/nwstext/ (IEM; NOT the NWS warning system), outlook.json (SPC Day 1
// tornado areas via IEM), status.json every 2 s, livefeed.log. Files are replaced whole (write + rename).
//   --parent-pid  stop by itself when that process (X-Plane) is gone
//   --now / --once  tests: pretend it is that time (UTC) / run one round and exit
// Test commands (compare with the Python reference, docs/PLAN_livefeed_cpp.md T1/T2):
//   tornadoxp_live --test-tags <scenario dir>           re-derive every warning's tags from its text, list differences
//   tornadoxp_live --test-outlook <start> <end> <out>   outlook.json for a window (like outlook.py --start --end)
#include "live.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace live;

namespace {

struct Args {
    double lat = 0, lon = 0, rangeNm = 250;
    bool haveLat = false, haveLon = false;
    std::string out;
    int radarS = 30, warnS = 60, outlookS = 1800, backfillMin = 36;
    double keepH = 2.0;
    long parentPid = 0;
    std::string now;
    bool once = false;
};

void WatchParent(long pid) {
    if (pid <= 0) return;
    std::thread([pid] {
#ifdef _WIN32
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
        if (!h) return;
        WaitForSingleObject(h, INFINITE);
#else
        while (kill(pid_t(pid), 0) == 0 || errno != ESRCH) SleepS(1.0);
#endif
        Log("X-Plane (process " + std::to_string(pid) + ") is gone: live feed stops");
        std::_Exit(0);
    }).detach();
}

bool ParseTimeArg(const std::string& s, double& t) {  // 2026-04-24T01:00:00Z or 2026-04-24T01:00Z
    if (ParseIso(s, t)) return true;
    int y, mo, d, h, mi;
    char z = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d%c", &y, &mo, &d, &h, &mi, &z) == 6 && z == 'Z') {
        t = UnixFromFields(y, mo, d, h, mi, 0);
        return true;
    }
    return false;
}

// T1: every warning product of a scenario: tags from its text vs the tags radarscen.py stored
int TestTags(const std::string& dir) {
    std::string text;
    JVal ev;
    if (!ReadFile((fs::u8path(dir) / "warnings" / "events.geojson").u8string(), text) || !tx::JParser(text).Parse(ev)) {
        std::printf("cannot read %s/warnings/events.geojson\n", dir.c_str());
        return 2;
    }
    int n = 0, bad = 0;
    for (const JVal& f : ev["features"].a) {
        const JVal& p = f["properties"];
        const std::string pid = p["product_id"].str();
        std::string t;
        if (!ReadFile((fs::u8path(dir) / "warnings" / "nwstext" / (pid + ".txt")).u8string(), t)) {
            std::printf("MISSING TEXT %s\n", pid.c_str());
            ++bad;
            continue;
        }
        const JVal tags = TagsFrom(SegmentFor(t, p["wfo"].str(), int(p["eventid"].num())));
        ++n;
        for (const char* k : {"tornadotag", "damagetag", "is_pds", "is_emergency", "motion"}) {
            const std::string mine = JDump(tags[k]), ref = JDump(p[k]);
            if (mine != ref) {
                std::printf("DIFF %s %s: python %s / c++ %s\n", pid.c_str(), k, ref.c_str(), mine.c_str());
                ++bad;
            }
        }
    }
    std::printf("%s: %d products, %d differences\n", dir.c_str(), n, bad);
    return bad ? 1 : 0;
}

int TestOutlook(const std::string& a, const std::string& b, const std::string& out) {
    double t0, t1;
    if (!ParseTimeArg(a, t0) || !ParseTimeArg(b, t1)) {
        std::printf("times: 2026-04-17T00:00Z\n");
        return 2;
    }
    JVal doc;
    std::string err;
    if (!OutlookFetch(t0, t1, doc, err) || !WriteAtomic(out, JDump(doc), err)) {
        std::printf("ERROR %s\n", err.c_str());
        return 1;
    }
    std::printf("%zu issuances -> %s\n", doc["issuances"].size(), out.c_str());
    return 0;
}

void WriteStatus(const std::string& out, const Args& a, const Box& box, const RadarState& rs, const WarnState& ws,
                 const std::string& err) {
    JVal s = JObj();
    JSet(s, "wall", JNum(WallUnix()));
    JSet(s, "now", JStr(Iso(NowUnix())));
    JVal c = JArr();
    c.a.push_back(JNum(a.lat));
    c.a.push_back(JNum(a.lon));
    JSet(s, "center", c);
    JVal b = JArr();
    for (double v : {box.latS, box.latN, box.lonW, box.lonE}) b.a.push_back(JNum(v));
    JSet(s, "box", b);
    JSet(s, "radar_last", rs.lastScan > 0 ? JStr(Iso(rs.lastScan)) : JNull());
    JSet(s, "radar_scans", JNum(RadarScans(rs)));
    JSet(s, "tor_active", JNum(ws.active));
    JSet(s, "error", JStr(err));
    std::string werr;
    if (!WriteAtomic((fs::u8path(out) / "status.json").u8string(), JDump(s), werr)) Log("ERROR status: " + werr);
}

// leftovers of a helper that was stopped mid-write
void RemoveTmp(const fs::path& dir) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && it->path().extension() == ".tmp") fs::remove(it->path(), ec);
}

int Run(const Args& a) {
    std::error_code ec;
    fs::create_directories(fs::u8path(a.out), ec);
    LogInit((fs::u8path(a.out) / "livefeed.log").u8string());
    WatchParent(a.parentPid);
    if (!a.now.empty()) {
        double t;
        if (!ParseTimeArg(a.now, t)) { Log("bad --now " + a.now); return 2; }
        gClockOffset = t - WallUnix();
        if (a.once) gClockFixed = t;
        Log("test clock: now = " + Iso(NowUnix()));
    }
    const double r = a.rangeNm / 60.0, rl = r / std::cos(a.lat * 3.14159265358979323846 / 180.0);
    Box box{RoundFmt(a.lat - r, "%.2f"), RoundFmt(a.lat + r, "%.2f"), RoundFmt(a.lon - rl, "%.2f"), RoundFmt(a.lon + rl, "%.2f")};

    RemoveTmp(fs::u8path(a.out));
    RadarState rs;
    rs.backfillMin = a.backfillMin;
    rs.keepH = a.keepH;
    RadarResume(a.out, box, rs);
    WarnState ws;
    const fs::path tdir = fs::u8path(a.out) / "warnings" / "nwstext";
    fs::create_directories(tdir, ec);
    for (fs::directory_iterator it(tdir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".txt") continue;
        std::string t;
        if (!ReadFile(it->path().u8string(), t)) continue;
        t.erase(std::remove(t.begin(), t.end(), '\r'), t.end());  // as Python's text mode read it
        ws.texts.emplace_back(it->path().stem().u8string(), t);
    }

    char b[256];
    std::snprintf(b, sizeof b, "TornadoXP live feed: radar every %ds, warnings every %ds, box %d nm around %.3f, %.3f -> %s",
                  a.radarS, a.warnS, int(a.rangeNm), a.lat, a.lon, a.out.c_str());
    Log(b);
    double nextR = 0, nextW = 0, nextO = 0;
    for (;;) {
        const double t = WallUnix();
        std::vector<std::string> errs;
        auto part = [&](const char* name, auto fn) {
            std::string err;
            bool ok = false;
            try {
                ok = fn(err);
            } catch (const std::exception& e) {
                err = std::string("crashed: ") + e.what();
            } catch (...) {
                err = "crashed";
            }
            if (!ok) errs.push_back(std::string(name) + ": " + (err.empty() ? "failed" : err));
            return ok;
        };
        if (t >= nextR) part("national radar", [&](std::string& e) { return NationalStep(a.out, e); });
        if (t >= nextW) {
            nextW = t + a.warnS;
            part("warnings", [&](std::string& e) { return WarningsStep(a.out, box, ws, e); });
        }
        if (t >= nextO) {
            nextO = t + a.outlookS;
            if (!part("outlook", [&](std::string& e) { return OutlookStep(a.out, e); })) nextO = t + 300;  // retry in 5 min
        }
        if (t >= nextR) {
            nextR = t + a.radarS;
            part("radar", [&](std::string& e) { return RadarStep(a.out, box, rs, e); });
        }
        std::string all;
        for (const std::string& e : errs) {
            Log("ERROR " + e);
            all += (all.empty() ? "" : "; ") + e;
        }
        WriteStatus(a.out, a, box, rs, ws, all);
        if (a.once) return errs.empty() ? 0 : 1;
        SleepS(2.0);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--test-tags") == 0) {
        int rc = 0;
        for (int i = 2; i < argc; ++i) rc |= TestTags(argv[i]);
        return rc;
    }
    if (argc == 5 && std::strcmp(argv[1], "--test-outlook") == 0) return TestOutlook(argv[2], argv[3], argv[4]);

    Args a;
    // default out: <plugin>/live next to this program's tools folder
    a.out = (fs::absolute(fs::u8path(argv[0])).parent_path().parent_path() / "live").u8string();
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        auto need = [&]() -> const char* {
            if (!v) { std::fprintf(stderr, "%s needs a value\n", k.c_str()); std::exit(2); }
            ++i;
            return v;
        };
        if (k == "--lat") { a.lat = std::atof(need()); a.haveLat = true; }
        else if (k == "--lon") { a.lon = std::atof(need()); a.haveLon = true; }
        else if (k == "--range-nm") a.rangeNm = std::atof(need());
        else if (k == "--out") a.out = fs::absolute(fs::u8path(need())).u8string();
        else if (k == "--radar-s") a.radarS = std::atoi(need());
        else if (k == "--warn-s") a.warnS = std::atoi(need());
        else if (k == "--outlook-s") a.outlookS = std::atoi(need());
        else if (k == "--backfill-min") a.backfillMin = std::atoi(need());
        else if (k == "--keep-h") a.keepH = std::atof(need());
        else if (k == "--parent-pid") a.parentPid = std::atol(need());
        else if (k == "--now") a.now = need();
        else if (k == "--once") a.once = true;
        else { std::fprintf(stderr, "unknown option %s (see the top of tools/live/live_main.cpp)\n", k.c_str()); return 2; }
    }
    if (!a.haveLat || !a.haveLon) {
        std::fprintf(stderr, "usage: tornadoxp_live --lat <deg> --lon <deg> [--out <dir>] ...\n");
        return 2;
    }
    try {
        return Run(a);
    } catch (const std::exception& e) {
        Log(std::string("FATAL ") + e.what());
        return 1;
    }
}

// tornadoxp_live - TornadoXP's live feed helper (replaces tools/livefeed.py; docs/PLAN_livefeed_cpp.md).
//
//   tornadoxp_live --lat 31.23 --lon -94.75 [--range-nm 250] [--out <dir>] [--radar-s 30] [--warn-s 120]
//                  [--outlook-s 1800] [--backfill-min 36] [--keep-h 2] [--parent-pid N] [--now ISO] [--once]
//                  [--backup-warnings]  (test: warnings from the backup source only)
//                  [--test-iem-down <file>]  (test: while <file> exists, IEM requests fail without being sent)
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
//   tornadoxp_live --test-alias <events.geojson> <now> <out>  back from the backup: IEM's copies keep the backup number
#include <chrono>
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
    int radarS = 30, warnS = 120, outlookS = 1800, backfillMin = 36;
    double keepH = 2.0;
    long parentPid = 0;
    std::string now;
    bool once = false;
    bool backupOnly = false;  // --backup-warnings: use the backup warnings source only (testing)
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

// --test-alias: the warnings of <events.geojson> become backup-source events, then one IEM round at <now> must
// match IEM's copies to them (alias_eventid in <out>/warnings/events.geojson)
int TestAlias(const std::string& events, const std::string& nowIso, const std::string& out) {
    double t;
    std::string text, err;
    JVal ev;
    if (!ParseTimeArg(nowIso, t) || !ReadFile(events, text) || !tx::JParser(text).Parse(ev)) {
        std::printf("usage: --test-alias <events.geojson> <now ISO> <out dir>\n");
        return 2;
    }
    gClockOffset = t - WallUnix();
    gClockFixed = t;
    std::error_code ec;
    fs::create_directories(fs::u8path(out) / "warnings" / "nwstext", ec);
    LogInit((fs::u8path(out) / "livefeed.log").u8string());
    WarnState ws;
    ws.backupMode = true;  // this IEM round is the first after the backup
    double la = 0, lo = 0;
    for (const JVal& f : ev["features"].a) {
        const JVal& p = f["properties"];
        const JVal& ring = f["geometry"]["coordinates"][size_t(0)][size_t(0)];
        BackupEvent e;
        e.wfo = p["wfo"].str();
        e.eventid = kBackupBase + (++ws.backup.counter);
        for (size_t k = 0; k + 1 < ring.size(); ++k) e.ring.push_back({ring[k][size_t(1)].num(), ring[k][size_t(0)].num()});
        if (e.ring.empty()) continue;
        for (const BackupPt& q : e.ring) e.lat += q.lat / double(e.ring.size()), e.lon += q.lon / double(e.ring.size());
        ParseIso(p["expire"].str(), e.end);
        e.products.push_back(f);
        la = e.lat, lo = e.lon;
        std::printf("backup event %d: %s #%d at %.2f, %.2f\n", e.eventid, e.wfo.c_str(), int(p["eventid"].num()), e.lat, e.lon);
        ws.backup.events.push_back(e);
    }
    const double r = 250 / 60.0, rl = r / std::cos(la * 3.14159265358979323846 / 180.0);
    const Box box{la - r, la + r, lo - rl, lo + rl};
    if (!WarningsStep(out, box, ws, err)) {
        std::printf("ERROR %s\n", err.c_str());
        return 1;
    }
    std::string res;
    JVal outEv;
    ReadFile((fs::u8path(out) / "warnings" / "events.geojson").u8string(), res);
    tx::JParser(res).Parse(outEv);
    int n = 0, aliased = 0;
    for (const JVal& f : outEv["features"].a) {
        const JVal& p = f["properties"];
        ++n;
        if (!p["alias_eventid"].isNull()) ++aliased;
        std::printf("IEM %s #%d %s -> alias %s\n", p["wfo"].str().c_str(), int(p["eventid"].num()), p["status"].str().c_str(),
                    p["alias_eventid"].isNull() ? "none" : std::to_string(int(p["alias_eventid"].num())).c_str());
    }
    std::printf("%d products, %d with the backup number\n", n, aliased);
    return aliased > 0 ? 0 : 1;
}

void WriteStatus(const std::string& out, const Args& a, const Box& box, const RadarState& rs, const WarnState& ws,
                 const std::string& err, const std::string& warnErr, double warnOkWall, bool warnBackup) {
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
    // the warnings source: its last error stays here until a download works again (the Radar Station shows it)
    JSet(s, "warnings_error", JStr(warnErr));
    JSet(s, "warnings_ok_wall", JNum(warnOkWall));
    JSet(s, "warnings_source", JStr(warnBackup ? "backup" : "iem"));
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
    // the warning texts are a cache kept across sessions and areas (never downloaded twice); texts older than
    // 2 days are dropped here
    const auto tooOld = fs::file_time_type::clock::now() - std::chrono::hours(48);
    for (fs::directory_iterator it(tdir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".txt") continue;
        std::error_code e2;
        if (fs::last_write_time(it->path(), e2) < tooOld && !e2) {
            fs::remove(it->path(), e2);
            continue;
        }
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
    std::string warnErr;
    double warnOkWall = 0, nextIem = 0;
    bool warnBackup = false;
    int iemFails = 0, outlookFails = 0;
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
            // IEM first. When it fails we back off (next try after 2, then 5, then every 10 minutes, one attempt
            // each, no quick retry) so a struggling IEM is not hammered; from the 2nd failure in a row the backup
            // source (Esri) gives the warnings until IEM answers again.
            bool ok = false;
            const bool tryIem = !a.backupOnly && t >= nextIem;
            if (tryIem) {
                ws.iemTries = iemFails ? 1 : 2;
                ok = part("warnings", [&](std::string& e) { return WarningsStep(a.out, box, ws, e); });
                if (ok) {
                    if (warnBackup || iemFails) Log("warnings: IEM answers again - back to the main source");
                    warnBackup = false;
                    iemFails = 0;
                    nextIem = 0;  // ws.backup is kept: IEM's copies are linked to it over several rounds
                } else {
                    warnErr = errs.back();
                    errs.pop_back();  // logged here with the back-off (not again as "ERROR", e.g. when the backup works)
                    static const double kBack[] = {120, 300, 600};
                    const double wait = kBack[std::min(++iemFails, 3) - 1];
                    nextIem = t + wait;
                    char lb[128];
                    std::snprintf(lb, sizeof lb, "warnings: IEM failed (%d in a row) - next try in %.0f min: ", iemFails, wait / 60);
                    Log(lb + warnErr);
                    if (!warnBackup && iemFails >= 2) {
                        warnBackup = true;
                        Log("warnings: using the backup source (Esri) until IEM answers");
                    }
                }
            }
            if (!ok && (warnBackup || a.backupOnly)) {
                warnBackup = true;
                if (part("warnings (backup)", [&](std::string& e) { return BackupWarningsStep(a.out, box, ws, e); })) ok = true;
                else warnErr = errs.back();  // the backup failed too
            }
            if (ok) {
                warnErr.clear();
                warnOkWall = WallUnix();
            }
        }
        if (t >= nextO) {
            nextO = t + a.outlookS;
            if (part("outlook", [&](std::string& e) { return OutlookStep(a.out, e); })) {
                outlookFails = 0;
            } else {  // back off: 5, 10, then every 30 minutes
                static const double kBackO[] = {300, 600, 1800};
                nextO = t + kBackO[std::min(++outlookFails, 3) - 1];
            }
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
        WriteStatus(a.out, a, box, rs, ws, all, warnErr, warnOkWall, warnBackup);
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
    if (argc == 5 && std::strcmp(argv[1], "--test-alias") == 0) return TestAlias(argv[2], argv[3], argv[4]);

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
        else if (k == "--backup-warnings") a.backupOnly = true;
        else if (k == "--test-iem-down") gTestIemDownFile = fs::absolute(fs::u8path(need())).string();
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

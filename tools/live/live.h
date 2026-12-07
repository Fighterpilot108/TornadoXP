// TornadoXP live feed helper (tornadoxp_live) - shared pieces. See docs/PLAN_livefeed_cpp.md.
//
// A separate program, started hidden by the plugin for "Go live". It keeps <plugin>/live/ up to date with
// NOAA MRMS radar (AWS Open Data), tornado warnings + product texts and the SPC Day 1 tornado outlook (both from
// IEM, Iowa State - never the NWS warning system). It writes the same files the old tools/livefeed.py wrote;
// the plugin only reads them. No X-Plane SDK in here.
#pragma once
#include "json.h"

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace live {

using tx::JVal;

// ---------- clock (UTC, unix seconds). --now shifts it for tests: real time + offset.
extern double gClockOffset;
extern double gClockFixed;              // > 0: --now with --once, the clock stands still
// test only (--test-iem-down <file>): while that file exists every IEM request fails at once, no network
extern std::string gTestIemDownFile;
double NowUnix();                       // the feed's "now"
double WallUnix();                      // real wall clock (status.json "wall")
std::string Iso(double t);              // 2026-04-24T01:00:00Z
std::string Stamp(double t);            // 20260424-010000
std::string DayStr(double t);           // 20260424
bool ParseIso(const std::string& s, double& t);         // YYYY-MM-DDTHH:MM:SSZ
bool ParseStamp(const std::string& s, double& t);       // YYYYMMDD-HHMMSS
double UnixFromFields(int y, int mo, int d, int h, int mi, int s);
double DayStart(double t);              // 00:00 UTC of t's day

// ---------- log: console + <out>/livefeed.log (time stamp in local time, like the Python)
void LogInit(const std::string& path);
void Log(const std::string& msg);

// ---------- files
bool ReadFile(const std::string& path, std::string& out);
bool WriteFileRaw(const std::string& path, const std::string& data);
// write <path>.tmp, then rename over path; while the plugin has the file open, keep trying for ~2 s
bool WriteAtomic(const std::string& path, const std::string& data, std::string& err);
// <out>/progress.json for the Radar Station's loading bar: {"stage": "radar", "done": 34, "total": 90, "wall": t}
// while a long step (the Go Live catch-up) runs; stage "" when done. At most ~3 writes a second.
void Progress(const std::string& out, const std::string& stage, int done, int total);

// ---------- http (WinHTTP on Windows, libcurl loaded at run time on Linux)
struct HttpOpts {
    std::string userAgent;
    int timeoutS = 120;
    int tries = 4;
    float retryBaseS = 3;  // wait retryBaseS * (k + 1) before retry k + 1
    float pauseAfterS = 0; // politeness: sleep after a successful request
};
bool HttpGet(const std::string& url, const HttpOpts& o, std::string& body, std::string& err);
void SleepS(double s);

// ---------- url
std::string QuotePlus(const std::string& s);  // Python urllib.parse.quote_plus
std::string UrlEncode(const std::vector<std::pair<std::string, std::string>>& q);

// ---------- json output (the reader is tx::JParser from src/json.h)
JVal JStr(const std::string& s);
JVal JNum(double d);
JVal JBool(bool b);
JVal JNull();
JVal JArr();
JVal JObj();
void JSet(JVal& obj, const std::string& key, JVal v);  // append (keys are not checked for duplicates)
std::string JDump(const JVal& v);
double RoundFmt(double v, const char* fmt);  // value as printf(fmt) would show it, read back (Python round)

// ---------- the three parts; each returns false with err set (the feed keeps running)
struct Box { double latS = 0, latN = 0, lonW = 0, lonE = 0; };

// backup warnings (live_warn_backup.cpp): our own event numbers, the products made so far
struct BackupPt { double lat, lon; };
constexpr int kBackupBase = 90000;  // backup event numbers are kBackupBase + n (the plugin shows "(backup)")
struct BackupEvent {
    std::string wfo, uid;         // office; the layer's id of the newest product
    int eventid = 0;              // kBackupBase + n, or the number (key) of the IEM warning it continues
    bool continues = false;       // continues an IEM warning: its first product is CON, not NEW
    double issue = 0, end = 0, lat = 0, lon = 0;
    std::vector<BackupPt> ring;
    bool inBox = false, closed = false;
    double closedAt = 0;          // when it was closed (left the list, or IEM never listed it)
    int missing = 0;              // rounds in a row not listed
    std::vector<JVal> products;   // events.geojson features
};
// Kept for the whole session (not cleared when IEM answers again): IEM's copies are linked to the backup events
// over several rounds, and the numbers kBackupBase + n are never given out twice.
struct BackupState {
    std::vector<BackupEvent> events;
    std::map<std::string, int> byUid;  // product id -> event index
    int counter = 0;
};

struct WarnState {
    std::vector<std::pair<std::string, std::string>> texts;  // product id -> text (cache, also on disk)
    BackupState backup;
    std::map<std::string, JVal> known;  // IEM products seen (product id -> feature), kept until an hour after they end
    int iemTries = 2;                   // 1 while IEM is failing (back-off, no quick retry)
    // IEM event (office + number, "GSP16") -> the backup event number it continues: when IEM answers again, its copy
    // of a warning the backup source had keeps the backup's number as "alias_eventid" (the plugin's key), so it is
    // not a second, new warning. Kept for the session.
    std::map<std::string, int> alias;
    bool backupMode = false;  // the last events.geojson came from the backup source
    double iemBack = 0;       // when IEM answered again after the backup (unlinked backup warnings close later)
    std::string lastJson;                                    // last events.geojson written
    int active = 0;                                          // tor_active for status.json
};
bool WarningsStep(const std::string& out, const Box& box, WarnState& st, std::string& err);
// the same files from the backup source (Esri), while IEM cannot be reached
bool BackupWarningsStep(const std::string& out, const Box& box, WarnState& st, std::string& err);
// IEM is back: link IEM's events (newest product each, key office + number "GSP16") to the backup events they
// continue (st.alias; one to one, nearest first, same office and place, overlapping times). Then the backup events
// IEM does not list (yet) are carried on in events.geojson (products added to `carried`); after a grace period
// still unlisted ones get a closing CAN product. now: the feed's time.
void BackupLink(WarnState& st, const std::map<std::string, const JVal*>& newest, double now,
                std::vector<const JVal*>& carried);
void WriteFarWarnings(const std::string& out, const std::vector<const JVal*>& far, double now);
// text tags, as radarscen.py segment_for + tags_from (exposed for the T1 test)
std::string SegmentFor(const std::string& text, const std::string& wfo, int eventid);
JVal TagsFrom(const std::string& seg);

bool OutlookStep(const std::string& out, std::string& err);
bool OutlookFetch(double start, double end, JVal& doc, std::string& err);  // also for the T2 test

struct RadarFrame { std::string t, file; double max = 0; };
struct RadarProd {
    std::string shortName, mrms;
    bool haveGrid = false;
    int nx = 0, ny = 0;
    double latN = 0, lonW = 0, dLat = 0, dLon = 0;
    double scale = 0, offset = 0;
    std::string unit;
    std::vector<RadarFrame> frames;
    std::string lastKey;
};
struct RadarState {
    std::vector<RadarProd> prod;
    double lastScan = 0;  // newest reflectivity scan (0 = none yet)
    bool dirty = false;   // index.json needs writing
    int backfillMin = 36;
    double keepH = 2.0;
};
void RadarResume(const std::string& out, const Box& box, RadarState& st);
bool RadarStep(const std::string& out, const Box& box, RadarState& st, std::string& err);
bool NationalStep(const std::string& out, std::string& err);  // the nationwide display frame (newest scan), first
int RadarScans(const RadarState& st);  // reflectivity frames kept

}  // namespace live

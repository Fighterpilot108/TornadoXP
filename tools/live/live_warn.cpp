// TornadoXP live feed helper - tornado warnings from IEM (Iowa State; NOT the NWS warning system).
// The last hour of tornado warning products with every update (sbw_interval; products seen earlier are kept until
// an hour after they end, so a long warning never drops out of the window), each new product's text once
// (at most 1 request per second), tags from the text -> warnings/events.geojson + warnings/nwstext/<id>.txt.
// Same as livefeed.py Live.warnings() with radarscen.py segment_for / tags_from / centroid.
#include "live.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace live {

static const char* kIem = "https://mesonet.agron.iastate.edu";
static const char* kUa = "TornadoXP-livefeed (flight-sim weather add-on)";

// ------------------------------------------------------------------ text tags
// The part of a (possibly multi-warning) product that belongs to this event: the '$$' segment with
// /O.<3 letters>.K<wfo>.TO.W.<eventid 4 digits>.
std::string SegmentFor(const std::string& text, const std::string& wfo, int eventid) {
    char tail[64];
    std::snprintf(tail, sizeof tail, ".K%s.TO.W.%04d.", wfo.c_str(), eventid);
    size_t start = 0;
    for (;;) {
        const size_t end = text.find("$$", start);
        const std::string seg = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        for (size_t p = seg.find("/O."); p != std::string::npos; p = seg.find("/O.", p + 1)) {
            if (p + 6 > seg.size()) break;
            if (std::isupper((unsigned char)seg[p + 3]) && std::isupper((unsigned char)seg[p + 4]) &&
                std::isupper((unsigned char)seg[p + 5]) && seg.compare(p + 6, std::strlen(tail), tail) == 0)
                return seg;
        }
        if (end == std::string::npos) break;
        start = end + 2;
    }
    return text;
}

namespace {
bool Digits(const std::string& s, size_t& p, size_t minN, size_t maxN, int& val) {
    size_t n = 0;
    val = 0;
    while (n < maxN && p + n < s.size() && std::isdigit((unsigned char)s[p + n])) val = val * 10 + (s[p + n++] - '0');
    if (n < minN) return false;
    p += n;
    return true;
}
bool Lit(const std::string& s, size_t& p, const char* w) {
    const size_t n = std::strlen(w);
    if (s.compare(p, n, w) != 0) return false;
    p += n;
    return true;
}
// TIME...MOT...LOC (\d{4})Z (\d{3})DEG (\d+)KT((?: \d{4,5} \d{4,5})+) at p (just after "TIME...MOT...LOC ")
bool Motion(const std::string& s, size_t p, JVal& out) {
    int hhmm, dir, kt;
    const size_t t0 = p;
    if (!Digits(s, p, 4, 4, hhmm) || !Lit(s, p, "Z ")) return false;
    const std::string time = s.substr(t0, 4);
    if (!Digits(s, p, 3, 3, dir) || !Lit(s, p, "DEG ")) return false;
    if (!Digits(s, p, 1, 18, kt) || !Lit(s, p, "KT")) return false;
    JVal pts = JArr();
    for (;;) {
        size_t q = p;
        int a, b;
        if (!Lit(s, q, " ") || !Digits(s, q, 4, 5, a) || !Lit(s, q, " ") || !Digits(s, q, 4, 5, b)) break;
        JVal pt = JArr();
        pt.a.push_back(JNum(a / 100.0));
        pt.a.push_back(JNum(-b / 100.0));
        pts.a.push_back(pt);
        p = q;
    }
    if (pts.a.empty()) return false;
    out = JObj();
    JSet(out, "time", JStr(time));
    JSet(out, "dir_from", JNum(dir));
    JSet(out, "kt", JNum(kt));
    JSet(out, "points", pts);
    return true;
}
}  // namespace

JVal TagsFrom(const std::string& seg) {
    // ' '.join(seg.upper().split())
    std::string s;
    bool space = false;
    for (unsigned char c : seg) {
        if (std::isspace(c)) { space = !s.empty(); continue; }
        if (space) s += ' ';
        space = false;
        s += char(std::toupper(c));
    }
    JVal t = JObj();
    JSet(t, "tornadotag", JStr(s.find("TORNADO...OBSERVED") != std::string::npos ? "OBSERVED" : "RADAR INDICATED"));
    JVal dmg = JNull();
    const std::string dt = "TORNADO DAMAGE THREAT...";
    for (size_t p = s.find(dt); p != std::string::npos; p = s.find(dt, p + 1)) {
        const size_t q = p + dt.size();
        if (s.compare(q, 12, "CONSIDERABLE") == 0) { dmg = JStr("CONSIDERABLE"); break; }
        if (s.compare(q, 12, "CATASTROPHIC") == 0) { dmg = JStr("CATASTROPHIC"); break; }
    }
    JSet(t, "damagetag", dmg);
    JSet(t, "is_pds", JBool(s.find("PARTICULARLY DANGEROUS SITUATION") != std::string::npos));
    JSet(t, "is_emergency", JBool(s.find("TORNADO EMERGENCY") != std::string::npos));
    JVal motion = JNull();
    const std::string ml = "TIME...MOT...LOC ";
    for (size_t p = s.find(ml); p != std::string::npos; p = s.find(ml, p + 1))
        if (Motion(s, p + ml.size(), motion)) break;
    JSet(t, "motion", motion);
    return t;
}

// ------------------------------------------------------------------ the step
namespace {
// mean of the first ring's points (closing point left out) of every polygon: (lat, lon)
bool Centroid(const JVal& geom, double& la, double& lo) {
    double sLat = 0, sLon = 0;
    size_t n = 0;
    const JVal& polys = geom["coordinates"];
    for (size_t i = 0; i < polys.size(); ++i) {
        const JVal& ring = polys[i][size_t(0)];
        for (size_t k = 0; k + 1 < ring.size(); ++k) {
            sLon += ring[k][size_t(0)].num();
            sLat += ring[k][size_t(1)].num();
            ++n;
        }
    }
    if (!n) return false;
    la = sLat / double(n);
    lo = sLon / double(n);
    return true;
}
const std::string* TextOf(const WarnState& st, const std::string& pid) {
    for (const auto& kv : st.texts)
        if (kv.first == pid) return &kv.second;
    return nullptr;
}
std::string Join6(const JVal& loc) {  // first 6 words of the locations text
    std::string o, w;
    int n = 0;
    const std::string s = loc.str() + " ";
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!w.empty() && n < 6) { o += (n ? " " : "") + w; ++n; }
            w.clear();
        } else {
            w += c;
        }
    }
    return o;
}
}  // namespace

// Tornado warnings in force now OUTSIDE the live box -> warnings/national.json, for display only (dashed outlines
// on the Radar Station's scope; never in events.geojson, so no storms, radio or sirens):
// {"t": now, "warnings": [{"key": "TSA72", "end": iso, "poly": [[lat, lon], ...]}, ...]}
void WriteFarWarnings(const std::string& out, const std::vector<const JVal*>& far, double now) {
    std::map<std::string, const JVal*> cur;  // event -> its newest product in force
    for (const JVal* f : far) {
        const JVal& p = (*f)["properties"];
        const std::string key = p["wfo"].str() + std::to_string(int(p["eventid"].num()));
        const JVal*& c = cur[key];
        if (!c || (*c)["properties"]["utc_polygon_begin"].str() < p["utc_polygon_begin"].str()) c = f;
    }
    JVal arr = JArr();
    for (const auto& kv : cur) {
        const JVal& p = (*kv.second)["properties"];
        double b, e;
        if (!ParseIso(p["utc_polygon_begin"].str(), b) || !ParseIso(p["utc_polygon_end"].str(), e)) continue;
        const std::string st = p["status"].str();
        if (st == "CAN" || st == "EXP" || now < b - 60 || now >= e) continue;  // not in force now
        const JVal& g = (*kv.second)["geometry"];  // MultiPolygon (made so above): first ring of the first polygon
        const JVal& ring = g["coordinates"][size_t(0)][size_t(0)];
        JVal poly = JArr();
        for (size_t k = 0; k + 1 < ring.size(); ++k) {
            JVal q = JArr();
            q.a.push_back(JNum(ring[k][size_t(1)].num()));
            q.a.push_back(JNum(ring[k][size_t(0)].num()));
            poly.a.push_back(q);
        }
        if (poly.a.size() < 3) continue;
        JVal w = JObj();
        JSet(w, "key", JStr(kv.first));
        JSet(w, "end", JStr(Iso(e)));
        JSet(w, "poly", poly);
        arr.a.push_back(w);
    }
    JVal doc = JObj();
    JSet(doc, "t", JStr(Iso(now)));
    JSet(doc, "warnings", arr);
    static std::string last;
    const std::string s = JDump(doc);
    if (s == last) return;
    std::string err;
    std::error_code ec;
    fs::create_directories(fs::u8path(out) / "warnings", ec);
    if (WriteAtomic((fs::u8path(out) / "warnings" / "national.json").u8string(), s, err)) last = s;
    else Log("warnings/national.json: " + err);
}

bool WarningsStep(const std::string& out, const Box& box, WarnState& st, std::string& err) {
    const double end = NowUnix(), begin = end - 3600.0;
    const std::string url = std::string(kIem) + "/api/1/vtec/sbw_interval.geojson?" +
                            UrlEncode({{"begints", Iso(begin)}, {"endts", Iso(end + 300)}, {"only_new", "false"}});
    HttpOpts ho;
    ho.userAgent = kUa;
    ho.tries = st.iemTries;
    std::string body;
    if (!HttpGet(url, ho, body, err)) return false;
    JVal j;
    if (!tx::JParser(body).Parse(j)) {
        err = "IEM warnings: not valid JSON";
        return false;
    }
    std::vector<const JVal*> rows, far;  // far: outside the box - the Radar Station draws them, nothing else uses them
    JVal& feats = const_cast<JVal&>(j["features"]);
    for (JVal& f : feats.a) {
        const JVal& p = f["properties"];
        JVal& g = const_cast<JVal&>(f["geometry"]);
        if (p["phenomena"].str() != "TO" || p["significance"].str() != "W" || g.isNull()) continue;
        if (g["type"].str() == "Polygon") {  // always MultiPolygon
            JVal mp = JObj();
            JSet(mp, "type", JStr("MultiPolygon"));
            JVal coords = JArr();
            coords.a.push_back(g["coordinates"]);
            JSet(mp, "coordinates", coords);
            g = mp;
        }
        st.known[p["product_id"].str()] = f;
    }
    // everything seen, minus products that ended more than an hour ago
    for (auto it = st.known.begin(); it != st.known.end();) {
        double pe;
        if (ParseIso(it->second["properties"]["utc_polygon_end"].str(), pe) && pe < begin) it = st.known.erase(it);
        else ++it;
    }
    for (auto& kv : st.known) {
        const JVal& f = kv.second;
        const JVal& g = f["geometry"];
        double la, lo;
        if (!Centroid(g, la, lo)) continue;
        if (box.latS <= la && la <= box.latN && box.lonW <= lo && lo <= box.lonE) rows.push_back(&f);
        else far.push_back(&f);
    }
    WriteFarWarnings(out, far, end);
    std::stable_sort(rows.begin(), rows.end(), [](const JVal* a, const JVal* b) {
        const JVal &pa = (*a)["properties"], &pb = (*b)["properties"];
        const std::string ka = pa["utc_polygon_begin"].str(), kb = pb["utc_polygon_begin"].str();
        if (ka != kb) return ka < kb;
        return pa["product_id"].str() < pb["product_id"].str();
    });

    // back from the backup source: IEM's copy of a warning the backup had = the same warning (office + overlapping
    // area, matched once per event, on its newest polygon) -> it keeps the backup number for the plugin
    if (!st.backup.events.empty()) {
        std::map<std::string, const JVal*> newest;
        for (const JVal* fp : rows) {
            const JVal& p = (*fp)["properties"];
            newest[p["wfo"].str() + std::to_string(int(p["eventid"].num()))] = fp;  // rows are oldest first
        }
        for (const auto& kv : newest) {
            if (st.alias.count(kv.first)) continue;
            const JVal& p = (*kv.second)["properties"];
            const JVal& ring = (*kv.second)["geometry"]["coordinates"][size_t(0)][size_t(0)];
            std::vector<BackupPt> r;
            for (size_t k = 0; k + 1 < ring.size(); ++k) r.push_back({ring[k][size_t(1)].num(), ring[k][size_t(0)].num()});
            double iss = 0;
            ParseIso(p["utc_issue"].str(), iss);
            if (const int id = BackupMatch(st.backup, p["wfo"].str(), r, iss)) {
                st.alias[kv.first] = id;
                char b[128];
                std::snprintf(b, sizeof b, "TOR %s #%d is the warning the backup source had as %d (same warning, not new)",
                              p["wfo"].str().c_str(), int(p["eventid"].num()), id);
                Log(b);
            }
        }
    }

    const std::string tdir = (fs::u8path(out) / "warnings" / "nwstext").u8string();
    HttpOpts to;
    to.userAgent = kUa;
    to.tries = 1;
    to.pauseAfterS = 1.0;  // polite: at most one text per second
    JVal outFeats = JArr();
    int textTotal = 0, textDone = 0;  // warning texts still to fetch (one a second): the loading bar
    for (const JVal* fp : rows)
        if (!TextOf(st, (*fp)["properties"]["product_id"].str())) ++textTotal;
    const bool show = textTotal > 2;
    for (const JVal* fp : rows) {
        const JVal& f = *fp;
        const JVal& p = f["properties"];
        const std::string pid = p["product_id"].str();
        const std::string wfo = p["wfo"].str();
        const int eventid = int(p["eventid"].num());
        if (!TextOf(st, pid)) {
            if (show) Progress(out, "warnings", ++textDone, textTotal);
            std::string text, terr;
            if (!HttpGet(kIem + std::string("/api/1/nwstext/") + pid, to, text, terr)) {  // not in IEM yet: next round
                Log("text " + pid + " not available yet (" + terr + ")");
                continue;
            }
            st.texts.emplace_back(pid, text);
            std::string disk = text;
#ifdef _WIN32
            // Python wrote these in text mode: CR LF on Windows. The plugin's readers (radio, storm motion) have
            // always seen that, so keep it.
            disk.clear();
            for (size_t i = 0; i < text.size(); ++i) {
                if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) disk += '\r';
                disk += text[i];
            }
#endif
            WriteFileRaw((fs::u8path(tdir) / (pid + ".txt")).u8string(), disk);
            char b[96];
            std::snprintf(b, sizeof b, "TOR %s #%d %s %s ", wfo.c_str(), eventid, p["status"].str().c_str(), pid.c_str());
            Log(b + Join6(p["locations"]));
        }
        const JVal t = TagsFrom(SegmentFor(*TextOf(st, pid), wfo, eventid));
        JVal props = JObj();
        JSet(props, "wfo", JStr(wfo));
        JSet(props, "eventid", p["eventid"]);
        {
            auto al = st.alias.find(wfo + std::to_string(eventid));
            if (al != st.alias.end()) JSet(props, "alias_eventid", JNum(al->second));
        }
        JSet(props, "phenomena", JStr("TO"));
        JSet(props, "significance", JStr("W"));
        JSet(props, "status", p["status"]);
        JSet(props, "product_id", JStr(pid));
        JSet(props, "issue", p["utc_issue"]);
        JSet(props, "expire", p["utc_expire"]);
        JSet(props, "polygon_begin", p["utc_polygon_begin"]);
        JSet(props, "polygon_end", p["utc_polygon_end"]);
        JSet(props, "locations", p["locations"]);
        for (const char* k : {"tornadotag", "damagetag", "is_pds", "is_emergency", "motion"}) JSet(props, k, t[k]);
        JSet(props, "live", JBool(true));
        JVal feat = JObj();
        JSet(feat, "type", JStr("Feature"));
        JSet(feat, "geometry", f["geometry"]);
        JSet(feat, "properties", props);
        outFeats.a.push_back(feat);
    }
    if (show) Progress(out, "", textTotal, textTotal);
    JVal gj = JObj();
    JSet(gj, "type", JStr("FeatureCollection"));
    JSet(gj, "live", JBool(true));
    JSet(gj, "source", JStr("IEM (Iowa State), live tornado warnings; not the NWS warning system"));
    JSet(gj, "features", outFeats);
    const std::string s = JDump(gj);
    if (s != st.lastJson) {
        if (!WriteAtomic((fs::u8path(out) / "warnings" / "events.geojson").u8string(), s, err)) return false;
        st.lastJson = s;
    }
    // active: not cancelled / expired and its polygon still valid now (one per office + event)
    std::vector<std::string> active;
    const std::string nowIso = Iso(end);
    for (const JVal& f : outFeats.a) {
        const JVal& p = f["properties"];
        const std::string status = p["status"].str();
        if (status == "CAN" || status == "EXP" || !(p["polygon_end"].str() > nowIso)) continue;
        const std::string key = p["wfo"].str() + "#" + std::to_string(int(p["eventid"].num()));
        if (std::find(active.begin(), active.end(), key) == active.end()) active.push_back(key);
    }
    st.active = int(active.size());
    return true;
}

}  // namespace live

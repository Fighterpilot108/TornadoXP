// TornadoXP live feed helper - BACKUP tornado warnings from Esri's public "NWS Watches and Warnings" layer
// (ArcGIS Living Atlas; Esri copies the NWS alerts itself - TornadoXP never asks an NWS warning server).
// Used only while IEM (the main source) cannot be reached. Writes the same warnings/events.geojson,
// warnings/nwstext/<id>.txt and warnings/national.json as WarningsStep, so the plugin needs no changes to use it.
//
// What the layer lacks, and how it is filled in:
// - VTEC (office + event number): the office comes from the text header ("TORFFC"); the event number is ours
//   (kBackupBase + n, shown as "(backup)" by the plugin). An update of a warning arrives under a new id while the
//   old one disappears: the same office + overlapping area = the same event (status CON).
// - TIME...MOT...LOC (storm location + motion): motion from "moving northeast at 40 mph"; location estimated
//   near the upstream end of the polygon (NWS polygons start at the storm and reach downstream).
// - cancelled / expired: an event that leaves the layer gets a closing CAN product (polygon ends now).
#include "live.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <utility>

namespace fs = std::filesystem;

namespace live {

static const char* kEsri =
    "https://services9.arcgis.com/RHVPKKiFTONKtxq3/arcgis/rest/services/NWS_Watches_Warnings_v1/FeatureServer/6/query";
static const char* kUaB = "TornadoXP-livefeed (flight-sim weather add-on)";
static const double kPiB = 3.14159265358979323846;

namespace {
std::string Upper(const std::string& s) {
    std::string o = s;
    for (char& c : o) c = char(std::toupper((unsigned char)c));
    return o;
}
std::string Trim(std::string s) {
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace((unsigned char)s[i])) ++i;
    return s.substr(i);
}
// "Chattooga, GA; Floyd, GA" -> "Chattooga [GA], Floyd [GA]" (IEM's locations form, which the plugin prints)
std::string IemLocations(const std::string& aff) {
    std::string out;
    size_t p = 0;
    while (p <= aff.size()) {
        size_t q = aff.find(';', p);
        if (q == std::string::npos) q = aff.size();
        std::string part = Trim(aff.substr(p, q - p));
        const size_t c = part.rfind(',');
        if (!part.empty()) {
            if (c != std::string::npos) part = Trim(part.substr(0, c)) + " [" + Trim(part.substr(c + 1)) + "]";
            out += (out.empty() ? "" : ", ") + part;
        }
        p = q + 1;
    }
    return out;
}
// 16 compass words -> degrees the storm moves TOWARD (-1: not found / stationary)
double MoveToward(const std::string& up, double& mph) {
    static const char* kDir[] = {"NORTH-NORTHEAST", "EAST-NORTHEAST", "EAST-SOUTHEAST", "SOUTH-SOUTHEAST",
                                 "SOUTH-SOUTHWEST", "WEST-SOUTHWEST", "WEST-NORTHWEST", "NORTH-NORTHWEST",
                                 "NORTHEAST", "SOUTHEAST", "SOUTHWEST", "NORTHWEST", "NORTH", "EAST", "SOUTH", "WEST"};
    static const double kDeg[] = {22.5, 67.5, 112.5, 157.5, 202.5, 247.5, 292.5, 337.5, 45, 135, 225, 315, 0, 90, 180, 270};
    // the text is one line here (whitespace squeezed)
    for (size_t p = up.find("MOVING "); p != std::string::npos; p = up.find("MOVING ", p + 1)) {
        const size_t q = p + 7;
        for (int k = 0; k < 16; ++k) {
            const size_t n = std::char_traits<char>::length(kDir[k]);
            if (up.compare(q, n, kDir[k]) != 0) continue;
            size_t r = q + n;
            if (up.compare(r, 4, " AT ") != 0) continue;
            r += 4;
            int v = 0, digits = 0;
            while (r < up.size() && std::isdigit((unsigned char)up[r])) v = v * 10 + (up[r++] - '0'), ++digits;
            if (!digits || up.compare(r, 4, " MPH") != 0) continue;
            mph = v;
            return kDeg[k];
        }
    }
    return -1;
}
std::string Squeeze(const std::string& s) {  // ' '.join(s.upper().split())
    std::string o;
    bool sp = false;
    for (unsigned char c : s) {
        if (std::isspace(c)) { sp = !o.empty(); continue; }
        if (sp) o += ' ';
        sp = false;
        o += char(std::toupper(c));
    }
    return o;
}
// outer ring of each polygon as (lon, lat) JSON pairs -> MultiPolygon geometry
bool ToMulti(const JVal& g, JVal& mp) {
    const std::string t = g["type"].str();
    if (t != "Polygon" && t != "MultiPolygon") return false;
    mp = JObj();
    JSet(mp, "type", JStr("MultiPolygon"));
    JVal coords = JArr();
    if (t == "Polygon") coords.a.push_back(g["coordinates"]);
    else coords = g["coordinates"];
    if (coords.a.empty()) return false;
    JSet(mp, "coordinates", coords);
    return true;
}
using Pt = BackupPt;
std::vector<Pt> Ring(const JVal& mp) {  // first ring of the first polygon, closing point left out
    std::vector<Pt> r;
    const JVal& ring = mp["coordinates"][size_t(0)][size_t(0)];
    for (size_t k = 0; k < ring.size(); ++k) r.push_back({ring[k][size_t(1)].num(), ring[k][size_t(0)].num()});
    if (r.size() > 1 && r.front().lat == r.back().lat && r.front().lon == r.back().lon) r.pop_back();
    return r;
}
void Mean(const std::vector<Pt>& r, double& la, double& lo) {
    la = lo = 0;
    for (const Pt& p : r) la += p.lat, lo += p.lon;
    la /= double(r.size());
    lo /= double(r.size());
}
bool Inside(const std::vector<Pt>& r, double la, double lo) {
    bool in = false;
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++)
        if ((r[i].lat > la) != (r[j].lat > la) &&
            lo < (r[j].lon - r[i].lon) * (la - r[i].lat) / (r[j].lat - r[i].lat) + r[i].lon)
            in = !in;
    return in;
}
double Km(double la1, double lo1, double la2, double lo2) {
    const double dn = (la2 - la1) * 111.2, de = (lo2 - lo1) * 111.2 * std::cos((la1 + la2) * 0.5 * kPiB / 180.0);
    return std::sqrt(dn * dn + de * de);
}
// The one "same warning" place rule (for one office): either polygon's mean point inside the other polygon, or the
// mean points within 25 km. d: their distance (the nearest match wins). Used for an update of a backup event, for
// a backup event continuing an IEM warning and for IEM's copy of a backup event.
bool SamePlace(const std::vector<Pt>& ra, double laA, double loA, const std::vector<Pt>& rb, double laB, double loB,
               double& d) {
    d = Km(laA, loA, laB, loB);
    return Inside(ra, laB, loB) || Inside(rb, laA, loA) || d < 25;
}
// the layer's Uid as part of a file name: NWS CAP ids ("urn:oid:2.49.0.1.840.0....") hold ':', not allowed on Windows
std::string SafeId(const std::string& uid) {
    std::string o = uid;
    for (char& c : o)
        if (!std::isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') c = '_';
    return o;
}
// an event that ended early: a closing CAN product so the plugin ends it now. It is in force from now to the
// planned end (the plugin picks the product in force; CAN = ended, drawn as cancelled).
// (Before 2026-12-06 it began and ended now, so the previous product stayed in force until the planned end.)
void CloseEvent(BackupEvent& e, double now) {
    e.closed = true;
    e.closedAt = now;
    if (e.products.empty() || e.end <= now) return;  // expired on its own
    const JVal feat = e.products.back();
    JVal props = JObj();
    for (const auto& kv : feat["properties"].o) {
        if (kv.first == "status") JSet(props, "status", JStr("CAN"));
        else if (kv.first == "polygon_end" || kv.first == "expire") JSet(props, kv.first, JStr(Iso(e.end)));
        else if (kv.first == "polygon_begin") JSet(props, kv.first, JStr(Iso(now)));
        else JSet(props, kv.first, kv.second);
    }
    JVal f2 = JObj();
    JSet(f2, "type", JStr("Feature"));
    JSet(f2, "geometry", feat["geometry"]);
    JSet(f2, "properties", props);
    e.products.push_back(f2);
}
// the number (plugin key) of the IEM warning in force that a new backup event continues: IEM went down while it
// was in force, so the backup's copy of it is not a new warning. 0: none. issue: that warning's issue time.
int ContinuesIem(const WarnState& st, const std::string& wfo, const std::vector<Pt>& ring, double la, double lo,
                 double now, double& issue) {
    std::map<std::string, const JVal*> newest;  // office + number -> newest product
    for (const auto& kv : st.known) {
        const JVal& p = kv.second["properties"];
        if (p["wfo"].str() != wfo) continue;
        const JVal*& c = newest[wfo + std::to_string(int(p["eventid"].num()))];
        if (!c || (*c)["properties"]["utc_polygon_begin"].str() < p["utc_polygon_begin"].str()) c = &kv.second;
    }
    std::set<int> used;  // numbers the backup events of this office already have
    for (const BackupEvent& e : st.backup.events)
        if (e.wfo == wfo) used.insert(e.eventid);
    double best = 1e9;
    int num = 0;
    for (const auto& kv : newest) {
        const JVal& p = (*kv.second)["properties"];
        const std::string status = p["status"].str();
        double pe = 0;
        if (status == "CAN" || status == "EXP" || !ParseIso(p["utc_polygon_end"].str(), pe) || pe <= now) continue;
        auto al = st.alias.find(kv.first);
        const int key = al != st.alias.end() ? al->second : int(p["eventid"].num());
        if (used.count(key)) continue;
        const std::vector<Pt> r = Ring((*kv.second)["geometry"]);
        if (r.size() < 3) continue;
        double ila, ilo, d;
        Mean(r, ila, ilo);
        if (SamePlace(r, ila, ilo, ring, la, lo, d) && d < best) {
            best = d, num = key;
            issue = 0;
            ParseIso(p["utc_issue"].str(), issue);
        }
    }
    return num;
}
// storm location estimate: on the line through the polygon's mean point along the motion, a fraction
// backup.upstream (0.15) of the polygon's length from its upstream end
void StormPoint(const std::vector<Pt>& r, double towardDeg, double& la, double& lo) {
    double cla, clo;
    Mean(r, cla, clo);
    la = cla, lo = clo;
    if (towardDeg < 0) return;
    const double ux = std::sin(towardDeg * kPiB / 180.0), uy = std::cos(towardDeg * kPiB / 180.0);
    const double kx = 111.2 * std::cos(cla * kPiB / 180.0), ky = 111.2;
    double tMin = 1e9, tMax = -1e9;
    for (const Pt& p : r) {
        const double t = (p.lon - clo) * kx * ux + (p.lat - cla) * ky * uy;
        tMin = std::min(tMin, t), tMax = std::max(tMax, t);
    }
    const double t = tMin + 0.15 * (tMax - tMin);
    la = cla + t * uy / ky;
    lo = clo + t * ux / kx;
}
std::string Hhmm(double t) {  // "1932" UTC
    const std::string iso = Iso(t);  // 2026-12-06T19:32:00Z
    return iso.substr(11, 2) + iso.substr(14, 2);
}
// "Birmingham AL" (the layer's Summary: "... by NWS Birmingham AL") -> "BMX": updates carry no "TORBMX" header
const char* OfficeId(const std::string& name) {
    static const std::map<std::string, const char*> k = {
        {"Aberdeen SD", "ABR"}, {"Albany NY", "ALY"}, {"Albuquerque NM", "ABQ"}, {"Amarillo TX", "AMA"},
        {"Atlanta GA", "FFC"}, {"Peachtree City GA", "FFC"}, {"Austin/San Antonio TX", "EWX"}, {"Baltimore MD/Washington DC", "LWX"},
        {"Sterling VA", "LWX"}, {"Billings MT", "BYZ"}, {"Binghamton NY", "BGM"}, {"Birmingham AL", "BMX"},
        {"Bismarck ND", "BIS"}, {"Blacksburg VA", "RNK"}, {"Boise ID", "BOI"}, {"Boston/Norton MA", "BOX"},
        {"Boston MA", "BOX"}, {"Brownsville TX", "BRO"}, {"Buffalo NY", "BUF"}, {"Burlington VT", "BTV"},
        {"Caribou ME", "CAR"}, {"Charleston SC", "CHS"}, {"Charleston WV", "RLX"}, {"Cheyenne WY", "CYS"},
        {"Chicago IL", "LOT"}, {"Cleveland OH", "CLE"}, {"Columbia SC", "CAE"}, {"Corpus Christi TX", "CRP"},
        {"Dallas/Fort Worth TX", "FWD"}, {"Fort Worth TX", "FWD"}, {"Denver CO", "BOU"}, {"Boulder CO", "BOU"},
        {"Des Moines IA", "DMX"}, {"Detroit/Pontiac MI", "DTX"}, {"Detroit MI", "DTX"}, {"Dodge City KS", "DDC"},
        {"Duluth MN", "DLH"}, {"El Paso TX", "EPZ"}, {"Santa Teresa NM", "EPZ"}, {"Elko NV", "LKN"},
        {"Eureka CA", "EKA"}, {"Flagstaff AZ", "FGZ"}, {"Gaylord MI", "APX"}, {"Glasgow MT", "GGW"},
        {"Goodland KS", "GLD"}, {"Grand Forks ND", "FGF"}, {"Grand Junction CO", "GJT"}, {"Grand Rapids MI", "GRR"},
        {"Great Falls MT", "TFX"}, {"Green Bay WI", "GRB"}, {"Greenville-Spartanburg SC", "GSP"}, {"Greer SC", "GSP"},
        {"Hanford CA", "HNX"}, {"Hastings NE", "GID"}, {"Houston/Galveston TX", "HGX"}, {"Huntsville AL", "HUN"},
        {"Indianapolis IN", "IND"}, {"Jackson KY", "JKL"}, {"Jackson MS", "JAN"}, {"Jacksonville FL", "JAX"},
        {"Kansas City/Pleasant Hill MO", "EAX"}, {"Key West FL", "KEY"}, {"La Crosse WI", "ARX"}, {"Lake Charles LA", "LCH"},
        {"Las Vegas NV", "VEF"}, {"Lincoln IL", "ILX"}, {"Little Rock AR", "LZK"}, {"Los Angeles/Oxnard CA", "LOX"},
        {"Louisville KY", "LMK"}, {"Lubbock TX", "LUB"}, {"Marquette MI", "MQT"}, {"Medford OR", "MFR"},
        {"Melbourne FL", "MLB"}, {"Memphis TN", "MEG"}, {"Miami FL", "MFL"}, {"Miami-South Florida FL", "MFL"},
        {"Midland/Odessa TX", "MAF"}, {"Milwaukee/Sullivan WI", "MKX"}, {"Missoula MT", "MSO"}, {"Mobile AL", "MOB"},
        {"Morehead City NC", "MHX"}, {"Newport/Morehead City NC", "MHX"}, {"Mount Holly NJ", "PHI"}, {"Nashville TN", "OHX"},
        {"New Orleans LA", "LIX"}, {"New York NY", "OKX"}, {"Upton NY", "OKX"}, {"Norman OK", "OUN"},
        {"North Platte NE", "LBF"}, {"Northern Indiana IN", "IWX"}, {"Syracuse IN", "IWX"}, {"Omaha/Valley NE", "OAX"},
        {"Paducah KY", "PAH"}, {"Pendleton OR", "PDT"}, {"Philadelphia/Mount Holly NJ", "PHI"}, {"Phoenix AZ", "PSR"},
        {"Pittsburgh PA", "PBZ"}, {"Pocatello ID", "PIH"}, {"Pocatello/Idaho Falls ID", "PIH"}, {"Portland ME", "GYX"},
        {"Gray ME", "GYX"}, {"Portland OR", "PQR"}, {"Pueblo CO", "PUB"}, {"Quad Cities IA IL", "DVN"},
        {"Quad Cities IA", "DVN"}, {"Davenport IA", "DVN"}, {"Raleigh NC", "RAH"}, {"Rapid City SD", "UNR"},
        {"Reno NV", "REV"}, {"Riverton WY", "RIW"}, {"Sacramento CA", "STO"}, {"Salt Lake City UT", "SLC"},
        {"San Angelo TX", "SJT"}, {"San Diego CA", "SGX"}, {"San Francisco CA", "MTR"}, {"San Francisco Bay Area/Monterey CA", "MTR"},
        {"Monterey CA", "MTR"}, {"San Joaquin Valley/Hanford CA", "HNX"}, {"Seattle WA", "SEW"}, {"Shreveport LA", "SHV"},
        {"Sioux Falls SD", "FSD"}, {"Spokane WA", "OTX"}, {"Springfield MO", "SGF"}, {"St. Louis MO", "LSX"},
        {"Saint Louis MO", "LSX"}, {"State College PA", "CTP"}, {"Tallahassee FL", "TAE"}, {"Tampa Bay Ruskin FL", "TBW"},
        {"Tampa Bay FL", "TBW"}, {"Ruskin FL", "TBW"}, {"Topeka KS", "TOP"}, {"Tucson AZ", "TWC"},
        {"Tulsa OK", "TSA"}, {"Twin Cities/Chanhassen MN", "MPX"}, {"Chanhassen MN", "MPX"}, {"Wakefield VA", "AKQ"},
        {"Wichita KS", "ICT"}, {"Wilmington NC", "ILM"}, {"Wilmington OH", "ILN"}, {"Morristown TN", "MRX"},
        {"Knoxville/Tri-Cities TN", "MRX"}, {"Hastings NE", "GID"}, {"Grand Junction CO", "GJT"}, {"Cleveland OH", "CLE"},
        {"Charlotte NC", "GSP"}, {"Columbus OH", "ILN"}, {"Cincinnati OH", "ILN"}, {"Dodge City KS", "DDC"},
        {"Lake Charles LA", "LCH"}, {"Fort Worth/Dallas TX", "FWD"}, {"Houston TX", "HGX"}, {"San Antonio TX", "EWX"},
        {"Austin TX", "EWX"}, {"Midland TX", "MAF"}, {"Kansas City MO", "EAX"}, {"Pleasant Hill MO", "EAX"},
        {"Omaha NE", "OAX"}, {"Valley NE", "OAX"}, {"Milwaukee WI", "MKX"}, {"Sullivan WI", "MKX"},
    };
    auto it = k.find(name);
    return it == k.end() ? nullptr : it->second;
}
// "Chattooga, GA; Floyd, GA" -> "Chattooga and Floyd Counties" (Louisiana: Parishes)
std::string CountyList(const std::string& aff) {
    std::vector<std::string> names;
    bool la = true;
    size_t p = 0;
    while (p <= aff.size()) {
        size_t q = aff.find(';', p);
        if (q == std::string::npos) q = aff.size();
        std::string part = Trim(aff.substr(p, q - p));
        const size_t c = part.rfind(',');
        if (!part.empty()) {
            if (c != std::string::npos) {
                la = la && Trim(part.substr(c + 1)) == "LA";
                part = Trim(part.substr(0, c));
            } else {
                la = false;
            }
            names.push_back(part);
        }
        p = q + 1;
    }
    std::string o;
    for (size_t i = 0; i < names.size(); ++i) o += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
    return o + (la ? (names.size() > 1 ? " Parishes" : " Parish") : (names.size() > 1 ? " Counties" : " County"));
}
// a product text the plugin's radio and text window understand (body like an NWS product, coded lines left out)
std::string ProductText(const std::string& wfo, const std::string& office, const std::string& desc,
                        const std::string& instr, const std::string& summary, const std::string& counties) {
    std::string body = desc;
    const size_t nl = body.find('\n');
    if (nl != std::string::npos && Upper(Trim(body.substr(0, nl))).rfind("TOR", 0) == 0) body = body.substr(nl + 1);  // "TORFFC"
    if (Trim(body).rfind("The National Weather Service", 0) != 0 && Trim(body).rfind("...", 0) != 0)  // an update
        body = "...A TORNADO WARNING REMAINS IN EFFECT FOR " + Upper(CountyList(counties)) + "...\n\n" + Trim(body);
    std::string t = "TOR" + wfo + "\n\nBULLETIN - EAS ACTIVATION REQUESTED\nTornado Warning\nNational Weather Service " +
                    office + "\n" + summary + "\n\n" + Trim(body) + "\n\n";
    if (!Trim(instr).empty()) t += "PRECAUTIONARY/PREPAREDNESS ACTIONS...\n\n" + Trim(instr) + "\n\n";
    t += "&&\n\nTornadoXP: this warning came from the backup source (Esri's copy of the NWS alerts) because the main\n"
         "source (IEM) could not be reached. Storm location and motion are estimated.\n\n$$\n";
    return t;
}
}  // namespace

void BackupLink(WarnState& st, const std::map<std::string, const JVal*>& newest, double now,
                std::vector<const JVal*>& carried) {
    BackupState& b = st.backup;
    std::set<int> taken;  // backup numbers already continued by an IEM event
    for (const auto& kv : st.alias) taken.insert(kv.second);
    struct Cand {
        double d;
        std::string key;
        int id;
    };
    std::vector<Cand> cs;
    for (const auto& kv : newest) {
        if (st.alias.count(kv.first)) continue;
        const JVal& p = (*kv.second)["properties"];
        const std::vector<Pt> r = Ring((*kv.second)["geometry"]);
        if (r.size() < 3) continue;
        double la, lo, iss = 0, iend = 0;
        Mean(r, la, lo);
        ParseIso(p["utc_issue"].str(), iss);
        if (!ParseIso(p["utc_polygon_end"].str(), iend)) ParseIso(p["utc_expire"].str(), iend);
        for (const BackupEvent& e : b.events) {
            // events with an IEM number continue that IEM event already (same key, no link needed)
            if (e.wfo != p["wfo"].str() || e.eventid < kBackupBase || taken.count(e.eventid) || e.products.empty() ||
                e.ring.size() < 3)
                continue;
            const double eEnd = e.closed ? std::min(e.end, e.closedAt) : e.end;
            if (eEnd <= iss || (iend > 0 && e.issue >= iend)) continue;  // their times must overlap
            double d;
            if (SamePlace(e.ring, e.lat, e.lon, r, la, lo, d)) cs.push_back({d, kv.first, e.eventid});
        }
    }
    std::stable_sort(cs.begin(), cs.end(), [](const Cand& x, const Cand& y) { return x.d < y.d; });
    for (const Cand& c : cs) {  // nearest first; each backup event continues at most one IEM event
        if (st.alias.count(c.key) || taken.count(c.id)) continue;
        st.alias[c.key] = c.id;
        taken.insert(c.id);
        Log("TOR " + c.key + " (IEM) is the warning the backup source had as " + std::to_string(c.id) +
            " (same warning, not new)");
    }

    // backup events IEM does not list (yet): kept in events.geojson; still unlisted after the grace period (IEM may
    // be catching up after its outage) = ended
    std::set<std::string> listed;  // office + key number of IEM's events
    for (const auto& kv : newest) {
        const JVal& p = (*kv.second)["properties"];
        auto al = st.alias.find(kv.first);
        listed.insert(p["wfo"].str() + "#" + std::to_string(al != st.alias.end() ? al->second : int(p["eventid"].num())));
    }
    for (BackupEvent& e : b.events) {
        if (!e.inBox || e.products.empty() || e.end <= now - 3 * 3600.0 ||
            listed.count(e.wfo + "#" + std::to_string(e.eventid)))
            continue;
        if (!e.closed && now - st.iemBack > 900) {
            CloseEvent(e, now);
            if (e.end > now) Log("TOR " + e.wfo + " (backup " + std::to_string(e.eventid) + ") not listed by IEM: ended");
        }
        for (const JVal& f : e.products) carried.push_back(&f);
    }
}

bool BackupWarningsStep(const std::string& out, const Box& box, WarnState& st, std::string& err) {
    const double now = NowUnix();
    const std::string url = std::string(kEsri) + "?" +
                            UrlEncode({{"where", "Event='Tornado Warning'"}, {"outFields", "*"}, {"returnGeometry", "true"},
                                       {"outSR", "4326"}, {"f", "geojson"}});
    HttpOpts ho;
    ho.userAgent = kUaB;
    ho.tries = 2;
    ho.timeoutS = 60;
    std::string body;
    if (!HttpGet(url, ho, body, err)) {
        err = "backup (Esri): " + err;
        return false;
    }
    JVal j;
    if (!tx::JParser(body).Parse(j) || j["features"].isNull()) {
        err = "backup (Esri): not valid GeoJSON";
        return false;
    }
    BackupState& b = st.backup;
    std::vector<JVal> far;  // IEM-shaped rows for WriteFarWarnings
    std::map<std::string, bool> seen;
    for (const JVal& f : j["features"].a) {
        const JVal& p = f["properties"];
        const std::string uid = p["Uid"].str();
        JVal geom;
        if (uid.empty() || !ToMulti(f["geometry"], geom)) continue;
        const std::vector<Pt> ring = Ring(geom);
        if (ring.size() < 3) continue;
        const double start = p["Start"].num() / 1000.0, end = p["End_"].num() / 1000.0;
        const double upd = p["Updated"].isNull() ? start : p["Updated"].num() / 1000.0;
        if (end <= now) continue;
        const std::string desc = p["Description"].str();
        // office: "TORFFC" header, else "...by NWS Peachtree City GA" has no id -> "XXX"
        std::string wfo = "XXX";
        {
            const std::string up = Upper(Trim(desc));
            if (up.rfind("TOR", 0) == 0 && up.size() >= 6 && std::isalpha((unsigned char)up[3]) &&
                std::isalpha((unsigned char)up[4]) && std::isalpha((unsigned char)up[5]))
                wfo = up.substr(3, 3);
        }
        std::string office;
        {
            const std::string sm = p["Summary"].str();
            const size_t q = sm.rfind(" by NWS ");
            office = q == std::string::npos ? wfo : Trim(sm.substr(q + 8));
        }
        if (wfo == "XXX")
            if (const char* id = OfficeId(office)) wfo = id;
        double la, lo;
        Mean(ring, la, lo);
        const bool inBox = box.latS <= la && la <= box.latN && box.lonW <= lo && lo <= box.lonE;
        seen[uid] = true;

        // which event: known id, or an update of an event of the same office whose id disappeared (overlapping)
        int ev = -1;
        auto it = b.byUid.find(uid);
        if (it != b.byUid.end()) {
            ev = it->second;
        } else {
            double best = 1e9;
            for (size_t k = 0; k < b.events.size(); ++k) {
                BackupEvent& e = b.events[k];
                if (e.closed || e.wfo != wfo || j["features"].a.end() != std::find_if(j["features"].a.begin(), j["features"].a.end(), [&](const JVal& g) {
                        return g["properties"]["Uid"].str() == e.uid;
                    }))
                    continue;  // other office, finished, or its own product is still listed (a separate warning)
                double d;
                if (SamePlace(e.ring, e.lat, e.lon, ring, la, lo, d) && d < best) best = d, ev = int(k);
            }
            if (ev < 0) {
                BackupEvent e;
                e.wfo = wfo;
                e.issue = start;
                // a warning IEM had in force when it went down: keep its number (the plugin's key), not a new warning
                double iss = 0;
                if (const int num = ContinuesIem(st, wfo, ring, la, lo, now, iss)) {
                    e.eventid = num;
                    e.continues = true;
                    if (iss > 0) e.issue = iss;
                } else {
                    e.eventid = kBackupBase + (++b.counter);  // never reset: numbers are not given out twice
                }
                b.events.push_back(e);
                ev = int(b.events.size()) - 1;
            }
            b.byUid[uid] = ev;
        }
        BackupEvent& e = b.events[size_t(ev)];
        e.missing = 0;
        if (e.closed) {  // listed again after a gap: take back the closing CAN product, it is in force again
            if (!e.products.empty() && std::as_const(e.products.back())["properties"]["status"].str() == "CAN") e.products.pop_back();
            e.closed = false;
            e.closedAt = 0;
            if (inBox) Log("TOR " + wfo + " (backup " + std::to_string(e.eventid) + ") listed again: still in force");
        }
        const bool fresh = e.uid != uid;
        e.uid = uid;
        e.lat = la, e.lon = lo;
        e.ring = ring;
        e.end = end;
        e.inBox = inBox;
        if (!inBox) {
            JVal fp = JObj();
            JSet(fp, "wfo", JStr(wfo));
            JSet(fp, "eventid", JNum(e.eventid));
            JSet(fp, "status", JStr("CON"));
            JSet(fp, "utc_polygon_begin", JStr(Iso(upd)));
            JSet(fp, "utc_polygon_end", JStr(Iso(end)));
            JVal row = JObj();
            JSet(row, "properties", fp);
            JSet(row, "geometry", geom);
            far.push_back(row);
        }
        if (!fresh) continue;

        // a new product of this event: text, tags, motion
        const std::string pid = "BACKUP-" + SafeId(uid);
        const std::string text = ProductText(wfo, office, desc, p["Instruction"].str(), p["Summary"].str(),
                                             p["Affected"].str());
        {  // always written: an event may move into the box later
            std::string disk;
            for (size_t i = 0; i < text.size(); ++i) {
#ifdef _WIN32
                if (text[i] == '\n') disk += '\r';  // same line ends as the IEM texts (see WarningsStep)
#endif
                disk += text[i];
            }
            WriteFileRaw((fs::u8path(out) / "warnings" / "nwstext" / (pid + ".txt")).u8string(), disk);
        }
        const std::string up = Squeeze(desc + " " + p["Instruction"].str());
        const bool observed = up.find("CONFIRMED TORNADO") != std::string::npos ||
                              up.find("TORNADO WAS REPORTED") != std::string::npos ||
                              up.find("OBSERVED TORNADO") != std::string::npos ||
                              up.find("TORNADO WAS OBSERVED") != std::string::npos;
        std::string dmg = Upper(p["DamageThreat"].str());
        if (dmg.find("CATASTROPHIC") != std::string::npos) dmg = "CATASTROPHIC";
        else if (dmg.find("CONSIDERABLE") != std::string::npos) dmg = "CONSIDERABLE";
        else dmg.clear();
        double mph = 0;
        const double toward = MoveToward(up, mph);
        double sLa, sLo;
        StormPoint(ring, toward, sLa, sLo);
        JVal motion = JObj();
        JSet(motion, "time", JStr(Hhmm(upd)));
        JSet(motion, "dir_from", JNum(toward < 0 ? 0 : std::fmod(toward + 180.0, 360.0)));
        JSet(motion, "kt", JNum(toward < 0 ? 0 : std::round(mph * 0.868976)));
        JVal pts = JArr(), pt = JArr();
        pt.a.push_back(JNum(RoundFmt(sLa, "%.2f")));
        pt.a.push_back(JNum(RoundFmt(sLo, "%.2f")));
        pts.a.push_back(pt);
        JSet(motion, "points", pts);

        JVal props = JObj();
        JSet(props, "wfo", JStr(wfo));
        JSet(props, "eventid", JNum(e.eventid));
        JSet(props, "phenomena", JStr("TO"));
        JSet(props, "significance", JStr("W"));
        JSet(props, "status", JStr(e.products.empty() && !e.continues ? "NEW" : "CON"));
        JSet(props, "product_id", JStr(pid));
        JSet(props, "issue", JStr(Iso(e.issue)));
        JSet(props, "expire", JStr(Iso(end)));
        JSet(props, "polygon_begin", JStr(Iso(upd)));
        JSet(props, "polygon_end", JStr(Iso(end)));
        JSet(props, "locations", JStr(IemLocations(p["Affected"].str())));
        JSet(props, "tornadotag", JStr(observed ? "OBSERVED" : "RADAR INDICATED"));
        JSet(props, "damagetag", dmg.empty() ? JNull() : JStr(dmg));
        JSet(props, "is_pds", JBool(up.find("PARTICULARLY DANGEROUS SITUATION") != std::string::npos));
        JSet(props, "is_emergency", JBool(up.find("TORNADO EMERGENCY") != std::string::npos));
        JSet(props, "motion", motion);
        JSet(props, "live", JBool(true));
        JSet(props, "backup", JBool(true));
        JVal feat = JObj();
        JSet(feat, "type", JStr("Feature"));
        JSet(feat, "geometry", geom);
        JSet(feat, "properties", props);
        e.products.push_back(feat);
        if (inBox) {
            char lb[96];
            std::snprintf(lb, sizeof lb, "TOR %s (backup %d) %s ", wfo.c_str(), e.eventid,
                          e.products.size() == 1 && !e.continues ? "NEW" : e.continues && e.products.size() == 1 ? "CON (continues IEM's)" : "CON");
            Log(lb + IemLocations(p["Affected"].str()) + (toward < 0 ? " (no motion in text)" : ""));
        }
    }
    // events no longer listed: cancelled (or expired) - a closing CAN product so the plugin ends them now
    for (BackupEvent& e : b.events) {
        if (e.closed || seen.count(e.uid)) continue;
        if (++e.missing < 2) continue;  // gone for two rounds in a row (the layer may skip one while it updates)
        const bool early = !e.products.empty() && e.end > now;
        CloseEvent(e, now);
        if (e.inBox && early) Log("TOR " + e.wfo + " (backup " + std::to_string(e.eventid) + ") left the list: ended");
    }
    std::vector<const JVal*> farP;
    for (const JVal& r : far) farP.push_back(&r);
    WriteFarWarnings(out, farP, now);

    // events.geojson: the last 3 hours of products of events in the box, oldest first
    std::vector<const JVal*> rows;
    for (const BackupEvent& e : b.events)
        if (e.inBox && e.end > now - 3 * 3600.0)
            for (const JVal& f : e.products) rows.push_back(&f);
    std::stable_sort(rows.begin(), rows.end(), [](const JVal* a, const JVal* c) {
        return (*a)["properties"]["polygon_begin"].str() < (*c)["properties"]["polygon_begin"].str();
    });
    JVal feats = JArr();
    for (const JVal* f : rows) feats.a.push_back(*f);
    JVal gj = JObj();
    JSet(gj, "type", JStr("FeatureCollection"));
    JSet(gj, "live", JBool(true));
    JSet(gj, "source", JStr("BACKUP: Esri Living Atlas NWS Watches and Warnings (IEM unreachable); not the NWS warning system"));
    JSet(gj, "features", feats);
    const std::string s = JDump(gj);
    if (s != st.lastJson) {
        if (!WriteAtomic((fs::u8path(out) / "warnings" / "events.geojson").u8string(), s, err)) return false;
        st.lastJson = s;
    }
    int active = 0;
    for (const BackupEvent& e : b.events) active += e.inBox && !e.closed && e.end > now;
    st.active = active;
    st.backupMode = true;
    return true;
}

}  // namespace live

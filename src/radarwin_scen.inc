// TornadoXP Radar Station - the Scenarios tab (included by radarwin.cpp inside its anonymous namespace).
//
// Pick a historical scenario, then a quick start (a chosen airport and time near a tornado, quick_starts.json) or a
// start time on the radar loop preview (real radar, the tornado warnings in force, the tornadoes that were reported)
// and an airport by a right-click on the map, then Play Scenario: a new flight with
// the current aircraft on that airport's longest runway, X-Plane's date and time set to the chosen moment and
// real weather; once the flight has loaded, the scenario starts on X-Plane's clock.
// Data per scenario: radar/index.json + frames, warnings/events.geojson, scenario.json (tools/scen_meta.py: label,
// airports from X-Plane's apt.dat with runway names, reported tornadoes from IEM).

struct ScenAirport {
    std::string id, name, surf;  // surf: the start runway's surface (asphalt, concrete, turf, ...)
    double lat = 0, lon = 0;
    int nm = 0, rwyFt = 0;
    std::vector<std::string> runways;
    bool picked = false;  // added to the list by a click on the map
};
// every land airport in the scenario area (scenario.json all_airports), for clicks on the map
struct MapAp {
    std::string id, name, surf, e1, e2, psurf, pe1, pe2;  // longest runway; longest paved runway (p*)
    double lat = 0, lon = 0;
    int ft = 0, pft = 0;  // pft 0: no paved runway
};
struct ScenReport { double t = 0, lat = 0, lon = 0; std::string where; };
struct ScenWarn { std::string ev, st; double b = 0, e = 0; bool hot = false; std::vector<LatLon> poly; };
// a surveyed damage path (damage.json, tools/dat_tracks.py): drawn as far as the tornado had got at the preview time
struct ScenPathPt { double lat = 0, lon = 0, km = 0; int ef = 0; };  // km: along the path; ef: of the piece to the next
struct ScenDamage { std::string id; int rating = 0; double b = 0, e = 0, widthYd = 0; std::vector<ScenPathPt> pts; };
// a quick start (user, 2026-12-10: replaces the start airport list): scenarios/<name>/quick_starts.json
struct QuickStart {
    std::string name, airport;
    double t = 0;
    bool maxRain = false;  // every storm at maximum rain (X-Plane's own lightning)
};
struct Scen {
    std::string name, label, title, airport;
    std::vector<QuickStart> quick;
    double start = 0, end = 0;
    std::vector<ScenAirport> airports;
    std::vector<MapAp> all;
    std::vector<ScenReport> reports;
    std::vector<ScenWarn> warns;
    std::vector<ScenDamage> damage;
    std::vector<std::pair<double, std::string>> frames;  // reflectivity: time, file (under radar/)
    RadarReflInfo grid;                                   // grid + encoding (path unused)
    bool full = false;                                    // warnings + frames loaded
};
std::vector<Scen> sScens;
bool sScensListed = false;
int sScenSel = 0, sScenAp = -1, sScenIdx = 0;
int sQs = -1;               // the chosen quick start (index into Scen::quick), -1 none
bool sPendMaxRain = false;  // Play Scenario from a quick start with maximum rain
bool sComboOpen = false, sLoopPlay = false;
double sLoopLast = 0;
int sTimeDrag = 0;  // dragging the time slider
// preview scope
constexpr int kPrevX = 322, kPrevY = 80, kPrev = 540;
constexpr int kTimeY = kPrevY + kPrev + 12;  // slider row
constexpr int kTimeX0 = kPrevX + 170, kTimeX1 = kPrevX + kPrev;  // slider track
Surf sPrev, sTimeSurf;
Tex sPrevTex, sTimeTex;
std::string sTimeKey;
std::string sPrevKey, sPrevPath;
std::vector<uint8_t> sPrevPx;
int sPrevW = 0, sPrevH = 0;
u32 sPrevLut[256];
std::vector<TextItem> sPrevTexts;
// pending start: Play Scenario -> new flight -> (loaded) -> scenario
std::string sPendScen;
double sPendT = 0;
float sPendWait = -1;  // seconds since the new flight loaded (-1: not loaded yet)
float sPendGiveUp = 0;
bool sPendLive = false;  // Spawn aircraft in live mode: restart live mode around the new spot once loaded

double IsoT(const std::string& s) {  // 2026-04-23T22:00:00Z
    int y, mo, d, h, mi, se;
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400), doy = unsigned((153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const long long days = (long long)era * 146097 + (long long)(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
    return double(days * 86400 + h * 3600 + mi * 60 + se);
}

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void ListScens() {
    if (sScensListed) return;
    sScensListed = true;
    for (const std::string& name : ScenarioList()) {
        const fs::path dir = fs::u8path(gPluginDir) / "scenarios" / fs::u8path(name);
        JVal j;
        const std::string text = ReadAll(dir / "scenario.json");
        if (text.empty() || !JParser(text).Parse(j)) {
            Log("Radar Station: scenario " + name + " has no scenario.json (tools/scen_meta.py) - not listed");
            continue;
        }
        Scen s;
        s.name = name;
        s.label = j["label"].str(name);
        s.title = j["title"].str();
        s.airport = j["airport"].str();
        s.start = IsoT(j["start"].str());
        s.end = IsoT(j["end"].str());
        for (const JVal& a : j["airports"].a) {
            ScenAirport ap;
            ap.id = a["id"].str(), ap.name = a["name"].str(), ap.lat = a["lat"].num(), ap.lon = a["lon"].num();
            ap.nm = int(a["nm"].num()), ap.rwyFt = int(a["rwy_ft"].num());
            for (const JVal& r : a["runways"].a) ap.runways.push_back(r.str());
            ap.surf = a["surface"].str();
            s.airports.push_back(ap);
        }
        for (const JVal& a : j["all_airports"].a) {
            if (a.size() < 12) continue;
            MapAp m;
            m.id = a[size_t(0)].str(), m.name = a[size_t(1)].str(), m.lat = a[size_t(2)].num(), m.lon = a[size_t(3)].num();
            m.ft = int(a[size_t(4)].num()), m.surf = a[size_t(5)].str(), m.e1 = a[size_t(6)].str(), m.e2 = a[size_t(7)].str();
            m.pft = int(a[size_t(8)].num()), m.psurf = a[size_t(9)].str(), m.pe1 = a[size_t(10)].str(), m.pe2 = a[size_t(11)].str();
            s.all.push_back(std::move(m));
        }
        for (const JVal& r : j["reports"].a) s.reports.push_back({r["t"].num(), r["lat"].num(), r["lon"].num(), r["where"].str()});
        JVal q;
        const std::string qtext = ReadAll(dir / "quick_starts.json");
        if (!qtext.empty() && JParser(qtext).Parse(q))
            for (const JVal& e : q["quick_starts"].a) {
                QuickStart k;
                k.name = e["name"].str(), k.airport = e["airport"].str(), k.t = IsoT(e["time"].str()), k.maxRain = e["max_rain"].truthy();
                if (!k.name.empty() && !k.airport.empty() && k.t > 0) s.quick.push_back(std::move(k));
            }
        sScens.push_back(std::move(s));
    }
    Log("Radar Station: " + std::to_string(sScens.size()) + " scenarios");
}

void LoadScenFull(Scen& s) {
    if (s.full) return;
    s.full = true;
    const fs::path dir = fs::u8path(gPluginDir) / "scenarios" / fs::u8path(s.name);
    JVal idx;
    if (JParser(ReadAll(dir / "radar" / "index.json")).Parse(idx)) {
        const JVal& r = idx["products"]["refl"];
        const JVal& g = r["grid"];
        s.grid.nx = int(g["nx"].num()), s.grid.ny = int(g["ny"].num());
        s.grid.latN = g["lat_n"].num(), s.grid.lonW = g["lon_w"].num(), s.grid.dLat = g["dlat"].num(0.01), s.grid.dLon = g["dlon"].num(0.01);
        s.grid.scale = float(r["encoding"]["scale"].num(0.5)), s.grid.offset = float(r["encoding"]["offset"].num(-32));
        for (const JVal& f : r["frames"].a) s.frames.push_back({IsoT(f["t"].str()), f["file"].str()});
    }
    JVal ev;
    if (JParser(ReadAll(dir / "warnings" / "events.geojson")).Parse(ev))
        for (const JVal& f : ev["features"].a) {
            const JVal& p = f["properties"];
            if (p["phenomena"].str() != "TO") continue;
            ScenWarn w;
            w.ev = p["wfo"].str() + std::to_string(int(p["eventid"].num()));
            w.st = p["status"].str();
            w.b = IsoT(p["polygon_begin"].str()), w.e = IsoT(p["polygon_end"].str());
            w.hot = p["tornadotag"].str() == "OBSERVED" || p["damagetag"].str() == "CONSIDERABLE" ||
                    p["damagetag"].str() == "CATASTROPHIC" || p["is_pds"].truthy() || p["is_emergency"].truthy();
            const JVal& g = f["geometry"];
            const JVal& ring = g["type"].str() == "Polygon" ? g["coordinates"][size_t(0)] : g["coordinates"][size_t(0)][size_t(0)];
            for (size_t k = 0; k + 1 < ring.size(); ++k) w.poly.push_back({ring[k][size_t(1)].num(), ring[k][size_t(0)].num()});
            if (w.poly.size() >= 3) s.warns.push_back(std::move(w));
        }
    JVal dj;
    if (JParser(ReadAll(dir / "damage.json")).Parse(dj))
        for (const JVal& k : dj["tracks"].a) {
            ScenDamage d;
            d.id = k["id"].str(), d.rating = int(k["rating"].num()), d.widthYd = k["width_yd"].num();
            d.b = IsoT(k["start"].str()), d.e = IsoT(k["end"].str());
            for (const JVal& q : k["path"].a) {
                ScenPathPt pt;
                pt.lat = q[size_t(0)].num(), pt.lon = q[size_t(1)].num(), pt.ef = int(q[size_t(2)].num());
                if (!d.pts.empty()) pt.km = d.pts.back().km + DistKm(d.pts.back().lat, d.pts.back().lon, pt.lat, pt.lon);
                d.pts.push_back(pt);
            }
            if (d.pts.size() >= 2 && d.e > d.b) s.damage.push_back(std::move(d));
        }
    // the slider runs over the scans inside the scenario window
    std::vector<std::pair<double, std::string>> in;
    for (const auto& f : s.frames)
        if (f.first >= s.start - 60 && f.first <= s.end + 60) in.push_back(f);
    if (!in.empty()) s.frames.swap(in);
}

Scen* CurScen() {
    ListScens();
    if (sScens.empty()) return nullptr;
    sScenSel = std::clamp(sScenSel, 0, int(sScens.size()) - 1);
    Scen& s = sScens[size_t(sScenSel)];
    LoadScenFull(s);
    return &s;
}

const ScenAirport* CurAirport(const Scen& s) {
    if (s.airports.empty()) return nullptr;
    if (sScenAp < 0 || sScenAp >= int(s.airports.size())) {
        sScenAp = 0;
        for (size_t i = 0; i < s.airports.size(); ++i)
            if (s.airports[i].id == s.airport) sScenAp = int(i);
    }
    return &s.airports[size_t(sScenAp)];
}

double ScenTime(const Scen& s) {
    if (s.frames.empty()) return s.start;
    sScenIdx = std::clamp(sScenIdx, 0, int(s.frames.size()) - 1);
    return s.frames[size_t(sScenIdx)].first;
}
// the start time Play Scenario uses: a quick start's own time, else the preview's scan
const QuickStart* CurQuick(const Scen& s) { return sQs >= 0 && sQs < int(s.quick.size()) ? &s.quick[size_t(sQs)] : nullptr; }
double StartTime(const Scen& s) {
    const QuickStart* q = CurQuick(s);
    return q ? q->t : ScenTime(s);
}

std::string DateStr(double t) {
    static const char* kMon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::time_t s = std::time_t(t);
    std::tm tm{};
#if IBM
    gmtime_s(&tm, &s);
#else
    gmtime_r(&s, &tm);
#endif
    char b[32];
    std::snprintf(b, sizeof b, "%d %s %d", tm.tm_mday, kMon[tm.tm_mon], tm.tm_year + 1900);
    return b;
}
std::string LocalCdt(double t) { std::string s = HhMm(t - 5 * 3600.0); s.pop_back(); return s + " CDT"; }

std::string FtStr(int ft) {  // 9000 -> "9,000"
    std::string s = std::to_string(std::max(0, ft));
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}
std::string Cap(std::string s) { if (!s.empty()) s[0] = char(std::toupper((unsigned char)s[0])); return s; }
double NmBetween(double la1, double lo1, double la2, double lo2) {
    const double r = kPi / 180, a = std::sin((la2 - la1) * r / 2), b = std::sin((lo2 - lo1) * r / 2);
    const double h = a * a + std::cos(la1 * r) * std::cos(la2 * r) * b * b;
    return 2 * 3440.065 * std::asin(std::min(1.0, std::sqrt(h)));
}

// ---------------------------------------------------------------- click on the map: closest airports to a spot
struct MapPick {
    bool on = false;
    double lat = 0, lon = 0;   // the spot clicked
    int any = -1, paved = -1;  // index into Scen::all
    double anyNm = 0, pavedNm = 0;
};
MapPick sPick;
int sPickSerial = 0;  // bumps on every pick (preview + chrome keys)

// ---------------------------------------------------------------- preview zoom + pan (like the radar tab)
// Zoom 0 = the whole scenario area; 1..3 = 100 / 50 / 25 NM range around a centre that drag pans (kept in the area).
constexpr double kPvRanges[] = {0, 100, 50, 25};
constexpr int kPvZooms = 4;
int sPvZoom = 0;
double sPvLat = 0, sPvLon = 0;              // centre while zoomed
int sPvDrag = 0, sPvDX = 0, sPvDY = 0;      // 1: mouse down on the map (a click or a pan)
bool sPvMoved = false;
double sPvDLat = 0, sPvDLon = 0;

// the preview's projection
View PrevView(const Scen& sc) {
    const double latS = sc.grid.latN - sc.grid.ny * sc.grid.dLat, lonE = sc.grid.lonW + sc.grid.nx * sc.grid.dLon;
    View v;
    v.cLat = (sc.grid.latN + latS) / 2, v.cLon = (sc.grid.lonW + lonE) / 2;
    const double cosL = std::cos(v.cLat * kPi / 180.0);
    v.ppLat = std::min(kPrev / (sc.grid.latN - latS), kPrev / ((lonE - sc.grid.lonW) * cosL));
    v.ppLon = v.ppLat * cosL;
    if (sPvZoom <= 0 || sPvZoom >= kPvZooms) return v;  // the whole area
    const double pp = (kPrev / 2.0) / (kPvRanges[sPvZoom] / 60.0);
    if (pp <= v.ppLat) return v;  // the range would show more than the whole area
    v.ppLat = pp, v.ppLon = pp * cosL;
    // the centre, kept so the view stays inside the scenario area
    const double hh = kPrev / 2.0 / v.ppLat, hw = kPrev / 2.0 / v.ppLon;
    v.cLat = std::clamp(sPvLat, latS + hh, sc.grid.latN - hh);
    v.cLon = std::clamp(sPvLon, sc.grid.lonW + hw, lonE - hw);
    return v;
}
void PvLatLon(const View& v, double px, double py, double& lat, double& lon) {
    lat = v.cLat - (py + 0.5 - kPrev / 2.0) / v.ppLat, lon = v.cLon + (px + 0.5 - kPrev / 2.0) / v.ppLon;
}
// zoom to level z keeping the spot under (px, py) where it is (buttons: the centre)
void SetPvZoom(const Scen& sc, int z, double px = kPrev / 2.0, double py = kPrev / 2.0) {
    z = std::clamp(z, 0, kPvZooms - 1);
    if (z == sPvZoom) return;
    double lat, lon;
    PvLatLon(PrevView(sc), px, py, lat, lon);
    sPvZoom = z;
    sPvLat = lat, sPvLon = lon;  // first centre on the spot, then shift it back under the mouse
    const View v = PrevView(sc);
    sPvLat = lat + (py + 0.5 - kPrev / 2.0) / v.ppLat, sPvLon = lon - (px + 0.5 - kPrev / 2.0) / v.ppLon;
    const View c = PrevView(sc);  // store the clamped centre so panning starts from what is shown
    sPvLat = c.cLat, sPvLon = c.cLon;
}

// Make an airport of the area the start airport: in the list already (as is, or on its paved runway for the paved
// pick), else added to the list in distance order; selected.
void UseStartAirport(Scen& sc, const MapAp& m, bool paved) {
    ScenAirport ap;
    ap.id = m.id, ap.name = m.name, ap.lat = m.lat, ap.lon = m.lon, ap.picked = true;
    const bool usePaved = paved || (m.pft > 0 && m.pft >= m.ft);
    ap.rwyFt = usePaved ? m.pft : m.ft;
    ap.surf = usePaved ? m.psurf : m.surf;
    ap.runways = usePaved ? std::vector<std::string>{m.pe1, m.pe2} : std::vector<std::string>{m.e1, m.e2};
    double hl = m.lat, ho = m.lon;  // the scenario's own airport, for the NM column
    for (const ScenAirport& a : sc.airports)
        if (a.id == sc.airport) hl = a.lat, ho = a.lon;
    ap.nm = int(std::lround(NmBetween(hl, ho, m.lat, m.lon)));
    int idx = -1;
    for (size_t i = 0; i < sc.airports.size(); ++i)
        if (sc.airports[i].id == m.id) idx = int(i);
    if (idx >= 0) {
        ScenAirport& e = sc.airports[size_t(idx)];
        if (paved && e.surf != "asphalt" && e.surf != "concrete") e.rwyFt = ap.rwyFt, e.surf = ap.surf, e.runways = ap.runways;
        else if (!paved && e.picked) e.rwyFt = ap.rwyFt, e.surf = ap.surf, e.runways = ap.runways;
    } else {
        auto it = std::find_if(sc.airports.begin(), sc.airports.end(), [&](const ScenAirport& a) { return a.nm > ap.nm; });
        idx = int(it - sc.airports.begin());
        sc.airports.insert(it, ap);
    }
    sScenAp = idx;
}
void ChoosePick(Scen& sc, bool paved) {  // a map pick (right column): the start airport, the quick start goes
    const int k = paved ? sPick.paved : sPick.any;
    if (!sPick.on || k < 0 || k >= int(sc.all.size())) return;
    sQs = -1;
    UseStartAirport(sc, sc.all[size_t(k)], paved);
}

// A quick start: its airport becomes the start airport, the preview jumps to its time and zooms in around the airport.
void ChooseQuick(Scen& sc, int i) {
    if (i < 0 || i >= int(sc.quick.size())) return;
    const QuickStart& q = sc.quick[size_t(i)];
    int k = -1;
    for (size_t j = 0; j < sc.all.size(); ++j)
        if (sc.all[j].id == q.airport) k = int(j);
    if (k < 0) {
        Log("Radar Station: quick start \"" + q.name + "\": airport " + q.airport + " is not in this scenario's area");
        return;
    }
    sc.airports.erase(std::remove_if(sc.airports.begin(), sc.airports.end(), [](const ScenAirport& a) { return a.picked; }),
                      sc.airports.end());
    sPick = MapPick{};
    ++sPickSerial;
    sQs = i;
    UseStartAirport(sc, sc.all[size_t(k)], false);
    if (!sc.frames.empty()) {  // the preview shows the scan nearest its time
        int best = 0;
        for (size_t j = 0; j < sc.frames.size(); ++j)
            if (std::fabs(sc.frames[j].first - q.t) < std::fabs(sc.frames[size_t(best)].first - q.t)) best = int(j);
        sScenIdx = best;
    }
    sLoopPlay = false;
    sPvZoom = 2;  // 50 NM around the airport
    sPvLat = sc.all[size_t(k)].lat, sPvLon = sc.all[size_t(k)].lon;
    const View c = PrevView(sc);
    sPvLat = c.cLat, sPvLon = c.cLon;
    Log("Radar Station: quick start \"" + q.name + "\" - " + q.airport + ", " + DateStr(q.t) + " " + HhMm(q.t) +
        (q.maxRain ? ", maximum rain" : ""));
}

// A click on the preview at (px, py) inside the square: find both airports, pick the closest.
void MapClick(int px, int py) {
    Scen* sc = CurScen();
    if (!sc || sc->all.empty() || sc->frames.empty()) return;
    double lat, lon;
    PvLatLon(PrevView(*sc), px, py, lat, lon);
    sQs = -1;  // a map pick replaces the quick start (its time stays on the slider)
    // the previous pick's added rows go
    sc->airports.erase(std::remove_if(sc->airports.begin(), sc->airports.end(), [](const ScenAirport& a) { return a.picked; }),
                       sc->airports.end());
    sPick = MapPick{};
    sPick.on = true, sPick.lat = lat, sPick.lon = lon;
    double best = 1e9, bestP = 1e9;
    for (size_t i = 0; i < sc->all.size(); ++i) {
        const double d = NmBetween(lat, lon, sc->all[i].lat, sc->all[i].lon);
        if (d < best) best = d, sPick.any = int(i);
        if (sc->all[i].pft > 0 && d < bestP) bestP = d, sPick.paved = int(i);
    }
    sPick.anyNm = best, sPick.pavedNm = bestP;
    ++sPickSerial;
    ChoosePick(*sc, false);
    if (sPick.any >= 0) {
        const MapAp& a = sc->all[size_t(sPick.any)];
        char b[240];
        std::snprintf(b, sizeof b, "Radar Station: map pick %.3f,%.3f -> closest %s (%s %d ft, %.1f NM), closest paved %s (%.1f NM)", lat, lon,
                      a.id.c_str(), a.surf.c_str(), a.ft, best, sPick.paved >= 0 ? sc->all[size_t(sPick.paved)].id.c_str() : "none", bestP);
        Log(b);
    }
}

// ---------------------------------------------------------------- the tab's window parts (chrome)
void BuildScenTab() {
    const Theme& t = T();
    Scen* sc = CurScen();
    GroupBox(10, kTop, 300, 150, "Scenario");
    if (!sc) {
        Note(24, kTop + 24, 270, "No scenarios installed (scenarios folder with scenario.json).");
        return;
    }
    // combo box: the scenario's label and a drop button
    Sunk(sChrome, 22, kTop + 22, 276, 26, t, t.well);
    Text(28, kTop + 27, sc->label, t.wellText);
    Btn(298 - 22, kTop + 24, 20, 22, kComboBtn, "v", sComboOpen);
    sButtons.push_back({22, kTop + 22, 276, 26, kComboBtn});
    Note(24, kTop + 58, 272, sc->title);
    char facts[160];
    std::set<std::string> evs;
    for (const ScenWarn& w : sc->warns) evs.insert(w.ev);
    std::snprintf(facts, sizeof facts, "%s to %s - %zu tornado warnings, %zu reported tornadoes, %zu damage paths",
                  HhMm(sc->start).c_str(), HhMm(sc->end).c_str(), evs.size(), sc->reports.size(), sc->damage.size());
    Note(24, kTop + 112, 272, facts);
    // quick starts: a chosen airport and time near a tornado (the start airport list's place, user 2026-12-10)
    const int ly = kTop + 160, listY = ly + 20, rowH = 44, boxH = 372;
    GroupBox(10, ly, 300, boxH, "Quick start");
    const int nq = int(sc->quick.size()), rows = std::min(nq, 6);
    if (nq > 0) {
        Sunk(sChrome, 20, listY, 280, rows * rowH + 8, t, t.well);
        for (int i = 0; i < rows; ++i) {
            const QuickStart& q = sc->quick[size_t(i)];
            const int ry = listY + 4 + i * rowH;
            const bool on = i == sQs;
            if (on) sChrome.Fill(23, ry, 274, rowH - 1, C(0, 0, 128));
            const float* col = on ? t.selText : t.wellText;
            std::string apName;
            for (const MapAp& m : sc->all)
                if (m.id == q.airport) apName = m.name;
            Text(30, ry + 5, Fit(q.name, 260), col, true);
            Text(30, ry + 23, Fit(DateStr(q.t) + " " + HhMm(q.t) + "  " + q.airport + " " + apName, 260), on ? t.selText : t.note);
            sButtons.push_back({23, ry, 274, rowH - 1, kQsRow0 + i});
        }
        Note(24, listY + rows * rowH + 16, 272, "Starts at that airport and time, close to a tornado. Or set your own time "
                                                "with the slider and right-click the map for an airport.");
    } else {
        Note(24, listY + 4, 272, "No quick starts for this scenario yet. Set the time with the slider and right-click the map "
                                 "to pick an airport (else the scenario starts at " + sc->airport + ").");
    }
    // map: zoom (wheel on the map zooms too; drag pans) and the radar on / off
    GroupBox(10, kTop + 542, 300, 74, "Map");
    static const char* kZl[] = {"Full", "100 NM", "50 NM", "25 NM"};
    for (int i = 0; i < kPvZooms; ++i) Btn(20 + i * 52, kTop + 562, 50, 28, kPvZoom0 + i, kZl[i], sPvZoom == i);
    Btn(238, kTop + 562, 62, 28, kPvRadar, "Radar", gSettings.scenShowRadar);
    // preview well, time controls
    Sunk(sChrome, kPrevX - 2, kPrevY - 2, kPrev + 4, kPrev + 4, t, C(0, 0, 0));
    Btn(kPrevX, kTimeY, 36, 28, kStepBack, "<", false);
    Btn(kPrevX + 40, kTimeY, 84, 28, kLoopPlay, sLoopPlay ? "Pause" : "Play loop", sLoopPlay);
    Btn(kPrevX + 128, kTimeY, 36, 28, kStepFwd, ">", false);
    // the time slider has its own little image (DrawScenTab), so moving it does not rebuild the whole window
    // right column: legend, start box
    const int rx = kPrevX + kPrev + 14, rw = kW - 10 - rx;
    GroupBox(rx, kTop, rw, 184, "Legend");
    auto swatch = [&](int y, u32 b1, u32 b2, u32 f1, u32 f2) {
        for (int j = 0; j < 16; ++j)
            for (int i = 0; i < 22; ++i) {
                const bool first = i * 16 + j * 22 < 16 * 22, edge = i < 2 || j < 2 || i > 19 || j > 13;
                sChrome.Put(rx + 14 + i, y + j, edge ? (first ? b1 : b2) : (first ? f1 : f2));
            }
    };
    auto mix = [&](u32 c, int a) {
        const u32 bg = t.face;
        return C((R(c) * a + R(bg) * (255 - a)) / 255, (G(c) * a + G(bg) * (255 - a)) / 255, (B(c) * a + B(bg) * (255 - a)) / 255);
    };
    swatch(kTop + 22, C(255, 32, 32), C(255, 32, 32), mix(C(255, 0, 0), 31), mix(C(255, 0, 0), 31));
    Text(rx + 44, kTop + 23, "Tornado warning", t.text);
    swatch(kTop + 46, C(255, 255, 255), C(255, 32, 32), mix(C(255, 255, 255), 64), mix(C(255, 0, 0), 38));
    Text(rx + 44, kTop + 47, "TOR OBSERVED", t.text);
    auto tri = [&](int cx, int cy, u32 fill, u32 edge) {
        for (int j = -6; j <= 6; ++j) {
            const int half = (6 - j) * 7 / 12;
            for (int i = -half; i <= half; ++i)
                sChrome.Put(cx + i, cy + j, (i == -half || i == half || j == -6) ? edge : fill);
        }
    };
    tri(rx + 25, kTop + 78, C(255, 32, 32), C(255, 255, 255));
    Text(rx + 44, kTop + 71, "Reported tornado (last 20 min)", t.text);
    tri(rx + 25, kTop + 102, C(122, 0, 0), C(180, 180, 180));
    Text(rx + 44, kTop + 95, "Reported tornado (earlier)", t.text);
    // damage path: one short bar per rating, EF0 to EF5
    for (int e = 0; e <= 5; ++e) {
        const int bx = rx + 14 + e * 26;
        sChrome.Fill(bx, kTop + 121, 24, 8, C(0, 0, 0));
        sChrome.Fill(bx + 1, kTop + 122, 22, 6, EfColour(e));
        Text(bx + 8, kTop + 130, std::to_string(e), t.note);
    }
    Text(rx + 14 + 6 * 26 + 6, kTop + 119, "Damage path (EF)", t.text);
    Text(rx + 44, kTop + 147, "Start airport", t.text);
    AirportMark(sChrome, rx + 175, kTop + 154, 360, 1);
    Text(rx + 192, kTop + 147, "Airport, 5,000 ft+ runway", t.text);
    for (int a = 0; a < 360; a += 3)
        sChrome.Put(rx + 25 + int(6 * std::cos(a * kPi / 180)), kTop + 154 + int(6 * std::sin(a * kPi / 180)), t.dark == C(0, 0, 0) ? C(230, 230, 230) : C(0, 0, 0));
    Note(rx + 14, kTop + 166, rw - 28, "Reports: storm reports via IEM. Paths: NWS damage surveys.");
    const int sy = kH - 36 - 232;
    {  // Map pick: the closest airport and the closest paved airport to a spot clicked on the map
        const int py = kTop + 196, ph = sy - 12 - py;
        GroupBox(rx, py, rw, ph, "Map pick");
        const ScenAirport* cur = CurAirport(*sc);
        auto row = [&](int y, int id, const std::string& what, const MapAp& m, bool paved, double nmv) {
            const int ft = paved ? m.pft : m.ft;
            const std::string surf = paved ? m.psurf : m.surf;
            const bool on = cur && cur->id == m.id && (!paved || cur->surf == "asphalt" || cur->surf == "concrete");
            Check(rx + 14, y, id, Fit(what + m.id + " " + m.name, rw - 60), on, true);
            char b[160];
            std::snprintf(b, sizeof b, "%s runway, %s ft, %.1f NM from the spot", Cap(surf.empty() ? "unknown" : surf).c_str(),
                          FtStr(ft).c_str(), nmv);
            Text(rx + 34, y + 18, b, t.note);
        };
        if (!sPick.on || sPick.any < 0) {
            Note(rx + 14, py + 24, rw - 28, "Right-click anywhere on the map to find the closest airport and the closest airport with a paved runway to that spot. Scroll to zoom, drag to move the map.");
        } else {
            const MapAp& a = sc->all[size_t(sPick.any)];
            row(py + 26, kPickAny, "Closest: ", a, false, sPick.anyNm);
            if (sPick.paved < 0) {
                Note(rx + 34, py + 80, rw - 48, "No airport with a paved runway in this scenario's area.");
            } else if (sPick.paved == sPick.any && a.surf == a.psurf && a.ft == a.pft) {
                Note(rx + 34, py + 80, rw - 48, "It is also the closest airport with a paved runway.");
            } else {
                row(py + 80, kPickPaved, "Closest paved: ", sc->all[size_t(sPick.paved)], true, sPick.pavedNm);
            }
            Note(rx + 14, py + ph - 38, rw - 28, "Right-click the map again to pick another spot.");
        }
    }
    GroupBox(rx, sy, rw, 232, "Start");
    Note(rx + 14, sy + 116, rw - 28, "Loads your current aircraft on the airport's longest runway and sets X-Plane's date and time. The scenario then plays in real time.");
    Btn(rx + 14, sy + 176, rw - 28, 44, kPlayScen, "Play Scenario", false);
    // the drop-down list, over everything (its rows are checked first)
    if (sComboOpen) {
        const int dy = kTop + 48, dh = int(sScens.size()) * 24 + 6;
        // text is drawn after the window image, so whatever would show through the open list is left out
        sTexts.erase(std::remove_if(sTexts.begin(), sTexts.end(),
                                    [&](const TextItem& it) {
                                        const int w = it.center ? it.w : TextW(it.s);
                                        return it.x < 22 + 276 && it.x + w > 22 && it.y + FontH() > dy && it.y < dy + dh;
                                    }),
                     sTexts.end());
        Raised(sChrome, 22, dy, 276, dh, t);
        std::vector<Button> rows;
        for (size_t i = 0; i < sScens.size(); ++i) {
            const int ry = dy + 3 + int(i) * 24;
            if (int(i) == sScenSel) sChrome.Fill(25, ry, 270, 23, C(0, 0, 128));
            Text(30, ry + 4, sScens[i].label, int(i) == sScenSel ? t.selText : t.text);
            rows.push_back({25, ry, 270, 23, kScenRow0 + int(i)});
        }
        sButtons.insert(sButtons.begin(), rows.begin(), rows.end());
    }
}

// ---------------------------------------------------------------- the preview scope
void BuildPreview(Scen& sc, double t, bool flashOn) {
    sPrev.Resize(kPrev, kPrev);
    std::fill(sPrev.px.begin(), sPrev.px.end(), C(0, 0, 0));
    sPrevTexts.clear();
    if (sc.frames.empty()) return;
    // fit the scenario's radar box into the square
    const double latS = sc.grid.latN - sc.grid.ny * sc.grid.dLat, lonE = sc.grid.lonW + sc.grid.nx * sc.grid.dLon;
    const View v = PrevView(sc);
    auto X = [&](double lon) { return kPrev / 2.0 + (lon - v.cLon) * v.ppLon; };
    auto Y = [&](double lat) { return kPrev / 2.0 - (lat - v.cLat) * v.ppLat; };
    // radar: the scan at t
    const std::string path = (fs::u8path(gPluginDir) / "scenarios" / fs::u8path(sc.name) / "radar" / fs::u8path(sc.frames[size_t(sScenIdx)].second)).u8string();
    if (path != sPrevPath) {
        std::string err;
        int w = 0, h = 0;
        std::vector<uint8_t> px;
        if (radar::ReadPng8(path, w, h, px, err)) sPrevPx.swap(px), sPrevW = w, sPrevH = h;
        else sPrevPx.clear();
        for (int k = 0; k < 256; ++k) sPrevLut[k] = k ? DbzColour(k * sc.grid.scale + sc.grid.offset) : 0;
        sPrevPath = path;
    }
    if (!sPrevPx.empty() && gSettings.scenShowRadar)  // the map's Radar button
        for (int j = 0; j < kPrev; ++j) {
            const double lat = v.cLat - (j + 0.5 - kPrev / 2.0) / v.ppLat;
            const int r = int(std::floor((sc.grid.latN - lat) / sc.grid.dLat + 0.5));
            if (r < 0 || r >= sPrevH) continue;
            for (int i = 0; i < kPrev; ++i) {
                const double lon = v.cLon + (i + 0.5 - kPrev / 2.0) / v.ppLon;
                const int c = int(std::floor((lon - sc.grid.lonW) / sc.grid.dLon + 0.5));
                if (c < 0 || c >= sPrevW) continue;
                const uint8_t b = sPrevPx[size_t(r) * sPrevW + c];
                if (b && sPrevLut[b]) sPrev.px[size_t(j) * kPrev + i] = sPrevLut[b];
            }
        }
    // county and state lines
    for (int pass = 0; pass < 2; ++pass)
        for (const Line& l : sLines) {
            if (l.kind != pass || l.la1 < latS || l.la0 > sc.grid.latN || l.lo1 < sc.grid.lonW || l.lo0 > lonE) continue;
            const u32 c = pass ? C(255, 242, 122) : C(232, 208, 0);
            for (size_t k = 2; k + 1 < l.p.size(); k += 2) sPrev.Line(X(l.p[k - 1]), Y(l.p[k - 2]), X(l.p[k + 1]), Y(l.p[k]), c, pass ? 2 : 1);
        }
    // warnings in force at t: each event's newest product
    std::map<std::string, const ScenWarn*> cur;
    for (const ScenWarn& w : sc.warns)
        if (w.b <= t && t < w.e && w.st != "CAN" && w.st != "EXP" && (!cur[w.ev] || cur[w.ev]->b < w.b)) cur[w.ev] = &w;
    int inForce = 0;
    for (const auto& kv : cur) {
        if (!kv.second) continue;
        ++inForce;
        const ScenWarn& w = *kv.second;
        std::vector<std::pair<double, double>> p;
        for (const LatLon& q : w.poly) p.push_back({X(q.second), Y(q.first)});
        const bool lit = flashOn && w.hot;
        sPrev.FillPoly(p, lit ? C(255, 255, 255, 77) : w.hot ? C(255, 0, 0, 77) : C(255, 0, 0, 31));
        for (size_t k = 0; k < p.size(); ++k)
            sPrev.Line(p[k].first, p[k].second, p[(k + 1) % p.size()].first, p[(k + 1) % p.size()].second, lit ? C(255, 255, 255) : C(255, 32, 32), 2);
    }
    // airports with a runway over 5,000 ft: a dot over the whole area, the mark at 100 NM, mark and code at 50 / 25 NM
    for (const MapAp& a : sc.all) {
        if (a.ft <= kBigRunwayFt) continue;
        const double x = X(a.lon), y = Y(a.lat);
        if (x < -10 || y < -10 || x > kPrev + 10 || y > kPrev + 10) continue;
        AirportMark(sPrev, x, y, RunwayHdg(a.e1), sPvZoom >= 1 ? 1 : 0);
    }
    // damage paths: as far as each tornado had got at t (black edge, then the rating's colour)
    int paths = 0;
    for (const ScenDamage& d : sc.damage) {
        if (t < d.b) continue;
        ++paths;
        const double upto = d.pts.back().km * std::clamp((t - d.b) / (d.e - d.b), 0.0, 1.0);
        const double wPx = d.widthYd * 0.0009144 / 111.32 * v.ppLat;  // the path's real width at this zoom
        const int th = std::max(3, int(std::lround(wPx)));
        for (int pass = 0; pass < 2; ++pass)
            for (size_t k = 0; k + 1 < d.pts.size() && d.pts[k].km < upto; ++k) {
                const ScenPathPt &a = d.pts[k], &b = d.pts[k + 1];
                const double f = b.km > a.km ? std::min(1.0, (upto - a.km) / (b.km - a.km)) : 1.0;
                const double lat = a.lat + (b.lat - a.lat) * f, lon = a.lon + (b.lon - a.lon) * f;
                sPrev.Line(X(a.lon), Y(a.lat), X(lon), Y(lat), pass ? EfColour(a.ef) : C(0, 0, 0), pass ? th : th + 2);
            }
    }
    // reported tornadoes so far
    int reported = 0;
    for (const ScenReport& r : sc.reports) {
        if (r.t > t + 60) continue;
        ++reported;
        const bool fresh = t - r.t < 20 * 60;
        const int cx = int(X(r.lon)), cy = int(Y(r.lat));
        for (int j = -6; j <= 6; ++j) {
            const int half = (6 - j) * 7 / 12;
            for (int i = -half; i <= half; ++i) {
                const bool edge = i == -half || i == half || j == -6;
                sPrev.Put(cx + i, cy + j, edge ? (fresh ? C(255, 255, 255) : C(180, 180, 180)) : (fresh ? C(255, 32, 32) : C(122, 0, 0)));
            }
        }
    }
    // map pick: the spot clicked (cross) and the pick that is not the start airport (small grey ring)
    if (sPick.on) {
        const int cx = int(X(sPick.lon)), cy = int(Y(sPick.lat));
        for (int d = -6; d <= 6; ++d)
            if (std::abs(d) > 1) sPrev.Put(cx + d, cy, C(0, 255, 255)), sPrev.Put(cx, cy + d, C(0, 255, 255));
        const ScenAirport* cur = CurAirport(sc);
        for (int k : {sPick.any, sPick.paved}) {
            if (k < 0 || k >= int(sc.all.size()) || (cur && cur->id == sc.all[size_t(k)].id)) continue;
            const MapAp& m = sc.all[size_t(k)];
            const double ax = X(m.lon), ay = Y(m.lat);
            for (int a = 0; a < 360; a += 3) sPrev.Put(int(ax + 5 * std::cos(a * kPi / 180)), int(ay + 5 * std::sin(a * kPi / 180)), C(170, 170, 170));
            sPrevTexts.push_back({int(ax) + 8, int(ay) - 7, m.id, kGrey});
        }
    }
    // start airport
    if (const ScenAirport* ap = CurAirport(sc)) {
        const double ax = X(ap->lon), ay = Y(ap->lat);
        for (int a = 0; a < 360; a += 2) {
            sPrev.Put(int(ax + 7 * std::cos(a * kPi / 180)), int(ay + 7 * std::sin(a * kPi / 180)), C(255, 255, 255));
            sPrev.Put(int(ax + 6 * std::cos(a * kPi / 180)), int(ay + 6 * std::sin(a * kPi / 180)), C(255, 255, 255));
        }
        sPrev.Fill(int(ax) - 1, int(ay) - 1, 3, 3, C(255, 255, 255));
        sPrevTexts.push_back({int(ax) + 10, int(ay) - 7, ap->id, kWhite, true});
    }
    if (sPvZoom >= 2) {  // airport codes where the start airport / map pick labels leave room
        std::vector<std::array<int, 4>> boxes;
        for (const TextItem& it : sPrevTexts) boxes.push_back({it.x, it.y, it.x + TextW(it.s), it.y + FontH()});
        boxes.push_back({0, 0, kPrev, 24});  // the header line
        for (const MapAp& a : sc.all) {
            if (a.ft <= kBigRunwayFt) continue;
            const int x = int(X(a.lon)) + 8, y = int(Y(a.lat)) - FontH() / 2 - 1;
            if (PlaceLabel(boxes, x, y, a.id, kPrev, kPrev, 0)) sPrevTexts.push_back({x, y, a.id, kAirportText});
        }
    }
    sPrevTexts.erase(std::remove_if(sPrevTexts.begin(), sPrevTexts.end(),
                                    [](const TextItem& it) { return it.x < 0 || it.y < 0 || it.x > kPrev - 30 || it.y > kPrev - 14; }),
                     sPrevTexts.end());
    char top[128];
    std::snprintf(top, sizeof top, "PREVIEW  %s  %d TOR WARNING%s  %d REPORTED", HhMm(t).c_str(), inForce, inForce == 1 ? "" : "S", reported);
    sPrevTexts.push_back({8, 6, top, kGreen});
}

// ---------------------------------------------------------------- Play Scenario
// The flight: current aircraft (and livery), runway start on the longest runway, the chosen moment, real weather.
std::string AircraftRelPath(std::string& livery) {
    char name[512] = {}, path[2048] = {};
    XPLMGetNthAircraftModel(0, name, path);
    std::string p = path, root = gSystemDir;
    std::replace(p.begin(), p.end(), '\\', '/');
    std::replace(root.begin(), root.end(), '\\', '/');
    if (!root.empty() && root.back() != '/') root += '/';
    if (p.compare(0, root.size(), root) == 0) p = p.substr(root.size());
    livery.clear();
    static XPLMDataRef lv = XPLMFindDataRef("sim/aircraft/view/acf_livery_path");
    if (lv) {
        char buf[1024] = {};
        XPLMGetDatab(lv, buf, 0, sizeof buf - 1);
        std::string l = buf;
        std::replace(l.begin(), l.end(), '\\', '/');
        const size_t k = l.find("liveries/");
        if (k != std::string::npos) {
            livery = l.substr(k + 9);
            while (!livery.empty() && livery.back() == '/') livery.pop_back();
            if (livery.find('/') != std::string::npos) livery = livery.substr(0, livery.find('/'));
        }
    }
    return p;
}

std::string JsonEsc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        o += c;
    }
    return o;
}

typedef int (*InitFlightFn)(const char*);

// A new flight: the current aircraft (and livery) on runway end `rwy` of airport `apId`, engines running, real
// weather, at day of year `yday` (0 = 1 Jan) and `hours` UTC. XPLMInitFlight (X-Plane 12.4+); returns false if it
// had to fall back to XPLMPlaceUserAtAirport (then the caller sets the date and time itself after loading).
bool StartFlight(const std::string& apId, const std::string& rwy, int yday, double hours) {
    std::string livery;
    const std::string acf = AircraftRelPath(livery);
    auto init = reinterpret_cast<InitFlightFn>(XPLMFindSymbol("XPLMInitFlight"));
    if (init && !rwy.empty()) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            char json[2048];
            std::snprintf(json, sizeof json,
                          "{\"aircraft\":{\"path\":\"%s\"%s},\"runway_start\":{\"airport_id\":\"%s\",\"runway\":\"%s\"},"
                          "\"gmt_time\":{\"day_of_year\":%d,\"time_in_24_hours\":%.4f},\"weather\":\"use_real_weather\"%s}",
                          JsonEsc(acf).c_str(), livery.empty() ? "" : (",\"livery\":\"" + JsonEsc(livery) + "\"").c_str(),
                          JsonEsc(apId).c_str(), JsonEsc(rwy).c_str(), yday, hours,
                          attempt == 0 ? ",\"engine_status\":{\"all_engines\":{\"running\":true}}" : "");
            const int r = init(json);
            if (r == 0) {
                Log(std::string("Radar Station: new flight started (") + (attempt == 0 ? "engines running" : "engines off") + ")");
                return true;
            }
            Log("Radar Station: X-Plane refused the new flight (XPLMInitFlight result " + std::to_string(r) + "): " + json);
            if (r != 1) break;  // not a format problem: no point retrying without the engine part
        }
    } else {
        Log("Radar Station: XPLMInitFlight not available (X-Plane before 12.4?) - placing the aircraft at the airport instead");
    }
    XPLMPlaceUserAtAirport(apId.c_str());
    return false;
}

void PlayScenario(const Scen& sc, const ScenAirport& ap, double t) {
    const std::time_t ts = std::time_t(t);
    std::tm tm{};
#if IBM
    gmtime_s(&tm, &ts);
#else
    gmtime_r(&ts, &tm);
#endif
    const double hours = tm.tm_hour + tm.tm_min / 60.0 + tm.tm_sec / 3600.0;
    sPendScen = sc.name;
    sPendT = t;
    sPendWait = -1;
    sPendGiveUp = 0;
    char msg[256];
    std::snprintf(msg, sizeof msg, "Radar Station: Play Scenario %s at %s, %s %s", sc.name.c_str(), ap.id.c_str(), DateStr(t).c_str(),
                  HhMm(t).c_str());
    Log(msg);
    // fallback: the aircraft is put at the airport; the clock is set when it has loaded (RadarWinUpdate)
    if (!StartFlight(ap.id, ap.runways.empty() ? std::string() : ap.runways[0], tm.tm_yday, hours)) sPendWait = -2;
}

// After the new flight has loaded: (fallback) set the date and time, then start the scenario on X-Plane's clock.
void StartPendingScenario() {
    if (sPendLive) {  // a spawn in live mode: live mode starts again around the new spot
        sPendLive = false;
        Log("Radar Station: spawned flight loaded - restarting live mode here");
        LiveModeStart(false);
        sChromeKey.clear();
        return;
    }
    if (sPendScen.empty()) return;
    static XPLMDataRef day = XPLMFindDataRef("sim/time/local_date_days"), zulu = XPLMFindDataRef("sim/time/zulu_time_sec");
    const std::time_t ts = std::time_t(sPendT);
    std::tm tm{};
#if IBM
    gmtime_s(&tm, &ts);
#else
    gmtime_r(&ts, &tm);
#endif
    // X-Plane's clock is checked (and set if needed: fallback path, or a sim that did not take the time)
    const double want = tm.tm_hour * 3600.0 + tm.tm_min * 60.0 + tm.tm_sec;
    if (zulu && std::fabs(XPLMGetDataf(zulu) - want) > 120) {
        if (day) XPLMSetDatai(day, tm.tm_yday);
        XPLMSetDataf(zulu, float(want));
        Log("Radar Station: X-Plane's date and time set to " + DateStr(sPendT) + " " + HhMm(sPendT));
    }
    const std::string name = sPendScen;
    sPendScen.clear();
    if (ScenarioModeStart(name, false)) {
        Log("Radar Station: scenario " + name + " started");
        PreviewSetMaxRain(sPendMaxRain);  // a quick start with maximum rain (after the start: a stop clears it)
        // every scenario's start applies its storms at once 20 s in (user, 2026-12-11: X-Plane's regenerate command no
        // longer redraws them); scenarios/<name>/weather.json "start_apply_now": false turns it off for one scenario
        JVal wj;
        const std::string wt = ReadAll(fs::u8path(gPluginDir) / "scenarios" / fs::u8path(name) / "weather.json");
        const bool off = !wt.empty() && JParser(wt).Parse(wj) && wj["start_apply_now"].type != JVal::Null &&
                         !wj["start_apply_now"].truthy();
        PreviewSetStartApplyNow(!off);
    }
    sPendMaxRain = false;
    sTab = 0;  // back to the radar
    sChromeKey.clear();
}

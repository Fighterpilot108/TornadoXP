// TornadoXP Radar Station - "Spawn at airport" on the Radar tab (included by radarwin.cpp after radarwin_scen.inc,
// inside its anonymous namespace).
//
// Right-click the scope: the closest airport to that spot and the closest airport with a paved runway (asphalt or
// concrete) are shown in the left column's "Spawn at airport" box and marked on the scope. "Spawn aircraft" starts a
// new flight there (current aircraft, longest runway - or longest paved runway for the paved pick - engines running,
// real weather, the sim's current date and time). A running scenario carries on at the same moment; live mode is
// restarted around the new spot (its radar area is centred on the aircraft at Go Live).
// Data: map/airports.txt (tools/make_airports.py, X-Plane's apt.dat): every land airport in the radar area.

std::vector<MapAp> sAirports;
bool sAirportsLoaded = false;
void LoadAirports() {
    if (sAirportsLoaded) return;
    sAirportsLoaded = true;
    std::ifstream f(fs::u8path(gPluginDir) / "map" / "airports.txt", std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> c;
        size_t p = 0;
        for (size_t e; (e = line.find('\t', p)) != std::string::npos; p = e + 1) c.push_back(line.substr(p, e - p));
        c.push_back(line.substr(p));
        if (c.size() < 12) continue;
        MapAp m;
        m.id = c[0], m.name = c[1], m.lat = std::atof(c[2].c_str()), m.lon = std::atof(c[3].c_str());
        m.ft = std::atoi(c[4].c_str()), m.surf = c[5], m.e1 = c[6], m.e2 = c[7];
        m.pft = std::atoi(c[8].c_str()), m.psurf = c[9], m.pe1 = c[10], m.pe2 = c[11];
        sAirports.push_back(std::move(m));
    }
    Log("Radar Station: " + std::to_string(sAirports.size()) + " airports for Spawn at airport");
}

// the Radar scope's airports over 5,000 ft (marks, then their codes): a dot at 250 NM, the mark at 100 NM, the mark
// and its code at 50 / 25 NM
void DrawBigAirports(const View& v, bool labels) {
    LoadAirports();
    const int r = gSettings.rangeIdx;
    if (labels && r > 1) return;
    std::vector<std::array<int, 4>> boxes;
    if (labels)
        for (const TextItem& it : sScopeTexts) boxes.push_back({it.x, it.y, it.x + TextW(it.s), it.y + FontH()});
    for (const MapAp& a : sAirports) {
        if (a.ft <= kBigRunwayFt) continue;
        const double x = v.X(a.lon), y = v.Y(a.lat);
        if (x < -10 || y < -10 || x > kScope + 10 || y > kScope + 10) continue;
        if (!labels) AirportMark(sScopeSurf, x, y, RunwayHdg(a.e1), r >= 3 ? 0 : 1);
        else if (PlaceLabel(boxes, int(x) + 8, int(y) - FontH() / 2 - 1, a.id, kScope, kScope, 26))
            sScopeTexts.push_back({int(x) + 8, int(y) - FontH() / 2 - 1, a.id, kAirportText});
    }
}

struct SpawnPick {
    bool on = false;
    double lat = 0, lon = 0;     // the spot right-clicked
    int any = -1, paved = -1;    // index into sAirports
    bool usePaved = false;       // which of the two is chosen
};
SpawnPick sSpawn;
int sSpawnSerial = 0;            // bumps on every change (chrome + scope keys)

// right-click on the scope at (lat, lon)
void SpawnPickAt(double lat, double lon) {
    LoadAirports();
    sSpawn = SpawnPick{};
    sSpawn.on = true, sSpawn.lat = lat, sSpawn.lon = lon;
    double best = 1e9, bestP = 1e9;
    for (size_t i = 0; i < sAirports.size(); ++i) {
        const double d = NmBetween(lat, lon, sAirports[i].lat, sAirports[i].lon);
        if (d < best) best = d, sSpawn.any = int(i);
        if (sAirports[i].pft > 0 && d < bestP) bestP = d, sSpawn.paved = int(i);
    }
    ++sSpawnSerial;
    if (sSpawn.any >= 0) {
        char b[220];
        std::snprintf(b, sizeof b, "Radar Station: spawn pick %.3f,%.3f -> closest %s (%.1f NM), closest paved %s (%.1f NM)", lat, lon,
                      sAirports[size_t(sSpawn.any)].id.c_str(), best,
                      sSpawn.paved >= 0 ? sAirports[size_t(sSpawn.paved)].id.c_str() : "none", bestP);
        Log(b);
    }
}

const MapAp* SpawnChosen() {
    if (!sSpawn.on) return nullptr;
    const int k = sSpawn.usePaved ? sSpawn.paved : sSpawn.any;
    return k >= 0 && k < int(sAirports.size()) ? &sAirports[size_t(k)] : nullptr;
}

// "Spawn aircraft": a new flight at the chosen airport, at the sim's current date and time
void SpawnAircraft() {
    const MapAp* m = SpawnChosen();
    if (!m || !sPendScen.empty() || sPendLive) return;
    const bool paved = sSpawn.usePaved || (m->pft > 0 && m->pft >= m->ft);
    const std::string rwy = paved ? m->pe1 : m->e1;
    int yday;
    double hours;
    if (FeedRunning()) {  // the feed's clock (scenario or live)
        const double t = NowT();
        const std::time_t ts = std::time_t(t);
        std::tm tm{};
#if IBM
        gmtime_s(&tm, &ts);
#else
        gmtime_r(&ts, &tm);
#endif
        yday = tm.tm_yday, hours = tm.tm_hour + tm.tm_min / 60.0 + tm.tm_sec / 3600.0;
        if (FeedScenario() && !FeedLive()) sPendScen = FeedScenarioName(), sPendT = t;  // carries on at this moment
        else if (FeedLive()) sPendLive = true;                                         // restarted around the new spot
    } else {
        static XPLMDataRef day = XPLMFindDataRef("sim/time/local_date_days"), zulu = XPLMFindDataRef("sim/time/zulu_time_sec");
        yday = day ? XPLMGetDatai(day) : 0;
        hours = (zulu ? XPLMGetDataf(zulu) : 0.0f) / 3600.0;
    }
    sPendWait = -1;
    sPendGiveUp = 0;
    Log("Radar Station: Spawn aircraft at " + m->id + " runway " + rwy + " (" + (paved ? m->psurf : m->surf) + ")" +
        (sPendLive ? ", live mode restarts there" : !sPendScen.empty() ? ", scenario carries on" : ""));
    if (!StartFlight(m->id, rwy, yday, hours) && !sPendScen.empty()) sPendWait = -2;
}

// left column box, between "Show on scope" and "Display" (y = its top)
void BuildSpawnBox(int y) {
    const Theme& t = T();
    GroupBox(kLeftX, y, kLeftW, 172, "Spawn at airport");
    const MapAp* cur = SpawnChosen();
    if (!sSpawn.on || sSpawn.any < 0) {
        Note(kLeftX + 12, y + 22, kLeftW - 24, "Right-click the map to find an airport to spawn at.");
    } else {
        auto row = [&](int ry, int id, const MapAp& m, bool paved, const char* what) {
            Check(kLeftX + 12, ry, id, Fit(m.id + " " + m.name, kLeftW - 46), cur == &m && sSpawn.usePaved == paved, true);
            const std::string surf = paved ? m.psurf : m.surf;
            Text(kLeftX + 32, ry + 17, Fit(std::string(what) + Cap(surf.empty() ? "unknown" : surf) + ", " +
                                               FtStr(paved ? m.pft : m.ft) + " ft", kLeftW - 40), t.note);
        };
        const MapAp& a = sAirports[size_t(sSpawn.any)];
        row(y + 24, kSpawnAny, a, false, "Closest: ");
        if (sSpawn.paved < 0) Note(kLeftX + 32, y + 68, kLeftW - 40, "No paved airport nearby.");
        else if (sSpawn.paved == sSpawn.any && a.surf == a.psurf && a.ft == a.pft) Note(kLeftX + 32, y + 68, kLeftW - 40, "It is also the closest paved.");
        else row(y + 68, kSpawnPaved, sAirports[size_t(sSpawn.paved)], true, "Paved: ");
    }
    const bool busy = !sPendScen.empty() || sPendLive;
    Btn(kLeftX + 10, y + 132, kLeftW - 20, 30, kSpawn, busy ? "Loading..." : "Spawn aircraft", busy);
}

// on the scope: the spot (cyan cross), the chosen airport (white ring + ID), the other pick (grey ring + ID)
void DrawSpawnOnScope(const View& v) {
    if (!sSpawn.on) return;
    const int cx = int(v.X(sSpawn.lon)), cy = int(v.Y(sSpawn.lat));
    for (int d = -6; d <= 6; ++d)
        if (std::abs(d) > 1) sScopeSurf.Put(cx + d, cy, C(0, 255, 255)), sScopeSurf.Put(cx, cy + d, C(0, 255, 255));
    const MapAp* cur = SpawnChosen();
    for (int k : {sSpawn.any, sSpawn.paved}) {
        if (k < 0 || k >= int(sAirports.size())) continue;
        const MapAp& m = sAirports[size_t(k)];
        const bool on = cur == &m;
        const double ax = v.X(m.lon), ay = v.Y(m.lat);
        const u32 c = on ? C(255, 255, 255) : C(170, 170, 170);
        for (int a = 0; a < 360; a += 2) {
            sScopeSurf.Put(int(ax + 7 * std::cos(a * kPi / 180)), int(ay + 7 * std::sin(a * kPi / 180)), c);
            if (on) sScopeSurf.Put(int(ax + 6 * std::cos(a * kPi / 180)), int(ay + 6 * std::sin(a * kPi / 180)), c);
        }
        if (on) sScopeSurf.Fill(int(ax) - 1, int(ay) - 1, 3, 3, c);
        if (ax > -20 && ax < kScope - 30 && ay > 0 && ay < kScope - 14)
            sScopeTexts.push_back({int(ax) + 10, int(ay) - 7, m.id, on ? kWhite : kGrey});
    }
}

// TornadoXP - our layer in X-Plane's own map (the Map window and the IOS map).
//
// Radar is X-Plane's built-in NEXRAD layer, which draws X-Plane's weather: our storms. On top we draw, in
// feed mode: warning polygons (dashed: red, magenta for PDS / emergency, grey for 10 min after they end),
// each tornado (triangle coloured by EF, hollow while roping out), storm centres with a motion arrow (30 min
// of travel), track trails, optional storm-cell outlines and simulator truth markers, and a label per storm.
// Only X-Plane's icon and label calls are used (no OpenGL of our own): lines are chains of rotated dash icons
// from map/icons.png (tools/gen_map_icons.py).
#include "tornadoxp.h"

#include "XPLMMap.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace tx {

namespace {
constexpr double kPi = 3.14159265358979;
XPLMMapLayerID sLayer[2] = {nullptr, nullptr};  // map window, IOS
std::string sSheet;
const char* kEfMph[6] = {"65-85 mph", "86-110 mph", "111-135 mph", "136-165 mph", "166-200 mph", "200+ mph"};

struct Ctx {
    XPLMMapLayerID layer;
    XPLMMapProjectionID proj;
    float mpu;  // map units per UI pixel
    float l = -1e30f, b = -1e30f, r = 1e30f, t = 1e30f;  // visible map area (+ a margin): nothing drawn outside it
};

Ctx MakeCtx(XPLMMapLayerID layer, XPLMMapProjectionID proj, float mpu, const float* ltrb) {
    Ctx c{layer, proj, mpu};
    if (ltrb) {
        const float m = 40 * mpu;  // icons straddling the edge still show
        c.l = std::min(ltrb[0], ltrb[2]) - m;
        c.r = std::max(ltrb[0], ltrb[2]) + m;
        c.b = std::min(ltrb[1], ltrb[3]) - m;
        c.t = std::max(ltrb[1], ltrb[3]) + m;
    }
    return c;
}
bool Visible(const Ctx& c, float x, float y) { return x >= c.l && x <= c.r && y >= c.b && y <= c.t; }

void Icon(const Ctx& c, int col, int row, float x, float y, float rotDeg, float sizePx) {
    if (!Visible(c, x, y)) return;  // off screen (zoomed in, the outlook outlines run far past the edges)
    const int t = Tune("map.t_from_top", 0) > 0.5f ? row : 7 - row;  // sheet rows counted from the bottom
    XPLMDrawMapIconFromSheet(c.layer, sSheet.c_str(), col, t, 8, 8, x, y, xplm_MapOrientation_UI,
                             rotDeg * Tune("map.rot_sign", 1), sizePx * c.mpu);
}

// dashed line between two map points
void Dashes(const Ctx& c, float x0, float y0, float x1, float y1, int col, float gapPx = 9, float sizePx = 12, int row = 1) {
    const float dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    if (len <= 0) return;
    // only the part of the segment on screen (Liang-Barsky clip to the visible area): zoomed in, one outlook
    // edge spans thousands of dashes, nearly all off screen. The dashes keep their places along the whole
    // segment, so they do not crawl while the map is panned.
    float t0 = 0, t1 = 1;
    const float p[4] = {-dx, dx, -dy, dy}, q[4] = {x0 - c.l, c.r - x0, y0 - c.b, c.t - y0};
    for (int k = 0; k < 4; ++k) {
        if (p[k] == 0) {
            if (q[k] < 0) return;  // parallel to that edge and outside it
            continue;
        }
        const float u = q[k] / p[k];
        if (p[k] < 0) t0 = std::max(t0, u);
        else t1 = std::min(t1, u);
        if (t0 > t1) return;
    }
    const int n = std::clamp(int(len / (gapPx * c.mpu)), 1, 1000000);
    const float ang = float(std::atan2(dx, dy) * 180.0 / kPi);  // clockwise from map +Y (screen up)
    const int i0 = std::max(0, int(std::ceil(t0 * n - 0.5f))), i1 = std::min(n - 1, int(std::floor(t1 * n - 0.5f)));
    for (int i = i0; i <= i1 && i - i0 < 2000; ++i) {  // a visible stretch never needs more than that
        const float t = (i + 0.5f) / n;
        Icon(c, col, row, x0 + dx * t, y0 + dy * t, ang, sizePx);
    }
}

void Polygon(const Ctx& c, const std::vector<LatLon>& poly, int col, int row = 1, float gapPx = 9, float sizePx = 12) {
    for (size_t i = 0; i < poly.size(); ++i) {
        const LatLon& a = poly[i];
        const LatLon& b = poly[(i + 1) % poly.size()];
        float x0, y0, x1, y1;
        XPLMMapProject(c.proj, a.first, a.second, &x0, &y0);
        XPLMMapProject(c.proj, b.first, b.second, &x1, &y1);
        Dashes(c, x0, y0, x1, y1, col, gapPx, sizePx, row);
    }
}

// SPC tornado outlook in force: outlines in SPC's colours (icons row 3), CIG areas black
void Outlook(const Ctx& c, double now) {
    const auto* areas = OutlookAreas(now);
    if (!areas) return;
    static const float kProb[7] = {0.02f, 0.05f, 0.10f, 0.15f, 0.30f, 0.45f, 0.60f};
    for (const OutlookArea& a : *areas) {
        int col = 7;  // CIG
        if (!a.cig) {
            col = 0;
            for (int k = 0; k < 7; ++k)
                if (a.prob + 1e-4f >= kProb[k]) col = k;
        }
        for (const auto& ring : a.rings) Polygon(c, ring, col, 3, a.cig ? 7.0f : 10.0f, 11.0f);
    }
}

const char* Compass8(float deg) {
    static const char* n[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    return n[int(std::fmod(deg + 382.5f, 360.0f) / 45.0f) % 8];
}

void IconsCb(XPLMMapLayerID layer, const float* ltrb, float, float mpu, XPLMMapStyle, XPLMMapProjectionID proj, void*) {
    if (!gState.feedMode) return;
    const Ctx c = MakeCtx(layer, proj, mpu, ltrb);
    const double now = FeedNow();
    if (gState.mapOutlook) Outlook(c, now);
    if (gState.mapEnded)
        for (const EndedPoly& e : StormsEndedPolys()) Polygon(c, e.poly, 2);
    for (const FeedWarning& w : FeedWarnings())
        if (w.Active(now)) Polygon(c, w.poly, w.pds || w.emergency ? 1 : 0);
    for (const Storm& s : StormList()) {
        float x, y;
        // track trail
        for (const LatLon& p : s.track) {
            XPLMMapProject(proj, p.first, p.second, &x, &y);
            Icon(c, 5, 1, x, y, 0, 5);
        }
        // where its core weather report went
        if (gState.mapCells && s.wxSent) {
            XPLMMapProject(proj, s.wxLat, s.wxLon, &x, &y);
            const float r = s.wxCoreNm * 1852.0f * XPLMMapScaleMeter(proj, x, y);
            const int n = std::clamp(int(2 * kPi * r / (10 * mpu)), 12, 300);
            for (int i = 0; i < n; ++i) {
                const float a = float(2 * kPi * i / n);
                Icon(c, 3, 1, x + r * std::sin(a), y + r * std::cos(a), float(a * 180.0 / kPi + 90.0), 10);
            }
        }
        // motion arrow: 30 min of travel
        float sx, sy, ex, ey;
        XPLMMapProject(proj, s.lat, s.lon, &sx, &sy);
        double eLat = s.lat, eLon = s.lon;
        const double d = s.speedKt * 1852.0 * 0.5, to = (s.dirFrom + 180.0) * kPi / 180.0;
        OffsetLatLon(eLat, eLon, d * std::sin(to), d * std::cos(to));
        XPLMMapProject(proj, eLat, eLon, &ex, &ey);
        Dashes(c, sx, sy, ex, ey, 4, 8, 10);
        Icon(c, 7, 1, ex, ey, float(std::atan2(ex - sx, ey - sy) * 180.0 / kPi), 14);
        if (s.radarId && !s.radarLost) Icon(c, s.rot >= Tune("radar.tor_rot", 8) ? 1 : 0, 2, sx, sy, 0, 16);  // storm from radar
        else Icon(c, 7, 0, sx, sy, 0, 9);
        // the tornado
        if (s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround || s.stage == TorStage::RopeOut) {
            XPLMMapProject(proj, s.torLat, s.torLon, &x, &y);
            const bool hollow = s.stage == TorStage::RopeOut;
            Icon(c, hollow ? 6 : std::clamp(s.ef, 0, 5), 0, x, y, 0, StormsFocused() >= 0 && &StormList()[StormsFocused()] == &s ? 22.0f : 18.0f);
        }
    }
    if (gState.mapTruth)
        for (const TruthStorm& t : FeedTruth()) {
            float x, y;
            XPLMMapProject(proj, t.lat, t.lon, &x, &y);
            Icon(c, 6, 1, x, y, 0, 16);
        }
}

void LabelsCb(XPLMMapLayerID layer, const float*, float, float mpu, XPLMMapStyle, XPLMMapProjectionID proj, void*) {
    if (!gState.feedMode) return;
    const double now = FeedNow();
    double aLat, aLon, aElev;
    AircraftGeo(aLat, aLon, aElev);
    const int focused = StormsFocused();
    const auto& storms = StormList();
    for (size_t i = 0; i < storms.size(); ++i) {
        const Storm& s = storms[i];
        const bool tor = s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround || s.stage == TorStage::RopeOut;
        float x, y;
        XPLMMapProject(proj, tor ? s.torLat : s.lat, tor ? s.torLon : s.lon, &x, &y);
        const float mPerPx = mpu / std::max(1e-9f, XPLMMapScaleMeter(proj, x, y));
        int lines = gState.mapFullLabels ? 7 : 3;
        // radar mode: a storm without a warning or tornado gets one line (an outbreak has dozens)
        if (s.radarId && !s.warned && s.stage == TorStage::None && int(i) != focused && !gState.mapFullLabels) lines = 1;
        if (mPerPx > Tune("map.compact_m_per_px", 400)) lines = 1;
        std::vector<std::string> L;
        char b[200];
        const int ef = std::clamp(s.ef, 0, 5);
        std::string shape = ShapeName(s.shape);
        if (s.morphT > 0.0f) {
            const Shape nxt = s.stage == TorStage::RopeOut ? Shape(int(s.shape) - 1)
                                                            : Shape(int(s.shape) + (s.target > s.shape ? 1 : -1));
            shape += std::string(">") + ShapeName(nxt);
        }
        if (tor) std::snprintf(b, sizeof b, "S%d TORNADO EF%d %s (%s)", s.id, ef, shape.c_str(), kEfMph[ef]);
        else if (s.radarId)
            std::snprintf(b, sizeof b, "S%d storm %.0f dBZ, tops %.0f km%s%s", s.id, s.maxDbz, s.topKm,
                          s.rot >= Tune("radar.tor_rot", 8) ? ", rotating" : "", s.stage == TorStage::Lifted ? " (tornado lifted)" : "");
        else std::snprintf(b, sizeof b, "S%d storm%s", s.id, s.stage == TorStage::Lifted ? " (tornado lifted)" : "");
        L.push_back(b);
        if (tor) {
            const double mins = (now - s.groundSince) / 60.0;
            std::snprintf(b, sizeof b, "%s, %.0f min since touchdown", StageName(s), std::max(0.0, mins));
            std::string st = b;
            st[0] = char(std::toupper(static_cast<unsigned char>(st[0])));
            L.push_back(st);
        } else if (s.endedAt == 0) {
            L.push_back(s.warned ? "Tornado warning" : "No tornado warning");
        } else {
            std::snprintf(b, sizeof b, "Warning ended %.0f min ago", std::max(0.0, (now - s.endedAt) / 60.0));
            L.push_back(b);
        }
        const float to = std::fmod(s.dirFrom + 180.0f, 360.0f);
        std::snprintf(b, sizeof b, "Moving %s (%03.0f) at %.0f kt / %.0f mph", Compass8(to), to, s.speedKt, s.speedKt * 1.15078f);
        L.push_back(b);
        std::snprintf(b, sizeof b, "Width %.0f m, path %.1f km", TornadoGroundWidthM(s.shape, s.ef), s.pathKm);
        L.push_back(b);
        if (s.warned) {
            std::snprintf(b, sizeof b, "TOR %s.%04d %s%s%s - ends %s (%.0f min)", s.warnKey.substr(0, s.warnKey.find('.')).c_str(),
                          s.eventId, s.tornadoTag.c_str(), s.damageTag.empty() ? "" : ", ", s.damageTag.c_str(),
                          HhMmZ(s.expire).c_str(), std::max(0.0, (s.expire - now) / 60.0));
        } else {
            std::snprintf(b, sizeof b, "No warning (ended %s)", HhMmZ(s.endedAt).c_str());
        }
        L.push_back(b);
        const double dk = DistKm(aLat, aLon, tor ? s.torLat : s.lat, tor ? s.torLon : s.lon);
        std::snprintf(b, sizeof b, "%.0f km %s of you", dk, Compass8(BearingDeg(aLat, aLon, s.lat, s.lon)));
        L.push_back(b);
        std::string dbg = int(i) == focused ? "3D tornado" : "map only";
        if (s.warned) dbg += s.inside ? " | inside polygon" : " | OUTSIDE polygon";
        if (s.truthKm >= 0) {
            std::snprintf(b, sizeof b, " | truth %.1f km", s.truthKm);
            dbg += b;
        }
        if (s.corrKm > 0.05f) {
            std::snprintf(b, sizeof b, " | correcting %.1f km", s.corrKm);
            dbg += b;
        }
        L.push_back(dbg);
        const float lh = Tune("map.line_px", 13) * mpu, dx = Tune("map.label_dx_px", 16) * mpu;
        for (int k = 0; k < lines && k < int(L.size()); ++k)
            XPLMDrawMapLabel(layer, L[k].c_str(), x + dx, y - k * lh, xplm_MapOrientation_UI, 0);
    }
}

void WillBeDeleted(XPLMMapLayerID layer, void*) {
    for (auto& l : sLayer)
        if (l == layer) l = nullptr;
}

void CreateIn(const char* map, int slot) {
    if (sLayer[slot]) return;
    XPLMCreateMapLayer_t p{};
    p.structSize = sizeof p;
    p.mapToCreateLayerIn = map;
    p.layerType = xplm_MapLayer_Markings;
    p.willBeDeletedCallback = WillBeDeleted;
    p.iconCallback = IconsCb;
    p.labelCallback = LabelsCb;
    p.showUiToggle = 1;
    p.layerName = "TornadoXP";
    sLayer[slot] = XPLMCreateMapLayer(&p);
    Log(std::string("Map: layer ") + (sLayer[slot] ? "added to " : "could not be added to ") + map);
}

void MapCreated(const char* id, void*) {
    if (!std::strcmp(id, XPLM_MAP_USER_INTERFACE)) CreateIn(XPLM_MAP_USER_INTERFACE, 0);
    else if (!std::strcmp(id, XPLM_MAP_IOS)) CreateIn(XPLM_MAP_IOS, 1);
}
}  // namespace

void MapInit() {
    sSheet = ArtRelPath((std::filesystem::path(gPluginDir) / "map" / "icons.png").string());
    XPLMRegisterMapCreationHook(MapCreated, nullptr);
    if (XPLMMapExists(XPLM_MAP_USER_INTERFACE)) CreateIn(XPLM_MAP_USER_INTERFACE, 0);
    if (XPLMMapExists(XPLM_MAP_IOS)) CreateIn(XPLM_MAP_IOS, 1);
}

void MapShutdown() {
    for (auto& l : sLayer) {
        if (l) XPLMDestroyMapLayer(l);
        l = nullptr;
    }
}

}  // namespace tx

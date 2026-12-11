// TornadoXP - the Radar Station window (end-user UI). See docs/PLAN_radar_window.md and the approved mockup.
//
// A modern X-Plane window (floating, or popped out to its own OS window) that we draw ourselves in the Win95
// style. Everything is software-drawn into two RGBA images - the window ("chrome") and the radar scope - which
// are uploaded as textures only when they change and drawn as two textured quads; text is X-Plane's own
// (XPLMDrawString). This is the SDK's 2-D window drawing (XPLMCreateWindowEx draw function); no 3-D drawing
// hooks, no shaders. The scope keeps a cached base (radar + county lines, rebuilt when the scan or the view
// changes) and an overlay (warnings, aircraft, range rings).
//
// The scope never shows whether a tornado is on the ground: only warnings (user decision 2026-12-05).
#include "json.h"
#include "tornadoxp.h"
#include "radar.h"

#include "XPLMDataAccess.h"
#include "XPLMDisplay.h"
#include "XPLMGraphics.h"
#include "XPLMPlanes.h"
#include "XPLMUtilities.h"

#if IBM
#include <windows.h>
#endif
#include <GL/gl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace fs = std::filesystem;

namespace tx {

namespace {
using u32 = uint32_t;
constexpr double kPi = 3.14159265358979323846;

// ------------------------------------------------------------------ colours (RGBA bytes in memory)
constexpr u32 C(int r, int g, int b, int a = 255) { return u32(r) | u32(g) << 8 | u32(b) << 16 | u32(a) << 24; }
int R(u32 c) { return int(c & 255); }
int G(u32 c) { return int(c >> 8 & 255); }
int B(u32 c) { return int(c >> 16 & 255); }
int A(u32 c) { return int(c >> 24 & 255); }

struct Theme {
    u32 face, hilite, light, shadow, dark, well, title;
    float text[3], wellText[3], note[3], titleText[3], selText[3];
    float off[3], offHi[3];  // greyed-out (disabled) button label and its etched highlight
};
const Theme kLight = {C(192, 192, 192), C(255, 255, 255), C(223, 223, 223), C(128, 128, 128), C(10, 10, 10),
                      C(255, 255, 255), C(0, 0, 128),     {0, 0, 0},         {0, 0, 0},          {0.2f, 0.2f, 0.2f},
                      {1, 1, 1},        {1, 1, 1},        {0.5f, 0.5f, 0.5f}, {1, 1, 1}};
const Theme kDark = {C(58, 58, 58),     C(106, 106, 106), C(78, 78, 78),      C(34, 34, 34),      C(0, 0, 0),
                     C(30, 30, 30),     C(0, 0, 128),     {0.9f, 0.9f, 0.9f}, {0.9f, 0.9f, 0.9f}, {0.71f, 0.71f, 0.71f},
                     {1, 1, 1},         {1, 1, 1},        {0.52f, 0.52f, 0.52f}, {0.36f, 0.36f, 0.36f}};

// ------------------------------------------------------------------ software surface
struct Surf {
    int w = 0, h = 0;
    std::vector<u32> px;
    void Resize(int W, int H) { w = W, h = H, px.assign(size_t(W) * H, 0); }
    void Put(int x, int y, u32 c) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        u32& d = px[size_t(y) * w + x];
        const int a = A(c);
        if (a >= 255) { d = c; return; }
        if (a <= 0) return;
        d = C((R(c) * a + R(d) * (255 - a)) / 255, (G(c) * a + G(d) * (255 - a)) / 255, (B(c) * a + B(d) * (255 - a)) / 255, 255);
    }
    void Fill(int x, int y, int ww, int hh, u32 c) {
        const int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(w, x + ww), y1 = std::min(h, y + hh);
        for (int j = y0; j < y1; ++j)
            for (int i = x0; i < x1; ++i) Put(i, j, c);
    }
    void HLine(int x0, int x1, int y, u32 c) { Fill(x0, y, x1 - x0 + 1, 1, c); }
    void VLine(int x, int y0, int y1, u32 c) { Fill(x, y0, 1, y1 - y0 + 1, c); }
    void Line(double x0, double y0, double x1, double y1, u32 c, int thick = 1) {
        const double dx = x1 - x0, dy = y1 - y0;
        const int n = int(std::max(std::fabs(dx), std::fabs(dy))) + 1;
        if (n > 4000) return;  // far off the surface
        for (int k = 0; k <= n; ++k) {
            const int x = int(std::lround(x0 + dx * k / n)), y = int(std::lround(y0 + dy * k / n));
            if (thick <= 1) Put(x, y, c);
            else Fill(x - thick / 2, y - thick / 2, thick, thick, c);
        }
    }
    // even-odd scanline fill (alpha colour)
    void FillPoly(const std::vector<std::pair<double, double>>& p, u32 c) {
        if (p.size() < 3) return;
        double ymin = 1e9, ymax = -1e9;
        for (auto& q : p) ymin = std::min(ymin, q.second), ymax = std::max(ymax, q.second);
        const int j0 = std::max(0, int(std::ceil(ymin))), j1 = std::min(h - 1, int(std::floor(ymax)));
        std::vector<double> xs;
        for (int j = j0; j <= j1; ++j) {
            xs.clear();
            const double y = j + 0.5;
            for (size_t k = 0; k < p.size(); ++k) {
                const auto &a = p[k], &b = p[(k + 1) % p.size()];
                if ((a.second <= y) != (b.second <= y)) xs.push_back(a.first + (y - a.second) / (b.second - a.second) * (b.first - a.first));
            }
            std::sort(xs.begin(), xs.end());
            for (size_t k = 0; k + 1 < xs.size(); k += 2)
                for (int i = std::max(0, int(std::ceil(xs[k]))); i <= std::min(w - 1, int(std::floor(xs[k + 1]))); ++i) Put(i, j, c);
        }
    }
};

// Win95 bevels: raised (button / window), sunk (wells), pressed (button held / toggled on)
void Raised(Surf& s, int x, int y, int w, int h, const Theme& t, bool fill = true) {
    if (fill) s.Fill(x, y, w, h, t.face);
    s.HLine(x, x + w - 1, y, t.hilite), s.VLine(x, y, y + h - 1, t.hilite);
    s.HLine(x, x + w - 1, y + h - 1, t.dark), s.VLine(x + w - 1, y, y + h - 1, t.dark);
    s.HLine(x + 1, x + w - 2, y + 1, t.light), s.VLine(x + 1, y + 1, y + h - 2, t.light);
    s.HLine(x + 1, x + w - 2, y + h - 2, t.shadow), s.VLine(x + w - 2, y + 1, y + h - 2, t.shadow);
}
void Pressed(Surf& s, int x, int y, int w, int h, const Theme& t) {
    s.Fill(x, y, w, h, t.face == kLight.face ? C(214, 214, 214) : C(44, 44, 44));
    s.HLine(x, x + w - 1, y, t.dark), s.VLine(x, y, y + h - 1, t.dark);
    s.HLine(x, x + w - 1, y + h - 1, t.hilite), s.VLine(x + w - 1, y, y + h - 1, t.hilite);
    s.HLine(x + 1, x + w - 2, y + 1, t.shadow), s.VLine(x + 1, y + 1, y + h - 2, t.shadow);
    s.HLine(x + 1, x + w - 2, y + h - 2, t.light), s.VLine(x + w - 2, y + 1, y + h - 2, t.light);
}
void Sunk(Surf& s, int x, int y, int w, int h, const Theme& t, u32 fill) {
    s.Fill(x, y, w, h, fill);
    s.HLine(x, x + w - 1, y, t.shadow), s.VLine(x, y, y + h - 1, t.shadow);
    s.HLine(x, x + w - 1, y + h - 1, t.hilite), s.VLine(x + w - 1, y, y + h - 1, t.hilite);
    s.HLine(x + 1, x + w - 2, y + 1, t.dark), s.VLine(x + 1, y + 1, y + h - 2, t.dark);
    s.HLine(x + 1, x + w - 2, y + h - 2, t.light), s.VLine(x + w - 2, y + 1, y + h - 2, t.light);
}
void Group(Surf& s, int x, int y, int w, int h, const Theme& t) {  // etched frame
    const u32 a = t.face == kLight.face ? t.shadow : C(30, 30, 30), b = t.face == kLight.face ? t.hilite : C(90, 90, 90);
    s.HLine(x, x + w - 2, y, a), s.VLine(x, y, y + h - 2, a), s.HLine(x, x + w - 2, y + h - 2, a), s.VLine(x + w - 2, y, y + h - 2, a);
    s.HLine(x + 1, x + w - 1, y + 1, b), s.VLine(x + 1, y + 1, y + h - 1, b), s.HLine(x, x + w - 1, y + h - 1, b),
        s.VLine(x + w - 1, y, y + h - 1, b);
}

// ------------------------------------------------------------------ GL texture holder
struct Tex {
    int id = 0, w = 0, h = 0;
    void Upload(const Surf& s) {
        if (!id) XPLMGenerateTextureNumbers(&id, 1);
        XPLMBindTexture2d(id, 0);
        if (w != s.w || h != s.h) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, s.w, s.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, s.px.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            w = s.w, h = s.h;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, s.w, s.h, GL_RGBA, GL_UNSIGNED_BYTE, s.px.data());
        }
    }
    void Draw(int l, int t, int r, int b) const {  // texture row 0 at the top
        if (!id) return;
        XPLMSetGraphicsState(0, 1, 0, 0, 1, 0, 0);
        XPLMBindTexture2d(id, 0);
        glColor4f(1, 1, 1, 1);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0), glVertex2i(l, t);
        glTexCoord2f(1, 0), glVertex2i(r, t);
        glTexCoord2f(1, 1), glVertex2i(r, b);
        glTexCoord2f(0, 1), glVertex2i(l, b);
        glEnd();
    }
    // GL calls belong in the draw callback only: at plugin disable the texture names are simply left behind
    void Forget() { id = w = h = 0; }
};

// ------------------------------------------------------------------ layout (boxels, origin top left)
constexpr int kW = 1290, kH = 724;
constexpr int kScopeX = 222, kScopeY = 80, kScope = 600;  // scope image (inside a 2 px well)
constexpr int kLeftX = 10, kLeftW = 200, kLegX = 834, kRightX = 956, kRightW = kW - 10 - kRightX;
constexpr int kTitleH = 24, kTabY = 34, kTop = 76;
constexpr int kListY = kTop + 146, kMaxRows = 7;  // right column: the warning list box

struct Button {
    int x, y, w, h, id;
};
enum Id {
    kNone, kClose, kPopOut, kTabRadar, kTabSettings, kGoLive, kScenario, kStop, kTRadar, kTCounties, kTWarnings,
    kTRings, kDarkMode, kR25, kR50, kR100, kR250, kCenter, kReplay, kSkip, kRStop, kRadioOn, kBrain0, kBrain1,
    kBrain2, kShowText, kTTowns, kAck, kShowDisc, kWin0, kWin1, kWin2, kRad25, kRad50, kRad100, kRad250, kRadAll,
    kLive100, kLive250, kSirensOn, kRoarOn, kWindsOn, kKeepReload, kMarkTor, kTabScen, kComboBtn, kStepBack, kLoopPlay,
    kStepFwd, kPlayScen, kPickAny, kPickPaved, kPvZoom0, kPvZoom1, kPvZoom2, kPvZoom3, kSpawnAny, kSpawnPaved, kSpawn, kTCancelled, kPvRadar, kRow0 = 100, kQsRow0 = 300, kScenRow0 = 600
};

struct TextItem {
    int x, y;  // top left of the text box (surface coords)
    std::string s;
    const float* col;
    bool bold = false, center = false;
    int w = 0;  // center within this width
};

struct Line {
    int kind;
    float la0, la1, lo0, lo1;
    std::vector<float> p;  // lat, lon pairs
};

// ------------------------------------------------------------------ state
XPLMWindowID sWin = nullptr;
// display choices (dark mode, layers, range) live in gSettings, so they are saved
int sTab = 0;
double sPanLat = 0, sPanLon = 0;  // view centre relative to the aircraft (deg)
std::string sSel;                 // selected warning key
Surf sChrome, sBase, sScopeSurf;
Tex sChromeTex, sScopeTex;
std::string sChromeKey, sBaseKey, sOverKey;
std::vector<Button> sButtons;
std::vector<TextItem> sTexts, sScopeTexts;
std::vector<Line> sLines;
bool sLinesLoaded = false;
// radar frame cache
std::string sFramePath;
std::vector<uint8_t> sFramePx;
int sFrameW = 0, sFrameH = 0;
RadarReflInfo sFrame;
u32 sLut[256];
// live mode: the newest scan nationwide (live/radar/national.json, written by the live helper, half resolution),
// drawn wherever the local frame has no data. Loaded on a worker thread (a 3500 x 1750 PNG takes a moment).
struct NatFrame {
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    double latN = 0, lonW = 0, dLat = 0.02, dLon = 0.02;
    float scale = 0.5f, offset = -32.0f;
    std::string file;
};
NatFrame sNat;                   // in use (main thread)
u32 sNatLut[256];
NatFrame sNatNew;                // just loaded (under sNatMx)
bool sNatReady = false;
std::mutex sNatMx;
std::thread sNatThread;
std::atomic<bool> sNatBusy{false};
std::string sNatWant;            // file being loaded
double sNatPollT = 0;
// live mode: tornado warnings in force OUTSIDE the live range (live/warnings/national.json), display only: dashed
// red outlines on the scope; not in the feed (no list, no storms, radio or sirens)
struct FarWarn { std::string key; std::vector<LatLon> poly; };
std::vector<FarWarn> sFar;
std::string sFarText;
int sFarSerial = 0;
// dragging
int sDrag = 0;  // 1 title bar, 2 scope pan
int sDragX = 0, sDragY = 0, sDragL = 0, sDragT = 0;
double sDragLat = 0, sDragLon = 0;
// timing
float sDrawMs = 0;
int sDrawN = 0;
double sStatT = 0;

const float kRanges[] = {25, 50, 100, 250};
const float kWhite[3] = {1, 1, 1}, kGreen[3] = {0.0f, 1.0f, 0.4f}, kGrey[3] = {0.78f, 0.78f, 0.78f};
const float kAirportText[3] = {0.78f, 0.69f, 1.0f};  // airport codes (lavender, like their marks)
void AirportMark(Surf& s, double x, double y, int hdg, int size);  // below, before BuildOverlay

const Theme& T() { return gSettings.dark ? kDark : kLight; }

// ------------------------------------------------------------------ data helpers
void LoadLines() {
    if (sLinesLoaded) return;
    sLinesLoaded = true;
    std::ifstream f(fs::u8path(gPluginDir) / "map" / "counties.bin", std::ios::binary);
    char magic[4] = {};
    uint32_t n = 0;
    if (!f.read(magic, 4) || std::memcmp(magic, "TXC1", 4) != 0 || !f.read(reinterpret_cast<char*>(&n), 4)) {
        Log("Radar Station: map/counties.bin missing or unreadable - no county lines");
        return;
    }
    sLines.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t kind = 0;
        uint32_t np = 0;
        float bb[4];
        if (!f.read(reinterpret_cast<char*>(&kind), 1) || !f.read(reinterpret_cast<char*>(&np), 4) ||
            !f.read(reinterpret_cast<char*>(bb), 16))
            break;
        Line l{kind, bb[0], bb[1], bb[2], bb[3], std::vector<float>(size_t(np) * 2)};
        if (!f.read(reinterpret_cast<char*>(l.p.data()), std::streamsize(l.p.size() * 4))) break;
        sLines.push_back(std::move(l));
    }
    Log("Radar Station: " + std::to_string(sLines.size()) + " county / state outlines");
}

u32 DbzColour(float dbz) {
    static const struct { float t; u32 c; } kPal[] = {
        {10, C(1, 159, 244)},  {15, C(3, 0, 244)},   {20, C(2, 253, 2)},    {25, C(1, 197, 1)},  {30, C(0, 142, 0)},
        {35, C(253, 248, 2)},  {40, C(229, 188, 0)}, {45, C(253, 149, 0)},  {50, C(253, 0, 0)},  {55, C(212, 0, 0)},
        {60, C(188, 0, 0)},    {65, C(248, 0, 253)}, {70, C(152, 84, 198)}, {75, C(253, 253, 253)}};
    u32 c = 0;
    for (const auto& p : kPal)
        if (dbz >= p.t) c = p.c;
    return c;
}

// damage path colour by EF rating (Scenarios preview; drawn with a black edge so it reads over the radar)
u32 EfColour(int ef) {
    static const u32 kEf[] = {C(150, 225, 255), C(40, 210, 90), C(255, 235, 0), C(255, 140, 0), C(255, 30, 30), C(235, 60, 255)};
    return kEf[std::clamp(ef, 0, 5)];
}

bool Hot(const FeedWarning& w) {  // observed or above
    return w.tornadoTag == "OBSERVED" || w.damageTag == "CONSIDERABLE" || w.damageTag == "CATASTROPHIC" || w.pds || w.emergency;
}

std::string PrettyArea(const std::string& a) {  // "Nacogdoches [TX], Panola [TX]" -> "Nacogdoches, Panola TX"
    std::string out, names, st;
    size_t p = 0;
    while (p < a.size()) {
        const size_t lb = a.find('[', p);
        if (lb == std::string::npos) break;
        const size_t rb = a.find(']', lb);
        if (rb == std::string::npos) break;
        std::string name = a.substr(p, lb - p);
        while (!name.empty() && (name.front() == ',' || name.front() == ' ')) name.erase(name.begin());
        while (!name.empty() && name.back() == ' ') name.pop_back();
        const std::string s = a.substr(lb + 1, rb - lb - 1);
        if (!st.empty() && s != st) out += (out.empty() ? "" : ", ") + names + " " + st, names.clear();
        names += (names.empty() ? "" : ", ") + name;
        st = s;
        p = rb + 1;
    }
    if (!names.empty()) out += (out.empty() ? "" : ", ") + names + " " + st;
    return out.empty() ? a : out;
}

std::string HhMm(double t) {
    const std::time_t s = std::time_t(t);
    std::tm tm{};
#if IBM
    gmtime_s(&tm, &s);
#else
    gmtime_r(&s, &tm);
#endif
    char b[16];
    std::snprintf(b, sizeof b, "%02d:%02dZ", tm.tm_hour, tm.tm_min);
    return b;
}

std::string TagText(const FeedWarning& w) {
    std::string s = w.tornadoTag == "OBSERVED" ? "Tornado observed" : "Radar indicated";
    if (!w.damageTag.empty()) s += ", " + std::string(w.damageTag == "CATASTROPHIC" ? "catastrophic" : "considerable") + " damage threat";
    if (w.emergency) s += ", TORNADO EMERGENCY";
    else if (w.pds) s += ", PDS";
    return s;
}

std::vector<const FeedWarning*> ActiveWarnings(double now) {
    std::vector<const FeedWarning*> v;
    if (!FeedRunning()) return v;
    for (const FeedWarning& w : FeedWarnings())
        if (w.Active(now) && w.poly.size() >= 3) v.push_back(&w);
    std::sort(v.begin(), v.end(), [](const FeedWarning* a, const FeedWarning* b) { return a->issue > b->issue; });
    return v;
}

double NowT() {
    if (FeedRunning()) return FeedNow();
    static XPLMDataRef zulu = XPLMFindDataRef("sim/time/zulu_time_sec");
    const std::time_t day = std::time(nullptr) / 86400 * 86400;
    return double(day) + (zulu ? XPLMGetDataf(zulu) : 0.0);
}

// ------------------------------------------------------------------ text helpers
int FontH() {
    int h = 12;
    XPLMGetFontDimensions(xplmFont_Proportional, nullptr, &h, nullptr);
    return h;
}
int TextW(const std::string& s) { return int(XPLMMeasureString(xplmFont_Proportional, s.c_str(), int(s.size()))); }
std::string Fit(std::string s, int w) {
    if (TextW(s) <= w) return s;
    while (!s.empty() && TextW(s + "...") > w) s.pop_back();
    return s + "...";
}
void Text(int x, int y, const std::string& s, const float* col, bool bold = false) { sTexts.push_back({x, y, s, col, bold}); }
void TextC(int x, int y, int w, const std::string& s, const float* col, bool bold = false) {
    sTexts.push_back({x, y, s, col, bold, true, w});
}

// Win95 buttons: pressed while the mouse is held on them; the action runs on release over the button
int sHeld = 0;          // button id held down (kNone = 0)
bool sHeldIn = false;   // the mouse is still over it
bool sAckHeld = false;  // the disclaimer's Acknowledge button held

void Btn(int x, int y, int w, int h, int id, const std::string& label, bool down) {
    down = down || (id == sHeld && sHeldIn);
    if (down) Pressed(sChrome, x, y, w, h, T());
    else Raised(sChrome, x, y, w, h, T());
    sButtons.push_back({x, y, w, h, id});
    TextC(x + (down ? 1 : 0), y + (h - FontH()) / 2 + (down ? 1 : 0), w, label, T().text);
}
// a greyed-out button (Windows 95 disabled look: etched grey label); not clickable (no hit area)
void BtnOff(int x, int y, int w, int h, const std::string& label) {
    Raised(sChrome, x, y, w, h, T());
    TextC(x + 1, y + (h - FontH()) / 2 + 1, w, label, T().offHi);
    TextC(x, y + (h - FontH()) / 2, w, label, T().off);
}
void GroupBox(int x, int y, int w, int h, const std::string& title) {
    Group(sChrome, x, y + 6, w, h - 6, T());
    const int tw = TextW(title) + 8;
    sChrome.Fill(x + 8, y, tw, 14, T().face);
    Text(x + 12, y - 1, title, T().text);
}
void Check(int x, int y, int id, const std::string& label, bool on, bool radio) {
    Sunk(sChrome, x, y, 13, 13, T(), T().well);
    if (on) {
        if (radio) sChrome.Fill(x + 4, y + 4, 5, 5, gSettings.dark ? C(230, 230, 230) : C(0, 0, 0));
        else
            for (int k = 0; k < 3; ++k) sChrome.Line(x + 3, y + 5 + k, x + 5, y + 7 + k, gSettings.dark ? C(230, 230, 230) : C(0, 0, 0)),
                    sChrome.Line(x + 5, y + 7 + k, x + 9, y + 3 + k, gSettings.dark ? C(230, 230, 230) : C(0, 0, 0));
    }
    sButtons.push_back({x - 2, y - 4, TextW(label) + 26, 22, id});
    Text(x + 20, y, label, T().text);
}


// ------------------------------------------------------------------ settings tab widgets
struct Slider {
    int x, y, w;  // track (surface coords)
    int* val;
    int lo, hi;
    bool enabled;
};
std::vector<Slider> sSliders;
int sSliderDrag = -1;  // index into sSliders while dragging

void SliderW(int x, int y, int w, const std::string& label, int* val, int lo, int hi, bool enabled) {
    const Theme& t = T();
    Text(x, y, label + ": " + std::to_string(*val) + "%", enabled ? t.text : t.note);
    const int ty = y + 26;
    Sunk(sChrome, x, ty, w, 6, t, gSettings.dark ? C(0, 0, 0) : C(255, 255, 255));
    const int fillW = int(double(*val - lo) / double(hi - lo) * (w - 4));
    if (enabled && fillW > 0) sChrome.Fill(x + 2, ty + 2, fillW, 2, C(26, 115, 232));  // the blue part
    const int tx = x + int(double(*val - lo) / double(hi - lo) * (w - 11));
    if (enabled) Raised(sChrome, tx, ty - 7, 11, 20, t);
    else Pressed(sChrome, tx, ty - 7, 11, 20, t);
    sSliders.push_back({x, ty - 8, w, val, lo, hi, enabled});
}

void Note(int x, int y, int w, const std::string& text) {  // wrapped grey note
    std::string line, word;
    int yy = y;
    auto flush = [&]() { if (!line.empty()) Text(x, yy, line, T().note), yy += 16, line.clear(); };
    for (size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : ' ';
        if (c != ' ') { word += c; continue; }
        if (word.empty()) continue;
        if (!line.empty() && TextW(line + " " + word) > w) flush();
        line += (line.empty() ? "" : " ") + word;
        word.clear();
    }
    flush();
}

bool InVr() {
    static XPLMDataRef vr = XPLMFindDataRef("sim/graphics/VR/enabled");
    return vr && XPLMGetDatai(vr) != 0;
}

void BuildSettings() {
    sSliders.clear();
    UserSettings& g = gSettings;
    // column 1
    // live mode only: scenarios always replay the real tornadoes (user 2026-12-10)
    GroupBox(10, kTop, 410, 176, "Tornado brain (live mode)");
    Check(24, kTop + 24, kBrain0, "Realistic", g.brainMode == 0, true);
    Check(24, kTop + 50, kBrain1, "Boosted", g.brainMode == 1, true);
    Check(24, kTop + 76, kBrain2, "Max", g.brainMode == 2, true);
    static const char* kBrainNote[] = {"Realistic: Follows realistic tornado statistics.", "Boosted: Boosts tornado spawn chance.",
                                       "Max: Every warning spawns a tornado."};
    Note(24, kTop + 106, 380, kBrainNote[std::clamp(g.brainMode, 0, 2)]);
    GroupBox(10, kTop + 186, 410, 130, "Window");
    Check(24, kTop + 210, kWin0, "Floating in X-Plane", g.windowMode == 0, true);
    Check(24, kTop + 236, kWin1, "Popped out (own window)", g.windowMode == 1, true);
    Check(24, kTop + 262, kWin2, InVr() ? "VR" : "VR (when X-Plane is in VR)", g.windowMode == 2, true);
    GroupBox(10, kTop + 326, 410, 170, "About");
    Text(24, kTop + 350, "TornadoXP 1.0.3 - not a warning system", T().text);
    Note(24, kTop + 372, 380, "Do not use for real-world safety decisions. Radar: NOAA MRMS (2013: NEXRAD via IEM). Warnings and outlook: IEM (Iowa State). Damage paths: NWS damage surveys, SPC. "
                              "Counties and towns: US Census Bureau. Sirens: OpenStreetMap (ODbL).");
    Btn(24, kTop + 450, 150, 30, kShowDisc, "Show disclaimer", false);
    // column 2
    GroupBox(430, kTop, 420, 180, "Radio warnings");
    Check(444, kTop + 24, kRadioOn, "Enable radio warnings", g.radioOn, false);
    Text(444, kTop + 54, "Read warnings within", g.radioOn ? T().text : T().note);
    static const int kRad[] = {25, 50, 100, 250, 0};
    for (int i = 0; i < 5; ++i)
        Btn(444 + i * 78, kTop + 74, 74, 28, kRad25 + i, kRad[i] ? std::to_string(kRad[i]) + " NM" : "All", g.radioRangeNm == kRad[i]);
    SliderW(444, kTop + 112, 390, "Radio volume", &g.radioVol, 0, 100, g.radioOn);
    GroupBox(430, kTop + 190, 420, 280, "Sounds");
    SliderW(444, kTop + 212, 390, "Master volume", &g.masterVol, 0, 100, true);
    Check(444, kTop + 272, kSirensOn, "Outdoor warning sirens", g.sirensOn, false);
    SliderW(468, kTop + 296, 366, "Siren volume", &g.sirenVol, 0, 100, g.sirensOn);
    Check(444, kTop + 356, kRoarOn, "Tornado roar", g.roarOn, false);
    SliderW(468, kTop + 380, 366, "Roar volume", &g.roarVol, 0, 100, g.roarOn);
    // column 3
    GroupBox(860, kTop, kW - 870, 130, "Live feed");
    Text(874, kTop + 24, "Radar range", T().text);
    Btn(874, kTop + 44, 90, 28, kLive100, "100 NM", g.liveRangeNm == 100);
    Btn(968, kTop + 44, 90, 28, kLive250, "250 NM", g.liveRangeNm == 250);
    Note(874, kTop + 82, kW - 900, "Radar: NOAA MRMS. Warnings and outlook: IEM (Iowa State). Takes effect at the next Go Live.");
    GroupBox(860, kTop + 140, kW - 870, 110, "Flight");
    Check(874, kTop + 164, kWindsOn, "Tornado winds affect the aircraft", g.windsOn, false);
    SliderW(874, kTop + 190, kW - 900, "Wind strength", &g.windStrength, 0, 300, g.windsOn);
    GroupBox(860, kTop + 260, kW - 870, 130, "Aircraft changes");
    Check(874, kTop + 284, kKeepReload, "Keep the scenario or live mode running", g.keepOnReload, false);
    Note(874, kTop + 312, kW - 900, g.keepOnReload
             ? "Loading another aircraft or flight keeps it running. A scenario stops if X-Plane's date and time leave "
               "the scenario's time span."
             : "Loading another aircraft or flight stops the scenario or live mode.");
    GroupBox(860, kTop + 400, kW - 870, 80, "Radar map");
    Check(874, kTop + 424, kMarkTor, "Mark tornadoes on the radar map", g.markTornadoes, false);
    Note(874, kTop + 450, kW - 900, "Shows where each tornado is on the ground, with its rating.");
    Text(430, kTop + 486, "Changes take effect right away and are saved for next time.", T().note);
}

// ------------------------------------------------------------------ first-start disclaimer (modal inside the window)
const char* kDiscTitle = "TornadoXP - Not an official warning source";
const struct { const char* text; bool bold; } kDisc[] = {
    {"TornadoXP is a flight simulator add-on. In live mode it shows tornado warnings issued by the National Weather Service, "
     "received through an unofficial third-party source. They may arrive late, be incomplete, or stop updating without notice.", false},
    {"The weather radio in TornadoXP is a computer-generated voice, not NOAA Weather Radio. The sirens and radio warnings you "
     "hear are simulated.", false},
    {"Never use TornadoXP to make safety decisions.", true},
    {"For real severe weather, rely on official sources: NOAA Weather Radio, weather.gov, your local TV and radio stations, "
     "and Wireless Emergency Alerts on your phone.", false},
    {"Radio warnings are off by default. If you wish to enable them, do so in the Settings menu.", true},
    {"Press Acknowledge to confirm you understand.", false}};
constexpr int kDiscW = 640;

std::vector<std::string> WrapText(const std::string& text, int w) {
    std::vector<std::string> out;
    std::string line, word;
    for (size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : ' ';
        if (c != ' ') { word += c; continue; }
        if (word.empty()) continue;
        if (!line.empty() && TextW(line + " " + word) > w) out.push_back(line), line.clear();
        line += (line.empty() ? "" : " ") + word;
        word.clear();
    }
    if (!line.empty()) out.push_back(line);
    return out;
}

// The dialog has its own image, drawn last over the live window (scope, warnings, texts keep running underneath).
Surf sDisc;
Tex sDiscTex;
std::string sDiscKey;
std::vector<TextItem> sDiscTexts;  // dialog coords
int sDiscX = 0, sDiscY = 0, sDiscH = 0;
Button sAckBtn{0, 0, 0, 0, kAck};  // window coords

void BuildDisclaimer() {
    const Theme& t = T();
    const int tw = kDiscW - 90;
    int lines = 0;
    for (const auto& p : kDisc) lines += int(WrapText(p.text, tw).size());
    const int h = 26 + 22 + lines * 17 + int(sizeof kDisc / sizeof kDisc[0]) * 8 + 60;
    sDiscH = h;
    sDiscX = (kW - kDiscW) / 2, sDiscY = (kH - h) / 2;
    sDisc.Resize(kDiscW, h);
    sDiscTexts.clear();
    Raised(sDisc, 0, 0, kDiscW, h, t);
    sDisc.Fill(3, 3, kDiscW - 6, kTitleH, t.title);
    sDiscTexts.push_back({9, 7, kDiscTitle, t.titleText, true});
    // warning triangle
    for (int j = 0; j < 34; ++j) {
        const int half = j / 2 + 1;
        sDisc.HLine(34 - half, 34 + half, 44 + j, C(255, 216, 0));
        sDisc.Put(34 - half, 44 + j, C(0, 0, 0)), sDisc.Put(34 + half, 44 + j, C(0, 0, 0));
    }
    sDisc.HLine(16, 52, 78, C(0, 0, 0));
    sDisc.Fill(33, 56, 3, 13, C(0, 0, 0));
    sDisc.Fill(33, 71, 3, 3, C(0, 0, 0));
    int ty = 26 + 18;
    for (const auto& p : kDisc) {
        for (const std::string& l : WrapText(p.text, tw)) sDiscTexts.push_back({70, ty, l, t.text, p.bold}), ty += 17;
        ty += 8;
    }
    const int bx = (kDiscW - 140) / 2, by = h - 44;
    const bool ackDown = sAckHeld && sHeldIn;
    if (ackDown) Pressed(sDisc, bx, by, 140, 30, t);
    else Raised(sDisc, bx, by, 140, 30, t);
    sDiscTexts.push_back({bx + (ackDown ? 1 : 0), by + (30 - FontH()) / 2 + (ackDown ? 1 : 0), "Acknowledge", t.text, false, true, 140});
    sAckBtn = {sDiscX + bx, sDiscY + by, 140, 30, kAck};
}

// ------------------------------------------------------------------ welcome box (user, 2026-12-11)
// After the disclaimer, once: the first choices (tornado brain, tornado markers, weather radio, aircraft winds, dark
// mode), drawn like the disclaimer over the window; Done saves them (setup_done). All are on the Settings tab too.
enum { kWelNone, kWelBrain0, kWelBrain1, kWelBrain2, kWelMarks, kWelRadio, kWelWinds, kWelDark, kWelDone };
constexpr int kWelW = 600, kWelH = 372;
Surf sWel;
Tex sWelTex;
std::string sWelKey;
std::vector<TextItem> sWelTexts;  // dialog coords
std::vector<Button> sWelBtns;     // dialog coords
int sWelX = 0, sWelY = 0, sWelHeld = kWelNone;
bool WelcomeUp() { return gSettings.ackVersion >= kDisclaimerVersion && !gSettings.setupDone; }

void BuildWelcome() {
    const Theme& t = T();
    const UserSettings& g = gSettings;
    sWelX = (kW - kWelW) / 2, sWelY = (kH - kWelH) / 2;
    sWel.Resize(kWelW, kWelH);
    sWelTexts.clear();
    sWelBtns.clear();
    Raised(sWel, 0, 0, kWelW, kWelH, t);
    sWel.Fill(3, 3, kWelW - 6, kTitleH, t.title);
    sWelTexts.push_back({9, 7, "Welcome to TornadoXP", t.titleText, true});
    const u32 ink = g.dark ? C(230, 230, 230) : C(0, 0, 0);
    auto box = [&](int x, int y, int id, const std::string& label, bool on, bool radio) {
        Sunk(sWel, x, y, 13, 13, t, t.well);
        if (on) {
            if (radio) sWel.Fill(x + 4, y + 4, 5, 5, ink);
            else
                for (int k = 0; k < 3; ++k) sWel.Line(x + 3, y + 5 + k, x + 5, y + 7 + k, ink), sWel.Line(x + 5, y + 7 + k, x + 9, y + 3 + k, ink);
        }
        sWelBtns.push_back({x - 2, y - 4, TextW(label) + 26, 22, id});
        sWelTexts.push_back({x + 20, y, label, t.text});
    };
    int y = 40;
    sWelTexts.push_back({20, y, "A few choices to start with. You can change them any time on the Settings tab.", t.text});
    y += 30;
    sWelTexts.push_back({20, y, "Tornado brain (live mode): how often warned storms make tornadoes", t.text, true});
    y += 24;
    box(30, y, kWelBrain0, "Realistic - follows real tornado statistics (most warnings have none)", g.brainMode == 0, true);
    y += 22;
    box(30, y, kWelBrain1, "Boosted - more warned storms make tornadoes", g.brainMode == 1, true);
    y += 22;
    box(30, y, kWelBrain2, "Max - every tornado warning makes a tornado", g.brainMode == 2, true);
    y += 22;
    sWelTexts.push_back({50, y, "Scenarios always replay historical tornado tracks.", t.note});
    y += 32;
    sWelTexts.push_back({20, y, "Other choices", t.text, true});
    y += 24;
    box(30, y, kWelMarks, "Mark tornadoes on the radar map (recommended off for a more authentic experience)", g.markTornadoes, false);
    y += 24;
    box(30, y, kWelRadio, "Weather Radio", g.radioOn, false);
    y += 24;
    box(30, y, kWelWinds, "Tornado winds can push and throw your aircraft", g.windsOn, false);
    y += 24;
    box(30, y, kWelDark, "Dark mode for the Radar Station", g.dark, false);
    const int bx = (kWelW - 140) / 2, by = kWelH - 44;
    const bool down = sWelHeld == kWelDone;
    if (down) Pressed(sWel, bx, by, 140, 30, t);
    else Raised(sWel, bx, by, 140, 30, t);
    sWelTexts.push_back({bx + (down ? 1 : 0), by + (30 - FontH()) / 2 + (down ? 1 : 0), "Done", t.text, false, true, 140});
    sWelBtns.push_back({bx, by, 140, 30, kWelDone});
}

int WelcomeHit(int lx, int ly) {  // window coords -> the welcome button there, kWelNone if none
    for (const Button& b : sWelBtns)
        if (lx >= sWelX + b.x && lx < sWelX + b.x + b.w && ly >= sWelY + b.y && ly < sWelY + b.y + b.h) return b.id;
    return kWelNone;
}

void WelcomePress(int id) {
    UserSettings& g = gSettings;
    switch (id) {
        case kWelBrain0: case kWelBrain1: case kWelBrain2: g.brainMode = id - kWelBrain0; break;
        case kWelMarks: g.markTornadoes = !g.markTornadoes; break;
        case kWelRadio: g.radioOn = !g.radioOn; break;
        case kWelWinds: g.windsOn = !g.windsOn; break;
        case kWelDark: g.dark = !g.dark; break;
        case kWelDone: {
            g.setupDone = true;
            static const char* kB[] = {"realistic", "boosted", "max"};
            char b[220];
            std::snprintf(b, sizeof b, "Radar Station: welcome choices - brain %s, tornado marks %s, radio %s, aircraft winds %s, dark mode %s",
                          kB[std::clamp(g.brainMode, 0, 2)], g.markTornadoes ? "on" : "off", g.radioOn ? "on" : "off",
                          g.windsOn ? "on" : "off", g.dark ? "on" : "off");
            Log(b);
            break;
        }
        default: return;
    }
    SettingsApply();
    SettingsSave();
    sChromeKey.clear();
}

// ------------------------------------------------------------------ town names (US Census places)
struct Place { float lat, lon; int pop; std::string name; };
std::vector<Place> sPlaces;
bool sPlacesLoaded = false;
void LoadPlaces() {
    if (sPlacesLoaded) return;
    sPlacesLoaded = true;
    std::ifstream f(fs::u8path(gPluginDir) / "map" / "places.txt", std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        Place p{};
        int n = 0;
        if (std::sscanf(line.c_str(), "%f %f %d %n", &p.lat, &p.lon, &p.pop, &n) < 3 || n <= 0) continue;
        p.name = line.substr(size_t(n));
        while (!p.name.empty() && (p.name.back() == '\r' || p.name.back() == ' ')) p.name.pop_back();
        sPlaces.push_back(std::move(p));
    }
    Log("Radar Station: " + std::to_string(sPlaces.size()) + " town names");
}

// ------------------------------------------------------------------ chrome
void BuildScenTab();
void BuildSpawnBox(int y);
void TornadoMark(Surf& s, int cx, int cy);  // Settings > Radar map: a tornado on the ground

void BuildChrome(const std::vector<const FeedWarning*>& warns, const std::string& selKey) {
    sButtons.clear();
    sTexts.clear();
    sChrome.Resize(kW, kH);
    const Theme& t = T();
    Raised(sChrome, 0, 0, kW, kH, t);
    // title bar
    sChrome.Fill(3, 3, kW - 6, kTitleH, t.title);
    Btn(kW - 3 - 2 - 20, 6, 20, 18, kClose, "x", false);
    {  // pop out / back: a small window glyph
        const int bx = kW - 3 - 2 - 20 - 2 - 20;
        Btn(bx, 6, 20, 18, kPopOut, "", false);
        const u32 g = gSettings.dark ? C(230, 230, 230) : C(0, 0, 0);
        sChrome.Fill(bx + 5, 10, 10, 2, g);
        sChrome.HLine(bx + 5, bx + 14, 18, g), sChrome.VLine(bx + 5, 10, 18, g), sChrome.VLine(bx + 14, 10, 18, g);
    }
    // tabs
    Btn(6, kTabY, 96, 30, kTabRadar, "Radar", sTab == 0);
    Btn(104, kTabY, 96, 30, kTabScen, "Scenarios", sTab == 2);
    Btn(202, kTabY, 96, 30, kTabSettings, "Settings", sTab == 1);
    if (sTab == 0) {
        // left column
        // live mode needs X-Plane on the real date and time: otherwise Go Live is greyed out (Stop too, unless a
        // scenario or live mode is running and needs stopping) and the box says why
        GroupBox(kLeftX, kTop, kLeftW, 136, "Feed");
        const bool realTime = XPlaneOnRealTime();
        if (realTime) Btn(kLeftX + 10, kTop + 20, kLeftW - 20, 28, kGoLive, "Go Live", FeedLive());
        else BtnOff(kLeftX + 10, kTop + 20, kLeftW - 20, 28, "Go Live");
        if (realTime || FeedScenario()) Btn(kLeftX + 10, kTop + 52, kLeftW - 20, 28, kStop, "Stop", false);
        else BtnOff(kLeftX + 10, kTop + 52, kLeftW - 20, 28, "Stop");
        if (realTime) Text(kLeftX + 12, kTop + 92, FeedScenario() && !FeedLive() ? "Scenario playing" : "Scenarios: see the tab", t.note);
        else Note(kLeftX + 12, kTop + 86, kLeftW - 24, "Switch X-Plane to the real date and time to use live features.");
        // 6 toggles, 28 high every 34 px (was 5 at 30 / 38: room for "Toggle Cancelled" above the status bar)
        GroupBox(kLeftX, kTop + 146, kLeftW, 226, "Show on scope");
        Btn(kLeftX + 10, kTop + 164, kLeftW - 20, 28, kTRadar, "Toggle Radar", gSettings.showRadar);
        Btn(kLeftX + 10, kTop + 198, kLeftW - 20, 28, kTCounties, "Toggle County Lines", gSettings.showCounties);
        Btn(kLeftX + 10, kTop + 232, kLeftW - 20, 28, kTWarnings, "Toggle Warnings", gSettings.showWarnings);
        Btn(kLeftX + 10, kTop + 266, kLeftW - 20, 28, kTCancelled, "Toggle Cancelled", gSettings.showCancelled);
        Btn(kLeftX + 10, kTop + 300, kLeftW - 20, 28, kTTowns, "Toggle Town Names", gSettings.showTowns);
        Btn(kLeftX + 10, kTop + 334, kLeftW - 20, 28, kTRings, "Toggle Range Rings", gSettings.showRings);
        BuildSpawnBox(kTop + 380);
        GroupBox(kLeftX, kTop + 560, kLeftW, 56, "Display");
        Btn(kLeftX + 10, kTop + 578, kLeftW - 20, 28, kDarkMode, "Dark Mode", gSettings.dark);
        // scope well
        Sunk(sChrome, kScopeX - 2, kScopeY - 2, kScope + 4, kScope + 4, t, C(0, 0, 0));
        // legend
        int y = kTop + 4;
        Text(kLegX, y, "dBZ", t.text);
        y += 18;
        for (int d = 75; d >= 10; d -= 5) {
            sChrome.Fill(kLegX, y, 20, 20, DbzColour(float(d)));
            Text(kLegX + 26, y + 3, std::to_string(d), t.text);
            y += 21;
        }
        y += 12;
        auto key = [&](u32 b1, u32 b2, u32 f1, u32 f2, const char* label) {
            for (int j = 0; j < 18; ++j)
                for (int i = 0; i < 22; ++i) {
                    const bool first = i * 18 + j * 22 < 18 * 22;  // diagonal split (top left / bottom right)
                    const bool edge = i < 2 || j < 2 || i > 19 || j > 15;
                    sChrome.Put(kLegX + i, y + j, edge ? (first ? b1 : b2) : (first ? f1 : f2));
                }
            const int room = kRightX - (kLegX + 28) - 6;  // up to the right column
            const size_t sp = std::string(label).rfind(' ');
            if (TextW(label) > room && sp != std::string::npos) {  // too wide: two lines
                const std::string s = label;
                Text(kLegX + 28, y - 4, s.substr(0, sp), t.text);
                Text(kLegX + 28, y + 11, s.substr(sp + 1), t.text);
                y += 30;
            } else {
                Text(kLegX + 28, y + 2, label, t.text);
                y += 24;
            }
        };
        const u32 bg = t.face;
        auto mix = [&](u32 c, int a) {
            return C((R(c) * a + R(bg) * (255 - a)) / 255, (G(c) * a + G(bg) * (255 - a)) / 255, (B(c) * a + B(bg) * (255 - a)) / 255);
        };
        key(C(255, 32, 32), C(255, 32, 32), mix(C(255, 0, 0), 31), mix(C(255, 0, 0), 31), "TOR WARNING");
        key(C(255, 255, 255), C(255, 32, 32), mix(C(255, 255, 255), 64), mix(C(255, 0, 0), 38), "TOR OBSERVED");
        key(C(255, 0, 255), C(255, 0, 255), mix(C(255, 0, 255), 56), mix(C(255, 0, 255), 56), "SELECTED");
        {  // far-away warnings: a dashed red box
            for (int i = 0; i < 22; ++i)
                if (i % 6 < 4) sChrome.Fill(kLegX + i, y, 1, 2, C(255, 32, 32)), sChrome.Fill(kLegX + i, y + 16, 1, 2, C(255, 32, 32));
            for (int j = 0; j < 18; ++j)
                if (j % 6 < 4) sChrome.Fill(kLegX, y + j, 2, 1, C(255, 32, 32)), sChrome.Fill(kLegX + 20, y + j, 2, 1, C(255, 32, 32));
            Text(kLegX + 28, y + 2, "OUT OF RANGE", t.text);
            y += 24;
        }
        {  // cancelled early: a dark grey outline, no fill
            const u32 g = C(110, 110, 110);
            sChrome.Fill(kLegX, y, 22, 2, g), sChrome.Fill(kLegX, y + 16, 22, 2, g);
            sChrome.Fill(kLegX, y, 2, 18, g), sChrome.Fill(kLegX + 20, y, 2, 18, g);
            Text(kLegX + 28, y + 2, "CANCELLED", t.text);
            y += 24;
        }
        {  // airports with a runway over 5,000 ft
            AirportMark(sChrome, kLegX + 11, y + 9, 360, 1);
            Text(kLegX + 28, y - 4, "AIRPORT", t.text);
            Text(kLegX + 28, y + 11, "5000+ FT", t.text);
            y += 30;
        }
        if (gSettings.markTornadoes) {  // Settings > Radar map: tornadoes on the ground
            TornadoMark(sChrome, kLegX + 11, y + 9);
            Text(kLegX + 28, y - 4, "TORNADO", t.text);
            Text(kLegX + 28, y + 11, "ON GROUND", t.text);
            y += 30;
        }

        // right column: selected warning
        const FeedWarning* sel = nullptr;
        for (const FeedWarning* w : warns)
            if (w->key == selKey) sel = w;
        GroupBox(kRightX, kTop, kRightW, 136, "Selected warning");
        if (sel) Btn(kRightX + 10, kTop + 96, 170, 30, kShowText, "Show warning text...", false);
        // warnings list
        const int rows = std::min<int>(int(warns.size()), kMaxRows);
        const int listH = std::max(1, rows) * 22 + 8;
        GroupBox(kRightX, kListY, kRightW, listH + 30, "Tornado warnings (" + std::to_string(warns.size()) + ")");
        Sunk(sChrome, kRightX + 10, kListY + 20, kRightW - 20, listH, t, t.well);
        for (int i = 0; i < rows; ++i) {
            const int ry = kListY + 24 + i * 22;
            if (warns[size_t(i)]->key == selKey) sChrome.Fill(kRightX + 13, ry, kRightW - 26, 21, C(0, 0, 128));
            sButtons.push_back({kRightX + 13, ry, kRightW - 26, 21, kRow0 + i});
        }
        int y2 = kListY + listH + 40;
        GroupBox(kRightX, y2, kRightW, 96, "Range");
        const int rb = (kRightW - 20 - 12) / 4;
        for (int i = 0; i < 4; ++i)
            Btn(kRightX + 10 + i * (rb + 4), y2 + 20, rb, 30, kR25 + i, std::to_string(int(kRanges[i])) + " NM", gSettings.rangeIdx == i);
        Btn(kRightX + 10, y2 + 56, 150, 30, kCenter, "Center on aircraft", false);
        y2 += 106;
        GroupBox(kRightX, y2, kRightW, 128, "Weather radio");
        Sunk(sChrome, kRightX + 10, y2 + 20, kRightW - 20, 24, t, t.well);
        Btn(kRightX + 10, y2 + 88, 96, 30, kReplay, "Replay", false);
        Btn(kRightX + 112, y2 + 88, 96, 30, kSkip, "Skip", false);
        Btn(kRightX + 214, y2 + 88, kRightW - 224, 30, kRStop, "Stop", false);
    } else if (sTab == 2) {
        BuildScenTab();
    } else {
        BuildSettings();
    }
    // status bar
    Sunk(sChrome, 4, kH - 28, kW - 8 - 260, 24, t, t.face);
    Sunk(sChrome, kW - 4 - 256, kH - 28, 160, 24, t, t.face);
    Sunk(sChrome, kW - 4 - 92, kH - 28, 92, 24, t, t.face);
}

// ------------------------------------------------------------------ scope
struct View {
    double cLat, cLon, ppLat, ppLon;  // centre, pixels per degree
    double X(double lon) const { return kScope / 2.0 + (lon - cLon) * ppLon; }
    double Y(double lat) const { return kScope / 2.0 - (lat - cLat) * ppLat; }
};

View MakeView(double acLat, double acLon) {
    View v;
    v.cLat = acLat + sPanLat;
    v.cLon = acLon + sPanLon;
    v.ppLat = (kScope / 2.0) / (kRanges[gSettings.rangeIdx] / 60.0);
    v.ppLon = v.ppLat * std::cos(v.cLat * kPi / 180.0);
    return v;
}

double IsoT(const std::string& s);  // radarwin_scen.inc
void NatPoll() {
    if (!FeedLive()) {
        if (!sNat.px.empty()) sNat = NatFrame{}, sBaseKey.clear();
        if (!sFar.empty()) sFar.clear(), sFarText.clear(), ++sFarSerial;
        return;
    }
    {
        std::lock_guard<std::mutex> lk(sNatMx);
        if (sNatReady) {
            sNat = std::move(sNatNew);
            sNatNew = NatFrame{};
            sNatReady = false;
            for (int k = 0; k < 256; ++k) sNatLut[k] = k ? DbzColour(k * sNat.scale + sNat.offset) : 0;
            sBaseKey.clear();
        }
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (wall - sNatPollT < 5.0) return;
    sNatPollT = wall;
    {  // far-away warnings (small file; re-parsed only when it changed)
        std::ifstream wf(fs::u8path(gPluginDir) / "live" / "warnings" / "national.json", std::ios::binary);
        std::stringstream ws;
        ws << wf.rdbuf();
        JVal wj;
        if (!ws.str().empty() && ws.str() != sFarText && JParser(ws.str()).Parse(wj)) {
            sFarText = ws.str();
            sFar.clear();
            for (const JVal& w : wj["warnings"].a) {
                FarWarn fw;
                fw.key = w["key"].str();
                for (const JVal& q : w["poly"].a) fw.poly.push_back({q[size_t(0)].num(), q[size_t(1)].num()});
                if (fw.poly.size() >= 3) sFar.push_back(std::move(fw));
            }
            ++sFarSerial;
        }
    }
    if (sNatBusy) return;
    const fs::path rdir = fs::u8path(gPluginDir) / "live" / "radar";
    std::ifstream f(rdir / "national.json", std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    JVal j;
    if (ss.str().empty() || !JParser(ss.str()).Parse(j)) return;
    // a frame left from an earlier session is not shown as today's radar
    if (std::fabs(double(std::time(nullptr)) - IsoT(j["t"].str())) > 20 * 60.0) return;
    NatFrame n;
    n.file = (rdir / fs::u8path(j["file"].str())).u8string();
    if (j["file"].str().empty() || n.file == sNat.file || n.file == sNatWant) return;
    n.latN = j["lat_n"].num(), n.lonW = j["lon_w"].num(), n.dLat = j["dlat"].num(0.02), n.dLon = j["dlon"].num(0.02);
    n.scale = float(j["scale"].num(0.5)), n.offset = float(j["offset"].num(-32));
    if (sNatThread.joinable()) sNatThread.join();
    sNatWant = n.file;
    sNatBusy = true;
    sNatThread = std::thread([n]() mutable {
        std::string err;
        if (radar::ReadPng8(n.file, n.w, n.h, n.px, err)) {
            std::lock_guard<std::mutex> lk(sNatMx);
            sNatNew = std::move(n);
            sNatReady = true;
        }
        sNatBusy = false;
    });
}

void BuildBase(const View& v, bool haveFrame) {
    sBase.Resize(kScope, kScope);
    std::fill(sBase.px.begin(), sBase.px.end(), C(0, 0, 0));
    const bool loc = haveFrame && !sFramePx.empty(), nat = FeedLive() && !sNat.px.empty();
    if (gSettings.showRadar && (loc || nat)) {
        // the local frame (full resolution, around Go Live) where it has data; the nationwide frame elsewhere
        std::vector<int> col(kScope), row(kScope), ncol(kScope), nrow(kScope);
        for (int i = 0; i < kScope; ++i) {
            const double lon = v.cLon + (i + 0.5 - kScope / 2.0) / v.ppLon, lat = v.cLat - (i + 0.5 - kScope / 2.0) / v.ppLat;
            col[size_t(i)] = loc ? int(std::floor((lon - sFrame.lonW) / sFrame.dLon + 0.5)) : -1;
            row[size_t(i)] = loc ? int(std::floor((sFrame.latN - lat) / sFrame.dLat + 0.5)) : -1;
            ncol[size_t(i)] = nat ? int(std::floor((lon - sNat.lonW) / sNat.dLon + 0.5)) : -1;
            nrow[size_t(i)] = nat ? int(std::floor((sNat.latN - lat) / sNat.dLat + 0.5)) : -1;
        }
        for (int j = 0; j < kScope; ++j) {
            const int r = row[size_t(j)], nr = nrow[size_t(j)];
            const bool rowLoc = r >= 0 && r < sFrameH, rowNat = nr >= 0 && nr < sNat.h;
            if (!rowLoc && !rowNat) continue;
            const uint8_t* src = rowLoc ? &sFramePx[size_t(r) * sFrameW] : nullptr;
            const uint8_t* nsrc = rowNat ? &sNat.px[size_t(nr) * sNat.w] : nullptr;
            u32* dst = &sBase.px[size_t(j) * kScope];
            for (int i = 0; i < kScope; ++i) {
                const int c = col[size_t(i)];
                if (src && c >= 0 && c < sFrameW) {
                    if (src[c] && sLut[src[c]]) dst[i] = sLut[src[c]];
                } else if (nsrc) {
                    const int nc = ncol[size_t(i)];
                    if (nc >= 0 && nc < sNat.w && nsrc[nc] && sNatLut[nsrc[nc]]) dst[i] = sNatLut[nsrc[nc]];
                }
            }
        }
    }
    if (gSettings.showCounties) {
        const double la0 = v.cLat - (kScope / 2.0 + 4) / v.ppLat, la1 = v.cLat + (kScope / 2.0 + 4) / v.ppLat;
        const double lo0 = v.cLon - (kScope / 2.0 + 4) / v.ppLon, lo1 = v.cLon + (kScope / 2.0 + 4) / v.ppLon;
        for (int pass = 0; pass < 2; ++pass)  // counties first, state lines on top
            for (const Line& l : sLines) {
                if (l.kind != pass || l.la1 < la0 || l.la0 > la1 || l.lo1 < lo0 || l.lo0 > lo1) continue;
                const u32 c = pass ? C(255, 242, 122) : C(232, 208, 0);
                for (size_t k = 2; k + 1 < l.p.size(); k += 2)
                    sBase.Line(v.X(l.p[k - 1]), v.Y(l.p[k - 2]), v.X(l.p[k + 1]), v.Y(l.p[k]), c, pass ? 2 : 1);
            }
    }
}

// Airports with a runway over 5,000 ft (user, 2026-12-07) on the Radar scope and the Scenarios preview: a chart-style
// mark - a ring with a bar along the longest runway - in lavender with a black edge (no radar colour is like it).
constexpr int kBigRunwayFt = 5000;
constexpr u32 kAirportCol = C(190, 160, 255);
int RunwayHdg(const std::string& end) {  // "09L" -> 90, "36" -> 360; -1 if the name has no number
    int n = 0, digits = 0;
    for (char c : end) {
        if (c < '0' || c > '9') break;
        n = n * 10 + (c - '0');
        ++digits;
    }
    return digits && n >= 1 && n <= 36 ? n * 10 : -1;
}
// size 0: a small dot (zoomed far out); 1: the ring with the runway bar
void AirportMark(Surf& s, double x, double y, int hdg, int size) {
    if (size <= 0) {
        s.Fill(int(x) - 2, int(y) - 2, 4, 4, C(0, 0, 0));
        s.Fill(int(x) - 1, int(y) - 1, 2, 2, kAirportCol);
        return;
    }
    for (int pass = 0; pass < 2; ++pass) {
        const u32 c = pass ? kAirportCol : C(0, 0, 0);
        for (int a = 0; a < 360; a += 4) {
            const double r = 5.0, ca = std::cos(a * kPi / 180), sa = std::sin(a * kPi / 180);
            if (pass) s.Put(int(std::lround(x + r * ca)), int(std::lround(y + r * sa)), c);
            else
                for (double rr : {4.0, 6.0}) s.Put(int(std::lround(x + rr * ca)), int(std::lround(y + rr * sa)), c);
        }
        if (hdg >= 0) {  // the runway, through the ring and a little beyond it
            const double h = hdg * kPi / 180.0, dx = std::sin(h) * 8.0, dy = -std::cos(h) * 8.0;
            s.Line(x - dx, y - dy, x + dx, y + dy, c, pass ? 2 : 4);
        }
    }
}
// a label goes in only where it overlaps nothing placed yet
bool PlaceLabel(std::vector<std::array<int, 4>>& boxes, int x, int y, const std::string& text, int limitW, int limitH, int top) {
    const int w = TextW(text), h = FontH();
    if (x < 2 || y < top || x + w > limitW - 2 || y + h > limitH - 2) return false;
    for (const auto& b : boxes)
        if (x - 3 < b[2] && x + w + 3 > b[0] && y - 2 < b[3] && y + h + 2 > b[1]) return false;
    boxes.push_back({x, y, x + w, y + h});
    return true;
}

void DrawSpawnOnScope(const View& v);
void DrawBigAirports(const View& v, bool labels);
// a tornado on the ground (as the X-Plane map layer: touchdown to rope-out)
bool OnGround(const Storm& s) {
    return s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround || s.stage == TorStage::RopeOut;
}
// its mark (Settings > Radar map): a red triangle pointing down, white edge, black rim; (cx, cy) = the tornado
void TornadoMark(Surf& s, int cx, int cy) {
    auto tri = [&](double k) {
        return std::vector<std::pair<double, double>>{{cx - 7 * k, cy - 5 * k}, {cx + 7 * k, cy - 5 * k}, {double(cx), cy + 7 * k}};
    };
    s.FillPoly(tri(1.45), C(0, 0, 0));
    const auto p = tri(1.0);
    s.FillPoly(p, C(255, 32, 32));
    for (size_t k = 0; k < 3; ++k) s.Line(p[k].first, p[k].second, p[(k + 1) % 3].first, p[(k + 1) % 3].second, C(255, 255, 255));
}

void BuildOverlay(const View& v, const std::vector<const FeedWarning*>& warns, const std::string& selKey, bool flashOn,
                  double acLat, double acLon, float hdg) {
    sScopeSurf = sBase;
    if (gSettings.showWarnings && FeedLive()) {  // far-away warnings: dashed red outlines, no fill
        for (const FarWarn& fw : sFar) {
            double phase = 0;
            for (size_t k = 0; k < fw.poly.size(); ++k) {
                const LatLon &a = fw.poly[k], &b = fw.poly[(k + 1) % fw.poly.size()];
                const double x0 = v.X(a.second), y0 = v.Y(a.first), x1 = v.X(b.second), y1 = v.Y(b.first);
                const double len = std::hypot(x1 - x0, y1 - y0);
                if (len > 4000 || ((x0 < -50 && x1 < -50) || (x0 > kScope + 50 && x1 > kScope + 50) ||
                                   (y0 < -50 && y1 < -50) || (y0 > kScope + 50 && y1 > kScope + 50))) {
                    phase += len;
                    continue;  // off the scope
                }
                for (double d = 0; d < len; d += 1.0) {  // 7 px on, 5 px off, carried round the corners
                    if (std::fmod(phase + d, 12.0) < 7.0)
                        sScopeSurf.Fill(int(x0 + (x1 - x0) * d / len) - 1, int(y0 + (y1 - y0) * d / len) - 1, 2, 2, C(255, 32, 32));
                }
                phase += len;
            }
        }
    }
    if (gSettings.showCancelled) {  // cancelled early: dark grey outline until the time it would have ended
        for (const FeedWarning& w : FeedCancelledWarnings()) {
            std::vector<std::pair<double, double>> p;
            for (const LatLon& q : w.poly) p.push_back({v.X(q.second), v.Y(q.first)});
            for (size_t k = 0; k < p.size(); ++k)
                sScopeSurf.Line(p[k].first, p[k].second, p[(k + 1) % p.size()].first, p[(k + 1) % p.size()].second,
                                C(110, 110, 110), 2);
        }
    }
    if (gSettings.showWarnings) {
        const FeedWarning* sel = nullptr;
        auto draw = [&](const FeedWarning* w) {
            std::vector<std::pair<double, double>> p;
            for (const LatLon& q : w->poly) p.push_back({v.X(q.second), v.Y(q.first)});
            const bool hot = Hot(*w), lit = flashOn && hot, isSel = w->key == selKey;
            const u32 stroke = lit ? C(255, 255, 255) : isSel ? C(255, 0, 255) : C(255, 32, 32);
            const u32 fill = lit ? C(255, 255, 255, 77) : isSel ? C(255, 0, 255, 56) : hot ? C(255, 0, 0, 77) : C(255, 0, 0, 31);
            sScopeSurf.FillPoly(p, fill);
            for (size_t k = 0; k < p.size(); ++k)
                sScopeSurf.Line(p[k].first, p[k].second, p[(k + 1) % p.size()].first, p[(k + 1) % p.size()].second, stroke,
                                isSel ? 3 : 2);
        };
        for (const FeedWarning* w : warns)
            if (w->key == selKey) sel = w;
            else draw(w);
        if (sel) draw(sel);
    }
    DrawBigAirports(v, false);  // under the rings and the aircraft
    const double ax = v.X(acLon), ay = v.Y(acLat);
    if (gSettings.showRings)
        for (int ring = 1; ring <= 2; ++ring) {
            const double rr = kScope / 2.0 * ring / 2.0;
            for (int k = 0; k < 360; ++k) {
                if ((k / 4) % 2) continue;  // dashes
                const double a0 = k * kPi / 180.0, a1 = (k + 1) * kPi / 180.0;
                sScopeSurf.Line(ax + rr * std::cos(a0), ay + rr * std::sin(a0), ax + rr * std::cos(a1), ay + rr * std::sin(a1),
                                C(200, 200, 200));
            }
        }
    // tornadoes on the ground (Settings > Radar map): under the aircraft arrow; their ratings are placed below
    std::vector<std::pair<int, int>> torAt;
    std::vector<int> torEf;
    if (gSettings.markTornadoes)
        for (const Storm& s : StormList()) {
            if (!OnGround(s)) continue;
            const double x = v.X(s.torLon), y = v.Y(s.torLat);
            if (x < -10 || y < -10 || x > kScope + 10 || y > kScope + 10) continue;
            TornadoMark(sScopeSurf, int(std::lround(x)), int(std::lround(y)));
            torAt.push_back({int(std::lround(x)), int(std::lround(y))});
            torEf.push_back(std::clamp(s.ef, 0, 5));
        }
    // aircraft: white arrow pointing along the heading
    const double h = hdg * kPi / 180.0, ch = std::cos(h), sh = std::sin(h);
    const double pts[4][2] = {{0, -11}, {7, 7}, {0, 2}, {-7, 7}};
    std::vector<std::pair<double, double>> p;
    for (const auto& q : pts) p.push_back({ax + q[0] * ch - q[1] * sh, ay + q[0] * sh + q[1] * ch});
    sScopeSurf.FillPoly(p, C(255, 255, 255));
    for (size_t k = 0; k < p.size(); ++k) sScopeSurf.Line(p[k].first, p[k].second, p[(k + 1) % 4].first, p[(k + 1) % 4].second, C(0, 0, 0));
    // texts on the scope
    sScopeTexts.clear();
    DrawSpawnOnScope(v);  // right-click "Spawn at airport" picks
    if (gSettings.showRings) {
        // each label sits on its ring: top right if it fits, else the nearest spot around the ring that lies wholly
        // inside the scope; no visible spot (ring off the screen) -> no label
        const int fh = FontH();
        for (int ring = 1; ring <= 2; ++ring) {
            const double rr = kScope / 2.0 * ring / 2.0;
            const std::string label = std::to_string(int(kRanges[gSettings.rangeIdx] * ring / 2)) + " NM";
            const int tw = TextW(label);
            for (int step = 0; step <= 24; ++step) {  // 15 deg steps either way: the whole ring
                const int sgn = step % 2 ? 1 : -1, deg = -45 + sgn * ((step + 1) / 2) * 15;  // -45 = up and to the right
                const double a = deg * kPi / 180.0;
                const int x = int(ax + rr * std::cos(a)) + 4, y = int(ay + rr * std::sin(a)) - fh - 2;
                if (x >= 4 && y >= 26 && x + tw <= kScope - 4 && y + fh <= kScope - 4) {  // 26: clear of the top line
                    sScopeTexts.push_back({x, y, label, kGrey});
                    break;
                }
            }
        }
    }
    for (size_t k = 0; k < torAt.size(); ++k) {  // tornado ratings, right of their marks (town names keep clear)
        const std::string label = "EF" + std::to_string(torEf[k]);
        const int fh = FontH(), tx = torAt[k].first + 10, ty = torAt[k].second - fh / 2 - 1;
        if (tx + TextW(label) <= kScope - 2 && tx >= 2 && ty >= 26 && ty + fh <= kScope - 2)
            sScopeTexts.push_back({tx, ty, label, kWhite, true});
    }
    if (gSettings.showTowns) {
        // biggest first; a name is left out where it would overlap one already placed (or the ring labels)
        static const int kMinPop[] = {500, 3000, 20000, 100000};  // 25 / 50 / 100 / 250 NM
        const int minPop = kMinPop[std::clamp(gSettings.rangeIdx, 0, 3)], fh = FontH();
        std::vector<std::array<int, 4>> boxes;
        for (const TextItem& it : sScopeTexts) boxes.push_back({it.x, it.y, it.x + TextW(it.s), it.y + fh});
        int placed = 0;
        for (const Place& p : sPlaces) {
            if (p.pop < minPop) break;  // sorted by population
            const double x = v.X(p.lon), y = v.Y(p.lat);
            if (x < 2 || y < 26 || x > kScope - 2 || y > kScope - 2) continue;
            const int tx = int(x) + 4, ty = int(y) - fh / 2 - 1, tw = TextW(p.name);
            if (tx + tw > kScope - 2 || ty + fh > kScope - 2) continue;
            bool clash = false;
            for (const auto& bx : boxes)
                if (tx - 3 < bx[2] && tx + tw + 3 > bx[0] && ty - 2 < bx[3] && ty + fh + 2 > bx[1]) { clash = true; break; }
            if (clash) continue;
            boxes.push_back({tx, ty, tx + tw, ty + fh});
            sScopeSurf.Fill(int(x) - 1, int(y) - 1, 3, 3, C(255, 255, 255));
            sScopeTexts.push_back({tx, ty, p.name, kWhite});
            if (++placed >= 60) break;
        }
    }
    DrawBigAirports(v, true);  // their codes, where town names and ring labels leave room
}

#include "radarwin_scen.inc"
#include "radarwin_spawn.inc"

void DrawStr(int l, int t, const TextItem& it);
void DrawStrBacked(int l, int t, const TextItem& it);

double WallNow();
void DrawMapCursor(int l, int t);
void DrawScenTab(int l, int t, bool flashOn) {
    Scen* sc = CurScen();
    if (!sc) return;
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (sLoopPlay && !sc->frames.empty() && wall - sLoopLast > 0.15) {  // the loop: a scan every 0.15 s
        sLoopLast = wall;
        sScenIdx = (sScenIdx + 1) % int(sc->frames.size());
    }
    const double tt = ScenTime(*sc);
    const ScenAirport* ap = CurAirport(*sc);
    const bool anyHot = std::any_of(sc->warns.begin(), sc->warns.end(), [&](const ScenWarn& w) { return w.hot && w.b <= tt && tt < w.e; });
    const std::string key = sc->name + "|" + std::to_string(sScenIdx) + "|" + std::to_string(anyHot && flashOn) + "|" + (ap ? ap->id : "") +
                            "|" + std::to_string(sPickSerial) +
                            "|" + std::to_string(sPvZoom) + "," + std::to_string(sPvLat) + "," + std::to_string(sPvLon) +
                            "|" + std::to_string(gSettings.scenShowRadar);
    if (key != sPrevKey || sPrevTex.id == 0) {
        sPrevKey = key;
        BuildPreview(*sc, tt, flashOn);
        sPrevTex.Upload(sPrev);
    }
    sPrevTex.Draw(l + kPrevX, t - kPrevY, l + kPrevX + kPrev, t - kPrevY - kPrev);
    {  // time slider: track, blue fill up to the thumb, thumb
        const int w = kTimeX1 - kTimeX0, nf = std::max(1, int(sc->frames.size()));
        const std::string tk = std::to_string(sScenIdx) + "|" + std::to_string(nf) + "|" + std::to_string(gSettings.dark);
        if (tk != sTimeKey || sTimeTex.id == 0) {
            sTimeKey = tk;
            const Theme& th = T();
            sTimeSurf.Resize(w, 28);
            std::fill(sTimeSurf.px.begin(), sTimeSurf.px.end(), th.face);
            Sunk(sTimeSurf, 0, 11, w, 6, th, gSettings.dark ? C(0, 0, 0) : C(255, 255, 255));
            const int tx = int(double(sScenIdx) / std::max(1, nf - 1) * (w - 11));
            if (tx > 2) sTimeSurf.Fill(2, 13, tx - 2, 2, C(26, 115, 232));
            Raised(sTimeSurf, tx, 4, 11, 20, th);
            sTimeTex.Upload(sTimeSurf);
        }
        sTimeTex.Draw(l + kTimeX0, t - kTimeY, l + kTimeX1, t - kTimeY - 28);
    }
    for (const TextItem& it : sPrevTexts) {
        const TextItem d{kPrevX + it.x, kPrevY + it.y, it.s, it.col, it.bold};
        if (it.col == kGreen) DrawStrBacked(l, t, d);  // the green status line
        else DrawStr(l, t, d);
    }
    const Theme& th = T();
    DrawStr(l, t, {kPrevX, kTimeY + 36, DateStr(tt) + "   " + HhMm(tt) + "  (" + LocalCdt(tt) + ")", th.text, true});
    const int rx = kPrevX + kPrev + 14, rw = kW - 10 - rx, sy = kH - 36 - 232;
    if (ap) {
        DrawStr(l, t, {rx + 14, sy + 22, Fit("Airport: " + ap->id + " " + ap->name, rw - 28), th.text});
        DrawStr(l, t, {rx + 14, sy + 40, Fit("Runway " + (ap->runways.empty() ? std::string("?") : ap->runways[0]) + ", " +
                                                (ap->surf.empty() ? std::string() : ap->surf + ", ") + FtStr(ap->rwyFt) + " ft, " +
                                                std::to_string(ap->nm) + " NM from " + sc->airport, rw - 28), th.text});
    }
    const double st = StartTime(*sc);  // a quick start's own time, else the scan shown
    DrawStr(l, t, {rx + 14, sy + 58, "Date: " + DateStr(st), th.text});
    DrawStr(l, t, {rx + 14, sy + 76, "Time: " + HhMm(st) + " (" + LocalCdt(st) + ")", th.text});
    if (const QuickStart* q = CurQuick(*sc))
        DrawStr(l, t, {rx + 14, sy + 94, Fit("Quick start: " + q->name, rw - 28), th.text, true});
    if (!sPendScen.empty()) DrawStr(l, t, {rx + 14, sy + 154, "Loading the flight...", th.text, true});
}

void SetScenTimeFromX(int lx) {
    if (Scen* sc = CurScen()) {
        const int n = int(sc->frames.size());
        if (n <= 1) return;
        const double f = double(lx - kTimeX0 - 5) / double(kTimeX1 - kTimeX0 - 11);
        sScenIdx = std::clamp(int(std::lround(f * (n - 1))), 0, n - 1);
        sLoopPlay = false;
        sQs = -1;  // your own time: the quick start goes (its airport stays)
    }
}

// ------------------------------------------------------------------ the window callbacks
void DrawStr(int l, int t, const TextItem& it) {
    if (it.s.empty()) return;
    int x = it.x;
    if (it.center) x += (it.w - TextW(it.s)) / 2;
    const int y = t - it.y - FontH() + 2;
    float col[3] = {it.col[0], it.col[1], it.col[2]};
    std::vector<char> buf(it.s.begin(), it.s.end());
    buf.push_back(0);
    XPLMDrawString(col, l + x, y, buf.data(), nullptr, xplmFont_Proportional);
    if (it.bold) XPLMDrawString(col, l + x + 1, y, buf.data(), nullptr, xplmFont_Proportional);
}
// ------------------------------------------------------------------ loading bar (status bar, left part)
// Shown while something is loading, so the user can see the program is working: a new flight (Play Scenario,
// Spawn aircraft: X-Plane gives no progress, so the blocks slide), the live helper's Go Live catch-up
// (live/progress.json: radar scans, warning texts) and the plugin's own radar catch-up (finding storms).
struct LiveProgress { std::string stage; int done = 0, total = 0; double wall = 0; };
LiveProgress ReadLiveProgress() {
    static LiveProgress last;
    static double readT = 0;
    const double w = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (w - readT < 0.3) return last;
    readT = w;
    std::ifstream f(fs::u8path(gPluginDir) / "live" / "progress.json", std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    JVal j;
    if (!ss.str().empty() && JParser(ss.str()).Parse(j))
        last = {j["stage"].str(), int(j["done"].num()), int(j["total"].num()), j["wall"].num()};
    return last;
}
bool DrawLoading(int l, int t) {
    std::string label;
    int done = 0, total = 0;  // total 0: no percentage (sliding blocks)
    if (!sPendScen.empty() || sPendLive) {
        label = sPendWait < 0 ? "Loading the new flight in X-Plane..." : sPendLive ? "Restarting live mode..." : "Starting the scenario...";
    } else {
        if (FeedLive() && !XPlaneOnRealTime()) return false;  // nothing loads on the wrong clock: the status bar says why
        bool on = false;
        if (FeedLive()) {
            const LiveProgress p = ReadLiveProgress();
            if (!p.stage.empty() && std::fabs(double(std::time(nullptr)) - p.wall) < 60) {  // the helper is on it
                label = p.stage == "radar" ? "Downloading radar scans" : p.stage == "warnings" ? "Downloading warning texts" : "Loading";
                done = p.done, total = p.total, on = true;
            }
        }
        int d = 0, n = 0;
        if (!on && FeedRunning() && RadarCatchUpProgress(d, n)) {
            if (n > 0) label = "Finding storms in the radar", done = d, total = n;
            else label = FeedLive() ? "Waiting for the first radar scans..." : "Loading the radar...";
            on = true;
        }
        if (!on) return false;
    }
    const Theme& th = T();
    if (total > 0) label += " " + std::to_string(std::min(done, total)) + " / " + std::to_string(total);
    DrawStr(l, t, {10, kH - 24, label, th.text, true});
    // the bar: a sunk field with navy blocks, Windows 95 style
    const int bx0 = l + 330, bx1 = l + kW - 8 - 260 - 6, by0 = t - (kH - 25), by1 = t - (kH - 9);
    XPLMSetGraphicsState(0, 0, 0, 0, 1, 0, 0);
    auto rect = [](int x0, int y0, int x1, int y1, u32 c) {
        glColor4f(R(c) / 255.0f, G(c) / 255.0f, B(c) / 255.0f, 1);
        glBegin(GL_QUADS);
        glVertex2i(x0, y0), glVertex2i(x1, y0), glVertex2i(x1, y1), glVertex2i(x0, y1);
        glEnd();
    };
    rect(bx0, by0, bx1, by1, th.shadow);              // sunk edge
    rect(bx0 + 1, by0 - 1, bx1, by1, th.hilite);
    rect(bx0 + 1, by0 - 1, bx1 - 1, by1 + 1, th.well);  // field
    const int fx0 = bx0 + 3, fx1 = bx1 - 3, fy0 = by0 - 3, fy1 = by1 + 3, bw = 10, gap = 2;
    const int nBlocks = (fx1 - fx0 + gap) / (bw + gap);
    int first = 0, last = 0;
    if (total > 0) {
        last = int(double(std::min(done, total)) / total * nBlocks + 0.5);
    } else {  // no percentage: a group of blocks slides across
        const double w = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const int span = nBlocks + 8;
        first = int(std::fmod(w * 20.0, double(span))) - 8;
        last = first + 8;
    }
    for (int k = std::max(0, first); k < std::min(last, nBlocks); ++k) rect(fx0 + k * (bw + gap), fy0, fx0 + k * (bw + gap) + bw, fy1, C(0, 0, 128));
    return true;
}

// text on a black box (the green status line on the scope and the Scenarios map), easy to read over radar
void DrawStrBacked(int l, int t, const TextItem& it) {
    if (it.s.empty()) return;
    const int x0 = l + it.x - 4, x1 = l + it.x + TextW(it.s) + (it.bold ? 1 : 0) + 4;
    const int y0 = t - it.y + 3, y1 = t - it.y - FontH() - 1;
    XPLMSetGraphicsState(0, 0, 0, 0, 1, 0, 0);
    glColor4f(0, 0, 0, 0.85f);
    glBegin(GL_QUADS);
    glVertex2i(x0, y0), glVertex2i(x1, y0), glVertex2i(x1, y1), glVertex2i(x0, y1);
    glEnd();
    DrawStr(l, t, it);
}

void Draw(XPLMWindowID win, void*) {
    const auto t0 = std::chrono::steady_clock::now();
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    LoadLines();
    LoadPlaces();
    const double now = NowT();
    double acLat = 0, acLon = 0, acEl = 0;
    AircraftGeo(acLat, acLon, acEl);
    static XPLMDataRef psi = XPLMFindDataRef("sim/flightmodel/position/psi");
    const float hdg = psi ? XPLMGetDataf(psi) : 0.0f;
    const std::vector<const FeedWarning*> warns = ActiveWarnings(now);
    if (!warns.empty() && std::none_of(warns.begin(), warns.end(), [](const FeedWarning* w) { return w->key == sSel; }))
        sSel = warns.front()->key;
    const bool anyHot = std::any_of(warns.begin(), warns.end(), [](const FeedWarning* w) { return Hot(*w); });
    const bool flashOn = anyHot && std::fmod(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), 1.0) < 0.5;

    NatPoll();  // live mode: the nationwide frame
    // radar frame
    RadarReflInfo fi;
    const bool haveFrame = RadarReflAt(now, fi);
    if (haveFrame && fi.path != sFramePath) {
        std::string err;
        int w = 0, h = 0;
        std::vector<uint8_t> px;
        if (radar::ReadPng8(fi.path, w, h, px, err)) {
            sFramePx.swap(px), sFrameW = w, sFrameH = h, sFrame = fi;
            for (int k = 0; k < 256; ++k) sLut[k] = k ? DbzColour(k * fi.scale + fi.offset) : 0;
        }
        sFramePath = fi.path;  // a bad file is not retried every frame
    }

    // chrome
    const UserSettings& g = gSettings;
    char ck[640];
    std::snprintf(ck, sizeof ck, "%d%d%d%d%d%d%d%d%d%d|%s|%zu|%d|%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d|%d", g.dark, sTab, g.showRadar,
                  g.showCounties, g.showWarnings, g.showRings, g.rangeIdx, FeedLive(), FeedScenario(), RadioOn(), sSel.c_str(),
                  warns.size(), g.brainMode, g.showTowns, g.radioOn, g.radioRangeNm, g.radioVol, g.liveRangeNm, g.windowMode,
                  g.masterVol, g.sirensOn, g.sirenVol, g.roarOn, g.roarVol, g.windsOn, g.windStrength, g.keepOnReload, g.markTornadoes, g.scenShowRadar, g.ackVersion,
                  int(InVr()), sSliderDrag);
    const std::string ckey = std::string(ck) + "|" + std::to_string(sScenSel) + "," + std::to_string(sScenAp) + "," +
                             std::to_string(sQs) + "," + std::to_string(sComboOpen) + "," + std::to_string(sLoopPlay) + "," +
                             std::to_string(sPickSerial) + "," + std::to_string(sPvZoom) + "," +
                             std::to_string(sSpawnSerial) + std::to_string(sSpawn.usePaved) + std::to_string(sPendLive) +
                             std::to_string(sPendScen.empty()) + std::to_string(g.showCancelled) +
                             std::to_string(XPlaneOnRealTime());  // Feed box greyed out while X-Plane is off real time
    if (sChromeKey != ckey || sChromeTex.id == 0) {
        sChromeKey = ckey;
        BuildChrome(warns, sSel);
        sChromeTex.Upload(sChrome);
    }
    sChromeTex.Draw(l, t, l + kW, t - kH);

    if (sTab == 0) {
        const View v = MakeView(acLat, acLon);
        // rebuild the base when the scan, range or layers changed, or the view moved by a pixel or more
        static double lastLat = 1e9, lastLon = 1e9;
        const bool moved = std::fabs(v.cLat - lastLat) * v.ppLat >= 1.0 || std::fabs(v.cLon - lastLon) * v.ppLon >= 1.0;
        const std::string bkey = (haveFrame ? sFramePath : std::string("-")) + "|" + sNat.file + "|" + std::to_string(gSettings.rangeIdx) +
                                 std::to_string(gSettings.showRadar) + std::to_string(gSettings.showCounties);
        if (bkey != sBaseKey || moved || sBase.w == 0) {
            sBaseKey = bkey;
            lastLat = v.cLat, lastLon = v.cLon;
            BuildBase(v, haveFrame);
            sOverKey.clear();
        }
        std::string okey = std::to_string(flashOn) + sSel + std::to_string(gSettings.showWarnings) + std::to_string(gSettings.showRings) +
                           std::to_string(gSettings.showTowns) + "|" + std::to_string(sFarSerial) + "," + std::to_string(sSpawnSerial) + std::to_string(sSpawn.usePaved) + "|" +
                           std::to_string(int(v.X(acLon))) + "," + std::to_string(int(v.Y(acLat))) + "," + std::to_string(int(hdg / 3));
        for (const FeedWarning* w : warns) okey += w->key + w->productId;
        okey += "|c" + std::to_string(gSettings.showCancelled);
        if (gSettings.markTornadoes) {  // a mark moves a pixel, or a rating changes: rebuild the overlay
            const View ov{lastLat, lastLon, v.ppLat, v.ppLon};
            for (const Storm& s : StormList())
                if (OnGround(s)) okey += "|t" + std::to_string(int(ov.X(s.torLon))) + "," + std::to_string(int(ov.Y(s.torLat))) + "," + std::to_string(s.ef);
        }
        for (const FeedWarning& w : FeedCancelledWarnings()) okey += w.key;
        if (okey != sOverKey) {
            sOverKey = okey;
            BuildOverlay(View{lastLat, lastLon, v.ppLat, v.ppLon}, warns, sSel, flashOn, acLat, acLon, hdg);
            sScopeTex.Upload(sScopeSurf);
        }
        sScopeTex.Draw(l + kScopeX, t - kScopeY, l + kScopeX + kScope, t - kScopeY - kScope);
    }

    // texts: chrome
    for (const TextItem& it : sTexts) DrawStr(l, t, it);
    if (sTab == 2) DrawScenTab(l, t, flashOn);
    const Theme& th = T();
    std::string mode = FeedLive() ? "LIVE" : FeedScenario() ? "SCENARIO" : "NO FEED";
    DrawStr(l, t, {9, 7, "Radar Station", th.titleText, true});
    if (sTab == 0) {
        // scope texts
        char top[128];
        std::snprintf(top, sizeof top, "%s  %s  REFL  RANGE %d NM", mode.c_str(),
                      haveFrame ? HhMm(sFrame.t).c_str() : "NO RADAR", int(kRanges[gSettings.rangeIdx]));
        DrawStrBacked(l, t, {kScopeX + 8, kScopeY + 6, top, kGreen});
        for (const TextItem& it : sScopeTexts) DrawStr(l, t, {kScopeX + it.x, kScopeY + it.y, it.s, it.col, it.bold});
        // selected warning
        const FeedWarning* sel = nullptr;
        for (const FeedWarning* w : warns)
            if (w->key == sSel) sel = w;
        const int tw = kRightW - 24;
        if (sel) {
            DrawStr(l, t, {kRightX + 12, kTop + 20, Fit("Tornado Warning " + sel->wfo + " " + WarnNum(*sel), tw), th.text, true});
            DrawStr(l, t, {kRightX + 12, kTop + 38, Fit(sel->area.empty() ? "(counties not given)" : PrettyArea(sel->area), tw), th.text});
            std::string mot = sel->haveMotion ? "storm moving from " + std::to_string(int(std::lround(sel->dirFrom))) + " at " +
                                                    std::to_string(int(std::lround(sel->speedKt))) + " kt"
                                              : "storm motion not given";
            DrawStr(l, t, {kRightX + 12, kTop + 56, Fit(TagText(*sel) + " - " + mot, tw), th.text});
            double cla = 0, clo = 0;
            for (const LatLon& q : sel->poly) cla += q.first, clo += q.second;
            cla /= double(sel->poly.size()), clo /= double(sel->poly.size());
            const double dn = (cla - acLat) * 60, de = (clo - acLon) * 60 * std::cos(acLat * kPi / 180);
            static const char* kComp[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
            const int ci = int(std::fmod(std::atan2(de, dn) * 180 / kPi + 360 + 22.5, 360) / 45) % 8;
            char d[160];
            std::snprintf(d, sizeof d, "Issued %s - expires %s - %.0f NM %s of you", HhMm(sel->issue).c_str(),
                          HhMm(sel->expire).c_str(), std::hypot(dn, de), kComp[ci]);
            DrawStr(l, t, {kRightX + 12, kTop + 74, Fit(d, tw), th.text});
        } else {
            DrawStr(l, t, {kRightX + 12, kTop + 22, FeedRunning() ? "No tornado warnings in force" : "No feed running", th.note});
        }
        // warning list rows
        const int rows = std::min<int>(int(warns.size()), kMaxRows);
        for (int i = 0; i < rows; ++i) {
            const FeedWarning* w = warns[size_t(i)];
            std::string label = w->wfo + " " + WarnNum(*w) + "  " + PrettyArea(w->area) + "  -" + HhMm(w->expire);
            if (Hot(*w)) label += "  [OBSERVED]";
            DrawStr(l, t, {kRightX + 18, kListY + 27 + i * 22, Fit(label, kRightW - 36), w->key == sSel ? th.selText : th.wellText});
        }
        if (warns.empty())
            DrawStr(l, t, {kRightX + 18, kListY + 27, Fit(FeedLiveWarningsDown() ? "Warnings source unreachable - retrying (every 2-10 min)" : "None", kW - kRightX - 40), th.note});
        if (int(warns.size()) > kMaxRows) DrawStr(l, t, {kRightX + 12, kListY + 30 + kMaxRows * 22 + 6, "+" + std::to_string(warns.size() - kMaxRows) + " more", th.note});
        // radio
        const int listH = std::max(1, rows) * 22 + 8;
        const int ry = kListY + listH + 40 + 106;
        DrawStr(l, t, {kRightX + 16, ry + 25, std::string("Radio warnings: ") + (RadioOn() ? "Enabled" : "Disabled"), th.wellText, true});
        if (RadioOn()) {
            const std::string key = RadioPlayingKey();
            const FeedWarning* rw = nullptr;
            for (const FeedWarning* w : warns)
                if (w->key == key) rw = w;
            if (rw) {
                DrawStr(l, t, {kRightX + 12, ry + 50, Fit("Now reading: Tornado Warning " + rw->wfo + " " + WarnNum(*rw), tw), th.text});
                DrawStr(l, t, {kRightX + 12, ry + 66, Fit(PrettyArea(rw->area) + ", until " + HhMm(rw->expire), tw), th.text});
            } else {
                DrawStr(l, t, {kRightX + 12, ry + 50, Fit(RadioDescribe(), tw), th.note});
            }
        } else {
            DrawStr(l, t, {kRightX + 12, ry + 50, "Turn them on under Settings.", th.note});
        }
        if (haveFrame) {
            char rl[96];
            std::snprintf(rl, sizeof rl, "Radar scan %s (%.1f min old)", HhMm(sFrame.t).c_str(), std::max(0.0, now - sFrame.t) / 60.0);
            DrawStr(l, t, {kRightX + 4, ry + 136, rl, th.text});
        }
    }
    // status bar
    std::string st = FeedLive() ? (XPlaneOnRealTime() ? "Live feed running"
                                                      : "Live feed paused - switch X-Plane to the real date and time")
                   : FeedScenario() ? "Scenario: " + FeedScenarioName()
                   : XPlaneOnRealTime() ? "No feed - Go Live or Play Scenario"
                                        : "No feed - Play Scenario (Go Live needs X-Plane on the real date and time)";
    if (!FeedRunning() && !FeedStopMessage().empty()) st = FeedStopMessage();  // why the scenario stopped by itself
    if (haveFrame) st += " - radar " + HhMm(sFrame.t);
    if (FeedLiveWarningsDown()) st += " - WARNINGS SOURCE UNREACHABLE (retrying)";
    else if (FeedLiveWarningsBackup()) st += " - warnings via backup source (IEM down)";
    if (!DrawLoading(l, t)) DrawStr(l, t, {10, kH - 24, Fit(st, kW - 280), th.text});
    DrawStr(l, t, {kW - 4 - 250, kH - 24, std::to_string(warns.size()) + " TOR warning" + (warns.size() == 1 ? "" : "s"), th.text});
    DrawStr(l, t, {kW - 4 - 86, kH - 24, HhMm(now), th.text});

    DrawMapCursor(l, t);  // the green X over the scope / Scenarios map
    // first-open disclaimer: over everything, the window keeps running underneath
    if (gSettings.ackVersion < kDisclaimerVersion) {
        const std::string dk = std::to_string(gSettings.dark) + std::to_string(sAckHeld && sHeldIn);
        if (dk != sDiscKey || sDiscTex.id == 0) {
            sDiscKey = dk;
            BuildDisclaimer();
            sDiscTex.Upload(sDisc);
        }
        sDiscTex.Draw(l + sDiscX, t - sDiscY, l + sDiscX + kDiscW, t - sDiscY - sDiscH);
        for (const TextItem& it : sDiscTexts) DrawStr(l + sDiscX, t - sDiscY, it);
    } else if (WelcomeUp()) {  // then, once, the welcome box with the first choices
        const UserSettings& g = gSettings;
        char wk[64];
        std::snprintf(wk, sizeof wk, "%d%d%d%d%d%d", g.dark, g.brainMode, g.markTornadoes, g.radioOn, g.windsOn, sWelHeld);
        if (wk != sWelKey || sWelTex.id == 0) {
            sWelKey = wk;
            BuildWelcome();
            sWelTex.Upload(sWel);
        }
        sWelTex.Draw(l + sWelX, t - sWelY, l + sWelX + kWelW, t - sWelY - kWelH);
        for (const TextItem& it : sWelTexts) DrawStr(l + sWelX, t - sWelY, it);
    }

    // cost log every 30 s (CPU time of this callback); a single slow frame goes to the Perf log at once
    const float frameMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (frameMs > Tune("perf.step_ms", 50)) {
        char pm[80];
        std::snprintf(pm, sizeof pm, "Perf: Radar Station draw took %.0f ms", frameMs);
        Log(pm);
    }
    sDrawMs += frameMs;
    ++sDrawN;
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (wall - sStatT > 30) {
        if (sStatT > 0 && sDrawN > 0) {
            char m[120];
            std::snprintf(m, sizeof m, "Radar Station: draw %.2f ms average over %d frames", sDrawMs / sDrawN, sDrawN);
            Log(m);
        }
        sStatT = wall, sDrawMs = 0, sDrawN = 0;
    }
}

void TextWinOpen();
void TextWinHide();

// Settings > Window: floating in X-Plane, popped out to its own OS window, or a VR window (only while in VR)
void ApplyWindowMode() {
    if (!sWin) return;
    const int m = gSettings.windowMode;
    if (m == 2 && InVr()) XPLMSetWindowPositioningMode(sWin, xplm_WindowVR, -1);
    else if (m == 1) XPLMSetWindowPositioningMode(sWin, xplm_WindowPopOut, -1);
    else XPLMSetWindowPositioningMode(sWin, xplm_WindowPositionFree, -1);
    XPLMSetWindowResizingLimits(sWin, kW, kH, kW, kH);
}

void Press(int id, const std::vector<const FeedWarning*>& warns) {
    UserSettings& g = gSettings;
    switch (id) {
        case kClose: XPLMSetWindowIsVisible(sWin, 0), TextWinHide(); break;
        case kPopOut: g.windowMode = XPLMWindowIsPoppedOut(sWin) ? 0 : 1, ApplyWindowMode(); break;
        case kWin0: case kWin1: case kWin2: g.windowMode = id - kWin0, ApplyWindowMode(); break;
        case kAck:
            g.ackVersion = kDisclaimerVersion;
            Log("Radar Station: disclaimer acknowledged");
            break;
        case kShowDisc: g.ackVersion = 0; break;
        case kTTowns: g.showTowns = !g.showTowns; break;
        case kRad25: case kRad50: case kRad100: case kRad250: case kRadAll: {
            static const int kRad[] = {25, 50, 100, 250, 0};
            g.radioRangeNm = kRad[id - kRad25];
            break;
        }
        case kLive100: g.liveRangeNm = 100; break;
        case kLive250: g.liveRangeNm = 250; break;
        case kSirensOn: g.sirensOn = !g.sirensOn; break;
        case kRoarOn: g.roarOn = !g.roarOn; break;
        case kWindsOn: g.windsOn = !g.windsOn; break;
        case kKeepReload: g.keepOnReload = !g.keepOnReload; break;
        case kMarkTor: g.markTornadoes = !g.markTornadoes; break;
        case kTabRadar: sTab = 0; break;
        case kTabSettings: sTab = 1; break;
        case kGoLive: LiveModeStart(); break;
        case kTabScen: sTab = 2, sComboOpen = false; break;
        case kComboBtn: sComboOpen = !sComboOpen; break;
        case kStepBack: case kStepFwd:
            if (Scen* sc = CurScen()) {
                const int n = std::max(1, int(sc->frames.size()));
                sScenIdx = (sScenIdx + (id == kStepFwd ? 1 : n - 1)) % n;
            }
            sLoopPlay = false;
            sQs = -1;  // your own time: the quick start goes (its airport stays)
            break;
        case kLoopPlay:
            sLoopPlay = !sLoopPlay;
            if (sLoopPlay) sQs = -1;
            break;
        case kSpawnAny: case kSpawnPaved:
            sSpawn.usePaved = id == kSpawnPaved;
            ++sSpawnSerial;
            break;
        case kSpawn: SpawnAircraft(); break;
        case kPvZoom0: case kPvZoom1: case kPvZoom2: case kPvZoom3:
            if (Scen* sc = CurScen()) SetPvZoom(*sc, id - kPvZoom0);
            break;
        case kPickAny: case kPickPaved:
            if (Scen* sc = CurScen()) ChoosePick(*sc, id == kPickPaved);
            break;
        case kPlayScen:
            if (Scen* sc = CurScen())
                if (const ScenAirport* ap = CurAirport(*sc)) {
                    const QuickStart* q = CurQuick(*sc);
                    sPendMaxRain = q && q->maxRain;
                    PlayScenario(*sc, *ap, StartTime(*sc));
                }
            break;
        case kStop: FeedModeStop(); break;
        case kTRadar: gSettings.showRadar = !gSettings.showRadar; break;
        case kPvRadar: gSettings.scenShowRadar = !gSettings.scenShowRadar; break;
        case kTCounties: gSettings.showCounties = !gSettings.showCounties; break;
        case kTWarnings: gSettings.showWarnings = !gSettings.showWarnings; break;
        case kTRings: gSettings.showRings = !gSettings.showRings; break;
        case kTCancelled: gSettings.showCancelled = !gSettings.showCancelled; break;
        case kDarkMode: gSettings.dark = !gSettings.dark; break;
        case kR25: case kR50: case kR100: case kR250: gSettings.rangeIdx = id - kR25; break;
        case kCenter: sPanLat = sPanLon = 0; break;
        case kReplay: RadioReplay(); break;
        case kSkip: RadioSkip(); break;
        case kRStop: RadioStop(); break;
        case kRadioOn: g.radioOn = !g.radioOn; break;
        case kShowText: TextWinOpen(); break;
        case kBrain0: case kBrain1: case kBrain2:
            g.brainMode = id - kBrain0;
            Log(std::string("Radar Station: live mode tornado brain ") +
                (id == kBrain0 ? "realistic" : id == kBrain1 ? "boosted" : "max"));
            break;
        default:
            if (id >= kScenRow0) {  // a scenario in the drop-down list
                if (id - kScenRow0 != sScenSel) sScenSel = id - kScenRow0, sScenAp = -1, sScenIdx = 0, sQs = -1, sLoopPlay = false, sPick = MapPick{}, sPvZoom = 0;
                sComboOpen = false;
            } else if (id >= kQsRow0) {
                if (Scen* sc = CurScen()) ChooseQuick(*sc, id - kQsRow0);
            } else if (id >= kRow0 && size_t(id - kRow0) < warns.size()) {
                sSel = warns[size_t(id - kRow0)]->key;  // select only; text via the button
            }
    }
    SettingsApply();  // every change takes effect at once...
    SettingsSave();   // ...and is kept for next time
    sChromeKey.clear();
}

void SliderSet(const Slider& sl, int lx) {
    const int v = sl.lo + int(std::lround(double(lx - sl.x - 5) / double(sl.w - 11) * (sl.hi - sl.lo)));
    *sl.val = std::clamp(v, sl.lo, sl.hi);
    SettingsApply();
    sChromeKey.clear();
}

void NoteMapMouse(int lx, int ly, XPLMMouseStatus status, bool right);  // the map cursor (below)
int Click(XPLMWindowID win, int x, int y, XPLMMouseStatus status, void*) {
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    const int lx = x - l, ly = t - y;
    NoteMapMouse(lx, ly, status, false);
    const bool modal = gSettings.ackVersion < kDisclaimerVersion;
    const auto inAck = [&] { return lx >= sAckBtn.x && lx < sAckBtn.x + sAckBtn.w && ly >= sAckBtn.y && ly < sAckBtn.y + sAckBtn.h; };
    const auto inHeld = [&] {
        for (const Button& bt : sButtons)
            if (bt.id == sHeld) return lx >= bt.x && lx < bt.x + bt.w && ly >= bt.y && ly < bt.y + bt.h;
        return false;
    };
    if (!modal && WelcomeUp()) {  // the welcome box: nothing else takes clicks until Done
        if (status == xplm_MouseDown) {
            sWelHeld = WelcomeHit(lx, ly);
            if (sWelHeld == kWelNone && ly < 3 + kTitleH && !XPLMWindowIsPoppedOut(win))
                sDrag = 1, sDragX = x, sDragY = y, sDragL = l, sDragT = t;
        } else if (status == xplm_MouseUp) {
            const int id = sWelHeld;
            sWelHeld = kWelNone;
            if (!sDrag && id != kWelNone && WelcomeHit(lx, ly) == id) WelcomePress(id);
            if (sDrag && status == xplm_MouseUp) sDrag = 0;
        } else if (sDrag) {
            XPLMSetWindowGeometry(win, sDragL + (x - sDragX), sDragT + (y - sDragY), sDragL + (x - sDragX) + kW, sDragT + (y - sDragY) - kH);
        }
        return 1;
    }
    if (status == xplm_MouseDown && modal) {
        if (inAck()) {
            sAckHeld = sHeldIn = true;
        } else if (ly < 3 + kTitleH && !XPLMWindowIsPoppedOut(win)) {
            sDrag = 1, sDragX = x, sDragY = y, sDragL = l, sDragT = t;
        }
        return 1;
    }
    if (status == xplm_MouseDown) {
        XPLMTakeKeyboardFocus(nullptr);
        for (const Button& bt : sButtons)
            if (bt.id != kNone && lx >= bt.x && lx < bt.x + bt.w && ly >= bt.y && ly < bt.y + bt.h) {
                sHeld = bt.id, sHeldIn = true;  // shown pressed; Press() on release
                sChromeKey.clear();
                return 1;
            }
        if (sComboOpen) {  // a click outside the open drop-down closes it
            sComboOpen = false;
            sChromeKey.clear();
            return 1;
        }
        if (sTab == 2 && lx >= kPrevX && lx < kPrevX + kPrev && ly >= kPrevY && ly < kPrevY + kPrev) {  // map pick
            sPvDrag = 1, sPvMoved = false, sPvDX = lx, sPvDY = ly;  // left button: pans the map (when zoomed in)
            if (Scen* sc = CurScen()) {
                const View v = PrevView(*sc);
                sPvDLat = v.cLat, sPvDLon = v.cLon;
            }
            return 1;
        }
        if (sTab == 2 && ly >= kTimeY && ly < kTimeY + 28 && lx >= kTimeX0 - 6 && lx < kTimeX1 + 6) {
            sTimeDrag = 1;
            SetScenTimeFromX(lx);
            return 1;
        }
        if (!modal && sTab == 1)
            for (size_t k = 0; k < sSliders.size(); ++k) {
                const Slider& sl = sSliders[k];
                if (sl.enabled && lx >= sl.x - 4 && lx < sl.x + sl.w + 4 && ly >= sl.y && ly < sl.y + 22) {
                    sSliderDrag = int(k);
                    SliderSet(sl, lx);
                    return 1;
                }
            }
        if (sTab == 0 && lx >= kScopeX && lx < kScopeX + kScope && ly >= kScopeY && ly < kScopeY + kScope) {
            sDrag = 2, sDragX = x, sDragY = y, sDragLat = sPanLat, sDragLon = sPanLon;
        } else if (ly < 3 + kTitleH && !XPLMWindowIsPoppedOut(win)) {
            sDrag = 1, sDragX = x, sDragY = y, sDragL = l, sDragT = t;
        }
        return 1;
    }
    if (status == xplm_MouseDrag && sPvDrag) {
        if (std::abs(lx - sPvDX) + std::abs(ly - sPvDY) > 4) sPvMoved = true;
        Scen* sc = CurScen();
        if (sPvMoved && sc && sPvZoom > 0) {  // the map follows the mouse
            const View v = PrevView(*sc);
            sPvLat = sPvDLat + (ly - sPvDY) / v.ppLat, sPvLon = sPvDLon - (lx - sPvDX) / v.ppLon;
            const View c = PrevView(*sc);
            sPvLat = c.cLat, sPvLon = c.cLon;
        }
        return 1;
    }
    if (status == xplm_MouseDrag) {
        if (sAckHeld || sHeld != kNone) {  // pops back up when the mouse leaves it, like Windows 95
            const bool in = sAckHeld ? inAck() : inHeld();
            if (in != sHeldIn) sHeldIn = in, sChromeKey.clear();
            return 1;
        }
        if (sTimeDrag) {
            SetScenTimeFromX(lx);
            return 1;
        }
        if (sSliderDrag >= 0 && size_t(sSliderDrag) < sSliders.size()) {
            SliderSet(sSliders[size_t(sSliderDrag)], lx);
            return 1;
        }
        if (sDrag == 1) {
            const int nl = sDragL + (x - sDragX), nt = sDragT + (y - sDragY);
            XPLMSetWindowGeometry(win, nl, nt, nl + kW, nt - kH);
        } else if (sDrag == 2) {
            double acLat, acLon, el;
            AircraftGeo(acLat, acLon, el);
            const View v = MakeView(acLat, acLon);
            sPanLat = sDragLat - (y - sDragY) / v.ppLat;  // the map follows the mouse (X-Plane y grows upward)
            sPanLon = sDragLon - (x - sDragX) / v.ppLon;
            if (FeedLive()) {  // live: anywhere over the nationwide radar
                sPanLat = std::clamp(acLat + sPanLat, radar::kNatLatS, radar::kNatLatN) - acLat;
                sPanLon = std::clamp(acLon + sPanLon, radar::kNatLonW, radar::kNatLonE) - acLon;
            } else {
                sPanLat = std::clamp(sPanLat, -8.0, 8.0);
                sPanLon = std::clamp(sPanLon, -10.0, 10.0);
            }
        }
        return 1;
    }
    if (sPvDrag) {  // mouse up on the map: no movement = a map pick
        sPvDrag = 0;
        // (a left click only pans now; airports are picked with a right-click, as on the Radar tab)
        return 1;
    }
    // mouse up: a held button acts if released over it
    if (sAckHeld) {
        const bool in = inAck();
        sAckHeld = sHeldIn = false;
        if (in && modal) Press(kAck, {});
        return 1;
    }
    if (sHeld != kNone) {
        const int id = sHeld;
        const bool in = inHeld();
        sHeld = kNone, sHeldIn = false;
        sChromeKey.clear();
        if (in) Press(id, ActiveWarnings(NowT()));
        return 1;
    }
    if (sSliderDrag >= 0) SettingsSave();  // slider let go: keep the value
    sSliderDrag = -1;
    sTimeDrag = 0;
    sDrag = 0;
    return 1;
}

// right-click on the Radar tab's scope: closest airports for "Spawn at airport"
int RightClick(XPLMWindowID win, int x, int y, XPLMMouseStatus status, void*) {
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    const int lx = x - l, ly = t - y;
    NoteMapMouse(lx, ly, status, true);
    if (status != xplm_MouseDown || gSettings.ackVersion < kDisclaimerVersion) return 1;
    if (sTab == 2) {  // Scenarios map: the closest airports to the spot (Map pick)
        if (!sComboOpen && lx >= kPrevX && lx < kPrevX + kPrev && ly >= kPrevY && ly < kPrevY + kPrev) {
            MapClick(lx - kPrevX, ly - kPrevY);
            sChromeKey.clear();
        }
        return 1;
    }
    if (sTab != 0) return 1;
    if (lx < kScopeX || lx >= kScopeX + kScope || ly < kScopeY || ly >= kScopeY + kScope) return 1;
    double acLat, acLon, el;
    AircraftGeo(acLat, acLon, el);
    const View v = MakeView(acLat, acLon);
    const double i = lx - kScopeX, j = ly - kScopeY;
    SpawnPickAt(v.cLat - (j + 0.5 - kScope / 2.0) / v.ppLat, v.cLon + (i + 0.5 - kScope / 2.0) / v.ppLon);
    sChromeKey.clear();
    return 1;
}

int Wheel(XPLMWindowID win, int x, int y, int wheel, int clicks, void*) {
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    const int lx = x - l, ly = t - y;
    if (wheel == 0 && sTab == 2 && lx >= kPrevX && lx < kPrevX + kPrev && ly >= kPrevY && ly < kPrevY + kPrev) {
        if (Scen* sc = CurScen()) SetPvZoom(*sc, sPvZoom + (clicks > 0 ? 1 : -1), lx - kPrevX, ly - kPrevY);
        sChromeKey.clear();
        return 1;
    }
    if (wheel == 0 && sTab == 0 && lx >= kScopeX && lx < kScopeX + kScope && ly >= kScopeY && ly < kScopeY + kScope) {
        if (gSettings.ackVersion < kDisclaimerVersion) return 1;
        gSettings.rangeIdx = std::clamp(gSettings.rangeIdx - (clicks > 0 ? 1 : -1), 0, 3);
        SettingsSave();
        sChromeKey.clear();
    }
    return 1;
}
void Key(XPLMWindowID, char, XPLMKeyFlags, char, void*, int) {}
// Over the radar scope or the Scenarios map the mouse pointer is a green X (four ticks, open in the middle): the
// system pointer is hidden there and Draw paints the X at the last position X-Plane gave the cursor callback.
int sCurX = 0, sCurY = 0;   // window coords (from the top left)
double sCurT = 0;           // when the cursor callback last saw the mouse over a map
bool OverMap(int lx, int ly) {
    if (gSettings.ackVersion < kDisclaimerVersion || WelcomeUp()) return false;  // a box is over the map: normal pointer
    if (sTab == 0) return lx >= kScopeX && lx < kScopeX + kScope && ly >= kScopeY && ly < kScopeY + kScope;
    if (sTab == 2) return !sComboOpen && lx >= kPrevX && lx < kPrevX + kPrev && ly >= kPrevY && ly < kPrevY + kPrev;
    return false;
}
// While a button is held the X changes colour: left = white, right = magenta. X-Plane sends the drag events to us
// while held, so they also keep the X following the mouse (the cursor callback may pause during a drag).
bool sLeftHeld = false, sRightHeld = false;
void NoteMapMouse(int lx, int ly, XPLMMouseStatus status, bool right) {
    bool& held = right ? sRightHeld : sLeftHeld;
    if (status == xplm_MouseDown) held = OverMap(lx, ly);
    else if (status == xplm_MouseUp) held = false;
    if (status != xplm_MouseUp && OverMap(lx, ly)) sCurX = lx, sCurY = ly, sCurT = WallNow();
}
XPLMCursorStatus Cursor(XPLMWindowID win, int x, int y, void*) {
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    const int lx = x - l, ly = t - y;
    if (!OverMap(lx, ly)) return xplm_CursorDefault;
    sCurX = lx, sCurY = ly, sCurT = WallNow();
    return xplm_CursorHidden;
}
void DrawMapCursor(int l, int t) {
    const bool held = sLeftHeld || sRightHeld;  // held still: no new events, but the X stays
    if ((!held && WallNow() - sCurT > 0.15) || !OverMap(sCurX, sCurY)) return;  // the mouse has left the map
    const float cx = float(l + sCurX), cy = float(t - sCurY);
    const float in = 4.0f, out = 11.0f, w = 1.1f;  // tick from 4 to 11 px out along each diagonal, ~2 px thick
    XPLMSetGraphicsState(0, 0, 0, 0, 1, 0, 0);
    auto ticks = [&](float rIn, float rOut, float half, float r, float g, float bl) {
        glColor4f(r, g, bl, 1);
        glBegin(GL_QUADS);
        for (int k = 0; k < 4; ++k) {
            const float dx = (k == 0 || k == 3) ? 0.7071f : -0.7071f, dy = (k < 2) ? 0.7071f : -0.7071f;
            const float px = -dy * half, py = dx * half;  // across the tick
            glVertex2f(cx + dx * rIn + px, cy + dy * rIn + py);
            glVertex2f(cx + dx * rOut + px, cy + dy * rOut + py);
            glVertex2f(cx + dx * rOut - px, cy + dy * rOut - py);
            glVertex2f(cx + dx * rIn - px, cy + dy * rIn - py);
        }
        glEnd();
    };
    ticks(in - 1.0f, out + 1.0f, w + 1.0f, 0, 0, 0);       // thin dark outline, so it shows on green radar echoes too
    if (sRightHeld) ticks(in, out, w, 1.0f, 0.0f, 1.0f);       // right button held: magenta
    else if (sLeftHeld) ticks(in, out, w, 1.0f, 1.0f, 1.0f);   // left button held: white
    else ticks(in, out, w, 0.0f, 1.0f, 0.25f);                 // the green X
}

// ------------------------------------------------------------------ warning text window (beside the radar)
// A second, non-modal window: the selected warning's full text, as the NWS issued it. It follows the selection.
constexpr int kTW = 580, kTH = kH, kTBoxX = 12, kTBoxY = 3 + kTitleH + 10, kSbW = 18;
constexpr int kTBoxW = kTW - 24 - kSbW, kTBoxH = kTH - kTBoxY - 54;
enum { kTxClose = 1, kTxClose2, kTxUp, kTxDown, kTxPgUp, kTxPgDn };
XPLMWindowID sTextWin = nullptr;
Surf sTextSurf;
Tex sTextTex;
std::string sTextKey, sTextPid, sTextTitle;
std::vector<std::string> sTextLines;
int sTextScroll = 0, sTDrag = 0, sTDragX = 0, sTDragY = 0, sTDragL = 0, sTDragT = 0;
std::vector<Button> sTextButtons;
int sTHeld = 0;          // text-window button held down (0 = none)
bool sTHeldIn = false;   // the mouse is still over it
double sTRepeatT = 0;    // scroll arrows: next auto-repeat (wall clock)
double WallNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int MonoW() { int w = 8; XPLMGetFontDimensions(xplmFont_Basic, &w, nullptr, nullptr); return std::max(1, w); }
int MonoH() { int h = 12; XPLMGetFontDimensions(xplmFont_Basic, nullptr, &h, nullptr); return std::max(1, h); }
int TextRows() { return (kTBoxH - 10) / (MonoH() + 2); }

void LoadText(const FeedWarning& w) {
    sTextPid = w.productId;
    sTextTitle = "Tornado Warning " + w.wfo + " " + WarnNum(w);
    sTextLines.clear();
    sTextScroll = 0;
    std::string text = FeedProductText(w.productId);
    if (text.empty()) text = "(The text of this warning is not available.)";
    const int cols = std::max(20, (kTBoxW - 14) / MonoW());
    size_t p = 0;
    while (p <= text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        std::string line = text.substr(p, e - p);
        line.erase(std::remove(line.begin(), line.end(), '\r'), line.end());
        do {  // wrap long lines at a space if there is one
            if (int(line.size()) <= cols) { sTextLines.push_back(line); break; }
            size_t cut = line.rfind(' ', size_t(cols));
            if (cut == std::string::npos || cut == 0) cut = size_t(cols);
            sTextLines.push_back(line.substr(0, cut));
            line = line.substr(cut + (line[cut] == ' ' ? 1 : 0));
        } while (true);
        p = e + 1;
    }
    while (!sTextLines.empty() && sTextLines.back().empty()) sTextLines.pop_back();
}

void ScrollText(int d) {
    const int maxS = std::max(0, int(sTextLines.size()) - TextRows());
    sTextScroll = std::clamp(sTextScroll + d, 0, maxS);
}

void BuildTextChrome() {
    const Theme& t = T();
    sTextButtons.clear();
    sTextSurf.Resize(kTW, kTH);
    Raised(sTextSurf, 0, 0, kTW, kTH, t);
    sTextSurf.Fill(3, 3, kTW - 6, kTitleH, t.title);
    auto btn = [&](int x, int y, int w, int h, int id, bool down = false) {
        down = down || (id == sTHeld && sTHeldIn);
        if (down) Pressed(sTextSurf, x, y, w, h, t);
        else Raised(sTextSurf, x, y, w, h, t);
        sTextButtons.push_back({x, y, w, h, id});
    };
    btn(kTW - 3 - 2 - 20, 6, 20, 18, kTxClose);
    Sunk(sTextSurf, kTBoxX, kTBoxY, kTBoxW, kTBoxH, t, t.well);
    // scroll bar: up, track, thumb, down
    const int sx = kTBoxX + kTBoxW + 2;
    btn(sx, kTBoxY, kSbW, kSbW, kTxUp);
    btn(sx, kTBoxY + kTBoxH - kSbW, kSbW, kSbW, kTxDown);
    const u32 g = gSettings.dark ? C(230, 230, 230) : C(0, 0, 0);
    const int du = (sTHeld == kTxUp && sTHeldIn) ? 1 : 0, dd = (sTHeld == kTxDown && sTHeldIn) ? 1 : 0;
    for (int k = 0; k < 4; ++k) {  // arrows
        sTextSurf.HLine(sx + 9 - k + du, sx + 9 + k + du, kTBoxY + 7 + k + du, g);
        sTextSurf.HLine(sx + 9 - k + dd, sx + 9 + k + dd, kTBoxY + kTBoxH - 7 - k + dd, g);
    }
    const int trackY = kTBoxY + kSbW, trackH = kTBoxH - 2 * kSbW;
    sTextSurf.Fill(sx, trackY, kSbW, trackH, gSettings.dark ? C(46, 46, 46) : C(223, 223, 223));
    const int total = std::max(1, int(sTextLines.size())), rows = TextRows();
    if (total > rows) {
        const int th = std::max(20, trackH * rows / total);
        const int ty = trackY + (trackH - th) * sTextScroll / std::max(1, total - rows);
        Raised(sTextSurf, sx, ty, kSbW, th, t);
        sTextButtons.push_back({sx, trackY, kSbW, ty - trackY, kTxPgUp});
        sTextButtons.push_back({sx, ty + th, kSbW, trackY + trackH - ty - th, kTxPgDn});
    }
    btn(kTW - 12 - 96, kTH - 42, 96, 30, kTxClose2);
}

void DrawTextWin(XPLMWindowID win, void*) {
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    const std::vector<const FeedWarning*> warns = ActiveWarnings(NowT());
    const FeedWarning* sel = nullptr;
    for (const FeedWarning* w : warns)
        if (w->key == sSel) sel = w;
    if (sel && sel->productId != sTextPid) LoadText(*sel);
    // a held scroll arrow repeats like Windows 95: after 0.4 s, then every 0.05 s
    if ((sTHeld == kTxUp || sTHeld == kTxDown) && sTHeldIn && WallNow() >= sTRepeatT) {
        ScrollText(sTHeld == kTxUp ? -1 : 1);
        sTRepeatT = WallNow() + 0.05;
    }
    const std::string key = std::to_string(gSettings.dark) + sTextPid + "|" + std::to_string(sTextScroll) + "|" +
                            std::to_string(sTextLines.size()) + "|" + std::to_string(sTHeld) + std::to_string(sTHeldIn);
    if (key != sTextKey || sTextTex.id == 0) {
        sTextKey = key;
        BuildTextChrome();
        sTextTex.Upload(sTextSurf);
    }
    sTextTex.Draw(l, t, l + kTW, t - kTH);
    const Theme& th = T();
    DrawStr(l, t, {9, 7, Fit((sTextPid.empty() ? std::string("No warning selected") : sTextTitle) + " - warning text", kTW - 60), th.titleText, true});
    const int dx = (sTHeld == kTxClose && sTHeldIn) ? 1 : 0, dc = (sTHeld == kTxClose2 && sTHeldIn) ? 1 : 0;
    TextItem x{kTW - 3 - 2 - 20 + dx, 7 + dx, "x", th.text, true, true, 20};
    DrawStr(l, t, x);
    DrawStr(l, t, {kTW - 12 - 96 + dc, kTH - 42 + (30 - FontH()) / 2 + dc, "Close", th.text, false, true, 96});
    const int lh = MonoH() + 2, rows = TextRows();
    float col[3] = {th.wellText[0], th.wellText[1], th.wellText[2]};
    for (int i = 0; i < rows && sTextScroll + i < int(sTextLines.size()); ++i) {
        std::vector<char> buf(sTextLines[size_t(sTextScroll + i)].begin(), sTextLines[size_t(sTextScroll + i)].end());
        buf.push_back(0);
        XPLMDrawString(col, l + kTBoxX + 7, t - (kTBoxY + 6 + i * lh) - MonoH() + 2, buf.data(), nullptr, xplmFont_Basic);
    }
}

int TextClick(XPLMWindowID win, int x, int y, XPLMMouseStatus status, void*) {
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    const int lx = x - l, ly = t - y;
    const auto inHeld = [&] {
        for (const Button& bt : sTextButtons)
            if (bt.id == sTHeld) return lx >= bt.x && lx < bt.x + bt.w && ly >= bt.y && ly < bt.y + bt.h;
        return false;
    };
    if (status == xplm_MouseDown) {
        for (const Button& bt : sTextButtons)
            if (lx >= bt.x && lx < bt.x + bt.w && ly >= bt.y && ly < bt.y + bt.h) {
                switch (bt.id) {
                    case kTxClose: case kTxClose2: sTHeld = bt.id, sTHeldIn = true; break;  // closes on release
                    case kTxUp: case kTxDown:  // scroll now, repeat while held
                        sTHeld = bt.id, sTHeldIn = true;
                        ScrollText(bt.id == kTxUp ? -1 : 1);
                        sTRepeatT = WallNow() + 0.4;
                        break;
                    case kTxPgUp: ScrollText(-TextRows()); break;
                    case kTxPgDn: ScrollText(TextRows()); break;
                }
                return 1;
            }
        if (ly < 3 + kTitleH && !XPLMWindowIsPoppedOut(win)) sTDrag = 1, sTDragX = x, sTDragY = y, sTDragL = l, sTDragT = t;
        return 1;
    }
    if (status == xplm_MouseDrag && sTHeld) {  // pops back up when the mouse leaves it
        sTHeldIn = inHeld();
        return 1;
    }
    if (status == xplm_MouseDrag && sTDrag) {
        const int nl = sTDragL + (x - sTDragX), nt = sTDragT + (y - sTDragY);
        XPLMSetWindowGeometry(win, nl, nt, nl + kTW, nt - kTH);
        return 1;
    }
    if (sTHeld) {  // mouse up
        const int id = sTHeld;
        const bool in = inHeld();
        sTHeld = 0, sTHeldIn = false;
        if (in && (id == kTxClose || id == kTxClose2)) XPLMSetWindowIsVisible(win, 0);
    }
    sTDrag = 0;
    return 1;
}

int TextWheel(XPLMWindowID, int, int, int wheel, int clicks, void*) {
    if (wheel == 0) ScrollText(-clicks * 3);
    return 1;
}

void TextWinOpen() {
    if (!sTextWin) {
        int l = 100, t = 800, r = 0, b = 0;
        if (sWin && !XPLMWindowIsPoppedOut(sWin)) {  // docked to the right of the Radar Station
            XPLMGetWindowGeometry(sWin, &l, &t, &r, &b);
            l = r + 6;
        } else {
            int sl, st, sr, sb;
            XPLMGetScreenBoundsGlobal(&sl, &st, &sr, &sb);
            l = sr - kTW - 40, t = st - 60;
        }
        XPLMCreateWindow_t p{};
        p.structSize = sizeof p;
        p.left = l, p.top = t, p.right = l + kTW, p.bottom = t - kTH;
        p.visible = 1;
        p.drawWindowFunc = DrawTextWin;
        p.handleMouseClickFunc = TextClick;
        p.handleRightClickFunc = TextClick;
        p.handleMouseWheelFunc = TextWheel;
        p.handleKeyFunc = Key;
        p.handleCursorFunc = Cursor;
        p.decorateAsFloatingWindow = xplm_WindowDecorationSelfDecorated;
        p.layer = xplm_WindowLayerFloatingWindows;
        sTextWin = XPLMCreateWindowEx(&p);
        XPLMSetWindowPositioningMode(sTextWin, xplm_WindowPositionFree, -1);
        XPLMSetWindowResizingLimits(sTextWin, kTW, kTH, kTW, kTH);
        XPLMSetWindowTitle(sTextWin, "TornadoXP warning text");
    }
    XPLMSetWindowIsVisible(sTextWin, 1);
    XPLMBringWindowToFront(sTextWin);
}

void TextWinHide() {
    if (sTextWin) XPLMSetWindowIsVisible(sTextWin, 0);
}

// ------------------------------------------------------------------ weather rebuild notice (user, 2026-12-11)
// A Windows 95 message box in the top right of the screen, shown 1 s before a scenario start's apply-now send
// (X-Plane freezes while it rebuilds its clouds) and hidden after the rebuild (preview.cpp decides when).
constexpr int kNW = 400, kNH = 104;
XPLMWindowID sNoteWin = nullptr;
Surf sNoteSurf;
Tex sNoteTex;
std::string sNoteKey;

void DrawNoteWin(XPLMWindowID win, void*) {
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    const Theme& th = T();
    const std::string key = std::to_string(gSettings.dark);
    if (key != sNoteKey || sNoteTex.id == 0) {
        sNoteKey = key;
        sNoteSurf.Resize(kNW, kNH);
        Raised(sNoteSurf, 0, 0, kNW, kNH, th);
        sNoteSurf.Fill(3, 3, kNW - 6, kTitleH, th.title);
        // the warning icon: a yellow triangle with a black edge and an exclamation mark
        const double cx = 34, top = 38, bot = 74;
        const std::vector<std::pair<double, double>> tri = {{cx, top}, {cx + 20, bot}, {cx - 20, bot}};
        sNoteSurf.FillPoly(tri, C(0, 0, 0));
        const std::vector<std::pair<double, double>> in = {{cx, top + 4}, {cx + 16, bot - 2}, {cx - 16, bot - 2}};
        sNoteSurf.FillPoly(in, C(255, 214, 0));
        sNoteSurf.Fill(int(cx) - 1, int(top) + 12, 3, 12, C(0, 0, 0));
        sNoteSurf.Fill(int(cx) - 1, int(bot) - 8, 3, 3, C(0, 0, 0));
        sNoteTex.Upload(sNoteSurf);
    }
    sNoteTex.Draw(l, t, l + kNW, t - kNH);
    DrawStr(l, t, {9, 7, "TornadoXP", th.titleText, true});
    DrawStr(l, t, {70, 40, "Rebuilding the weather", th.text, true});
    DrawStr(l, t, {70, 60, "X-Plane will pause for a few seconds while it", th.text});
    DrawStr(l, t, {70, 76, "draws the storms. Please wait.", th.text});
}
int NoteClick(XPLMWindowID, int, int, XPLMMouseStatus, void*) { return 1; }
}  // namespace

void RebuildNoticeShow(bool on) {
    if (!on) {
        if (sNoteWin) XPLMSetWindowIsVisible(sNoteWin, 0);
        return;
    }
    int sl, st, sr, sb;
    XPLMGetScreenBoundsGlobal(&sl, &st, &sr, &sb);
    const int l = sr - kNW - 24, t = st - 48;  // top right of the main screen
    if (!sNoteWin) {
        XPLMCreateWindow_t p{};
        p.structSize = sizeof p;
        p.left = l, p.top = t, p.right = l + kNW, p.bottom = t - kNH;
        p.visible = 1;
        p.drawWindowFunc = DrawNoteWin;
        p.handleMouseClickFunc = NoteClick;
        p.handleRightClickFunc = NoteClick;
        p.decorateAsFloatingWindow = xplm_WindowDecorationNone;
        p.layer = xplm_WindowLayerFloatingWindows;
        sNoteWin = XPLMCreateWindowEx(&p);
    } else {
        XPLMSetWindowGeometry(sNoteWin, l, t, l + kNW, t - kNH);
        XPLMSetWindowIsVisible(sNoteWin, 1);
    }
    XPLMBringWindowToFront(sNoteWin);
}

void RadarWinShow() {
    if (!sWin) {
        int sl, st, sr, sb;
        XPLMGetScreenBoundsGlobal(&sl, &st, &sr, &sb);
        const int l = sl + std::max(20, (sr - sl - kW) / 2), t = st - std::max(40, (st - sb - kH) / 2);
        XPLMCreateWindow_t p{};
        p.structSize = sizeof p;
        p.left = l, p.top = t, p.right = l + kW, p.bottom = t - kH;
        p.visible = 1;
        p.drawWindowFunc = Draw;
        p.handleMouseClickFunc = Click;
        p.handleRightClickFunc = RightClick;
        p.handleMouseWheelFunc = Wheel;
        p.handleKeyFunc = Key;
        p.handleCursorFunc = Cursor;
        p.decorateAsFloatingWindow = xplm_WindowDecorationSelfDecorated;
        p.layer = xplm_WindowLayerFloatingWindows;
        sWin = XPLMCreateWindowEx(&p);
        XPLMSetWindowTitle(sWin, "Radar Station");
        ApplyWindowMode();
        Log("Radar Station: window opened");
    }
    XPLMSetWindowIsVisible(sWin, 1);
    XPLMBringWindowToFront(sWin);
}

// flight loop: a Play Scenario waiting for its new flight to load, then 2 s for X-Plane to settle
void RadarWinUpdate(float dt) {
    if (sPendScen.empty() && !sPendLive) return;
    if (sPendWait >= 0) {
        if ((sPendWait += dt) > 2.0f) StartPendingScenario();
    } else if ((sPendGiveUp += dt) > 60.0f) {
        Log("Radar Station: no new flight seen after 60 s - starting the scenario anyway");
        StartPendingScenario();
    }
}
void RadarWinFlightLoaded() {
    if (!sPendScen.empty() || sPendLive) sPendWait = 0;
}
bool RadarWinPendingStart() { return !sPendScen.empty() || sPendLive; }

void RadarWinToggle() {
    if (sWin && XPLMGetWindowIsVisible(sWin)) XPLMSetWindowIsVisible(sWin, 0);
    else RadarWinShow();
}

void RadarWinShutdown() {
    if (sNatThread.joinable()) sNatThread.join();
    sNat = NatFrame{}, sNatNew = NatFrame{}, sNatReady = false, sNatWant.clear();
    if (sTextWin) XPLMDestroyWindow(sTextWin);
    sTextWin = nullptr;
    sTextTex.Forget();
    sTextKey.clear(), sTextPid.clear();
    sDiscTex.Forget();
    sDiscKey.clear();
    sPrevTex.Forget(), sTimeTex.Forget();
    sPrevKey.clear(), sTimeKey.clear(), sPrevPath.clear();
    if (sWin) XPLMDestroyWindow(sWin);
    sWin = nullptr;
    sChromeTex.Forget();
    sScopeTex.Forget();
    sChromeKey.clear(), sBaseKey.clear(), sOverKey.clear(), sFramePath.clear();
}

}  // namespace tx

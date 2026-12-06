// TornadoXP - Weather Lab: try X-Plane 12's PUBLIC weather controls on a thunderstorm.
//
// Hidden (sim/private) controls were removed after writing thunder/anvil/strength crashed X-Plane.
// Here only documented, writable datarefs, X-Plane's own commands and our own storm-cell
// parameters are touched (the undocumented storm_points/storm_dim and the weather_preset writes
// were removed 2026-11-30: the storm is set only through the weather API):
//   * buttons: regenerate weather, one big Cb report vs the 39-report cell;
//   * sliders: sim/weather/region/variability_pct, and scales on the weather reports we send
//     (coverage, radius, tops, rain), which re-send the cell to X-Plane.
// Nothing is written from the window callbacks: changes are queued, wait until the slider has been
// still for a moment, and are applied from the pre-flight-model loop (WxLabUpdate), logged first.
#include "tornadoxp.h"

#include "XPLMDataAccess.h"
#include "XPLMDisplay.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"
#include "XPStandardWidgets.h"
#include "XPWidgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace tx {

namespace {

struct Row {
    std::string label;
    std::string dref;   // public dataref, or empty for one of our tuning keys
    std::string tune;   // tuning key (re-sends the storm cell)
    float lo = 0, hi = 1, def = 0;  // slider range; def = value when there is nothing to read
    XPLMDataRef ref = nullptr;
    float orig = 0;
    bool haveOrig = false, pending = false;
    float pendingVal = 0, movedAt = 0;
    XPWidgetID slider = nullptr, field = nullptr;
};

std::vector<Row> sRows;
XPWidgetID sWin = nullptr;
int sL = 0, sT = 0;
struct Btn {
    XPWidgetID id;
    std::function<void()> fn;
};
std::vector<Btn> sBtns;

std::string Fmt(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.4g", v);
    return b;
}
XPLMDataRef Dr(const char* n) { return XPLMFindDataRef(n); }

Row MakeRow(const char* label, const char* dref, const char* tune, float lo, float hi, float def) {
    Row r;
    r.label = label;
    r.dref = dref;
    r.tune = tune;
    r.lo = lo;
    r.hi = hi;
    r.def = def;
    return r;
}

void InitRows() {
    if (!sRows.empty()) return;
    sRows.push_back(MakeRow("Variability (region/variability_pct)", "sim/weather/region/variability_pct", "", 0, 1, 0));
    sRows.push_back(MakeRow("Cell coverage x (our reports)", "", "wx.cover_scale", 0, 1.2f, 1));
    sRows.push_back(MakeRow("Cell radius x (our reports)", "", "wx.radius_scale", 0.3f, 3, 1));
    sRows.push_back(MakeRow("Cell tops x (our reports)", "", "wx.tops_scale", 0.5f, 1.4f, 1));
    sRows.push_back(MakeRow("Cell rain x (our reports)", "", "wx.precip_scale", 0, 3, 1));
    sRows.push_back(MakeRow("One-big-report radius (nm)", "", "wx.single_radius_nm", 1, 20, 5));
    for (Row& r : sRows) {
        if (!r.dref.empty()) {
            r.ref = Dr(r.dref.c_str());
            if (r.ref && XPLMCanWriteDataRef(r.ref)) {
                r.orig = XPLMGetDataf(r.ref);
                r.haveOrig = true;
            } else {
                Log("Weather lab: " + r.dref + (r.ref ? " is read-only" : " not found"));
                r.ref = nullptr;
            }
        } else {
            r.orig = Tune(r.tune, r.def);
            r.haveOrig = true;
        }
    }
}

float Current(const Row& r) {
    if (r.ref) return XPLMGetDataf(r.ref);
    if (!r.tune.empty()) return Tune(r.tune, r.def);
    return 0;
}

void Queue(Row& r, float v, bool now) {
    r.pending = true;
    r.pendingVal = v;
    r.movedAt = now ? -10.0f : XPLMGetElapsedTime();
}

// ---------------------------------------------------------------- buttons
enum class Act { Regen };
std::vector<Act> sActs;  // button presses, carried out from the flight loop

void DoAct(Act a) {
    switch (a) {
        case Act::Regen:
            if (XPLMCommandRef c = XPLMFindCommand("sim/operation/regen_weather")) {
                Log("Weather lab: regenerate weather");
                XPLMCommandOnce(c);
            }
            break;
    }
}

// ---------------------------------------------------------------- window
const int kW = 600, kRowH = 24;

XPWidgetID Caption(int x, int y, int w, const char* text) {
    return XPCreateWidget(sL + x, sT - y, sL + x + w, sT - y - 18, 1, text, 0, sWin, xpWidgetClass_Caption);
}
void Button(int x, int y, int w, const char* text, std::function<void()> fn) {
    XPWidgetID b = XPCreateWidget(sL + x, sT - y, sL + x + w, sT - y - 20, 1, text, 0, sWin, xpWidgetClass_Button);
    XPSetWidgetProperty(b, xpProperty_ButtonType, xpPushButton);
    sBtns.push_back({b, std::move(fn)});
}
int SliderPos(const Row& r, float v) {
    return std::clamp(int(std::lround(1000.0 * (v - r.lo) / std::max(r.hi - r.lo, 1e-9f))), 0, 1000);
}
void SyncRow(Row& r) {
    if (!r.slider || r.pending) return;
    const float v = Current(r);
    XPSetWidgetProperty(r.slider, xpProperty_ScrollBarSliderPosition, SliderPos(r, v));
    XPSetWidgetDescriptor(r.field, Fmt(v).c_str());
}

void ApplyTyped() {
    char buf[64];
    for (Row& r : sRows) {
        if (!r.field) continue;
        XPGetWidgetDescriptor(r.field, buf, sizeof buf);
        if (!buf[0]) continue;
        const float want = float(std::atof(buf));
        if (std::fabs(want - Current(r)) > 1e-6f * std::max(1.0f, std::fabs(want))) Queue(r, want, true);
    }
}

void RestoreAll() {
    for (Row& r : sRows)
        if (r.haveOrig && std::fabs(Current(r) - r.orig) > 1e-6f) Queue(r, r.orig, true);
}

int Handler(XPWidgetMessage msg, XPWidgetID, intptr_t p1, intptr_t) {
    if (msg == xpMessage_CloseButtonPushed) {
        XPHideWidget(sWin);
        return 1;
    }
    if (msg == xpMsg_PushButtonPressed) {
        for (auto& b : sBtns)
            if (b.id == reinterpret_cast<XPWidgetID>(p1)) {
                b.fn();
                return 1;
            }
    }
    if (msg == xpMsg_ScrollBarSliderPositionChanged) {
        for (Row& r : sRows)
            if (r.slider == reinterpret_cast<XPWidgetID>(p1)) {
                const float pos = float(XPGetWidgetProperty(r.slider, xpProperty_ScrollBarSliderPosition, nullptr));
                const float v = r.lo + (r.hi - r.lo) * pos / 1000.0f;
                Queue(r, v, false);
                XPSetWidgetDescriptor(r.field, Fmt(v).c_str());
                return 1;
            }
    }
    return 0;
}

void Create() {
    InitRows();
    int l, t, rr, b;
    XPLMGetScreenBoundsGlobal(&l, &t, &rr, &b);
    const int h = 110 + int(sRows.size()) * kRowH;
    sL = l + 460;
    sT = t - 80;
    sWin = XPCreateWidget(sL, sT, sL + kW, sT - h, 1, "TornadoXP Weather Lab", 1, nullptr, xpWidgetClass_MainWindow);
    XPSetWidgetProperty(sWin, xpProperty_MainWindowHasCloseBoxes, 1);
    XPAddWidgetCallback(sWin, Handler);

    int y = 26;
    Button(10, y, 140, "Regenerate weather", [] { sActs.push_back(Act::Regen); });
    Button(156, y, 140, "Cb: one big report", [] { PreviewSetSingleCell(true); });
    Button(302, y, 140, "Cb: 39-report cell", [] { PreviewSetSingleCell(false); });
    Button(448, y, 142, "Restore all", [] { RestoreAll(); });
    y += 28;
    Caption(10, y, 430, "Sliders apply when you let go. Type a value + Apply for exact numbers.");
    Button(448, y, 142, "Apply typed values", [] { ApplyTyped(); });
    y += 22;
    Caption(10, y, 580, "Clouds take 1-2 minutes to re-form after each change. Log.txt lines: \"Weather lab:\"");
    y += 28;
    for (Row& r : sRows) {
        Caption(10, y, 270, (r.label + (r.haveOrig ? "" : "  (unavailable)")).c_str());
        if (r.haveOrig) {
            r.slider = XPCreateWidget(sL + 285, sT - y, sL + 515, sT - y - 18, 1, "", 0, sWin, xpWidgetClass_ScrollBar);
            XPSetWidgetProperty(r.slider, xpProperty_ScrollBarType, xpScrollBarTypeSlider);
            XPSetWidgetProperty(r.slider, xpProperty_ScrollBarMin, 0);
            XPSetWidgetProperty(r.slider, xpProperty_ScrollBarMax, 1000);
            XPSetWidgetProperty(r.slider, xpProperty_ScrollBarPageAmount, 50);
            r.field = XPCreateWidget(sL + 522, sT - y, sL + 590, sT - y - 18, 1, "", 0, sWin, xpWidgetClass_TextField);
            XPSetWidgetProperty(r.field, xpProperty_TextFieldType, xpTextEntryField);
            SyncRow(r);
        }
        y += kRowH;
    }
}

}  // namespace

void WxLabShow() {
    if (!sWin) Create();
    XPShowWidget(sWin);
    XPBringRootWidgetToFront(sWin);
}

// Pre-flight-model loop: queued buttons, then at most one settled slider change per frame.
void WxLabUpdate() {
    if (!sActs.empty()) {
        Act a = sActs.front();
        sActs.erase(sActs.begin());
        DoAct(a);
        return;
    }
    const float now = XPLMGetElapsedTime();
    for (Row& r : sRows) {
        if (!r.pending || now - r.movedAt < 0.4f) continue;
        r.pending = false;
        Log("Weather lab: " + (r.ref ? r.dref : r.tune) + " = " + Fmt(r.pendingVal) + " (was " + Fmt(Current(r)) + ")");
        if (r.ref) {
            XPLMSetDataf(r.ref, r.pendingVal);
        } else {
            SetTune(r.tune, r.pendingVal);
            PreviewResendStorm();
        }
        SyncRow(r);
        return;
    }
}

// Plugin disable: put the public dataref back (our tuning overrides die with the plugin anyway).
void WxLabShutdown() {
    for (Row& r : sRows)
        if (r.ref && r.haveOrig) XPLMSetDataf(r.ref, r.orig);
    if (sWin) XPDestroyWidget(sWin, 1);
    sWin = nullptr;
    sBtns.clear();
    sRows.clear();
    sActs.clear();
}

}  // namespace tx

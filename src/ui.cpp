// TornadoXP - the Debug window (XPWidgets): preview controls on the left, feed controls on the right.
#include "tornadoxp.h"
#include "brain.h"

#include "XPLMDisplay.h"
#include "XPStandardWidgets.h"
#include "XPWidgets.h"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace tx {

static XPWidgetID sWin = nullptr, sFeedWin = nullptr;
static int sL = 0, sT = 0;  // window top-left in global screen coords
// the window the helpers below add widgets to, and its top-left
static XPWidgetID sParent = nullptr;
static int sPL = 0, sPT = 0;
struct Btn {
    XPWidgetID id;
    std::function<void()> fn;
};
static std::vector<Btn> sBtns;
static XPWidgetID sCapSel = nullptr, sCapTornado = nullptr, sCapCam = nullptr, sCapArt = nullptr;
static XPWidgetID sCapMove = nullptr;
static XPWidgetID sChkFunnel = nullptr, sChkDebris = nullptr, sChkPause = nullptr, sChkSky = nullptr;
// feed window
static XPWidgetID sCapSender = nullptr, sCapRadar = nullptr;
static size_t sScenIdx = 0;
static XPWidgetID sCapFeed = nullptr, sCapStorms = nullptr, sCapFocus = nullptr, sCapFocus2 = nullptr;
static XPWidgetID sChkLabels = nullptr, sChkTruth = nullptr, sChkCells = nullptr, sChkEnded = nullptr;
static XPWidgetID sChkOutlook = nullptr, sCapOutlook = nullptr;
static XPWidgetID sBtnBrain = nullptr, sCapBrain = nullptr;
static XPWidgetID sBtnRadio = nullptr, sBtnRange = nullptr, sCapRadio = nullptr;
static XPWidgetID sBtnWinds = nullptr, sCapWinds = nullptr;
static XPWidgetID sBtnRoar = nullptr, sCapRoar = nullptr;
static XPWidgetID sBtnSirens = nullptr, sBtnSirenPrev = nullptr, sCapSirens = nullptr;
static XPWidgetID sBtnTestKt = nullptr;
static float sTestKt = -1;  // wind test speed (kt); -1: test.speed_kt from tornado.cfg
static float TestKt() { return sTestKt >= 0 ? sTestKt : Tune("test.speed_kt", 30); }
static void FeedColumn(int L, int T);
static int BrainModeUi() {  // live mode's dice: realistic, boosted, max (scenarios always historical)
    const int m = gState.brainMode >= 0 ? gState.brainMode : int(std::lround(Tune("brain.mode", 0)));
    return m >= kBrainRealistic && m <= kBrainMax ? m : int(kBrainRealistic);
}


// Debug window: preview controls in the left column, feed controls in the right one
static const int kColW = 380, kW = 2 * kColW + 10, kH = 662;

static XPWidgetID Caption(int x, int y, int w, const char* text) {
    return XPCreateWidget(sPL + x, sPT - y, sPL + x + w, sPT - y - 18, 1, text, 0, sParent, xpWidgetClass_Caption);
}
static void Button(int x, int y, int w, const char* text, std::function<void()> fn) {
    XPWidgetID b = XPCreateWidget(sPL + x, sPT - y, sPL + x + w, sPT - y - 20, 1, text, 0, sParent, xpWidgetClass_Button);
    XPSetWidgetProperty(b, xpProperty_ButtonType, xpPushButton);
    sBtns.push_back({b, std::move(fn)});
}
static XPWidgetID Check(int x, int y, const char* text, bool on, int textW = 68) {
    XPWidgetID b = XPCreateWidget(sPL + x, sPT - y, sPL + x + 18, sPT - y - 18, 1, "", 0, sParent, xpWidgetClass_Button);
    XPSetWidgetProperty(b, xpProperty_ButtonType, xpRadioButton);
    XPSetWidgetProperty(b, xpProperty_ButtonBehavior, xpButtonBehaviorCheckBox);
    XPSetWidgetProperty(b, xpProperty_ButtonState, on ? 1 : 0);
    Caption(x + 20, y, textW, text);
    return b;
}

static int Handler(XPWidgetMessage msg, XPWidgetID win, intptr_t p1, intptr_t p2) {
    if (msg == xpMessage_CloseButtonPushed) {
        XPHideWidget(win);
        return 1;
    }
    if (msg == xpMsg_PushButtonPressed) {
        for (auto& b : sBtns)
            if (b.id == reinterpret_cast<XPWidgetID>(p1)) {
                b.fn();
                UiRefresh();
                return 1;
            }
    }
    if (msg == xpMsg_ButtonStateChanged) {
        auto id = reinterpret_cast<XPWidgetID>(p1);
        bool on = p2 != 0;
        if (id == sChkFunnel) gState.showFunnel = on;
        else if (id == sChkDebris) gState.showDebris = on;
        else if (id == sChkPause) gState.spinPaused = on;
        else if (id == sChkSky) { gState.stormSky = on; PreviewStormSkyChanged(); }
        else if (id == sChkLabels) gState.mapFullLabels = on;
        else if (id == sChkTruth) gState.mapTruth = on;
        else if (id == sChkCells) gState.mapCells = on;
        else if (id == sChkEnded) gState.mapEnded = on;
        else if (id == sChkOutlook) gState.mapOutlook = on;
        else return 0;
        UiRefresh();
        return 1;
    }
    return 0;
}

// act on the selected tornado (feed mode: the focused storm's; its storm steers it back to the warning's shape)
static void SetShape(Shape s) { TornadoSetShape(s); }
static void SetEf(int ef) { TornadoSetEf(ef); }

void UiCreate() {
    if (sWin) return;
    int l, t, r, b;
    XPLMGetScreenBoundsGlobal(&l, &t, &r, &b);
    sL = l + 60;
    sT = t - 110;
    sWin = XPCreateWidget(sL, sT, sL + kW, sT - kH, 0, "TornadoXP Debug", 1, nullptr, xpWidgetClass_MainWindow);
    XPSetWidgetProperty(sWin, xpProperty_MainWindowHasCloseBoxes, 1);
    XPAddWidgetCallback(sWin, Handler);
    sParent = sWin;
    sPL = sL;
    sPT = sT;

    int y = 26;
    Button(10, y, 116, "Start preview", [] { FeedModeStop(); PreviewStart(); });
    Button(132, y, 116, "Stop preview", [] { if (gState.feedMode) FeedModeStop(); else PreviewStop(); });
    Button(254, y, 116, "Release camera", [] { PreviewReleaseCamera(); });

    y += 30;
    sCapSel = Caption(10, y, 360, "");
    y += 20;
    Button(10, y, 116, "Rope", [] { SetShape(Rope); });
    Button(132, y, 116, "Cone", [] { SetShape(Cone); });
    Button(254, y, 116, "Wedge", [] { SetShape(Wedge); });
    y += 26;
    static const char* efNames[6] = {"EF0", "EF1", "EF2", "EF3", "EF4", "EF5"};
    for (int i = 0; i < 6; ++i) Button(10 + i * 61, y, 55, efNames[i], [i] { SetEf(i); });
    y += 26;
    Button(10, y, 86, "Rope > Cone", [] { TornadoStartTransition(Rope, Cone); });
    Button(102, y, 86, "Cone > Rope", [] { TornadoStartTransition(Cone, Rope); });
    Button(194, y, 86, "Cone > Wedge", [] { TornadoStartTransition(Cone, Wedge); });
    Button(286, y, 84, "Wedge > Cone", [] { TornadoStartTransition(Wedge, Cone); });
    y += 26;
    Button(10, y, 116, "Life: Touchdown", [] { TornadoStartBirth(); });
    Button(132, y, 116, "Life: Rope out", [] { TornadoStartDeath(); });
    Button(254, y, 116, "Power flash", [] { TornadoFlash(); });

    y += 30;
    Caption(10, y, 360, "Movement (storm direction is where it comes from)");
    y += 20;
    Button(10, y, 66, "Move", [] { gState.moveOn = !gState.moveOn; });
    Button(82, y, 66, "< Dir", [] { gState.moveDirFrom = std::fmod(gState.moveDirFrom + 345.0f, 360.0f); });
    Button(154, y, 66, "Dir >", [] { gState.moveDirFrom = std::fmod(gState.moveDirFrom + 15.0f, 360.0f); });
    Button(226, y, 66, "Slower", [] { gState.moveKt = std::max(5.0f, gState.moveKt - 5.0f); });
    Button(298, y, 72, "Faster", [] { gState.moveKt = std::min(70.0f, gState.moveKt + 5.0f); });
    y += 24;
    sCapMove = Caption(10, y, 360, "");

    y += 30;
    Caption(10, y, 200, "Camera");
    y += 20;
    Button(10, y, 86, "Chaser", [] { PreviewSetView(ViewChaser); });
    Button(102, y, 86, "Aircraft", [] { PreviewSetView(ViewAircraft); });
    Button(194, y, 86, "Close pass", [] { PreviewSetView(ViewClose); });
    Button(286, y, 84, "Storm", [] { PreviewSetView(ViewStorm); });
    y += 26;
    Button(10, y, 86, "< Orbit", [] { PreviewOrbit(-20); });
    Button(102, y, 86, "Orbit >", [] { PreviewOrbit(20); });
    Button(194, y, 86, "Zoom in", [] { PreviewZoom(0.8f); });
    Button(286, y, 84, "Zoom out", [] { PreviewZoom(1.25f); });
    y += 26;
    Button(10, y, 86, "Up", [] { PreviewRaise(100); });
    Button(102, y, 86, "Down", [] { PreviewRaise(-100); });
    Button(194, y, 176, "Auto orbit on/off", [] { PreviewToggleAutoOrbit(); });

    y += 32;
    Button(10, y, 176, "New variation", [] { TornadoNewVariation(); });
    Button(194, y, 86, "Reload art", [] { ArtReload(); });
    Button(286, y, 84, "Weather lab", [] { WxLabShow(); });

    y += 30;
    sChkFunnel = Check(10, y, "Funnel", gState.showFunnel);
    sChkDebris = Check(100, y, "Debris", gState.showDebris);
    sChkSky = Check(190, y, "Storm sky", gState.stormSky);
    sChkPause = Check(280, y, "Pause spin", gState.spinPaused);

    y += 30;
    sCapTornado = Caption(10, y, 360, "");
    y += 18;
    sCapCam = Caption(10, y, 360, "");
    y += 18;
    sCapArt = Caption(10, y, 360, "");
    FeedColumn(sL + kColW + 10, sT);
    UiRefresh();
}

void UiRefresh() {
    if (!sWin) return;
    std::string sel = std::string("Shape and intensity: ") + ShapeName(TornadoShape()) + ", EF" + std::to_string(TornadoEf());
    XPSetWidgetDescriptor(sCapSel, sel.c_str());
    XPSetWidgetDescriptor(sCapTornado, TornadoDescribe().c_str());
    XPSetWidgetDescriptor(sCapCam, PreviewDescribe().c_str());
    XPSetWidgetDescriptor(sCapArt, ArtStatus().c_str());
    XPSetWidgetDescriptor(sCapMove, MotionDescribe().c_str());
    if (!sFeedWin) return;
    XPSetWidgetDescriptor(sCapFeed, FeedDescribe().c_str());
    XPSetWidgetDescriptor(sCapSender, LiveFeedDescribe().c_str());
    XPSetWidgetDescriptor(sCapRadar, gState.radarMode ? RadarDescribe().c_str() : "");
    {
        std::string o = FeedRunning() ? OutlookDescribe(FeedNow()) : std::string();
        if (StormsGateHeld() > 0) o += "; " + std::to_string(StormsGateHeld()) + " held back";
        XPSetWidgetDescriptor(sCapOutlook, o.c_str());
        XPSetWidgetDescriptor(sBtnBrain, (std::string("Brain: ") +
                                          BrainModeName(StormsHistoricalPaths() > 0 ? int(kBrainHistorical) : BrainModeUi())).c_str());
        XPSetWidgetDescriptor(sCapBrain, gState.brainSeedAdd ? ("dice +" + std::to_string(gState.brainSeedAdd)).c_str() : "");
        XPSetWidgetDescriptor(sBtnRadio, RadioOn() ? "Radio: on" : "Radio: off");
        XPSetWidgetDescriptor(sBtnRange, ("Range: " + RadioRangeLabel()).c_str());
        XPSetWidgetDescriptor(sCapRadio, ("Weather radio: " + RadioDescribe()).c_str());
        XPSetWidgetDescriptor(sBtnWinds, FlightOn() ? "Winds: on" : "Winds: off");
        XPSetWidgetDescriptor(sBtnTestKt, TestKt() < 0.5f ? "Speed: stopped" : ("Speed: " + std::to_string(int(TestKt())) + " kt").c_str());
        XPSetWidgetDescriptor(sCapWinds, FlightDescribe().c_str());
        XPSetWidgetDescriptor(sBtnRoar, RoarOn() ? "Roar: on" : "Roar: off");
        XPSetWidgetDescriptor(sCapRoar, RoarDescribe().c_str());
        XPSetWidgetDescriptor(sBtnSirens, SirensOn() ? "Sirens: on" : "Sirens: off");
        XPSetWidgetDescriptor(sBtnSirenPrev, SirensPreview() ? "Siren preview: ON" : "Siren preview: off");
        XPSetWidgetDescriptor(sCapSirens, SirensDescribe().c_str());
    }
    const auto& st = StormList();
    int onGround = 0;
    for (const Storm& s : st)
        if (s.stage == TorStage::Touchdown || s.stage == TorStage::OnGround || s.stage == TorStage::RopeOut) ++onGround;
    char b[220];
    int tFull = 0, tCard = 0, tOff = 0;
    TornadoTierCounts(tFull, tCard, tOff);
    if (gState.feedMode)
        std::snprintf(b, sizeof b, "%d storm%s, %d on the ground; 3-D %d full, %d card, %d off", int(st.size()),
                      st.size() == 1 ? "" : "s", onGround, tFull, tCard, tOff);
    else
        std::snprintf(b, sizeof b, "Start the feed (Add storm / Test warning), Play scenario or Go live");
    XPSetWidgetDescriptor(sCapStorms, b);
    const int f = StormsFocused();
    if (f >= 0) {
        const Storm& s = st[f];
        std::snprintf(b, sizeof b, "Focus S%d: %s EF%d, %s, 3-D %s", s.id, ShapeName(s.shape), s.ef, StageName(s),
                      TwTierName(s.tw));
        XPSetWidgetDescriptor(sCapFocus, b);
        std::string radar;
        if (s.radarId) {
            char rb[100];
            std::snprintf(rb, sizeof rb, "; radar %.0f dBZ, tops %.0f km, rot %.0f%s", s.maxDbz, s.topKm, s.rot,
                          s.radarLost ? " (lost)" : "");
            radar = rb;
        }
        std::snprintf(b, sizeof b, "  from %03.0f at %.0f kt, %s%s%s", s.dirFrom, s.speedKt,
                      s.warned ? (s.tornadoTag + (s.damageTag.empty() ? "" : ", " + s.damageTag)).c_str() : "no warning",
                      s.warned && !s.inside ? ", OUTSIDE polygon" : "", radar.c_str());
        XPSetWidgetDescriptor(sCapFocus2, b);
    } else {
        XPSetWidgetDescriptor(sCapFocus, gState.feedMode ? "No storms yet" : "");
        XPSetWidgetDescriptor(sCapFocus2, "");
    }
}

// Feed column of the Debug window: start/stop the warning feed, scenarios, brain, radio, winds, map options.
static void FeedColumn(int L, int T) {
    sFeedWin = sWin;  // one window now; sFeedWin only says "the feed controls exist"
    sParent = sWin;
    sPL = L;
    sPT = T;
    int y = 26;
    Button(10, y, 116, "Start feed", [] { FeedModeStart(); });
    Button(132, y, 116, "Stop feed", [] { FeedModeStop(); });
    Button(254, y, 116, "Add storm", [] {
        if (!gState.feedMode) FeedModeStart();
        FeedAddManualStorm();
    });
    y += 26;
    Button(10, y, 116, "Play scenario", [] {  // historical radar scenarios, in turn
        const std::vector<std::string> list = ScenarioList();
        if (list.empty()) {
            Log("No scenarios in the plugin's scenarios folder (tools/radarscen.py makes them)");
            return;
        }
        ScenarioModeStart(list[sScenIdx++ % list.size()]);
    });
    y += 26;
    Button(10, y, 116, "Go live", [] { LiveModeStart(); });  // live radar + warnings around the aircraft
    Caption(132, y, 238, "X-Plane on real date/time + real weather");
    y += 26;
    // a tornado warning centred on the aircraft: storm, tornado, radio, sirens, roar, winds (feed.cpp)
    Button(10, y, 116, "Test warning", [] {
        if (!gState.feedMode) FeedModeStart();
        FeedAddTestWarning();
    });
    Caption(132, y, 238, "warning on you: tornado, radio, sirens");
    y += 26;
    // tornado brain: realistic -> boosted -> max odds, and new dice (warnings decided from now on)
    Button(10, y, 116, "Brain: realistic", [] {
        gState.brainMode = (BrainModeUi() + 1) % (kBrainMax + 1);  // live mode's dice; scenarios stay historical
        Log(std::string("Brain: live mode ") + BrainModeName(BrainModeUi()) + " (warnings decided from now on)");
    });
    sBtnBrain = sBtns.back().id;
    Button(132, y, 116, "Reroll dice", [] {
        ++gState.brainSeedAdd;
        Log("Brain: new dice (+" + std::to_string(gState.brainSeedAdd) + ") for warnings decided from now on");
    });
    sCapBrain = Caption(254, y, 116, "");
    y += 26;
    // weather radio: warnings near the aircraft read aloud (radio_play.cpp)
    Button(10, y, 116, "Radio: on", [] { RadioSetOn(!RadioOn()); });
    sBtnRadio = sBtns.back().id;
    Button(132, y, 116, "Range: 100 nm", [] { RadioCycleRange(); });
    sBtnRange = sBtns.back().id;
    Button(254, y, 56, "Skip", [] { RadioSkip(); });
    Button(314, y, 56, "Replay", [] { RadioReplay(); });
    y += 22;
    sCapRadio = Caption(10, y, 360, "");
    y += 22;
    // flight effects: the tornado's winds on the aircraft (flight.cpp)
    Button(10, y, 116, "Winds: on", [] { FlightSetOn(!FlightOn()); });
    sBtnWinds = sBtns.back().id;
    Button(132, y, 116, "Wind test", [] { PreviewWindTest(TestKt()); });  // tornado 2 km ahead, coming at you
    // the test tornado's speed: cycles; during a test it changes the speed at once
    Button(254, y, 116, "Speed: 30 kt", [] {
        static const float kSpeeds[] = {0, 10, 20, 30, 45, 60};
        int i = 0;
        for (int k = 0; k < 6; ++k)
            if (std::fabs(kSpeeds[k] - TestKt()) < 0.5f) i = k;
        sTestKt = kSpeeds[(i + 1) % 6];
        if (PreviewActive() && !gState.feedMode && gState.moveOn) gState.moveKt = sTestKt;
        Log("Wind test speed: " + std::to_string(int(sTestKt)) + " kt");
    });
    sBtnTestKt = sBtns.back().id;
    y += 22;
    sCapWinds = Caption(10, y, 360, "");
    y += 26;
    // the tornado's roar (roar.cpp)
    Button(10, y, 116, "Roar: on", [] { RoarSetOn(!RoarOn()); });
    sBtnRoar = sBtns.back().id;
    sCapRoar = Caption(132, y, 238, "");
    y += 26;
    // outdoor warning sirens (sirens.cpp); preview: every siren within 3 nm of the camera sounds
    Button(10, y, 116, "Sirens: on", [] { SirensSetOn(!SirensOn()); });
    sBtnSirens = sBtns.back().id;
    Button(132, y, 116, "Siren preview: off", [] { SirensSetPreview(!SirensPreview()); });
    sBtnSirenPrev = sBtns.back().id;
    y += 22;
    sCapSirens = Caption(10, y, 360, "");
    y += 24;
    sCapSender = Caption(10, y, 360, "");
    y += 22;
    sCapFeed = Caption(10, y, 360, "");
    y += 18;
    sCapStorms = Caption(10, y, 360, "");
    y += 18;
    sCapRadar = Caption(10, y, 360, "");
    y += 26;
    Button(10, y, 116, "< Prev storm", [] { StormsFocusStep(-1); });
    Button(132, y, 116, "Next storm >", [] { StormsFocusStep(1); });
    Button(254, y, 116, "Release camera", [] { PreviewReleaseCamera(); });
    y += 26;
    Button(10, y, 116, "< Prev tornado", [] { StormsFocusTornado(-1); });
    Button(132, y, 116, "Next tornado >", [] { StormsFocusTornado(1); });
    Button(254, y, 116, "Power flash", [] { TornadoFlash(); });  // at the focused storm's tornado
    y += 24;
    sCapFocus = Caption(10, y, 360, "");
    y += 18;
    sCapFocus2 = Caption(10, y, 360, "");
    y += 24;
    Caption(10, y, 360, "Camera on the focused storm");
    y += 20;
    Button(10, y, 116, "Chaser", [] { PreviewSetView(ViewChaser); });
    Button(132, y, 116, "Close pass", [] { PreviewSetView(ViewClose); });
    Button(254, y, 116, "Storm", [] { PreviewSetView(ViewStorm); });
    y += 30;
    sChkLabels = Check(10, y, "Full labels", gState.mapFullLabels, 90);
    sChkTruth = Check(130, y, "Truth", gState.mapTruth, 60);
    sChkCells = Check(220, y, "Cell outlines", gState.mapCells, 100);
    y += 24;
    sChkEnded = Check(10, y, "Ended warnings", gState.mapEnded, 110);
    sChkOutlook = Check(160, y, "Outlook", gState.mapOutlook, 60);
    y += 24;
    sCapOutlook = Caption(10, y, 360, "");
    sParent = sWin;
    sPL = sL;
    sPT = sT;
}

void UiFeedShow() { UiShow(); }  // the feed controls are the Debug window's right column

void UiShow() {
    if (!sWin) UiCreate();
    XPShowWidget(sWin);
    XPBringRootWidgetToFront(sWin);
}

void UiHide() {
    if (sWin) XPHideWidget(sWin);
}

void UiDestroy() {
    if (sWin) XPDestroyWidget(sWin, 1);
    sWin = nullptr;
    sFeedWin = nullptr;  // part of sWin
    sBtns.clear();
}

}  // namespace tx

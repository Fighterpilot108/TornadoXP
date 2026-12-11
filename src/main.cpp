// TornadoXP - plugin entry points.
#include "tornadoxp.h"
#include "xpweather.h"

#include "XPLMMenus.h"
#include "XPLMPlugin.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>

namespace tx {
std::string gPluginDir;
std::string gSystemDir;
State gState;
WeatherApi gWx;

void Log(const std::string& msg) { XPLMDebugString(("TornadoXP: " + msg + "\n").c_str()); }

const char* ShapeName(Shape s) {
    switch (s) {
        case Rope: return "Rope";
        case Cone: return "Cone";
        default: return "Wedge";
    }
}
}  // namespace tx

using namespace tx;

static XPLMFlightLoopID sLoop = nullptr;
static XPLMMenuID sMenu = nullptr;
static int sMenuItem = -1;
static float sUiTimer = 0;

enum MenuCmd { kMenuWindow = 1, kMenuRadar, kMenuFeed };

// X-Plane commands, so the preview can be driven from key/joystick bindings (or X-Plane's web API).
struct Cmd {
    const char* name;
    const char* desc;
    void (*fn)();
    XPLMCommandRef ref;
};
static Cmd sCmds[] = {
    {"tornadoxp/preview_start", "TornadoXP: start preview", [] { PreviewStart(); }, nullptr},
    {"tornadoxp/preview_stop", "TornadoXP: stop preview", [] { PreviewStop(); }, nullptr},
    {"tornadoxp/view_chaser", "TornadoXP: chaser view", [] { PreviewSetView(ViewChaser); }, nullptr},
    {"tornadoxp/view_aircraft", "TornadoXP: aircraft view", [] { PreviewSetView(ViewAircraft); }, nullptr},
    {"tornadoxp/view_close", "TornadoXP: close-pass view", [] { PreviewSetView(ViewClose); }, nullptr},
    {"tornadoxp/view_storm", "TornadoXP: whole-storm view", [] { PreviewSetView(ViewStorm); }, nullptr},
    {"tornadoxp/orbit_left", "TornadoXP: orbit camera left", [] { PreviewOrbit(-20); }, nullptr},
    {"tornadoxp/orbit_right", "TornadoXP: orbit camera right", [] { PreviewOrbit(20); }, nullptr},
    {"tornadoxp/release_camera", "TornadoXP: release camera", [] { PreviewReleaseCamera(); }, nullptr},
    {"tornadoxp/show_window", "TornadoXP: show the Debug window", [] { UiShow(); }, nullptr},
    {"tornadoxp/hide_window", "TornadoXP: hide preview window", [] { UiHide(); }, nullptr},
    {"tornadoxp/radar_station", "TornadoXP: show / hide the Radar Station", [] { RadarWinToggle(); }, nullptr},
    {"tornadoxp/feed_start", "TornadoXP: start the warning feed", [] { FeedModeStart(); }, nullptr},
    {"tornadoxp/feed_stop", "TornadoXP: stop the warning feed", [] { FeedModeStop(); }, nullptr},
    {"tornadoxp/go_live", "TornadoXP: live radar + warnings around the aircraft", [] { LiveModeStart(); }, nullptr},
    {"tornadoxp/feed_add_storm", "TornadoXP: add a simulated warned storm", [] {
         if (!gState.feedMode) FeedModeStart();
         FeedAddManualStorm();
     }, nullptr},
    {"tornadoxp/focus_next", "TornadoXP: 3-D tornado on the next storm", [] { StormsFocusStep(1); }, nullptr},
    {"tornadoxp/focus_prev", "TornadoXP: 3-D tornado on the previous storm", [] { StormsFocusStep(-1); }, nullptr},
    {"tornadoxp/show_feed_window", "TornadoXP: show the Debug window", [] { UiFeedShow(); }, nullptr},
    {"tornadoxp/flash", "TornadoXP: power flash at the selected tornado", [] { TornadoFlash(); }, nullptr},
};

static int CmdHandler(XPLMCommandRef, XPLMCommandPhase phase, void* refcon) {
    if (phase == xplm_CommandBegin) {
        static_cast<Cmd*>(refcon)->fn();
        UiRefresh();
    }
    return 0;  // handled
}

static void MenuHandler(void*, void* item) {
    switch (reinterpret_cast<intptr_t>(item)) {
        case kMenuWindow: UiShow(); break;
        case kMenuRadar: RadarWinShow(); break;
        case kMenuFeed: UiFeedShow(); break;
    }
    UiRefresh();
}

// Stall detector (2026-12-05): every step of our flight loop is timed; a step over perf.step_ms, or a gap between
// two frames over perf.gap_s, is logged ("Perf: ...") with what ran last, so any freeze left can be traced in
// Log.txt. A long gap with fast steps of ours is X-Plane's own work (its weather reloads, scenery, ...).
static const char* sPerfLast = "start";
static std::chrono::steady_clock::time_point sPerfPrev;
static float sPerfSince = 0;
template <class F> static void Timed(const char* name, F&& f) {
    const auto t0 = std::chrono::steady_clock::now();
    f();
    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    sPerfLast = name;
    if (ms > Tune("perf.step_ms", 50)) {
        char b[120];
        std::snprintf(b, sizeof b, "Perf: %s took %.0f ms", name, ms);
        Log(b);
    }
}

static float FlightLoop(float sinceLast, float, int, void*) {
    float dt = std::clamp(sinceLast, 0.0f, 0.1f);
    const auto now = std::chrono::steady_clock::now();
    if (sPerfPrev.time_since_epoch().count() != 0) {
        const float gap = std::chrono::duration<float>(now - sPerfPrev).count();
        sPerfSince += gap;
        if (gap > Tune("perf.gap_s", 0.5f) && sPerfSince > 10) {  // not in the first seconds after loading
            char b[160];
            std::snprintf(b, sizeof b, "Perf: X-Plane stalled %.1f s between frames (our last step: %s)", gap, sPerfLast);
            Log(b);
        }
    }
    sPerfPrev = now;
    Timed("art poll", [&] { ArtPoll(dt); });
    Timed("roads", [&] { RoadsPoll(); });
    Timed("feed poll", [&] { FeedPoll(dt); });
    if (FeedTakeStopRequest()) {  // X-Plane's time left the scenario's window
        FeedModeStop();
        UiRefresh();
    }
    Timed("radar station", [&] { RadarWinUpdate(dt); });
    Timed("storms", [&] { StormsUpdate(dt); });
    Timed("radio", [&] { RadioUpdate(dt); });
    Timed("flight winds", [&] { FlightUpdate(dt); });
    Timed("roar", [&] { RoarUpdate(dt); });
    Timed("sirens", [&] { SirensUpdate(dt); });
    Timed("motion", [&] { MotionUpdate(dt); });
    Timed("tornadoes", [&] { TornadoUpdate(dt); });
    Timed("weather send", [&] { PreviewUpdate(dt); });
    WxLabUpdate();
    sUiTimer += dt;
    if (sUiTimer > 0.5f) {
        sUiTimer = 0;
        Timed("debug window", [&] { UiRefresh(); });
    }
    return -1.0f;  // every frame
}

PLUGIN_API int XPluginStart(char* outName, char* outSig, char* outDesc) {
    std::strcpy(outName, "TornadoXP");
    std::strcpy(outSig, "tornadoxp.core");
    std::strcpy(outDesc, "Severe weather and tornadoes for X-Plane 12.");
    XPLMEnableFeature("XPLM_USE_NATIVE_PATHS", 1);
    // Widget windows become modern X-Plane windows: they follow the user's UI size and work in VR.
    XPLMEnableFeature("XPLM_USE_NATIVE_WIDGET_WINDOWS", 1);

    // Needs the XPLM 4.2 weather API. Its calls are looked up by name (not linked), so on an older
    // X-Plane we still get here, explain, and decline to start instead of failing to load.
    int xpVer = 0, xplmVer = 0;
    XPLMHostApplicationID host;
    XPLMGetVersions(&xpVer, &xplmVer, &host);
    gWx.Begin = reinterpret_cast<void (*)()>(XPLMFindSymbol("XPLMBeginWeatherUpdate"));
    gWx.End = reinterpret_cast<void (*)(int, int)>(XPLMFindSymbol("XPLMEndWeatherUpdate"));
    gWx.SetAt = reinterpret_cast<void (*)(double, double, double, XPLMWeatherInfo_t*)>(
        XPLMFindSymbol("XPLMSetWeatherAtLocation"));
    if (xplmVer < kMinXplm || !gWx.Ok()) {
        Log(std::string("NOT STARTED: TornadoXP needs ") + kMinXPlaneText + " or newer (XPLM " +
            std::to_string(kMinXplm) + "); this is X-Plane " + std::to_string(xpVer) + " with XPLM " +
            std::to_string(xplmVer) + ".");
        return 0;
    }

    char path[2048] = {0};
    XPLMGetPluginInfo(XPLMGetMyID(), nullptr, path, nullptr, nullptr);
    gPluginDir = std::filesystem::path(path).parent_path().parent_path().string();  // strip win_x64/TornadoXP.xpl
    char sys[2048] = {0};
    XPLMGetSystemPath(sys);
    gSystemDir = sys;
    Log("Started, plugin folder " + gPluginDir);
    return 1;
}

PLUGIN_API int XPluginEnable() {
    ArtInit();
    RoadsInit();
    RadioInit();
    SettingsLoad();
    SettingsApply();  // radio off by default, brain mode, sounds, winds
    XPLMCreateFlightLoop_t fl{};
    fl.structSize = sizeof fl;
    fl.phase = xplm_FlightLoop_Phase_BeforeFlightModel;  // instance create/destroy and weather calls belong here
    fl.callbackFunc = FlightLoop;
    sLoop = XPLMCreateFlightLoop(&fl);
    XPLMScheduleFlightLoop(sLoop, -1.0f, 1);

    sMenuItem = XPLMAppendMenuItem(XPLMFindPluginsMenu(), "TornadoXP", nullptr, 0);
    sMenu = XPLMCreateMenu("TornadoXP", XPLMFindPluginsMenu(), sMenuItem, MenuHandler, nullptr);
    XPLMAppendMenuItem(sMenu, "Radar Station", reinterpret_cast<void*>(intptr_t(kMenuRadar)), 0);
    XPLMAppendMenuItem(sMenu, "Debug window", reinterpret_cast<void*>(intptr_t(kMenuWindow)), 0);
    for (Cmd& c : sCmds) {
        c.ref = XPLMCreateCommand(c.name, c.desc);
        XPLMRegisterCommandHandler(c.ref, CmdHandler, 1, &c);
    }
    UiCreate();
    MapInit();
    return 1;
}

PLUGIN_API void XPluginDisable() {
    for (Cmd& c : sCmds)
        if (c.ref) XPLMUnregisterCommandHandler(c.ref, CmdHandler, 1, &c);
    WxLabShutdown();
    MapShutdown();
    RadarWinShutdown();
    LiveFeedStop();
    PreviewShutdown();
    RadioShutdown();
    RoarShutdown();
    SirensShutdown();
    FeedStop();
    RadarStop();
    StormsClear();
    gState.feedMode = false;
    gState.radarMode = false;
    MotionShutdown();
    TornadoRemoveAll();
    if (sLoop) XPLMDestroyFlightLoop(sLoop);
    sLoop = nullptr;
    UiDestroy();
    if (sMenu) XPLMDestroyMenu(sMenu);
    sMenu = nullptr;
    if (sMenuItem >= 0) XPLMRemoveMenuItem(XPLMFindPluginsMenu(), sMenuItem);
    sMenuItem = -1;
    ArtShutdown();
    RoadsShutdown();
}

PLUGIN_API void XPluginStop() {}

// A new aircraft or a new flight:
// - a scenario or live mode keeps running (user 2026-12-10; Settings > Aircraft changes): the storms are sent to
//   X-Plane again and the flight effects start fresh. A scenario still stops if X-Plane's time is now outside its
//   window (feed.cpp). Play Scenario / Spawn aircraft restart the feed themselves once their flight has loaded.
// - with that setting off, or the Debug preview alone: it stops, so the tornado is not left at the old location.
PLUGIN_API void XPluginReceiveMessage(XPLMPluginID, int msg, void* param) {
    const bool userPlane = msg == XPLM_MSG_PLANE_LOADED && reinterpret_cast<intptr_t>(param) == 0;
    if (userPlane || msg == XPLM_MSG_AIRPORT_LOADED) {
        const std::string what = userPlane ? "New aircraft loaded" : "New flight loaded";
        if (gState.feedMode && RadarWinPendingStart()) {
            // the Radar Station restarts the feed when its new flight has loaded (RadarWinFlightLoaded below)
        } else if (gState.feedMode && gSettings.keepOnReload) {
            Log(what + ": " + (FeedLive() ? "live mode" : FeedScenario() ? "the scenario" : "the feed") + " carries on");
            PreviewFlightReloaded();
            TornadoFlightReloaded();
            FlightReset();
            UiRefresh();
        } else if (PreviewActive() || gState.feedMode) {
            Log(what + ": stopping the preview");
            if (gState.feedMode) FeedModeStop();
            else PreviewStop();
            UiRefresh();
        }
    }
    if (msg == XPLM_MSG_AIRPORT_LOADED) RadarWinFlightLoaded();  // a Play Scenario flight: start the scenario next
}

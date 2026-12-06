// TornadoXP - storm movement.
//
// The storm (its mesocyclone: wall cloud, X-Plane cloud cell, rain, anvil) moves as one unit, either
// by the preview's manual speed and direction (warning-driven storms come with the feed, docs/PLAN_*).
// The tornado sits under it but not exactly at its centre: it wanders slowly around under the wall
// cloud, and while roping out its base curls away to the left and rear of the storm's motion while
// the top stays in the wall cloud, stretching the rope. The funnel leans from its base up to the wall
// cloud, so the offset shows as lean (tornado.cpp).
// Positions are kept as lat/lon and converted to local coordinates every frame, which stays right
// when X-Plane moves its local origin.
#include "tornadoxp.h"

#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"
#include "XPLMScenery.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

namespace tx {

namespace {
constexpr double kPi = 3.14159265358979;
constexpr double kMPerDegLat = 111320.0;

bool   sInit = false;
double sLat = 0, sLon = 0, sElev = 0;  // storm centre (ground under the mesocyclone)
float  sDirFrom = 240, sSpeedKt = 0;   // current motion (from, knots)
float  sOffE = 0, sOffN = 0;           // tornado base relative to the storm centre (m)
float  sTgtE = 0, sTgtN = 0, sTgtT = 0;
bool   sJumped = false;
XPLMProbeRef sProbe = nullptr;
std::mt19937 sRng(1234);

double MPerDegLon(double lat) { return kMPerDegLat * std::cos(lat * kPi / 180.0); }

// Ground height (m MSL) at a lat/lon; keeps the previous value where the terrain isn't loaded.
double GroundElev(double lat, double lon, double prev) {
    if (!sProbe) sProbe = XPLMCreateProbe(xplm_ProbeY);
    double x, y, z;
    XPLMWorldToLocal(lat, lon, prev, &x, &y, &z);
    XPLMProbeInfo_t info{};
    info.structSize = sizeof info;
    if (XPLMProbeTerrainXYZ(sProbe, float(x), float(y), float(z), &info) != xplm_ProbeHitTerrain) return prev;
    double la, lo, alt;
    XPLMLocalToWorld(x, info.locationY, z, &la, &lo, &alt);
    return alt;
}
}  // namespace

void AircraftGeo(double& lat, double& lon, double& elev) {
    lat = XPLMGetDatad(XPLMFindDataRef("sim/flightmodel/position/latitude"));
    lon = XPLMGetDatad(XPLMFindDataRef("sim/flightmodel/position/longitude"));
    elev = XPLMGetDatad(XPLMFindDataRef("sim/flightmodel/position/elevation"));
}

void MotionReset() {
    sInit = false;
    sOffE = sOffN = sTgtE = sTgtN = 0;
    sTgtT = 0;
    sSpeedKt = 0;
}

void MotionStormJumped() { sJumped = true; }

bool MotionMoving() { return sInit && sSpeedKt > 0.5f; }
float MotionSpeedKt() { return sInit ? sSpeedKt : 0.0f; }

float MotionHeadingTo() { return float(std::fmod(sDirFrom + 180.0f, 360.0f)); }

void MotionStormGeo(double& lat, double& lon, double& elev) {
    if (!sInit) { TornadoGeo(lat, lon, elev); return; }
    lat = sLat;
    lon = sLon;
    elev = sElev;
}

// Where to put the storm's X-Plane weather: ahead of the storm by about the time X-Plane takes to blend a
// change in, so the drawn cloud keeps up with the wall cloud instead of trailing it.
void MotionWxCentre(double& lat, double& lon, double& elev, bool atTornado) {
    MotionStormGeo(lat, lon, elev);
    if (atTornado && sInit) {  // the tornado's own spot (its wander and rope-out curl)
        lat += sOffN / kMPerDegLat;
        lon += sOffE / MPerDegLon(lat);
    }
    if (!MotionMoving()) return;
    const double lead = sSpeedKt * 0.514444 * Tune("wx.move_lead_s", 90);
    const double to = (sDirFrom + 180.0) * kPi / 180.0;
    lat += lead * std::cos(to) / kMPerDegLat;
    lon += lead * std::sin(to) / MPerDegLon(lat);
}

void MotionUpdate(float dt) {
    if (gState.feedMode || !TornadoExists()) { sInit = false; return; }  // feed: storms.cpp places the tornado
    if (!sInit) {  // start where the tornado was placed
        TornadoGeo(sLat, sLon, sElev);
        sOffE = sOffN = sTgtE = sTgtN = 0;
        sInit = true;
    }
    const float sdt = gState.spinPaused ? 0.0f : dt;  // storm time
    // --- where the storm is
    {
        sDirFrom = gState.moveDirFrom;
        sSpeedKt = gState.moveOn ? gState.moveKt : 0.0f;
        const double d = sSpeedKt * 0.514444 * sdt, to = (sDirFrom + 180.0) * kPi / 180.0;
        sLat += d * std::cos(to) / kMPerDegLat;
        sLon += d * std::sin(to) / MPerDegLon(sLat);
    }

    // --- the tornado under it: slow wander, plus the rope-out curl to the left-rear of the motion
    sTgtT -= sdt;
    if (sTgtT <= 0) {
        std::uniform_real_distribution<float> U(-1.0f, 1.0f);
        const float R = Tune("drift.radius", 150);
        do { sTgtE = U(sRng); sTgtN = U(sRng); } while (sTgtE * sTgtE + sTgtN * sTgtN > 1.0f);
        sTgtE *= R;
        sTgtN *= R;
        sTgtT = Tune("drift.period_s", 40) * (0.6f + 0.8f * (U(sRng) * 0.5f + 0.5f));
    }
    const float curl = Tune("drift.ropeout_m", 600) * TornadoDeathProgress();
    const float leftRear = float((sDirFrom + 180.0 - 135.0) * kPi / 180.0);  // motion heading - 135 deg
    const float wantE = sTgtE + curl * std::sin(leftRear), wantN = sTgtN + curl * std::cos(leftRear);
    const float k = 1.0f - std::exp(-sdt / std::max(1.0f, Tune("drift.lag_s", 20)));
    sOffE += (wantE - sOffE) * k;
    sOffN += (wantN - sOffN) * k;

    const double tLat = sLat + sOffN / kMPerDegLat, tLon = sLon + sOffE / MPerDegLon(sLat);
    double dummyLat, dummyLon, tElev;
    TornadoGeo(dummyLat, dummyLon, tElev);
    tElev = GroundElev(tLat, tLon, tElev);
    sElev = GroundElev(sLat, sLon, sElev);
    TornadoMoveTo(tLat, tLon, tElev, sOffE, sOffN);
}

std::string MotionDescribe() {
    if (!sInit) return "Movement: no tornado";
    char buf[200];
    std::snprintf(buf, sizeof buf, "Movement %s: from %03.0f deg at %.0f kt, tornado %.0f m off centre",
                  gState.moveOn ? "manual" : "stopped", sDirFrom, sSpeedKt, std::hypot(sOffE, sOffN));
    return buf;
}

void MotionShutdown() {
    if (sProbe) XPLMDestroyProbe(sProbe);
    sProbe = nullptr;
    sInit = false;
}

}  // namespace tx

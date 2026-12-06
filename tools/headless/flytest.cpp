// TornadoXP - offline test of the flight effects model (src/flight_model.cpp), no X-Plane needed.
//   tornadoxp_flytest            wind table per EF, fly-throughs (C172, A320) and parked aircraft in a tornado's path
// The aircraft here keeps its attitude and only the tornado's extra force acts (X-Plane's own flight model is
// represented by the same simple aero, as in the plugin: its part cancels out except for what the tornado adds).
#include "flight.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace tx;

static const double kG = 9.81;

// heading east, level: body x right = south, y up, z back = west
static V3 ToBody(const V3& enu) { return {-enu.y, enu.z, -enu.x}; }
static V3 ToWorld(double fx, double fy, double fz) { return {-fz, -fx, fy}; }

struct Result {
    double peakG = 0, peakUpG = 0, peakSideG = 0, drift = 0, climb = 0, peakRoll = 0, peakYaw = 0, peakWind = 0;
};

static Result Pass(const char* what, double mass, double v0, double hAgl, const Vortex& vx, double offsetN, bool print) {
    const Airframe a = EstimateAirframe(mass);
    const double ixx = mass * std::pow(0.25 * a.span, 2), izz = mass * std::pow(0.3 * a.span, 2);
    double e = -1.6 * vx.reach, n = offsetN, h = hAgl;
    V3 dv;  // velocity the tornado added (world)
    Result r;
    const double dt = 0.02;
    for (double t = 0; e < 1.6 * vx.reach && t < 600; t += dt) {
        const V3 w = VortexWind(vx, e, n, h);
        r.peakWind = std::max(r.peakWind, std::sqrt(w.x * w.x + w.y * w.y + w.z * w.z));
        // X-Plane's own flight model reacts to the velocity the tornado added (slip, sink) as well, so the total
        // change from trimmed flight is the aero of (trimmed airflow + tornado wind - added velocity) minus trimmed
        const V3 q0 = {0, 0, v0};
        const V3 dvb = ToBody(dv);
        auto rel = [&](const V3& wb) { return V3{wb.x - dvb.x, wb.y - dvb.y, wb.z - dvb.z}; };
        const double semi = 0.4 * a.span;
        const V3 wL = rel(ToBody(VortexWind(vx, e, n + semi, h))), wR = rel(ToBody(VortexWind(vx, e, n - semi, h)));
        const V3 wT = rel(ToBody(VortexWind(vx, e - a.tailArm, n, h)));
        const Forces f = WindForces(a, q0, rel(ToBody(w)), wL, wR, wT);
        const V3 fw = ToWorld(f.fx, f.fy, f.fz);
        const double g = std::sqrt(fw.x * fw.x + fw.y * fw.y + fw.z * fw.z) / mass / kG;
        r.peakG = std::max(r.peakG, g);
        r.peakUpG = std::max(r.peakUpG, std::fabs(fw.z) / mass / kG);
        r.peakSideG = std::max(r.peakSideG, std::fabs(fw.y) / mass / kG);
        r.peakRoll = std::max(r.peakRoll, std::fabs(f.L) / ixx * 57.3);
        r.peakYaw = std::max(r.peakYaw, std::fabs(f.N) / izz * 57.3);
        dv.x += fw.x / mass * dt;
        dv.y += fw.y / mass * dt;
        dv.z += fw.z / mass * dt;
        e += (v0 + dv.x) * dt;
        n += dv.y * dt;
        h += dv.z * dt;
    }
    r.drift = n - offsetN;
    r.climb = h - hAgl;
    if (print)
        std::printf("  %-34s peak wind %3.0f m/s  peak %4.1f g (up %4.1f, side %4.1f)  roll %5.0f deg/s2  yaw %4.0f deg/s2"
                    "  pushed %+5.0f m sideways, %+5.0f m up\n",
                    what, r.peakWind, r.peakG, r.peakUpG, r.peakSideG, r.peakRoll, r.peakYaw, r.drift, r.climb);
    return r;
}

// a parked aircraft facing north while the tornado passes over it, moving east at 15 m/s
static void Parked(const char* what, double mass, Vortex vx) {
    const Airframe a = EstimateAirframe(mass);
    double peakSide = 0, peakUp = 0, peakRoll = 0;
    for (double x = -vx.reach; x <= vx.reach; x += 2) {
        vx.e = x;
        // body: x right = east, y up, z back = south; heading north
        auto toB = [](const V3& w) { return V3{w.x, w.z, -w.y}; };
        const V3 w = toB(VortexWind(vx, 0, 0, 2));
        const double semi = 0.4 * a.span;
        const Forces f = WindForces(a, {0, 0, 0}, w, toB(VortexWind(vx, -semi, 0, 2)), toB(VortexWind(vx, semi, 0, 2)),
                                    toB(VortexWind(vx, 0, -a.tailArm, 2)));
        peakSide = std::max(peakSide, std::hypot(f.fx, f.fz) / mass / kG);
        peakUp = std::max(peakUp, f.fy / mass / kG);
        peakRoll = std::max(peakRoll, std::fabs(f.L) / (mass * std::pow(0.25 * a.span, 2)) * 57.3);
    }
    std::printf("  %-34s peak push %4.1f g sideways, lift %4.1f g (%s), roll %5.0f deg/s2\n", what, peakSide, peakUp,
                peakUp >= 1.0 ? "LIFTS OFF" : "stays down", peakRoll);
}

// as the plugin builds it with the defaults: one EF step up, core and reach x1.5
static Vortex Make(int ef, double coreR) {
    Vortex v;
    v.vmax = VortexVmax(ef + 1.0);
    v.coreR = 1.5 * coreR;
    v.reach = VortexReach(v.coreR, 1.5);
    v.moveE = 15;
    return v;
}

int main() {
    std::printf("Wind the tornado adds (m/s horizontal / up) at 30 m above ground, by distance from the centre:\n");
    const struct { const char* name; int ef; double rc; } kinds[] = {
        {"EF0 rope", 0, 30}, {"EF1 rope", 1, 30}, {"EF2 cone", 2, 60}, {"EF3 cone", 3, 80}, {"EF4 wedge", 4, 400}, {"EF5 wedge", 5, 450}};
    for (const auto& k : kinds) {
        Vortex v = Make(k.ef, k.rc);
        v.moveE = 0;
        std::printf("  %-10s core %3.0f m, reach %4.0f m:", k.name, v.coreR, v.reach);
        for (double f : {0.5, 1.0, 2.0, 4.0, 8.0}) {
            const V3 w = VortexWind(v, f * v.coreR, 0, 30);
            std::printf("  %3.1fRc %3.0f/%2.0f", f, std::hypot(w.x, w.y), w.z);
        }
        std::printf("\n");
    }
    std::printf("Same EF3 cone at the core edge by height above ground (m/s horizontal):");
    for (double h : {10, 100, 300, 600, 950, 1100, 1300}) {
        const V3 w = VortexWind(Make(3, 80), 120, 0, h);
        std::printf("  %4.0f m %3.0f", h, std::hypot(w.x, w.y));
    }
    std::printf("\n\nFly-throughs (level, heading east, attitude held; tornado moving east at 15 m/s):\n");
    const struct { const char* name; double mass, v0; } planes[] = {
        {"C172 1.1 t 55 m/s", 1100, 55}, {"A320 65 t 80 m/s", 65000, 80}, {"A330 180 t 85 m/s", 180000, 85}};
    for (const auto& p : planes) {
        for (const auto& k : {kinds[1], kinds[3], kinds[4]}) {
            for (double off : {0.0, 2.0}) {
                for (double h : {150.0, 600.0}) {
                    char what[80];
                    std::snprintf(what, sizeof what, "%s %s, %s, %3.0f m AGL", p.name, k.name, off == 0 ? "centre" : "2 cores off", h);
                    Pass(what, p.mass, p.v0, h, Make(k.ef, k.rc), off * k.rc, true);
                }
            }
        }
    }
    std::printf("\nParked aircraft, the tornado's core passing straight over:\n");
    for (const auto& p : planes)
        for (const auto& k : {kinds[1], kinds[3], kinds[4], kinds[5]}) {
            char what[80];
            std::snprintf(what, sizeof what, "%.4s %s", p.name, k.name);
            Parked(what, p.mass, Make(k.ef, k.rc));
        }
    return 0;
}

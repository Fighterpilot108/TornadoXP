// TornadoXP - flight effects: the winds of every tornado on the ground act on the user's aircraft.
//
// X-Plane 12 gives plugins no way to set the wind at the aircraft (sim/weather/aircraft/wind_* are read-only), and its
// weather wind layers are kilometres wide. So the tornado's wind goes in as force: the SDK's plugin force datarefs
// (sim/flightmodel/forces/{fside,fnrml,faxil,L,M,N}_plug_acf), added to every frame before the flight model.
// The force is the aero of the true airflow (X-Plane's wind + the tornado's) minus the aero X-Plane computes itself
// (its wind only), on a simple whole-aircraft model sized from the aircraft's mass (flight_model.cpp). So an aircraft
// carried along by the tornado is not pushed back by X-Plane, and a parked one keeps getting pushed while it blows.
// Roll comes from the two wingtips feeling different winds, yaw and pitch from the tail.
// Limits: the airspeed indicator does not see the tornado's wind (X-Plane's air data uses its own wind).
// Tuning (tornado.cfg): flight.enabled, flight.strength, flight.force_mul, flight.pull_g,
// flight.core_min_m, flight.max_g, flight.max_mom,
// flight.span_m (0: estimated from the mass).
#include "tornadoxp.h"
#include "flight.h"

#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace tx {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kG = 9.81;

struct Refs {
    XPLMDataRef x, y, z, vx, vy, vz, psi, theta, phi, agl, mass, wx, wy, wz, paused, replay;
    XPLMDataRef fside, fnrml, faxil, L, M, N;
    bool ok = false;
} R;

bool sOn = true;
double sWindMs = 0, sUpMs = 0, sG = 0, sPeakG = 0;
int sNearId = 0;            // storm id whose winds we are in (0 none)
// launch (user 2026-12-05, not realistic on purpose): an aircraft on the ground under an EF4+ core is thrown up
double sLaunchT0 = -1;      // sNow when the current launch started (-1 none)
double sLaunchBase = 0;     // ground height (local y) at launch
int sLaunchId = 0;          // tornado that launched us
double sLogT = -1e9, sNow = 0;

void Find() {
    if (R.ok) return;
    auto f = [](const char* n) { return XPLMFindDataRef(n); };
    R.x = f("sim/flightmodel/position/local_x");
    R.y = f("sim/flightmodel/position/local_y");
    R.z = f("sim/flightmodel/position/local_z");
    R.vx = f("sim/flightmodel/position/local_vx");
    R.vy = f("sim/flightmodel/position/local_vy");
    R.vz = f("sim/flightmodel/position/local_vz");
    R.psi = f("sim/flightmodel/position/psi");
    R.theta = f("sim/flightmodel/position/theta");
    R.phi = f("sim/flightmodel/position/phi");
    R.agl = f("sim/flightmodel/position/y_agl");
    R.mass = f("sim/flightmodel/weight/m_total");
    R.wx = f("sim/weather/aircraft/wind_now_x_msc");
    R.wy = f("sim/weather/aircraft/wind_now_y_msc");
    R.wz = f("sim/weather/aircraft/wind_now_z_msc");
    R.paused = f("sim/time/paused");
    R.replay = f("sim/operation/prefs/replay_mode");
    R.fside = f("sim/flightmodel/forces/fside_plug_acf");
    R.fnrml = f("sim/flightmodel/forces/fnrml_plug_acf");
    R.faxil = f("sim/flightmodel/forces/faxil_plug_acf");
    R.L = f("sim/flightmodel/forces/L_plug_acf");
    R.M = f("sim/flightmodel/forces/M_plug_acf");
    R.N = f("sim/flightmodel/forces/N_plug_acf");
    R.ok = R.x && R.vx && R.psi && R.agl && R.mass && R.fside && R.fnrml && R.faxil && R.L && R.M && R.N;
    if (!R.ok) Log("Flight: some flight model datarefs are missing, tornado winds off");
}

// 0..1: winds build up while the funnel comes down and die away while it ropes out
double StageK(const Storm& s) {
    switch (s.stage) {
        case TorStage::Touchdown: return std::clamp(s.stageT / std::max(1.0f, Tune("life.descent_s", 40)), 0.0f, 1.0f);
        case TorStage::OnGround: return 1;
        case TorStage::RopeOut:
            if (s.shape != Rope) return 1;  // still shrinking to a rope
            return 1.0 - std::clamp(double(s.stageT) / std::max(1.0f, Tune("life.handoff_s", 6) + Tune("life.ropeout_s", 40)), 0.0, 1.0);
        default: return 0;
    }
}

struct Pt {
    double x, y, z;
};
Pt Plus(const Pt& a, const Pt& d, double k) { return {a.x + d.x * k, a.y + d.y * k, a.z + d.z * k}; }
double Dot(const Pt& a, const Pt& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
}  // namespace

void FlightUpdate(float dt) {
    (void)dt;
    sWindMs = sUpMs = sG = 0;
    const bool preview = !gState.feedMode && PreviewActive() && TornadoExists();  // the preview's single tornado
    if (!sOn || Tune("flight.enabled", 1) < 0.5f || (!gState.feedMode && !preview)) return;
    Find();
    if (!R.ok) return;
    if ((R.paused && XPLMGetDatai(R.paused)) || (R.replay && XPLMGetDatai(R.replay))) return;
    sNow += dt;

    const Pt cg = {XPLMGetDatad(R.x), XPLMGetDatad(R.y), XPLMGetDatad(R.z)};
    const double agl = XPLMGetDataf(R.agl);
    const double mass = std::max(200.0f, XPLMGetDataf(R.mass));
    const Airframe a = EstimateAirframe(mass, Tune("flight.span_m", 0));

    // the tornadoes on the ground near us, as vortices in local metres (e = x, n = -z)
    std::vector<Vortex> vs;
    std::vector<int> ids, efs;
    const float strength = std::max(0.0f, Tune("flight.strength", 1));
    auto addVortex = [&](double lat, double lon, Shape shape, int ef, double k, float dirTo, float spdKt, int id) {
        double tx, ty, tz;
        XPLMWorldToLocal(lat, lon, 0, &tx, &ty, &tz);
        Vortex v;
        v.e = tx;
        v.n = -tz;
        // more severe than the funnel's own EF and size (user 2026-12-05): each EF blows like the next one up,
        // and the wind core and its reach are 50% larger than the visible funnel
        const double sizeMul = std::max(0.1f, Tune("flight.size_mul", 1.5f));
        v.vmax = VortexVmax(ef + Tune("flight.ef_shift", 1));
        v.coreR = sizeMul * std::max(double(Tune("flight.core_min_m", 30)), 0.5 * TornadoGroundWidthM(shape, ef));
        v.reach = VortexReach(v.coreR, sizeMul);
        const double to = dirTo * kPi / 180.0, spd = spdKt * 0.514444;
        v.moveE = spd * std::sin(to);
        v.moveN = spd * std::cos(to);
        v.cloudBase = Tune("cloud_base", 950);
        v.updraft = std::max(0.0f, Tune("flight.updraft", 0.8f));
        v.pull = kG * std::max(0.0f, Tune("flight.pull_g", 0.5f));
        v.k = k;
        if (std::hypot(cg.x - v.e, -cg.z - v.n) > v.reach + a.span) return;
        vs.push_back(v);
        ids.push_back(id);
        efs.push_back(ef);
    };
    if (preview) {
        double lat, lon, elev;
        TornadoGeo(lat, lon, elev);
        addVortex(lat, lon, TornadoShape(), TornadoEf(), strength, MotionHeadingTo(), MotionSpeedKt(), 0);
    }
    for (const Storm& s : StormList()) {
        if (preview) break;
        // the brain's stage, or the drawn funnel if more of it is down (one made by hand in the Debug window)
        double sk = StageK(s);
        Shape shape = s.shape;
        int ef = s.ef;
        if (s.tw >= 0 && TwExists(s.tw) && TwGroundK(s.tw) > sk) sk = TwGroundK(s.tw), shape = TwShape(s.tw), ef = TwEf(s.tw);
        const double k = sk * strength;
        if (k <= 0) continue;
        addVortex(s.torLat, s.torLon, shape, ef, k, std::fmod(s.dirFrom + 180.0f, 360.0f), s.speedKt * FeedRate(), s.id);
    }
    if (vs.empty()) {
        sNearId = 0;
        return;
    }

    // aircraft axes in OpenGL coordinates (x east, y up, z south) from heading, pitch and roll
    const double ps = XPLMGetDataf(R.psi) * kPi / 180, th = XPLMGetDataf(R.theta) * kPi / 180, ph = XPLMGetDataf(R.phi) * kPi / 180;
    const Pt fwd = {std::sin(ps) * std::cos(th), std::sin(th), -std::cos(ps) * std::cos(th)};
    const Pt right0 = {std::cos(ps), 0, std::sin(ps)};
    const Pt up0 = {-std::sin(ps) * std::sin(th), std::cos(th), std::cos(ps) * std::sin(th)};
    const Pt right = {right0.x * std::cos(ph) - up0.x * std::sin(ph), right0.y * std::cos(ph) - up0.y * std::sin(ph),
                      right0.z * std::cos(ph) - up0.z * std::sin(ph)};
    const Pt up = {up0.x * std::cos(ph) + right0.x * std::sin(ph), up0.y * std::cos(ph) + right0.y * std::sin(ph),
                   up0.z * std::cos(ph) + right0.z * std::sin(ph)};
    const Pt back = {-fwd.x, -fwd.y, -fwd.z};
    auto toBody = [&](const Pt& o) { return V3{Dot(o, right), Dot(o, up), Dot(o, back)}; };
    // the tornadoes' wind at a point (OpenGL position), in aircraft axes
    auto windAt = [&](const Pt& p, Pt* ogl = nullptr) {
        V3 sum;
        for (const Vortex& v : vs) {
            const V3 w = VortexWind(v, p.x, -p.z, agl + (p.y - cg.y));
            sum.x += w.x;
            sum.y += w.y;
            sum.z += w.z;
        }
        const Pt o = {sum.x, sum.z, -sum.y};  // east, up, -north
        if (ogl) *ogl = o;
        return toBody(o);
    };
    // the air's motion relative to the aircraft that X-Plane's flight model sees (its own wind only)
    const Pt qAmb = {(R.wx ? XPLMGetDataf(R.wx) : 0.0f) - XPLMGetDataf(R.vx), (R.wy ? XPLMGetDataf(R.wy) : 0.0f) - XPLMGetDataf(R.vy),
                     (R.wz ? XPLMGetDataf(R.wz) : 0.0f) - XPLMGetDataf(R.vz)};
    Pt wOgl;
    const V3 wCg = windAt(cg, &wOgl);
    const double semi = 0.4 * a.span;
    const V3 wL = windAt(Plus(cg, right, -semi)), wR = windAt(Plus(cg, right, semi)), wT = windAt(Plus(cg, back, a.tailArm));
    Forces f = WindForces(a, toBody(qAmb), wCg, wL, wR, wT);
    // overall force multiplier: Settings > Flight > Wind strength (300% = the x3 the user chose); the wind is unchanged
    const double forceMul = std::max(0, gSettings.windStrength) / 100.0;
    f.fx *= forceMul;
    f.fy *= forceMul;
    f.fz *= forceMul;
    f.L *= forceMul;
    f.M *= forceMul;
    f.N *= forceMul;
    // pull toward the centre of the funnel (user 2026-12-05): an acceleration, so the same for any aircraft size
    {
        V3 pull;
        for (const Vortex& v : vs) {
            const V3 p = VortexPull(v, cg.x, -cg.z, agl);
            pull.x += p.x;
            pull.y += p.y;
        }
        const V3 pb = toBody(Pt{pull.x, 0, -pull.y});  // east, up, -north
        f.fx += pb.x * mass;
        f.fy += pb.y * mass;
        f.fz += pb.z * mass;
    }

    // LAUNCH (user 2026-12-05): on the ground (or nearly) inside the core of an EF flight.launch_ef+ tornado, the
    // aircraft is thrown straight up so that its climb peaks at flight.launch_ft above where it started. A vertical
    // speed controller aims at the ballistic speed that just reaches that height (v = sqrt(2 g (H - h))), so the
    // push stops early and the aircraft coasts to the top instead of overshooting; then it falls.
    if (Tune("flight.launch", 1) >= 0.5f) {
        const double vy = XPLMGetDataf(R.vy);
        const double H = Tune("flight.launch_ft", 1000) * 0.3048;
        if (sLaunchT0 < 0) {
            for (size_t i = 0; i < vs.size(); ++i) {
                const Vortex& v = vs[i];
                if (efs[i] < Tune("flight.launch_ef", 4) || v.k < 0.5) continue;
                const double r = std::hypot(cg.x - v.e, -cg.z - v.n);
                if (r > v.coreR * Tune("flight.launch_r", 1.0f)) continue;
                if (agl > Tune("flight.launch_start_ft", 100) * 0.3048) continue;
                sLaunchT0 = sNow;
                sLaunchBase = cg.y - agl;
                sLaunchId = ids[i];
                char b[160];
                std::snprintf(b, sizeof b, "Flight: LAUNCH by EF%d tornado (%.0f m from centre, %.0f ft AGL) -> aiming for %.0f ft",
                              efs[i], r, agl / 0.3048, H / 0.3048);
                Log(b);
                break;
            }
        }
        if (sLaunchT0 >= 0) {
            const double h = cg.y - sLaunchBase;
            const double vWant = std::sqrt(2.0 * kG * std::max(0.0, H - h));
            const bool done = (h > 0.5 * H && vy <= 0) || sNow - sLaunchT0 > Tune("flight.launch_max_s", 20);
            if (done) {
                char b[120];
                std::snprintf(b, sizeof b, "Flight: launch over (top %.0f ft above the start, %.1f s)", h / 0.3048, sNow - sLaunchT0);
                Log(b);
                sLaunchT0 = -1;
            } else if (vy < vWant) {
                // gravity plus closing the speed gap within ~0.5 s, never more than flight.launch_g
                const double up = std::min(kG + (vWant - vy) / 0.5, double(Tune("flight.launch_g", 4)) * kG);
                const V3 ub = toBody(Pt{0, up, 0});
                f.fx += ub.x * mass;
                f.fy += ub.y * mass;
                f.fz += ub.z * mass;
            }
        }
    }

    // limits: total force and moments (a runaway force would only break the flight model)
    const double fm = std::sqrt(f.fx * f.fx + f.fy * f.fy + f.fz * f.fz), fMax = Tune("flight.max_g", 15) * kG * mass;
    if (fm > fMax) {
        const double s = fMax / fm;
        f.fx *= s;
        f.fy *= s;
        f.fz *= s;
    }
    const double mMax = Tune("flight.max_mom", 3) * kG * mass * a.span;
    f.L = std::clamp(f.L, -mMax, mMax);
    f.M = std::clamp(f.M, -mMax, mMax);
    f.N = std::clamp(f.N, -mMax, mMax);
    // added to what X-Plane and other plugins put there this frame
    XPLMSetDataf(R.fside, XPLMGetDataf(R.fside) + float(f.fx));
    XPLMSetDataf(R.fnrml, XPLMGetDataf(R.fnrml) + float(f.fy));
    XPLMSetDataf(R.faxil, XPLMGetDataf(R.faxil) + float(f.fz));
    XPLMSetDataf(R.L, XPLMGetDataf(R.L) + float(f.L));
    XPLMSetDataf(R.M, XPLMGetDataf(R.M) + float(f.M));
    XPLMSetDataf(R.N, XPLMGetDataf(R.N) + float(f.N));

    sWindMs = std::hypot(wOgl.x, wOgl.z);
    sUpMs = wOgl.y;
    sG = std::min(fm, fMax) / mass / kG;
    sPeakG = std::max(sPeakG, sG);
    // a line in the log when we fly (or sit) in a tornado's winds, at most every 10 s
    const int nearId = sWindMs > 15 ? (ids.front() > 0 ? ids.front() : -1) : 0;  // -1: the preview tornado
    if (nearId && (nearId != sNearId || sNow - sLogT > 10)) {
        char b[160];
        std::snprintf(b, sizeof b, "Flight: in %s's winds: %.0f kt, %+.0f kt vertical, pushing %.1f g (peak %.1f g), %.0f m above ground",
                      nearId > 0 ? ("S" + std::to_string(nearId)).c_str() : "the preview tornado", sWindMs / 0.514444, sUpMs / 0.514444, sG, sPeakG, agl);
        Log(b);
        sLogT = sNow;
    }
    if (!nearId && sNearId) {
        char b[80];
        std::snprintf(b, sizeof b, "Flight: out of the tornado's winds (peak push %.1f g)", sPeakG);
        Log(b);
        sPeakG = 0;
    }
    sNearId = nearId;
}

void FlightReset() {
    if (sLaunchT0 >= 0) Log("Flight: new aircraft - launch cancelled");
    sLaunchT0 = -1;
    sLaunchId = 0;
    sNearId = 0;
    sPeakG = 0;
}

void FlightSetOn(bool on) {
    sOn = on;
    Log(on ? "Flight: tornado winds on" : "Flight: tornado winds off");
}
bool FlightOn() { return sOn; }
std::string FlightDescribe() {
    if (!sOn || Tune("flight.enabled", 1) < 0.5f) return "Tornado winds off";
    if (sWindMs < 1 && std::fabs(sUpMs) < 1) return "No tornado wind here";
    char b[120];
    std::snprintf(b, sizeof b, "Tornado wind here %.0f kt, %+.0f kt vertical, push %.1f g", sWindMs / 0.514444,
                  sUpMs / 0.514444, sG);
    return b;
}

}  // namespace tx

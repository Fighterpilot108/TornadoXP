// TornadoXP - the tornado wind field and its force on an aircraft (pure; see flight.h).
#include "flight.h"

#include <algorithm>
#include <cmath>

namespace tx {

namespace {
constexpr double kMphToMs = 0.44704;
// whole-aircraft aero, kept simple: only differences between two airflows are ever used
constexpr double kCL0 = 0.35;   // lift coefficient at zero angle of attack
constexpr double kA = 4.5;      // lift slope per radian
constexpr double kClMax = 1.4;  // +- (stall: no more lift beyond it)
constexpr double kCdFlat = 1.1; // flat plate: wing hit from above/below, fuselage side hit sideways
constexpr double kCdFront = 0.3;
constexpr double kCySlope = 2.0;  // side force slope of a fin / fuselage per radian, saturating at kCyMax
constexpr double kCyMax = 0.9;
// a crosswind over the wings: the upwind wing gets lift, the downwind one loses some (dihedral, sweep) - rolls an
// aircraft over on the ground; and a little net lift from air spilling over the fuselage and wing
constexpr double kDihedral = 0.25;
constexpr double kCrossLift = 0.12;

double Smooth(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

// lift-type force of a surface of area s (body y), from airflow q
double LiftForce(double rho, double s, const V3& q) {
    const double qz = std::max(q.z, 0.0);
    const double alpha = std::atan2(q.y, std::max(qz, 0.5));
    const double cl = kCL0 + std::clamp(kA * alpha, -kClMax, kClMax);
    return 0.5 * rho * s * (cl * qz * qz + kCdFlat * std::fabs(q.y) * q.y);
}
// side force of a vertical surface of area s (body x)
double SideForce(double rho, double s, const V3& q) {
    const double qz = std::max(q.z, 0.0);
    const double beta = std::atan2(q.x, std::max(qz, 0.5));
    const double cy = std::clamp(kCySlope * beta, -kCyMax, kCyMax);
    return 0.5 * rho * s * (cy * qz * qz + kCdFlat * std::fabs(q.x) * q.x);
}
// drag along the body (z)
double DragForce(double rho, double s, const V3& q) {
    const double m = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    return 0.5 * rho * s * kCdFront * m * q.z;
}
V3 Add(const V3& a, const V3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
}  // namespace

double VortexVmax(double ef) {
    // the middle of each EF band; "EF6" (260 mph) only as the top of the scale when flight.ef_shift lifts an EF5
    static const double mph[7] = {75, 98, 123, 150, 183, 220, 260};
    const double e = std::clamp(ef, 0.0, 6.0);
    const int i = std::min(5, int(e));
    return (mph[i] + (mph[i + 1] - mph[i]) * (e - i)) * kMphToMs;
}

double VortexReach(double coreR, double sizeMul) {
    return std::clamp(10.0 * coreR, 300.0 * sizeMul, 3000.0 * sizeMul);
}

namespace {
// with height: full to 300 m, 40% at cloud base, none 300 m above it
double HeightFactor(const Vortex& v, double hAgl) {
    const double base = std::max(400.0, v.cloudBase), h = std::max(0.0, hAgl);
    if (h <= 300) return 1;
    if (h <= base) return 1.0 - 0.6 * (h - 300) / (base - 300);
    return 0.4 * (1.0 - Smooth((h - base) / 300.0));
}
}  // namespace

V3 VortexPull(const Vortex& v, double e, double n, double hAgl) {
    V3 a;
    if (v.k <= 0 || v.pull <= 0) return a;
    const double dx = e - v.e, dy = n - v.n, r = std::hypot(dx, dy);
    if (r >= v.reach || r < 0.01 || hAgl < -50) return a;
    const double rc = std::max(1.0, v.coreR);
    const double fade = 1.0 - Smooth((r - 0.7 * v.reach) / (0.3 * v.reach));
    const double hf = HeightFactor(v, hAgl);
    if (hf <= 0) return a;
    // strongest at the core edge, falling to zero at the centre (no flip-flopping across it) and like the wind outside
    const double prof = r < rc ? r / rc : std::pow(rc / r, 0.6);
    const double m = v.pull * prof * hf * fade * v.k;
    a.x = -dx / r * m;
    a.y = -dy / r * m;
    return a;
}

V3 VortexWind(const Vortex& v, double e, double n, double hAgl) {
    V3 w;
    if (v.k <= 0 || v.vmax <= 0) return w;
    const double dx = e - v.e, dy = n - v.n, r = std::hypot(dx, dy);
    if (r >= v.reach || hAgl < -50) return w;
    const double rc = std::max(1.0, v.coreR);
    const double fade = 1.0 - Smooth((r - 0.7 * v.reach) / (0.3 * v.reach));
    const double h = std::max(0.0, hAgl);
    const double hf = HeightFactor(v, hAgl);
    if (hf <= 0) return w;
    const double vt = r < rc ? v.vmax * r / rc : v.vmax * std::pow(rc / r, 0.6);
    const double ux = r > 0.01 ? dx / r : 0, uy = r > 0.01 ? dy / r : 0;  // outward
    // tangential (counter-clockwise), inflow near the ground, the storm's motion
    const double inflow = 0.4 * vt * (h < 150 ? 1.0 : h < 300 ? (300 - h) / 150 : 0.0);
    w.x = (-uy * vt - ux * inflow + v.moveE) * hf * fade;
    w.y = (ux * vt - uy * inflow + v.moveN) * hf * fade;
    // updraft: strongest at the core edge (the corner flow that lofts debris and vehicles), weaker in the centre,
    // dying out ~2 core radii out; half of it already at the ground, all of it from 100 m up
    const double ring = r < rc ? 0.6 + 0.4 * (r / rc) : std::exp(-((r - rc) / (0.7 * rc)) * ((r - rc) / (0.7 * rc)));
    w.z = v.updraft * v.vmax * ring * (0.5 + 0.5 * std::clamp(h / 100.0, 0.0, 1.0)) * hf;
    w.x *= v.k;
    w.y *= v.k;
    w.z *= v.k;
    return w;
}

Airframe EstimateAirframe(double massKg, double spanOverride) {
    Airframe a;
    a.mass = std::max(200.0, massKg);
    // wing loading (kg/m2): C172 69 rising to the ~650 of airliners (A320 640, A330 ~600), never more
    const double wl = std::min(650.0, 69.0 * std::pow(a.mass / 1100.0, 0.523));
    a.S = a.mass / wl;
    a.span = spanOverride > 0 ? spanOverride : std::sqrt(8.0 * a.S);
    // side area against the wing: ~0.6 for a light single, ~1.2 for an airliner (long fuselage, tall fin)
    const double big = std::clamp(std::log(a.mass / 1100.0) / std::log(60000.0 / 1100.0), 0.0, 1.0);
    a.sideA = (0.6 + 0.6 * big) * a.S;
    a.frontA = 0.15 * a.S;
    a.finA = 0.12 * a.S;
    a.tailA = 0.2 * a.S;
    a.tailArm = 0.45 * a.span;
    return a;
}

Forces WindForces(const Airframe& a, const V3& qXp, const V3& wCg, const V3& wLeft, const V3& wRight, const V3& wTail,
                  double rho) {
    Forces f;
    const V3 qC = Add(qXp, wCg), qL = Add(qXp, wLeft), qR = Add(qXp, wRight), qT = Add(qXp, wTail);
    // whole airframe at the centre of gravity
    f.fy = LiftForce(rho, a.S, qC) - LiftForce(rho, a.S, qXp);
    f.fx = SideForce(rho, a.sideA, qC) - SideForce(rho, a.sideA, qXp);
    f.fz = DragForce(rho, a.frontA, qC) - DragForce(rho, a.frontA, qXp);
    // roll: the two half wings (their lift acts ~0.21 span out); more lift on the left rolls right
    const double arm = 0.21 * a.span;
    f.L = (LiftForce(rho, a.S / 2, qL) - LiftForce(rho, a.S / 2, qR)) * arm;
    // crosswind (q.x > 0: air moving to the right, so the left wing is upwind): roll right, plus some lift
    auto cross = [](const V3& q) { return std::fabs(q.x) * q.x; };
    f.L += 0.5 * rho * (a.S / 2) * kDihedral * 2.0 * (cross(qC) - cross(qXp)) * arm;
    f.fy += 0.5 * rho * a.S * kCrossLift * (qC.x * qC.x - qXp.x * qXp.x);
    // yaw: the fin behind the CG pushed right swings the nose left; pitch: the tailplane pushed up, nose down
    f.N = -(SideForce(rho, a.finA, qT) - SideForce(rho, a.finA, qXp)) * a.tailArm;
    f.M = -(LiftForce(rho, a.tailA, qT) - LiftForce(rho, a.tailA, qXp)) * a.tailArm;
    return f;
}

}  // namespace tx

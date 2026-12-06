// TornadoXP - flight effects: the tornado's winds acting on the aircraft (docs: see flight.cpp).
// The model here is pure (no X-Plane calls): the plugin (flight.cpp) and the offline test (tools/headless/flytest.cpp)
// both use it.
#pragma once

namespace tx {

struct V3 {
    double x = 0, y = 0, z = 0;
};

// One tornado's wind field. Horizontal positions in metres east (e) / north (n) in any flat local frame.
struct Vortex {
    double e = 0, n = 0;          // centre (the tornado's base)
    double vmax = 0;              // peak tangential wind, m/s (at the core edge, near the ground)
    double coreR = 30;            // core radius, m (the funnel's base radius, at least flight.core_min_m)
    double reach = 300;           // no wind beyond this, m (10 core radii, 300..3000 m)
    double moveE = 0, moveN = 0;  // the storm's motion, m/s (the vortex's air moves with it)
    double cloudBase = 950;       // m above ground: winds taper toward it and stop a little above
    double k = 1;                 // 0..1: touchdown / rope-out ramp, times flight.strength
    double updraft = 0.8;         // peak updraft (at the core edge) as a fraction of vmax
    double pull = 0;              // peak pull toward the centre, m/s2 (at the core edge; flight.pull_g x g)
};

double VortexVmax(double ef);  // m/s: the middle of the EF band (EF0 75 mph .. EF5 220 mph, 6 = 260 mph), interpolated
double VortexReach(double coreR, double sizeMul = 1);  // 10 core radii, within (300..3000 m) x sizeMul
// Ground-relative wind the tornado adds at a point: x east, y north, z up (m/s). Counter-clockwise (northern
// hemisphere); solid-body inside the core, ~r^-0.6 outside, faded out at reach; inflow near the ground, an
// updraft peaking at the core edge (half of it at the ground); full strength up to 300 m above ground, 40% at cloud
// base, none 300 m above it.
V3 VortexWind(const Vortex& v, double e, double n, double hAgl);
// Horizontal pull toward the tornado's centre at a point, as an acceleration (x east, y north, m/s2): v.pull at the
// core edge, falling linearly to zero at the centre and ~r^-0.6 outside; same height taper and reach fade as the wind.
V3 VortexPull(const Vortex& v, double e, double n, double hAgl);

// The aircraft as the wind sees it, estimated from its mass (wing loading 69 kg/m2 at 1.1 t rising to at most
// 650; side area 0.6 .. 1.2 x wing area from light singles to airliners).
struct Airframe {
    double mass = 1100, S = 16, span = 11, sideA = 13, frontA = 2.4, finA = 1.9, tailA = 3.2, tailArm = 5;
};
Airframe EstimateAirframe(double massKg, double spanOverride = 0);

// The extra force and moments the tornado's wind makes, in X-Plane's aircraft axes: x right, y up, z back
// (sim/flightmodel/forces/*_plug_acf signs: fside +right, fnrml +up, faxil +back, L +roll right, M +pitch up,
// N +yaw right). Velocities are the air's motion relative to the aircraft in the same axes (z > 0: air flowing
// backward, i.e. normal flight). qXp: what X-Plane's own flight model uses (its wind only); wCg / wLeft / wRight /
// wTail: the tornado's wind at the centre of gravity, the two wingtips and the tail. The result is the true
// airflow's force minus X-Plane's, so an aircraft carried along by the tornado is not pushed back by X-Plane.
struct Forces {
    double fx = 0, fy = 0, fz = 0, L = 0, M = 0, N = 0;
};
Forces WindForces(const Airframe& a, const V3& qXp, const V3& wCg, const V3& wLeft, const V3& wRight, const V3& wTail,
                  double rho = 1.15);

}  // namespace tx

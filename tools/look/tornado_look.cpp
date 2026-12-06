// TornadoXP look-dev: offline volumetric tornado renderer (runs outside X-Plane).
// Renders a cone tornado (same radius profile / centreline as src/tornado.cpp) as a true
// participating medium: condensation funnel + debris cloud + storm base with wall-cloud lowering.
// Single scattering with self-shadowing, multiple-scattering octaves, HG phase, ambient occlusion.
// Output: raw RGB8 files (<name>.raw, with a tiny header) that pack_png.py turns into PNG / APNG.
//
// Build: cl /O2 /fp:fast /openmp /EHsc /std:c++17 tornado_look.cpp
// Usage: tornado_look <outdir> [still|anim|all]
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static constexpr float PI = 3.14159265f;

struct V3 { float x, y, z; };
static inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static inline V3 mul(V3 a, V3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
static inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 norm(V3 a) { float l = std::sqrt(dot(a, a)); return a * (1.0f / l); }
static inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline float smooth(float e0, float e1, float x) {
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// ------------------------------------------------------------------ Perlin noise
static int P[512];
static void InitPerm(unsigned seed) {
    int p[256];
    for (int i = 0; i < 256; ++i) p[i] = i;
    for (int i = 255; i > 0; --i) {
        seed = seed * 1664525u + 1013904223u;
        int j = int((seed >> 8) % unsigned(i + 1));
        std::swap(p[i], p[j]);
    }
    for (int i = 0; i < 512; ++i) P[i] = p[i & 255];
}
static inline float fade(float t) { return t * t * t * (t * (t * 6 - 15) + 10); }
static inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
static inline float grad(int h, float x, float y, float z) {
    int hh = h & 15;
    float u = hh < 8 ? x : y, v = hh < 4 ? y : (hh == 12 || hh == 14 ? x : z);
    return ((hh & 1) ? -u : u) + ((hh & 2) ? -v : v);
}
static float pnoise(float x, float y, float z) {
    float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    int X = int(fx) & 255, Y = int(fy) & 255, Z = int(fz) & 255;
    x -= fx; y -= fy; z -= fz;
    float u = fade(x), v = fade(y), w = fade(z);
    int A = P[X] + Y, AA = P[A] + Z, AB = P[A + 1] + Z, B = P[X + 1] + Y, BA = P[B] + Z, BB = P[B + 1] + Z;
    return lerp(lerp(lerp(grad(P[AA], x, y, z), grad(P[BA], x - 1, y, z), u),
                     lerp(grad(P[AB], x, y - 1, z), grad(P[BB], x - 1, y - 1, z), u), v),
                lerp(lerp(grad(P[AA + 1], x, y, z - 1), grad(P[BA + 1], x - 1, y, z - 1), u),
                     lerp(grad(P[AB + 1], x, y - 1, z - 1), grad(P[BB + 1], x - 1, y - 1, z - 1), u), v),
                w);
}
static float fbm(float x, float y, float z, int oct) {
    float s = 0, a = 0.5f;
    for (int i = 0; i < oct; ++i) {
        s += a * pnoise(x, y, z);
        x = x * 2.03f + 17.1f; y = y * 2.03f + 3.7f; z = z * 2.03f + 9.2f;
        a *= 0.5f;
    }
    return s;
}

// ------------------------------------------------------------------ scene (cone, EF3)
static const float H = 950;                        // cloud base
// Shape (defaults = cone at EF3, as in src/tornado.cpp); SetShape() switches for bakes.
static float RB = 40 * 1.12f, RT = 210 * 1.12f, PP = 1.45f, FLARE = 240 * 1.12f, BULGE = 0.06f, SEED = 2.0f;
static float LEANX = -169, LEANZ = -62, SWAY = 45, ROPE = 6;
static int KSYM = 1;  // noise repeats KSYM times around the funnel; a seamless loop then needs only 1/KSYM turn
static bool WITH_DEBRIS = true;                     // the X-Plane bake leaves dust to particles
static float TOP_FADE0 = 0.80f, TOP_FADE1 = 0.97f;  // funnel fades out between these heights (fraction of H)
static float SHEATH_MUL = 1.0f;  // wispy outer sheath; the wedge bake cuts it (it poked out as slivers in X-Plane)
static bool WALL_ON = false;                       // wall cloud is the baked mesh (wall mode), not a base lowering
static bool VWALL = false;                          // wall cloud is a true volume (vwall mode)
static float CLOUD_Y0 = 950 - 280;                  // lowest height where cloud is sampled
static float VWallDensity(V3 p, float* depth = nullptr);  // (defined with the wall-cloud shape below)
static const float TWIST = 2.2f;                   // helical striation turn over the height
static const V3 STORM_C = {5000, 0, 2500};         // storm base disk (tornado sits on its SW flank)
static const float STORM_R = 7000;
static V3 SUN = norm(V3{-0.90f, 0.16f, -0.40f});  // low sun from the WSW, getting under the base
static const V3 SUN_COL = V3{1.0f, 0.86f, 0.68f} * 9.0f;
static const V3 SKY_AMB = V3{0.42f, 0.50f, 0.62f} * 1.0f;

static float ProfileR(float y) {
    float s = smooth(0.78f, 1.0f, y);
    float r = RB + (RT - RB) * std::pow(std::max(y, 0.0f), PP) + FLARE * s * s;
    r *= 1.0f + BULGE * std::sin(y * 11.0f + SEED * 3.1f) + BULGE * 0.6f * std::sin(y * 23.0f + SEED);
    return std::max(r, 1.0f);
}
static void Center(float y, float& cx, float& cz) {
    float s = std::sin(PI * y);
    cx = LEANX * y + SWAY * s * std::sin(SEED + y * 2.3f) + ROPE * s * std::sin(y * 9.0f + SEED);
    cz = LEANZ * y + SWAY * s * std::cos(SEED * 1.7f + y * 1.9f) + ROPE * s * std::cos(y * 7.0f + SEED * 2.0f);
}
static float BaseHeight(float x, float z) {
    float tx, tz;
    Center(1.0f, tx, tz);
    float dx = x - tx, dz = z - tz;
    float r2 = dx * dx + dz * dz;
    float lower = (WALL_ON || VWALL) ? 0.0f : 220.0f * std::exp(-r2 / (1000.0f * 1000.0f)) + 120.0f * std::exp(-r2 / (420.0f * 420.0f));  // wall cloud
    return H + 80.0f * fbm(x / 420.0f, 0.5f, z / 420.0f, 4) - lower;
}
static bool UnderStorm(float x, float z) {
    float dx = x - STORM_C.x, dz = z - STORM_C.z;
    return dx * dx + dz * dz < STORM_R * STORM_R;
}

struct Samp {
    float sig = 0;      // extinction (1/m)
    V3 alb{0, 0, 0};    // single-scattering albedo colour
    float occl = 0;     // optical depth to the outside, for ambient occlusion
    bool cloud = false;
};

// phi = rotation phase (radians); features are fixed in the rotating frame, so the loop is seamless.
static Samp Sample(V3 p, float phi, bool withCloud) {
    float sigF = 0, sigD = 0, sigC = 0, dirt = 0, occF = 0, occD = 0;
    // --- condensation funnel
    float y01 = p.y / H;
    if (y01 > -0.01f && y01 < TOP_FADE1 + 0.01f) {
        float yc = clampf(y01, 0.0f, 1.0f);
        float cx, cz;
        Center(yc, cx, cz);
        float dx = p.x - cx, dz = p.z - cz, d = std::sqrt(dx * dx + dz * dz);
        float R = ProfileR(yc);
        if (d < R * 1.5f + 25) {
            float th = KSYM * (std::atan2(dz, dx) - phi) + yc * TWIST;
            float cs = std::cos(th), sn = std::sin(th);
            float big = fbm(cs * 1.3f, p.y / 150.0f, sn * 1.3f, 3);
            float str = fbm(cs * 2.6f + 5.0f, p.y / 16.0f, sn * 2.6f, 3);       // fine helical striations
            float Rn = R * (1.0f + 0.11f * big + 0.035f * str);
            float e = 0.06f * R + 2.0f;
            float core = smooth(Rn + e, Rn - e, d);
            float wisp = fbm(cs * 3.0f, p.y / 45.0f + d / R * 0.8f, sn * 3.0f, 4);
            float sheathAmt = (0.25f + 0.9f * smooth(0.18f, 0.0f, yc) + 0.7f * smooth(0.8f, 1.0f, yc)) * SHEATH_MUL;
            float sheath = smooth(Rn * 1.45f + 12, Rn, d) * clampf((wisp + 0.08f) * 2.4f, 0, 1) * sheathAmt;
            float dens = core + 0.30f * sheath;
            dens *= smooth(-0.02f, 0.07f, yc) * smooth(TOP_FADE1, TOP_FADE0, y01);
            sigF = 0.05f * dens;
            occF = 0.05f * std::max(0.0f, Rn - d) * 0.7f;
            dirt = smooth(0.35f, 0.0f, yc);
        }
    }
    // --- debris cloud (spiralling dust skirt at the base)
    if (WITH_DEBRIS && p.y < 450) {
        float d = std::sqrt(p.x * p.x + p.z * p.z);
        const float hd = 170, Rd0 = RB * 1.4f + 120;
        float Rd = Rd0 * (1.0f + 0.5f * p.y / hd);
        if (d < Rd * 1.4f) {
            float th = KSYM * (std::atan2(p.z, p.x) - phi) + std::log(d + 6.0f) * 1.5f;  // spiral arms
            float cs = std::cos(th), sn = std::sin(th);
            float n = fbm(cs * 2.0f + d / 70.0f, p.y / 32.0f, sn * 2.0f + d / 90.0f, 5);
            float shape = smooth(Rd * 1.35f, Rd * 0.25f, d) * std::exp(-p.y / hd) * smooth(440.0f, 260.0f, p.y);
            float dens = shape * clampf(0.22f + 1.7f * n, 0.0f, 1.6f);
            sigD = 0.016f * dens;
            occD = 0.011f * std::max(0.0f, Rd - d) * 0.5f * std::exp(-p.y / hd);
        }
    }
    // --- storm base with wall-cloud lowering
    bool inCloud = false;
    if (withCloud && p.y > H - 260 && p.y < 3200) {
        float dx = p.x - STORM_C.x, dz = p.z - STORM_C.z;
        float rs = std::sqrt(dx * dx + dz * dz);
        float edgeN = 900.0f * fbm(p.x / 2500.0f, 1.3f, p.z / 2500.0f, 2);
        if (rs + edgeN < STORM_R + 200) {
            float hb = BaseHeight(p.x, p.z);
            if (p.y > hb - 40) {
                float edge = smooth(STORM_R, STORM_R - 1200.0f, rs + edgeN);
                float n = fbm(p.x / 260.0f, p.y / 200.0f, p.z / 260.0f, 5);
                sigC = 0.02f * smooth(hb - 40, hb + 90, p.y) * edge * clampf(0.7f + 1.4f * n, 0.05f, 1.8f);
                inCloud = sigC > 0;
            }
        }
    }
    if (withCloud && VWALL) {
        float w = VWallDensity(p);
        if (w > 0) { sigC += w; inCloud = true; }
    }
    Samp s;
    s.sig = sigF + sigD + sigC;
    if (s.sig <= 0) return s;
    V3 cloudA{0.90f, 0.91f, 0.94f}, dirtyA{0.58f, 0.50f, 0.42f}, debA{0.44f, 0.36f, 0.27f};
    V3 fA = cloudA * (1 - dirt) + dirtyA * dirt;
    s.alb = (fA * sigF + debA * sigD + V3{0.88f, 0.89f, 0.92f} * sigC) * (1.0f / s.sig);
    s.occl = occF + occD;
    s.cloud = inCloud;
    return s;
}

// Optical depth toward the sun: short marched part through the tornado + analytic storm-base shadow.
static float SunTau(V3 p, float phi) {
    // marched all the way out, through the funnel, the wall-cloud lowering and the storm base
    float tau = 0, t = 2.0f, dt = 4.0f;
    for (int i = 0; i < 17 && tau < 9; ++i) {
        V3 q = p + SUN * (t + dt * 0.5f);
        if (q.y > 3200) break;
        tau += Sample(q, phi, true).sig * dt;
        t += dt;
        dt *= 1.45f;
    }
    return tau;
}

static inline float HG(float c, float g) {
    float g2 = g * g;
    return (1 - g2) / (4 * PI * std::pow(1 + g2 - 2 * g * c, 1.5f));
}

static V3 Sky(V3 d) {
    float t = clampf(d.y, 0.0f, 1.0f);
    V3 hor{1.00f, 0.88f, 0.72f}, zen{0.32f, 0.42f, 0.58f};
    float k = std::pow(t, 0.45f);
    V3 c = hor * (0.95f * (1 - k)) + zen * (0.85f * k);
    float sd = std::max(0.0f, dot(d, SUN));
    return c + SUN_COL * (0.03f * std::pow(sd, 8.0f));
}

static unsigned Hash(unsigned x) {
    x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16;
    return x;
}

static bool RayY(V3 o, V3 d, float y0, float y1, float& t0, float& t1) {
    if (std::fabs(d.y) < 1e-6f) {
        if (o.y < y0 || o.y > y1) return false;
        t0 = 0; t1 = 1e9f; return true;
    }
    float a = (y0 - o.y) / d.y, b = (y1 - o.y) / d.y;
    t0 = std::max(0.0f, std::min(a, b));
    t1 = std::max(a, b);
    return t1 > t0;
}
static bool RayCyl(V3 o, V3 d, float cx, float cz, float r, float& t0, float& t1) {
    float ox = o.x - cx, oz = o.z - cz;
    float A = d.x * d.x + d.z * d.z, B = 2 * (ox * d.x + oz * d.z), C = ox * ox + oz * oz - r * r;
    if (A < 1e-8f) { if (C > 0) return false; t0 = 0; t1 = 1e9f; return true; }
    float disc = B * B - 4 * A * C;
    if (disc < 0) return false;
    float s = std::sqrt(disc);
    t0 = std::max(0.0f, (-B - s) / (2 * A));
    t1 = (-B + s) / (2 * A);
    return t1 > t0;
}

static inline uint8_t ToSrgb(float v);
static void Dilate(std::vector<float>& rgb, const std::vector<float>& a, int w, int h, int passes);
static void WriteRgba(const std::string& file, int w, int h, const std::vector<uint8_t>& px);

// ------------------------------------------------------------------ wall cloud (3D mesh + baked texture)
// A lumpy, slowly rotating lowering under the storm base, built as a real mesh for X-Plane (it is too wide
// for a camera-facing card). Its top reaches well into the X-Plane cloud deck, so the deck buries it.
// The look is baked from a thin volumetric shell around the mesh surface: colour x AO, alpha (ragged scud
// skirt) and a tangent-space normal map, so X-Plane lights it live like the funnel core.
// Local frame = X-Plane OBJ frame: +x east, +y up, +z SOUTH (scene z is north).
static V3 WALL_C = {233, 0, 139};      // centre (ground point) in scene coordinates
static const float WR = 1150;          // nominal radius (the body; the rim is pulled in from this)
static const float W_TOP = H + 700;    // mesh top, inside the cloud deck
static const float W_BOT0 = H - 470;   // underside height at the centre
static const float W_RIM = H - 360;    // underside height at the rim
static const float W_FRINGE = 30;      // the main mesh ends just under the rim; scud is the moving skirts
static const float W_YF = W_RIM - W_FRINGE;
static const float W_UR = WR * 1.2f;   // half size of the underside texture square
static float WALL_ROT = 0;             // rotation (radians), the X-Plane ANIM_rotate angle

static inline V3 RotY(V3 v, float a) {  // counter-clockwise seen from above, in the X-Plane frame
    float c = std::cos(a), s = std::sin(a);
    return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}
static inline V3 ToLocal(V3 p) { return RotY(V3{p.x - WALL_C.x, p.y, -(p.z - WALL_C.z)}, -WALL_ROT); }
static inline V3 DirToLocal(V3 d) { return RotY(V3{d.x, d.y, -d.z}, -WALL_ROT); }
static inline V3 DirToWorld(V3 d) { V3 r = RotY(d, WALL_ROT); return {r.x, r.y, -r.z}; }

// k-fold symmetry for the flipbook bake: noise repeats W_K times around, so a seamless spin loop needs
// only 1/W_K of a turn (more frames per degree). W_K = 1 leaves everything as it was.
static int W_K = 1;
static inline void KXZ(float x, float z, float& wx, float& wz) {
    if (W_K == 1) { wx = x; wz = z; return; }
    // circle of radius r/k traversed k times (true scale around), plus a linear term in r so the noise
    // also varies at true scale outward; no squeeze toward the centre
    const float r = std::sqrt(x * x + z * z), th = std::atan2(z, x);
    wx = r / W_K * std::cos(W_K * th) + 0.7f * r;
    wz = r / W_K * std::sin(W_K * th) + 0.7f * r;
}
static float SCUD_ROT = 0;  // extra turn of the scud relative to the wall cloud

static float Billow(float x, float y, float z, int oct) {
    float s = 0, a = 0.5f;
    for (int i = 0; i < oct; ++i) {
        s += a * (0.75f - 2.0f * std::fabs(pnoise(x, y, z)));
        x = x * 2.03f + 17.1f; y = y * 2.03f + 3.7f; z = z * 2.03f + 9.2f;
        a *= 0.5f;
    }
    return s;
}

// Mesh radius at angle th (atan2(z, x), local frame) and height y.
static float WallR(float th, float y) {
    float t = clampf((y - W_RIM) / (W_TOP - W_RIM), 0.0f, 1.0f);
    const float k = float(W_K);
    float c = std::cos(k * th) / k, s = std::sin(k * th) / k;  // (W_K = 1: the plain circle)
    float fl = smooth(0.45f, 1.0f, t);
    float rd = std::sqrt(smooth(W_RIM - 20.0f, W_RIM + 170.0f, y));               // rounded bottom edge
    float r = WR * (0.84f + 0.16f * rd) * (1.0f + 0.16f * fl * fl);                 // flares out into the base
    r *= 1.0f + 0.13f * fbm(c * 1.3f + 3.0f, y / 750.0f, s * 1.3f, 3);            // tall lobes
    float band = std::sin(2 * PI * y / 105.0f + (W_K == 1 ? 1.3f * th : k * th) +
                          3.0f * fbm(c * 2.0f, y / 300.0f, s * 2.0f + 7.0f, 2));
    float bandAmt = std::max(0.0f, fbm(c * 1.1f + 9.0f, y / 400.0f, s * 1.1f, 2));   // striations come and go
    r *= 1.0f + 0.012f * band * bandAmt * (1.0f - 0.6f * fl);                      // faint spiralling striations
    if (y < W_RIM) r *= 1.0f - 0.06f * smooth(W_RIM, W_YF, y);                     // skirt tucks in
    return r;
}
static inline float CapR(float th) { return WallR(th, W_RIM) * 0.985f; }
static float Ybot(float x, float z) {
    float rc = CapR(std::atan2(z, x));
    float k = clampf((x * x + z * z) / (rc * rc), 0.0f, 1.0f);
    float wx, wz;
    KXZ(x, z, wx, wz);
    float y = W_BOT0 + (W_RIM - W_BOT0) * k * k + 45.0f * fbm(wx / 520.0f, 2.0f, wz / 520.0f, 3) * (1 - k * k);
    if (VWALL) y += 70.0f * fbm(wx / 260.0f + 4.0f, 1.0f, wz / 260.0f, 3);  // lumpy, not a flat plate
    return y;
}
static inline float FSide(V3 q) { return std::sqrt(q.x * q.x + q.z * q.z) - WallR(std::atan2(q.z, q.x), q.y); }
static inline float FUnder(V3 q) { return Ybot(q.x, q.z) - q.y; }  // > 0 below the underside
static V3 GradF(V3 q, bool side) {
    const float h = 1.0f;
    auto F = [&](V3 p) { return side ? FSide(p) : FUnder(p); };
    return norm(V3{F({q.x + h, q.y, q.z}) - F({q.x - h, q.y, q.z}), F({q.x, q.y + h, q.z}) - F({q.x, q.y - h, q.z}),
                   F({q.x, q.y, q.z + h}) - F({q.x, q.y, q.z - h})});
}
// Tangent frame matching the OBJ UVs: T = dP/du, B = dP/dv = cross(N, T).
static void WallFrame(V3 q, bool side, V3& N, V3& T, V3& B) {
    N = GradF(q, side);
    if (side) { float th = std::atan2(q.z, q.x); T = {std::sin(th), 0, -std::cos(th)}; }  // u grows as th falls
    else T = {1, 0, 0};
    T = norm(T - N * dot(T, N));
    B = cross(N, T);
}

struct WallTex { int w = 0, h = 0; std::vector<float> rgb, a, n; };
static WallTex gWSide, gWUnder;

// Detail density around the mesh surface, > 0 inside the cloud.
static float SideD(V3 q, float Rn, float lim) {
    float s = std::sqrt(q.x * q.x + q.z * q.z) - Rn;
    float b = 30.0f * Billow(q.x / 150.0f, q.y / 125.0f, q.z / 150.0f, 3) +
              6.0f * Billow(q.x / 40.0f + 5.0f, q.y / 34.0f, q.z / 40.0f, 2);
    (void)lim;
    return -s + b;
}
static float SideLim(float th, float Rn) {  // how far (fraction of the skirt) the scud hangs at this angle
    float c = std::cos(th), s = std::sin(th);
    return 0.35f + 1.2f * fbm(c * Rn / 260.0f, 0.37f, s * Rn / 260.0f, 2);
}
static float SideDFull(V3 q) {
    float th = std::atan2(q.z, q.x), Rn = WallR(th, q.y);
    return SideD(q, Rn, SideLim(th, Rn));
}
static float UnderD(V3 q, float yb) {
    float b = 30.0f * Billow(q.x / 170.0f, q.y / 120.0f, q.z / 170.0f, 3) +
              5.0f * Billow(q.x / 35.0f + 3.0f, q.y / 35.0f, q.z / 35.0f, 2);
    return (q.y - yb) + b;
}

// One texel: march a thin volumetric shell along -N from outside, return colour, alpha, tangent-space normal.
static void BakeTexel(V3 q0, bool side, V3& col, float& alpha, V3& nts) {
    V3 N, T, B;
    WallFrame(q0, side, N, T, B);
    float Rn = 0, lim = 0, yb = 0;
    if (side) { float th = std::atan2(q0.z, q0.x); Rn = WallR(th, q0.y); lim = SideLim(th, Rn); }
    else yb = Ybot(q0.x, q0.z);
    auto D = [&](V3 q) { return side ? SideD(q, Rn, lim) : UnderD(q, yb); };
    auto DFull = [&](V3 q) { return side ? SideDFull(q) : UnderD(q, Ybot(q.x, q.z)); };
    const V3 alb = side ? V3{0.74f, 0.76f, 0.80f} : V3{0.66f, 0.68f, 0.72f};
    float Tr = 1;
    V3 C{0, 0, 0}, nw{0, 0, 0};
    bool haveN = false;
    const float ds = 1.5f;
    for (float s = 55.0f; s > -75.0f && Tr > 0.003f; s -= ds) {
        V3 q = q0 + N * s;
        float d = D(q);
        float sig = 0.09f * smooth(-3.0f, 3.0f, d);
        if (sig <= 0) continue;
        float tr = std::exp(-sig * ds), w = Tr * (1 - tr);
        float occl = 0.02f * std::max(0.0f, 22.0f - s);  // crevices (deep hits) are darker
        C = C + alb * (w * std::exp(-occl));
        if (!haveN && Tr < 0.6f) {
            const float h = 1.5f;
            V3 g{DFull({q.x + h, q.y, q.z}) - DFull({q.x - h, q.y, q.z}), DFull({q.x, q.y + h, q.z}) - DFull({q.x, q.y - h, q.z}),
                 DFull({q.x, q.y, q.z + h}) - DFull({q.x, q.y, q.z - h})};
            if (dot(g, g) > 1e-12f) { nw = norm(g * -1.0f); haveN = true; }
        }
        Tr *= tr;
    }
    alpha = 1 - Tr;
    col = alpha > 1e-4f ? C * (1.0f / alpha) : alb;
    if (!haveN) nw = N;
    nts = norm(V3{dot(nw, T), dot(nw, B), dot(nw, N)} + V3{0, 0, side ? 1.0f : 1.3f});  // a volume is softer
}

static void BakeWallTex(int AW) {
    gWSide.w = AW; gWSide.h = AW / 2;
    gWUnder.w = gWUnder.h = AW / 2;
    for (WallTex* t : {&gWSide, &gWUnder}) {
        size_t n = size_t(t->w) * t->h;
        t->rgb.assign(n * 3, 0); t->a.assign(n, 0); t->n.assign(n * 3, 0);
    }
    for (int pass = 0; pass < 2; ++pass) {
        WallTex& t = pass == 0 ? gWSide : gWUnder;
#pragma omp parallel for schedule(dynamic, 1)
        for (int py = 0; py < t.h; ++py) {
            for (int px = 0; px < t.w; ++px) {
                V3 q;
                if (pass == 0) {
                    float th = -2 * PI * (px + 0.5f) / t.w;
                    float y = W_TOP - (py + 0.5f) / t.h * (W_TOP - W_YF);
                    float R = WallR(th, y);
                    q = {R * std::cos(th), y, R * std::sin(th)};
                } else {
                    float x = -W_UR + (px + 0.5f) / t.w * 2 * W_UR, z = W_UR - (py + 0.5f) / t.h * 2 * W_UR;
                    if (x * x + z * z > W_UR * W_UR) continue;
                    q = {x, Ybot(x, z), z};
                }
                V3 c, n;
                float a;
                BakeTexel(q, pass == 0, c, a, n);
                size_t i = size_t(py) * t.w + px;
                t.a[i] = a;
                t.rgb[i * 3] = c.x; t.rgb[i * 3 + 1] = c.y; t.rgb[i * 3 + 2] = c.z;
                t.n[i * 3] = n.x; t.n[i * 3 + 1] = n.y; t.n[i * 3 + 2] = n.z;
            }
        }
        Dilate(t.rgb, t.a, t.w, t.h, 8);
        Dilate(t.n, t.a, t.w, t.h, 8);
        std::printf("baked wall %s %dx%d\n", pass == 0 ? "side" : "underside", t.w, t.h);
        std::fflush(stdout);
    }
}

static void TexLookup(const WallTex& t, float fx, float fy, bool wrapX, V3& c, float& a, V3& n) {
    fx -= 0.5f; fy -= 0.5f;
    int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
    float tx = fx - x0, ty = fy - y0;
    c = {0, 0, 0}; n = {0, 0, 0}; a = 0;
    for (int k = 0; k < 4; ++k) {
        int x = x0 + (k & 1), y = std::clamp(y0 + (k >> 1), 0, t.h - 1);
        x = wrapX ? ((x % t.w) + t.w) % t.w : std::clamp(x, 0, t.w - 1);
        float w = ((k & 1) ? tx : 1 - tx) * ((k >> 1) ? ty : 1 - ty);
        size_t i = size_t(y) * t.w + x;
        c = c + V3{t.rgb[i * 3], t.rgb[i * 3 + 1], t.rgb[i * 3 + 2]} * w;
        n = n + V3{t.n[i * 3], t.n[i * 3 + 1], t.n[i * 3 + 2]} * w;
        a += t.a[i] * w;
    }
}
static void WallTexAt(V3 q, bool side, V3& c, float& a, V3& n) {
    if (side) {
        float u = -std::atan2(q.z, q.x) / (2 * PI);
        u -= std::floor(u);
        TexLookup(gWSide, u * gWSide.w, (W_TOP - q.y) / (W_TOP - W_YF) * gWSide.h, true, c, a, n);
    } else {
        TexLookup(gWUnder, (q.x + W_UR) / (2 * W_UR) * gWUnder.w, (W_UR - q.z) / (2 * W_UR) * gWUnder.h, false, c, a, n);
    }
}

// The wall cloud as a participating medium: the same shape as the mesh, but with soft billowed edges,
// and ragged scud fragments hanging under it (they turn with it via WALL_ROT, and churn with SCUD_T).
static float SCUD_T = 0;
static float VWallDensity(V3 p, float* depth) {
    if (p.y < W_RIM - 330 || p.y > H + 150) return 0;
    V3 q = ToLocal(p);
    float r = std::sqrt(q.x * q.x + q.z * q.z);
    if (r > WR * 1.5f) return 0;
    float th = std::atan2(q.z, q.x);
    float ds = WallR(th, q.y) - r;       // > 0 inside the side
    float du = q.y - Ybot(q.x, q.z);     // > 0 above the underside
    float wx, wz;
    KXZ(q.x, q.z, wx, wz);
    float n = 45.0f * fbm(wx / 170.0f, q.y / 120.0f, wz / 170.0f, 4) + 14.0f * fbm(wx / 45.0f + 3, q.y / 38.0f, wz / 45.0f, 3);
    float dens = smooth(-25.0f, 35.0f, std::min(ds, du) + n);
    if (depth) *depth = std::min(ds, du) + n;
    if (du < 0 && ds > -200) {           // scud: torn, horizontally stretched fragments below the base
        float below = -du;
        V3 qs = RotY(q, -SCUD_ROT);      // the scud turns faster than the wall cloud
        float sx, sz;
        KXZ(qs.x, qs.z, sx, sz);
        float sn = fbm(sx / 170.0f, q.y / 50.0f + SCUD_T, sz / 170.0f, 4) + 0.12f * fbm(sx / 50.0f, q.y / 25.0f, sz / 50.0f + SCUD_T, 2);
        float sc = smooth(0.0f, 0.30f, sn + 0.18f - below / 260.0f) * smooth(-200.0f, 0.0f, ds + n);
        dens = std::max(dens, 0.85f * sc);
    }
    return 0.022f * dens;
}

static bool InWallSolid(V3 q) {
    if (q.y < W_RIM - 60 || q.y > W_TOP) return false;
    return FSide(q) < 0 && FUnder(q) < 0;
}
// Sun visibility past the wall cloud (marched through its bounding cylinder).
static float WallSunVis(V3 p) {
    float t0, t1, y0, y1;
    if (!RayCyl(p, SUN, WALL_C.x, WALL_C.z, WR * 1.45f, t0, t1)) return 1;
    if (!RayY(p, SUN, W_RIM - 60, W_TOP, y0, y1)) return 1;
    t0 = std::max({t0, y0, 3.0f}); t1 = std::min(t1, y1);
    float occ = 0;
    t0 += 12.0f * (Hash(unsigned(p.x * 7.0f) * 73856093u ^ unsigned(p.z * 7.0f) * 19349663u) & 0xffff) / 65536.0f;
    for (float t = t0; t < t1 && occ < 4; t += 12.0f)
        if (InWallSolid(ToLocal(p + SUN * t))) occ += 1;
    return std::exp(-occ * 1.2f);
}
static float StormSunVis(V3 p) {
    float tb = std::max(0.0f, (H - 60 - p.y) / SUN.y);
    V3 b = p + SUN * tb;
    float dx = b.x - STORM_C.x, dz = b.z - STORM_C.z;
    return 1.0f - smooth(STORM_R + 300.0f, STORM_R - 900.0f, std::sqrt(dx * dx + dz * dz)) * 0.95f;
}

static float WALL_CUTOFF = 0.45f;
// First alpha-tested surface of the wall cloud along the ray (no culling, as in the OBJ).
static bool WallHit(V3 o, V3 d, float tmax, float& tHit, V3& col) {
    float t0, t1, y0, y1;
    if (!RayCyl(o, d, WALL_C.x, WALL_C.z, WR * 1.45f, t0, t1)) return false;
    if (!RayY(o, d, W_YF - 5, W_TOP, y0, y1)) return false;
    t0 = std::max(t0, y0); t1 = std::min({t1, y1, tmax});
    if (t1 <= t0) return false;
    struct E { float fs, fu; bool vs, vu; };
    auto eval = [&](float t) {
        V3 q = ToLocal(o + d * t);
        float r = std::sqrt(q.x * q.x + q.z * q.z), th = std::atan2(q.z, q.x);
        E e;
        e.vs = q.y >= W_YF && q.y <= W_TOP;
        e.fs = e.vs ? r - WallR(th, q.y) : 0;
        e.vu = q.y < W_RIM + 80 && r < CapR(th);
        e.fu = e.vu ? Ybot(q.x, q.z) - q.y : 0;
        return e;
    };
    float t = t0;
    E prev = eval(t);
    for (int it = 0; it < 1200 && t < t1; ++it) {
        float m = 1e9f;
        if (prev.vs) m = std::min(m, std::fabs(prev.fs));
        if (prev.vu) m = std::min(m, std::fabs(prev.fu));
        float step = clampf(m * 0.5f, 1.5f, 40.0f);
        float tn = std::min(t + step, t1);
        E cur = eval(tn);
        for (int surf = 0; surf < 2; ++surf) {
            bool side = surf == 0;
            bool valid = side ? (prev.vs && cur.vs) : (prev.vu && cur.vu);
            float fa = side ? prev.fs : prev.fu, fb = side ? cur.fs : cur.fu;
            if (!valid || (fa > 0) == (fb > 0)) continue;
            float lo = t, hi = tn;
            for (int b = 0; b < 12; ++b) {
                float mid = 0.5f * (lo + hi);
                E e = eval(mid);
                float fm = side ? e.fs : e.fu;
                if ((fm > 0) == (fa > 0)) lo = mid; else hi = mid;
            }
            float th = 0.5f * (lo + hi);
            V3 pw = o + d * th, q = ToLocal(pw);
            V3 c, n;
            float a;
            WallTexAt(q, side, c, a, n);
            if (a < WALL_CUTOFF) continue;
            V3 Nm, T, B;
            WallFrame(q, side, Nm, T, B);
            V3 Nl = norm(T * n.x + B * n.y + Nm * n.z);
            V3 Nw = DirToWorld(Nl), Nmw = DirToWorld(Nm);
            if (dot(Nmw, d) > 0) Nw = Nw * -1.0f;  // seen from inside (no cull)
            float ndl = std::max(0.0f, dot(Nw, SUN));
            float sh = ndl > 0 ? StormSunVis(pw) * WallSunVis(pw + Nw * 4.0f) : 0;
            float under = UnderStorm(pw.x, pw.z) ? 0.35f : 1.0f;
            V3 L = mul(c, SUN_COL * (0.35f * ndl * sh) + SKY_AMB * (0.9f * under * (0.6f + 0.4f * Nw.y)));
            float f = std::exp(-th / 26000.0f);
            col = L * f + V3{0.50f, 0.53f, 0.58f} * (1 - f);
            tHit = th;
            return true;
        }
        prev = cur;
        t = tn;
    }
    return false;
}

static void WriteWallObj(const std::string& file, int NT, int NY, int NR) {
    std::vector<float> vt;
    std::vector<int> idx;
    auto add = [&](V3 q, V3 n, float u, float v) { vt.insert(vt.end(), {q.x, q.y, q.z, n.x, n.y, n.z, u, v}); };
    for (int i = 0; i <= NY; ++i) {  // side
        float y = W_YF + (W_TOP - W_YF) * i / NY;
        for (int j = 0; j <= NT; ++j) {
            float th = -2 * PI * j / NT, R = WallR(th, y);
            V3 q{R * std::cos(th), y, R * std::sin(th)};
            add(q, GradF(q, true), float(j) / NT, 0.5f + 0.5f * (y - W_YF) / (W_TOP - W_YF));
        }
    }
    for (int i = 0; i < NY; ++i)
        for (int j = 0; j < NT; ++j) {
            int a = i * (NT + 1) + j, b = a + 1, c = a + NT + 1, e = c + 1;
            idx.insert(idx.end(), {a, c, b, b, c, e});
        }
    const int base = int(vt.size() / 8);
    for (int i = 0; i <= NR; ++i) {  // underside
        for (int j = 0; j <= NT; ++j) {
            float th = -2 * PI * j / NT, r = CapR(th) * std::pow(float(i) / NR, 0.8f);
            float x = r * std::cos(th), z = r * std::sin(th);
            V3 q{x, Ybot(x, z), z};
            add(q, GradF(q, false), 0.5f * (x + W_UR) / (2 * W_UR), 0.5f * (z + W_UR) / (2 * W_UR));
        }
    }
    for (int i = 0; i < NR; ++i)
        for (int j = 0; j < NT; ++j) {
            int a = base + i * (NT + 1) + j, b = a + 1, c = a + NT + 1, e = c + 1;
            idx.insert(idx.end(), {a, c, b, b, c, e});
        }
    FILE* f = std::fopen(file.c_str(), "w");
    if (!f) { std::printf("cannot write %s\n", file.c_str()); return; }
    const int nv = int(vt.size() / 8), ni = int(idx.size());
    std::fprintf(f, "I\n800\nOBJ\n\n# TornadoXP wall cloud (tools/look/tornado_look.cpp wall)\n"
                    "TEXTURE wallcloud.png\nTEXTURE_NORMAL wallcloud_nml.png\nGLOBAL_no_shadow\nPOINT_COUNTS %d 0 0 %d\n",
                 nv, ni);
    for (int i = 0; i < nv; ++i) {
        const float* v = &vt[size_t(i) * 8];
        std::fprintf(f, "VT %.2f %.2f %.2f %.4f %.4f %.4f %.5f %.5f\n", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    int i = 0;
    for (; i + 10 <= ni; i += 10) {
        std::fprintf(f, "IDX10");
        for (int k = 0; k < 10; ++k) std::fprintf(f, " %d", idx[i + k]);
        std::fprintf(f, "\n");
    }
    for (; i < ni; ++i) std::fprintf(f, "IDX %d\n", idx[i]);
    std::fprintf(f, "ATTR_no_cull\nATTR_no_blend %.2f\nANIM_begin\nANIM_rotate 0 1 0 0 360 0 360 tornadoxp/wall/rot\n"
                    "TRIS 0 %d\nANIM_end\n",
                 WALL_CUTOFF, ni);
    std::fclose(f);
    std::printf("wrote %s (%d verts, %d tris)\n", file.c_str(), nv, ni / 3);
}

static void WriteWallAtlas(const std::string& out) {
    const int AW = gWSide.w, AH = AW;
    std::vector<uint8_t> col(size_t(AW) * AH * 4, 0), nml(size_t(AW) * AH * 4, 0);
    for (size_t i = 0; i < size_t(AW) * AH; ++i) { nml[i * 4] = 128; nml[i * 4 + 1] = 128; nml[i * 4 + 2] = 255; }
    auto put = [&](const WallTex& t, int ox, int oy) {
        for (int y = 0; y < t.h; ++y)
            for (int x = 0; x < t.w; ++x) {
                size_t i = size_t(y) * t.w + x, o = (size_t(oy + y) * AW + ox + x) * 4;
                for (int c = 0; c < 3; ++c) col[o + c] = ToSrgb(clampf(t.rgb[i * 3 + c], 0, 1));
                col[o + 3] = uint8_t(clampf(t.a[i], 0, 1) * 255 + 0.5f);
                for (int c = 0; c < 3; ++c) nml[o + c] = uint8_t(clampf(t.n[i * 3 + c] * 0.5f + 0.5f, 0, 1) * 255 + 0.5f);
                nml[o + 3] = 0;
            }
    };
    put(gWSide, 0, 0);
    put(gWUnder, 0, AH / 2);
    WriteRgba(out + "/wallcloud.rgba", AW, AH, col);
    WriteRgba(out + "/wallcloud_nml.rgba", AW, AH, nml);
}

// ------------------------------------------------------------------ moving scud skirts
// Three ragged rings hanging under the wall cloud, each turned at its own rate by the plugin and each a
// flipbook of SC_F slowly evolving frames (seamless loop), so the bottom edge keeps tearing and re-forming.
// The texture repeats twice around a ring; each ring is built from two halves (an atlas cannot wrap).
struct ScudLayer { float r, top, depth; };
static const ScudLayer kScud[3] = {{0.80f * WR, W_RIM + 60, 230}, {0.62f * WR, H - 380, 160}, {0.42f * WR, H - 400, 130}};
static const int SC_L = 3, SC_F = 16, SC_W = 2048, SC_H = 128, SC_AW = 4096;
static const int SC_AH = (SC_L * SC_F / 2) * SC_H;  // two strips per atlas row

static inline float ScudR(int l, float ph) {  // ring radius, periodic in 2*ph
    return kScud[l].r * (1.0f + 0.05f * fbm(std::cos(2 * ph) * 1.5f + l * 7.0f, 0.5f, std::sin(2 * ph) * 1.5f, 2));
}
// Three noise fields cross-faded around a loop: smooth, seamless evolution over tau = 0..2pi.
static float EvoFbm(float x, float y, float z, float tau, int oct) {
    float s = 0, w2 = 0;
    for (int k = 0; k < 3; ++k) {
        float w = 0.5f + 0.5f * std::cos(tau - k * 2 * PI / 3);
        s += w * fbm(x + k * 31.7f, y + k * 13.1f, z + k * 7.3f, oct);
        w2 += w * w;
    }
    return s / std::sqrt(w2);
}

static void BakeScud(const std::string& out) {
    std::vector<uint8_t> col(size_t(SC_AW) * SC_AH * 4, 0), nml(size_t(SC_AW) * SC_AH * 4, 0);
    for (size_t i = 0; i < size_t(SC_AW) * SC_AH; ++i) { nml[i * 4] = 128; nml[i * 4 + 1] = 128; nml[i * 4 + 2] = 255; }
    for (int l = 0; l < SC_L; ++l) {
        const ScudLayer& L = kScud[l];
        const float rho = L.r * 0.5f;  // noise circle: half the ring's circumference per texture repeat
        for (int fr = 0; fr < SC_F; ++fr) {
            const float tau = 2 * PI * fr / SC_F;
            std::vector<float> rgb(size_t(SC_W) * SC_H * 3, 0), nrm(size_t(SC_W) * SC_H * 3, 0), alp(size_t(SC_W) * SC_H, 0);
#pragma omp parallel for schedule(dynamic, 1)
            for (int py = 0; py < SC_H; ++py) {
                for (int px = 0; px < SC_W; ++px) {
                    const float a = -2 * PI * (px + 0.5f) / SC_W, ca = std::cos(a), sa = std::sin(a);
                    const float f = (py + 0.5f) / SC_H, y = L.top - f * L.depth;
                    const V3 R{ca, 0, sa}, T{sa, 0, -ca}, B{0, 1, 0};
                    // ragged tatters: hang to a varying depth, torn top (it is tucked inside the wall cloud)
                    const V3 q0 = R * rho + V3{0, y, 0};
                    const float n2 = EvoFbm(q0.x / 110.0f, y / 36.0f + l * 5.0f, q0.z / 110.0f, tau, 3);
                    const float lim = 0.45f + 1.1f * fbm(ca * rho / 240.0f, 0.37f + l, sa * rho / 240.0f, 2);
                    const float keep = smooth(-0.08f, 0.08f, lim + 1.5f * n2 - f) * smooth(0.02f, 0.18f, f + 0.15f * n2);
                    auto D = [&](V3 q, float s) {
                        float b = 22.0f * Billow(q.x / 100.0f, q.y / 70.0f + l * 3.0f, q.z / 100.0f, 3) +
                                  10.0f * EvoFbm(q.x / 45.0f, q.y / 40.0f, q.z / 45.0f, tau, 2);
                        return -s + b - 90.0f * (1.0f - keep);
                    };
                    float Tr = 1;
                    V3 C{0, 0, 0}, nw = R;
                    bool haveN = false;
                    const float ds = 1.5f;
                    const V3 alb{0.66f, 0.68f, 0.72f};
                    for (float s = 40.0f; s > -45.0f && Tr > 0.003f; s -= ds) {
                        V3 q = q0 + R * s;
                        float d = D(q, s);
                        float sig = 0.09f * smooth(-3.0f, 3.0f, d);
                        if (sig <= 0) continue;
                        float tr = std::exp(-sig * ds), w = Tr * (1 - tr);
                        C = C + alb * (w * std::exp(-0.02f * std::max(0.0f, 22.0f - s)));
                        if (!haveN && Tr < 0.6f) {
                            const float h = 1.5f;
                            auto Dw = [&](V3 p) {  // s from the radial distance, for the gradient
                                return D(p, std::sqrt(p.x * p.x + p.z * p.z) - rho);
                            };
                            V3 g{Dw({q.x + h, q.y, q.z}) - Dw({q.x - h, q.y, q.z}), Dw({q.x, q.y + h, q.z}) - Dw({q.x, q.y - h, q.z}),
                                 Dw({q.x, q.y, q.z + h}) - Dw({q.x, q.y, q.z - h})};
                            if (dot(g, g) > 1e-12f) { nw = norm(g * -1.0f); haveN = true; }
                        }
                        Tr *= tr;
                    }
                    float al = 1 - Tr;
                    if (py < 1 || py >= SC_H - 1) al = 0;  // no bleed between stacked strips
                    size_t i = size_t(py) * SC_W + px;
                    alp[i] = al;
                    V3 c = al > 1e-4f ? C * (1.0f / al) : alb;
                    float th = smooth(0.35f, 0.9f, al);  // thin edges are lighter, not dark outlines
                    c = alb * (1 - th) + c * th;
                    rgb[i * 3] = c.x; rgb[i * 3 + 1] = c.y; rgb[i * 3 + 2] = c.z;
                    V3 n = norm(V3{dot(nw, T), dot(nw, B), dot(nw, R)} + V3{0, 0, 1.0f});
                    nrm[i * 3] = n.x; nrm[i * 3 + 1] = n.y; nrm[i * 3 + 2] = n.z;
                }
            }
            Dilate(rgb, alp, SC_W, SC_H, 8);
            Dilate(nrm, alp, SC_W, SC_H, 8);
            const int si = l * SC_F + fr, ox = (si % 2) * SC_W, oy = (si / 2) * SC_H;
            for (int py = 0; py < SC_H; ++py)
                for (int px = 0; px < SC_W; ++px) {
                    size_t i = size_t(py) * SC_W + px, o = (size_t(oy + py) * SC_AW + ox + px) * 4;
                    for (int c = 0; c < 3; ++c) col[o + c] = ToSrgb(clampf(rgb[i * 3 + c], 0, 1));
                    col[o + 3] = uint8_t(clampf(alp[i], 0, 1) * 255 + 0.5f);
                    for (int c = 0; c < 3; ++c) nml[o + c] = uint8_t(clampf(nrm[i * 3 + c] * 0.5f + 0.5f, 0, 1) * 255 + 0.5f);
                    nml[o + 3] = 0;
                }
        }
        std::printf("baked scud layer %d (%d frames)\n", l, SC_F);
        std::fflush(stdout);
    }
    WriteRgba(out + "/wallscud.rgba", SC_AW, SC_AH, col);
    WriteRgba(out + "/wallscud_nml.rgba", SC_AW, SC_AH, nml);
}

static void WriteScudObj(const std::string& file) {
    const int NTH = 80, NY = 6;
    std::vector<float> vt;
    std::vector<int> idx;
    std::vector<int> start(SC_L * SC_F), count(SC_L * SC_F);
    for (int l = 0; l < SC_L; ++l) {
        const ScudLayer& L = kScud[l];
        for (int fr = 0; fr < SC_F; ++fr) {
            const int si = l * SC_F + fr, ox = (si % 2) * SC_W, oy = (si / 2) * SC_H;
            start[si] = int(idx.size());
            for (int h = 0; h < 2; ++h) {
                const int base = int(vt.size() / 8);
                for (int i = 0; i <= NY; ++i) {
                    float f = float(i) / NY, y = L.top - f * L.depth;
                    float v = 1.0f - (oy + 0.5f + f * (SC_H - 1)) / SC_AH;
                    for (int j = 0; j <= NTH; ++j) {
                        float g = float(j) / NTH, ph = -PI * (h + g), R = ScudR(l, ph);
                        float u = (ox + 0.5f + g * (SC_W - 1)) / SC_AW;
                        vt.insert(vt.end(), {R * std::cos(ph), y, R * std::sin(ph), std::cos(ph), 0.0f, std::sin(ph), u, v});
                    }
                }
                for (int i = 0; i < NY; ++i)
                    for (int j = 0; j < NTH; ++j) {
                        int a = base + i * (NTH + 1) + j, b = a + 1, c = a + NTH + 1, e = c + 1;
                        idx.insert(idx.end(), {a, c, b, b, c, e});
                    }
            }
            count[si] = int(idx.size()) - start[si];
        }
    }
    FILE* f = std::fopen(file.c_str(), "w");
    if (!f) { std::printf("cannot write %s\n", file.c_str()); return; }
    const int nv = int(vt.size() / 8), ni = int(idx.size());
    std::fprintf(f, "I\n800\nOBJ\n\n# TornadoXP wall-cloud scud skirts (tools/look/tornado_look.cpp wall)\n"
                    "TEXTURE wallscud.png\nTEXTURE_NORMAL wallscud_nml.png\nGLOBAL_no_shadow\nPOINT_COUNTS %d 0 0 %d\n",
                 nv, ni);
    for (int i = 0; i < nv; ++i) {
        const float* v = &vt[size_t(i) * 8];
        std::fprintf(f, "VT %.2f %.2f %.2f %.4f %.4f %.4f %.6f %.6f\n", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    int i = 0;
    for (; i + 10 <= ni; i += 10) {
        std::fprintf(f, "IDX10");
        for (int k = 0; k < 10; ++k) std::fprintf(f, " %d", idx[i + k]);
        std::fprintf(f, "\n");
    }
    for (; i < ni; ++i) std::fprintf(f, "IDX %d\n", idx[i]);
    std::fprintf(f, "ATTR_no_cull\nATTR_no_blend %.2f\n", WALL_CUTOFF);
    for (int l = 0; l < SC_L; ++l) {
        std::fprintf(f, "ANIM_begin\nANIM_trans 0 -100 0 0 100 0 -100 100 tornadoxp/wall/scud_y%d\n"
                        "ANIM_rotate 0 1 0 0 360 0 360 tornadoxp/wall/scud_rot%d\n", l, l);
        for (int fr = 0; fr < SC_F; ++fr) {
            const int show = (fr + SC_F * 2 - 5 * l) % SC_F;  // layers run out of step with each other
            std::fprintf(f, "ANIM_begin\nANIM_hide -1 100000 tornadoxp/wall/scud_frame\nANIM_show %.1f %.1f tornadoxp/wall/scud_frame\n"
                            "TRIS %d %d\nANIM_end\n",
                         show - 0.5f, show + 0.5f, start[l * SC_F + fr], count[l * SC_F + fr]);
        }
        std::fprintf(f, "ANIM_end\n");
    }
    std::fclose(f);
    std::printf("wrote %s (%d verts, %d tris)\n", file.c_str(), nv, ni / 3);
}

// ------------------------------------------------------------------ wall-cloud impostor for X-Plane
// The volumetric wall cloud (VWallDensity: soft body + ragged scud) baked like the funnel: a straight,
// unlit side view, F frames of a seamless spin loop (1/W_K turn; the scud turns at twice the wall's rate),
// colour = albedo x AO, alpha, tangent-space normal map. The plugin shows it on one camera-facing card.
static void BakeWallImp(const std::string& out) {
    VWALL = true;
    W_K = 4;
    WALL_C = {0, 0, 0};
    const int F = 36;
    const float y0 = W_RIM - 330, y1 = H + 150, HT = y1 - y0;
    const float halfW = WR * 1.42f;
    const float aspect = 2 * halfW / HT;
    int bestC = 1, bestW = 0, bestH = 0;
    for (int C = 1; C <= F; ++C) {
        int rows = (F + C - 1) / C;
        int cw = 4096 / C, ch = int(cw / aspect);
        if (rows * ch > 4096) { ch = 4096 / rows; cw = int(ch * aspect); }
        cw &= ~3; ch &= ~3;
        if (cw * ch > bestW * bestH) { bestC = C; bestW = cw; bestH = ch; }
    }
    const int C = bestC, R = (F + C - 1) / C, cw = bestW, ch = bestH;
    int AW = 4096, AH = 1;
    while (AH < R * ch) AH *= 2;
    std::printf("wall impostor: %d frames as %dx%d cells of %dx%d (%.1f m/px) in a %dx%d atlas\n", F, C, R, cw, ch,
                2 * halfW / cw, AW, AH);
    std::fflush(stdout);
    std::vector<uint8_t> col(size_t(AW) * AH * 4, 0), nml(size_t(AW) * AH * 4, 0);
    for (size_t i = 0; i < size_t(AW) * AH; ++i) { nml[i * 4] = 128; nml[i * 4 + 1] = 128; nml[i * 4 + 2] = 255; }
    const V3 alb{0.74f, 0.76f, 0.80f};
    for (int fr = 0; fr < F; ++fr) {
        WALL_ROT = 2 * PI / W_K * fr / F;
        SCUD_ROT = WALL_ROT;  // the scud turns twice as fast as the wall; still loops (2/W_K of a turn)
        std::vector<float> rgb(size_t(cw) * ch * 3, 0), nrm(size_t(cw) * ch * 3, 0), alp(size_t(cw) * ch, 0);
#pragma omp parallel for schedule(dynamic, 1)
        for (int py = 0; py < ch; ++py) {
            for (int px = 0; px < cw; ++px) {
                const float x = ((px + 0.5f) / cw * 2 - 1) * halfW, y = y1 - (py + 0.5f) / ch * HT;
                // orthographic ray from the south (z = -halfW) toward +z (north), as in the funnel bake
                float T = 1;
                V3 C3{0, 0, 0}, N{0, 0, 0};
                float z = -halfW + 6.0f * (Hash(unsigned(py * cw + px) * 747796405u + fr) & 0xffff) / 65536.0f;
                while (z < halfW && T > 0.003f) {
                    float depth = 0;
                    float sig = VWallDensity({x, y, z}, &depth);
                    float step = sig > 0 ? 3.0f : 6.0f;
                    if (sig > 0) {
                        float tr = std::exp(-sig * step), w = T * (1 - tr);
                        C3 = C3 + alb * (w * std::exp(-0.006f * std::max(0.0f, depth)));
                        if (T > 0.12f && w > 1e-4f) {
                            const float h = 4.0f;
                            V3 g{VWallDensity({x + h, y, z}) - VWallDensity({x - h, y, z}),
                                 VWallDensity({x, y + h, z}) - VWallDensity({x, y - h, z}),
                                 VWallDensity({x, y, z + h}) - VWallDensity({x, y, z - h})};
                            float gl = std::sqrt(dot(g, g));
                            if (gl > 1e-9f) N = N + g * (-w / gl);
                        }
                        T *= tr;
                    }
                    z += step;
                }
                float a = 1 - T;
                float u = (px + 0.5f) / cw;
                a *= smooth(0.0f, 0.02f, u) * smooth(1.0f, 0.98f, u);
                if (px < 3 || py < 3 || px >= cw - 3 || py >= ch - 3) a = 0;  // gutter
                size_t i = size_t(py) * cw + px;
                alp[i] = a;
                if (1 - T > 1e-4f) {
                    V3 c = C3 * (1.0f / (1 - T));
                    rgb[i * 3] = c.x; rgb[i * 3 + 1] = c.y; rgb[i * 3 + 2] = c.z;
                }
                V3 n{N.x, N.y, -N.z};
                float nl = std::sqrt(dot(n, n));
                n = nl > 1e-6f ? n * (1.0f / nl) : V3{0, 0, 1};
                n = norm(n + V3{0, 0, 0.5f});  // a volume is softer than a surface
                nrm[i * 3] = n.x; nrm[i * 3 + 1] = n.y; nrm[i * 3 + 2] = n.z;
            }
        }
        Dilate(rgb, alp, cw, ch, 6);
        Dilate(nrm, alp, cw, ch, 6);
        const int ox = (fr % C) * cw, oy = (fr / C) * ch;
        for (int py = 0; py < ch; ++py)
            for (int px = 0; px < cw; ++px) {
                size_t i = size_t(py) * cw + px, o = (size_t(oy + py) * AW + ox + px) * 4;
                for (int c = 0; c < 3; ++c) col[o + c] = ToSrgb(clampf(rgb[i * 3 + c], 0, 1));
                col[o + 3] = uint8_t(clampf(alp[i], 0, 1) * 255 + 0.5f);
                for (int c = 0; c < 3; ++c) nml[o + c] = uint8_t(clampf(nrm[i * 3 + c] * 0.5f + 0.5f, 0, 1) * 255 + 0.5f);
                nml[o + 3] = 0;
            }
        std::printf("  frame %d/%d\n", fr + 1, F);
        std::fflush(stdout);
    }
    WriteRgba(out + "/wallimp.rgba", AW, AH, col);
    WriteRgba(out + "/wallimp_nml.rgba", AW, AH, nml);
    if (FILE* f = std::fopen((out + "/wallimp.txt").c_str(), "w")) {
        std::fprintf(f, "# TornadoXP wall-cloud impostor bake (tools/look/tornado_look.cpp wallimp)\nframes %d\ncols %d\nrows %d\n"
                        "cell_w %d\ncell_h %d\natlas_w %d\natlas_h %d\nhalf_width_m %.1f\nbottom_m %.1f\nheight_m %.1f\nloop_deg %.1f\n",
                     F, C, R, cw, ch, AW, AH, halfW, y0, HT, 360.0f / W_K);
        std::fclose(f);
    }
    // One quad per frame (heights for a 950 m cloud base; the plugin shifts it for other bases).
    if (FILE* f = std::fopen((out + "/wallimp.obj").c_str(), "w")) {
        std::fprintf(f, "I\n800\nOBJ\n\n# TornadoXP wall-cloud impostor (tools/look/tornado_look.cpp wallimp)\n"
                        "TEXTURE wallimp.png\nTEXTURE_NORMAL wallimp_nml.png\nGLOBAL_no_shadow\nPOINT_COUNTS %d 0 0 %d\n",
                     4 * F, 6 * F);
        for (int fr = 0; fr < F; ++fr) {
            int ox = (fr % C) * cw, oy = (fr / C) * ch;
            float u0 = (ox + 0.5f) / AW, u1 = (ox + cw - 0.5f) / AW;
            float v0 = 1.0f - (oy + ch - 0.5f) / AH, v1 = 1.0f - (oy + 0.5f) / AH;  // PNG rows run top-down
            std::fprintf(f, "VT %.2f %.2f 0 0 0 1 %.6f %.6f\nVT %.2f %.2f 0 0 0 1 %.6f %.6f\n"
                            "VT %.2f %.2f 0 0 0 1 %.6f %.6f\nVT %.2f %.2f 0 0 0 1 %.6f %.6f\n",
                         -halfW, y0, u0, v0, halfW, y0, u1, v0, halfW, y1, u1, v1, -halfW, y1, u0, v1);
        }
        for (int fr = 0; fr < F; ++fr) {
            int b = fr * 4;
            std::fprintf(f, "IDX %d\nIDX %d\nIDX %d\nIDX %d\nIDX %d\nIDX %d\n", b, b + 1, b + 2, b, b + 2, b + 3);
        }
        std::fprintf(f, "ATTR_no_cull\nATTR_no_blend %.2f\n", WALL_CUTOFF);
        for (int fr = 0; fr < F; ++fr)
            std::fprintf(f, "ANIM_begin\nANIM_hide -1 100000 tornadoxp/wallimp/frame\nANIM_show %.1f %.1f tornadoxp/wallimp/frame\n"
                            "TRIS %d 6\nANIM_end\n",
                         fr - 0.5f, fr + 0.5f, fr * 6);
        std::fclose(f);
    }
    std::printf("wrote wallimp.rgba / _nml.rgba / .txt / .obj\n");
}

struct Cam { V3 pos, fwd, right, up; float tanY, aspect; };
static Cam MakeCam(V3 pos, V3 target, float fovYdeg, int w, int h) {
    Cam c;
    c.pos = pos;
    c.fwd = norm(target - pos);
    c.right = norm(cross(c.fwd, V3{0, 1, 0}));
    c.up = cross(c.right, c.fwd);
    c.tanY = std::tan(fovYdeg * 0.5f * PI / 180.0f);
    c.aspect = float(w) / h;
    return c;
}

static V3 Render(const Cam& cam, float px, float py, int w, int h, float phi, unsigned seed) {
    float sx = (2 * (px + 0.5f) / w - 1) * cam.tanY * cam.aspect;
    float sy = (1 - 2 * (py + 0.5f) / h) * cam.tanY;
    V3 d = norm(cam.fwd + cam.right * sx + cam.up * sy);
    V3 o = cam.pos;
    float tGround = d.y < 0 ? -o.y / d.y : 1e9f;
    float tMax = std::min(tGround, 30000.0f);
    float tWall = 1e9f;
    V3 wallCol{0, 0, 0};
    bool hitWall = WALL_ON && WallHit(o, d, tMax, tWall, wallCol);
    if (hitWall) tMax = tWall;

    // intervals: tornado cylinder and storm-base slab
    float a0, a1, b0, b1;
    bool hasA = RayCyl(o, d, LEANX * 0.5f, LEANZ * 0.5f, 1100.0f, a0, a1);
    float ya0, ya1;
    if (hasA && RayY(o, d, -5.0f, H + 120.0f, ya0, ya1)) { a0 = std::max(a0, ya0); a1 = std::min(a1, ya1); hasA = a1 > a0; }
    else hasA = false;
    bool hasB = RayY(o, d, std::min(H - 260.0f, CLOUD_Y0), 3200.0f, b0, b1);

    V3 L{0, 0, 0};
    float T = 1.0f;
    const float cosT = dot(d, SUN);
    const float ph0 = 0.75f * HG(cosT, 0.62f) + 0.25f * HG(cosT, -0.25f);
    const float ph1 = 0.75f * HG(cosT, 0.31f) + 0.25f * HG(cosT, -0.12f);
    const float ph2 = 0.75f * HG(cosT, 0.15f) + 0.25f * HG(cosT, -0.06f);
    const V3 haze{0.50f, 0.53f, 0.58f};
    float jitter = (Hash(seed) & 0xffff) / 65536.0f;

    auto march = [&](float t0, float t1, bool fine) {
        t1 = std::min(t1, tMax);
        float t = t0;
        bool first = true;
        while (t < t1 && T > 0.004f) {
            V3 p = o + d * t;
            float step;
            if (fine) {
                // skip empty space quickly using the funnel / debris envelopes
                float yc = clampf(p.y / H, 0.0f, 1.0f), cx, cz;
                Center(yc, cx, cz);
                float df = std::sqrt((p.x - cx) * (p.x - cx) + (p.z - cz) * (p.z - cz));
                float R = ProfileR(yc);
                float env = df - (R * 1.5f + 30);
                float dd = std::sqrt(p.x * p.x + p.z * p.z);
                if (p.y < 450) env = std::min(env, dd - (RB * 1.4f + 120) * (1 + 0.9f * p.y / 170) * 1.4f - 20);
                if (p.y > CLOUD_Y0) env = std::min(env, 8.0f);  // near the base: fine steps
                float inner = clampf(R * 0.035f, 1.5f, 6.0f);
                step = env > 0 ? clampf(env * 0.85f, inner, 80.0f) : inner;
            } else {
                step = clampf(t * 0.004f, 12.0f, 60.0f);
                if (VWALL && p.y < H + 160) {  // fine steps through the wall cloud and its scud
                    float dx = p.x - WALL_C.x, dz = p.z - WALL_C.z;
                    if (dx * dx + dz * dz < (WR * 1.6f) * (WR * 1.6f)) step = std::min(step, 7.0f);
                }
            }
            if (first) { t += step * jitter; first = false; if (t >= t1) break; p = o + d * t; }
            Samp s = Sample(p, phi, !fine || p.y > CLOUD_Y0);
            if (fine && p.y > H - 280 && !s.cloud) {
                // the slab pass handles the cloud base outside the tornado box; avoid double counting
            }
            if (s.sig > 0) {
                float tau = SunTau(p, phi);
                V3 sun = SUN_COL * (ph0 * std::exp(-tau) + 0.5f * ph1 * std::exp(-tau * 0.5f) +
                                    0.25f * ph2 * std::exp(-tau * 0.25f));
                float under = UnderStorm(p.x, p.z) ? 0.35f : 1.0f;
                float amb = under * std::exp(-s.occl) * (s.cloud ? 0.45f : 1.0f);
                V3 Lsrc = mul(s.alb, sun + SKY_AMB * amb);
                float tr = std::exp(-s.sig * step);
                float f = std::exp(-t / 26000.0f);
                L = L + (Lsrc * f + haze * (1 - f)) * (T * (1 - tr));
                T *= tr;
            }
            t += step;
        }
    };
    // march nearest interval first; the cloud slab inside the tornado box is covered by the fine pass
    if (hasA && hasB && b0 < a0) {
        march(b0, std::min(b1, a0), false);
        march(a0, a1, true);
        if (b1 > a1) march(a1, b1, false);
    } else {
        if (hasA) march(a0, a1, true);
        if (hasB) {
            if (hasA && b0 < a1) { if (b0 < a0) march(b0, a0, false); march(std::max(b0, a1), b1, false); }
            else march(b0, b1, false);
        }
    }

    // background
    V3 bg;
    if (hitWall) {
        bg = wallCol;
    } else if (tGround < 30000.0f) {
        V3 g = o + d * tGround;
        float sh = 1.0f;
        {
            float tb = (H - 60) / SUN.y;
            V3 b = g + SUN * tb;
            float dx = b.x - STORM_C.x, dz = b.z - STORM_C.z;
            sh = 1.0f - smooth(STORM_R + 300.0f, STORM_R - 900.0f, std::sqrt(dx * dx + dz * dz)) * 0.95f;
            if (std::sqrt(g.x * g.x + g.z * g.z) < 2500.0f) {
                float tau = 0, t = 3, dt = 6;
                for (int i = 0; i < 12; ++i) { tau += Sample(g + SUN * t, phi, false).sig * dt; t += dt; dt *= 1.5f; }
                sh *= std::exp(-tau);
            }
            if (WALL_ON && sh > 0.01f) sh *= WallSunVis(g);
        }
        float n = fbm(g.x / 900.0f, 0.3f, g.z / 900.0f, 3);
        V3 alb = V3{0.10f, 0.12f, 0.06f} * (1.0f + 0.5f * n);
        float under = UnderStorm(g.x, g.z) ? 0.35f : 1.0f;
        bg = mul(alb, SUN_COL * (SUN.y * sh) + SKY_AMB * (0.9f * under));
        float f = std::exp(-tGround / 26000.0f);
        bg = bg * f + haze * (1 - f);
    } else {
        bg = Sky(d);
    }
    return L + bg * T;
}

static inline float Aces(float x) { return clampf(x * (2.51f * x + 0.03f) / (x * (2.43f * x + 0.59f) + 0.14f), 0, 1); }
static inline uint8_t ToSrgb(float v) {
    v = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
    return uint8_t(clampf(v, 0, 1) * 255.0f + 0.5f);
}

static void RenderImage(const std::string& file, V3 pos, V3 target, float fov, int w, int h, float phi, float exposure) {
    Cam cam = MakeCam(pos, target, fov, w, h);
    std::vector<uint8_t> img(size_t(w) * h * 3);
#pragma omp parallel for schedule(dynamic, 1)
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            unsigned seed = Hash(unsigned(y * w + x) * 2654435761u + unsigned(phi * 1000));
            V3 c = Render(cam, float(x), float(y), w, h, phi, seed) * exposure;
            uint8_t* px = &img[(size_t(y) * w + x) * 3];
            px[0] = ToSrgb(Aces(c.x));
            px[1] = ToSrgb(Aces(c.y));
            px[2] = ToSrgb(Aces(c.z));
        }
    }
    FILE* f = std::fopen(file.c_str(), "wb");
    if (!f) { std::printf("cannot write %s\n", file.c_str()); return; }
    int32_t hdr[2] = {w, h};
    std::fwrite(hdr, sizeof hdr, 1, f);
    std::fwrite(img.data(), 1, img.size(), f);
    std::fclose(f);
    std::printf("wrote %s\n", file.c_str());
    std::fflush(stdout);
}

// ------------------------------------------------------------------ impostor bake for X-Plane
// A straight, unlit side view of one shape: F frames of a seamless spin loop packed in one atlas
// (colour = albedo x ambient occlusion, alpha = opacity) plus a tangent-space normal map, so that
// X-Plane's own sun and sky light it. The plugin shows it on a camera-facing, bendable strip.
// Linear-light tint on the baked colour: darker and a little bluer, to match the particle wall cloud in
// X-Plane (2026-12-01; the cone's atlas was tinted by tools/look/tint_png.ps1 with the same numbers).
static const float FUNNEL_TINT[3] = {0.42f, 0.45f, 0.52f};
struct ShapeDef { const char* name; float rb, rt, p, flare, bulge; };
static const ShapeDef kShapes[] = {{"rope", 9, 40, 2.6f, 140, 0.16f},
                                   {"cone", 40, 210, 1.45f, 240, 0.06f},
                                   {"wedge", 380, 620, 1.25f, 320, 0.03f},
                                   // in-between stages for the rope -> cone transition (25/50/75 %, linear)
                                   {"ropecone1", 16.75f, 82.5f, 2.3125f, 165, 0.135f},
                                   {"ropecone2", 24.5f, 125, 2.025f, 190, 0.11f},
                                   {"ropecone3", 32.25f, 167.5f, 1.7375f, 215, 0.085f},
                                   // cone -> wedge stages (25/50/75 %, linear)
                                   {"conewedge1", 125, 312.5f, 1.4f, 260, 0.0525f},
                                   {"conewedge2", 210, 415, 1.35f, 280, 0.045f},
                                   {"conewedge3", 295, 517.5f, 1.3f, 300, 0.0375f}};

static void Dilate(std::vector<float>& rgb, const std::vector<float>& a, int w, int h, int passes) {
    std::vector<uint8_t> known(size_t(w) * h);
    for (size_t i = 0; i < known.size(); ++i) known[i] = a[i] > 0.004f;
    for (int pass = 0; pass < passes; ++pass) {
        std::vector<uint8_t> next = known;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                size_t i = size_t(y) * w + x;
                if (known[i]) continue;
                float s[3] = {0, 0, 0};
                int n = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int xx = x + dx, yy = y + dy;
                        if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                        size_t j = size_t(yy) * w + xx;
                        if (!known[j]) continue;
                        for (int c = 0; c < 3; ++c) s[c] += rgb[j * 3 + c];
                        ++n;
                    }
                if (n) {
                    for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = s[c] / n;
                    next[i] = 1;
                }
            }
        known.swap(next);
    }
}

static void WriteRgba(const std::string& file, int w, int h, const std::vector<uint8_t>& px) {
    FILE* f = std::fopen(file.c_str(), "wb");
    if (!f) { std::printf("cannot write %s\n", file.c_str()); return; }
    int32_t hdr[2] = {w, h};
    std::fwrite(hdr, sizeof hdr, 1, f);
    std::fwrite(px.data(), 1, px.size(), f);
    std::fclose(f);
}

static void Bake(const ShapeDef& sd, const std::string& out) {
    RB = sd.rb; RT = sd.rt; PP = sd.p; FLARE = sd.flare * 0.3f; BULGE = sd.bulge;  // small flare: a wide flat top reads as a plate
    {   // wedge: thin wispy sheath (it poked out as slivers); the cone->wedge stages fade toward it
        const std::string n = sd.name;
        SHEATH_MUL = n == "wedge" ? 0.33f : n == "conewedge1" ? 0.83f : n == "conewedge2" ? 0.67f
                   : n == "conewedge3" ? 0.5f : 1.0f;
    }
    LEANX = LEANZ = SWAY = ROPE = 0;  // straight: the plugin bends the strip
    KSYM = 6;                         // loop = 1/6 turn: smoother flipbook at real spin rates
    WITH_DEBRIS = false;              // dust and debris are particles in X-Plane
    TOP_FADE0 = 0.99f; TOP_FADE1 = 1.06f;  // solid up into the cloud base; X-Plane's clouds hide the top
    const float HT = H * 1.07f;       // card height
    const int F = 48;
    float maxR = 0;
    for (int i = 0; i <= 200; ++i) maxR = std::max(maxR, ProfileR(i / 200.0f));
    const float Rd0 = RB * 1.4f + 120;
    const float halfW = maxR * 1.3f + 15;
    const float aspect = 2 * halfW / HT;
    // atlas layout: up to 4096 x 4096, as much resolution per frame as fits
    int bestC = 1, bestW = 0, bestH = 0;
    for (int C = 1; C <= F; ++C) {
        int rows = (F + C - 1) / C;
        int cw = 4096 / C, ch = int(cw / aspect);
        if (rows * ch > 4096) { ch = 4096 / rows; cw = int(ch * aspect); }
        cw &= ~3; ch &= ~3;
        if (cw * ch > bestW * bestH) { bestC = C; bestW = cw; bestH = ch; }
    }
    const int C = bestC, R = (F + C - 1) / C, cw = bestW, ch = bestH;
    int AW = 4096, AH = 1;
    while (AH < R * ch) AH *= 2;
    std::printf("%s: half width %.0f m, %d frames as %dx%d cells of %dx%d in a %dx%d atlas\n", sd.name, halfW, F, C, R,
                cw, ch, AW, AH);
    std::fflush(stdout);
    std::vector<uint8_t> col(size_t(AW) * AH * 4, 0), nml(size_t(AW) * AH * 4, 0);
    for (size_t i = 0; i < size_t(AW) * AH; ++i) { nml[i * 4 + 0] = 128; nml[i * 4 + 1] = 128; nml[i * 4 + 2] = 255; }

    for (int fr = 0; fr < F; ++fr) {
        const float phi = 2 * PI / KSYM * fr / F;
        std::vector<float> rgb(size_t(cw) * ch * 3, 0), nrm(size_t(cw) * ch * 3, 0), alp(size_t(cw) * ch, 0);
#pragma omp parallel for schedule(dynamic, 1)
        for (int py = 0; py < ch; ++py) {
            for (int px = 0; px < cw; ++px) {
                float x = ((px + 0.5f) / cw * 2 - 1) * halfW, y = HT * (1 - (py + 0.5f) / ch);
                // orthographic ray from the south (z = -halfW) toward +z (north)
                float T = 1, z = -halfW;
                V3 C3{0, 0, 0}, N{0, 0, 0};
                float jit = (Hash(unsigned(py * cw + px) * 747796405u + fr) & 0xffff) / 65536.0f;
                bool first = true;
                while (z < halfW && T > 0.003f) {
                    V3 p{x, y, z};
                    float yc = clampf(y / H, 0.0f, 1.0f);
                    float Rr = ProfileR(yc);
                    float df = std::sqrt(x * x + z * z);
                    float env = df - (Rr * 1.5f + 30);
                    if (WITH_DEBRIS && y < 450) env = std::min(env, df - Rd0 * (1 + 0.9f * y / 170) * 1.4f - 20);
                    float inner = clampf(Rr * 0.03f, 1.0f, 5.0f);
                    float step = env > 0 ? clampf(env * 0.85f, inner, 80.0f) : inner;
                    if (first) { z += step * jit; first = false; continue; }
                    Samp s = Sample(p, phi, false);
                    if (s.sig > 0) {
                        float tr = std::exp(-s.sig * step), w = T * (1 - tr);
                        C3 = C3 + s.alb * (w * std::exp(-s.occl));
                        if (T > 0.12f && w > 1e-4f) {
                            const float h = 2.0f;
                            V3 g{Sample({x + h, y, z}, phi, false).sig - Sample({x - h, y, z}, phi, false).sig,
                                 Sample({x, y + h, z}, phi, false).sig - Sample({x, y - h, z}, phi, false).sig,
                                 Sample({x, y, z + h}, phi, false).sig - Sample({x, y, z - h}, phi, false).sig};
                            float gl = std::sqrt(dot(g, g));
                            if (gl > 1e-9f) N = N + g * (-w / gl);
                        }
                        T *= tr;
                    }
                    z += step;
                }
                float a = 1 - T;
                float u = (px + 0.5f) / cw;
                a *= smooth(0.0f, 0.03f, u) * smooth(1.0f, 0.97f, u);  // never a hard cut at the cell edge
                if (px < 3 || py < 3 || px >= cw - 3 || py >= ch - 3) a = 0;  // gutter: no bleed between frames
                size_t i = size_t(py) * cw + px;
                alp[i] = a;
                if (1 - T > 1e-4f) {
                    V3 c = C3 * (1.0f / (1 - T));
                    rgb[i * 3] = c.x; rgb[i * 3 + 1] = c.y; rgb[i * 3 + 2] = c.z;
                }
                // tangent space: +x right, +y up, +z toward the viewer (who is at -z)
                V3 n{N.x, N.y, -N.z};
                float nl = std::sqrt(dot(n, n));
                n = nl > 1e-6f ? n * (1.0f / nl) : V3{0, 0, 1};
                n = norm(n + V3{0, 0, 0.35f});  // a volume is softer than a surface
                nrm[i * 3] = n.x; nrm[i * 3 + 1] = n.y; nrm[i * 3 + 2] = n.z;
            }
        }
        Dilate(rgb, alp, cw, ch, 6);
        Dilate(nrm, alp, cw, ch, 6);
        const int ox = (fr % C) * cw, oy = (fr / C) * ch;
        for (int py = 0; py < ch; ++py)
            for (int px = 0; px < cw; ++px) {
                size_t i = size_t(py) * cw + px, o = (size_t(oy + py) * AW + ox + px) * 4;
                for (int c = 0; c < 3; ++c) col[o + c] = ToSrgb(clampf(rgb[i * 3 + c] * FUNNEL_TINT[c], 0, 1));
                col[o + 3] = uint8_t(clampf(alp[i], 0, 1) * 255 + 0.5f);
                for (int c = 0; c < 3; ++c) nml[o + c] = uint8_t(clampf(nrm[i * 3 + c] * 0.5f + 0.5f, 0, 1) * 255 + 0.5f);
                nml[o + 3] = 0;  // no shine
            }
        std::printf("  frame %d/%d\n", fr + 1, F);
        std::fflush(stdout);
    }
    WriteRgba(out + "/impostor_" + sd.name + ".rgba", AW, AH, col);
    WriteRgba(out + "/impostor_" + sd.name + "_nml.rgba", AW, AH, nml);
    FILE* f = std::fopen((out + "/impostor_" + std::string(sd.name) + ".txt").c_str(), "w");
    if (f) {
        std::fprintf(f, "# TornadoXP impostor bake (tools/look/tornado_look.cpp bake)\nframes %d\ncols %d\nrows %d\n"
                        "cell_w %d\ncell_h %d\natlas_w %d\natlas_h %d\nhalf_width_m %.1f\nheight_m %.1f\nloop_deg %.1f\n",
                     F, C, R, cw, ch, AW, AH, halfW, HT, 360.0f / KSYM);
        std::fclose(f);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: tornado_look <outdir> [still|anim|all|bake [shape]]\n"); return 1; }
    std::string out = argv[1], mode = argc > 2 ? argv[2] : "all";
    InitPerm(1337);
    if (mode == "bake") {
        for (const auto& sd : kShapes)
            if (argc < 4 || std::string(argv[3]) == sd.name) Bake(sd, out);
        return 0;
    }
    const float ex = 0.75f;
    if (mode == "wall") {  // wall [atlas size] [noviews]: bake the wall cloud, write its OBJ, render previews
        WALL_ON = true;
        BakeWallTex(argc > 3 ? std::atoi(argv[3]) : 4096);
        WriteWallObj(out + "/wallcloud.obj", 160, 48, 28);
        WriteWallAtlas(out);
        BakeScud(out);
        WriteScudObj(out + "/wallscud.obj");
        if (argc > 4) return 0;  // (the previews below do not draw the scud skirts)
        const int W = 1440, Hh = 810;
        RenderImage(out + "/w01_chaser_6km.raw", {2600, 2, -5600}, {0, 620, 0}, 42, W, Hh, 0.0f, ex);
        RenderImage(out + "/w02_close_2500m.raw", {1100, 2, -2300}, {60, 560, 0}, 62, W, Hh, 0.0f, ex);
        RenderImage(out + "/w03_aircraft_600m_agl.raw", {3800, 600, -3800}, {100, 520, 0}, 48, W, Hh, 0.0f, ex);
        RenderImage(out + "/w04_sunlit_from_west.raw", {-5600, 2, -1800}, {0, 620, 0}, 42, W, Hh, 0.0f, ex);
        RenderImage(out + "/w05_underneath.raw", {950, 120, -700}, {150, 640, 250}, 80, W, Hh, 0.0f, ex);
        return 0;
    }
    if (mode == "wallimp") {  // bake the volumetric wall cloud as an X-Plane impostor
        BakeWallImp(out);
        return 0;
    }
    if (mode == "vwall") {  // volumetric wall cloud + funnel, look-dev only
        VWALL = true;
        CLOUD_Y0 = W_RIM - 340;
        const int W = 1440, Hh = 810;
        RenderImage(out + "/v01_chaser_6km.raw", {2600, 2, -5600}, {0, 560, 0}, 42, W, Hh, 0.0f, ex);
        RenderImage(out + "/v02_close_2500m.raw", {1100, 2, -2300}, {60, 520, 0}, 62, W, Hh, 0.0f, ex);
        RenderImage(out + "/v03_aircraft_600m_agl.raw", {3800, 600, -3800}, {100, 500, 0}, 48, W, Hh, 0.0f, ex);
        RenderImage(out + "/v04_sunlit_from_west.raw", {-5600, 2, -1800}, {0, 560, 0}, 42, W, Hh, 0.0f, ex);
        RenderImage(out + "/v05_underneath.raw", {950, 120, -700}, {150, 600, 250}, 80, W, Hh, 0.0f, ex);
        return 0;
    }
    if (mode == "still" || mode == "all") {
        RenderImage(out + "/01_chaser_2km.raw", {1500, 2, -2000}, {-60, 400, -20}, 44, 1600, 900, 0.0f, ex);
        RenderImage(out + "/02_close_800m.raw", {560, 2, -600}, {-40, 430, 0}, 64, 1600, 900, 0.0f, ex);
        RenderImage(out + "/03_aircraft_600m_agl.raw", {2600, 600, -2400}, {-80, 330, 0}, 46, 1600, 900, 0.0f, ex);
        RenderImage(out + "/04_backlit_from_east.raw", {2600, 2, 300}, {-60, 380, -30}, 44, 1600, 900, 0.0f, ex);
    }
    if (mode == "anim" || mode == "all") {
        const int F = 48;
        for (int k = 0; k < F; ++k) {
            char name[64];
            std::snprintf(name, sizeof name, "/anim_%02d.raw", k);
            RenderImage(out + name, {1500, 2, -2000}, {-60, 400, -20}, 44, 800, 450, 2 * PI * k / F, ex);
        }
    }
    return 0;
}

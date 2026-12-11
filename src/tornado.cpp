// TornadoXP - the tornadoes.
//
// Any number of tornadoes (one per storm in feed mode, one in the manual preview), each a Twister with its
// own shape, life cycle, timers and instances. Layers, all positioned per frame along a bent, swaying centreline:
//  * Card        - the volumetric impostor: a baked spinning funnel on a camera-facing strip that bends
//                  with the centreline (art/impostor_<shape>.*), lit by X-Plane through its normal map.
//                  The card OBJ bakes in the stage, EF scale and cloud base, so tornadoes that match share
//                  one loaded object (card cache below).
//  * Ring emitters - the 3-D particle funnel: up close, around card swaps, and alone during birth and
//                  rope-out (also the fallback when a shape has no bake).
//  * Wall cloud  - rings of particle puffs: a lowered, slowly turning wall cloud under the base.
//  * Debris      - a low skirt of dust plus flung chunks at the base.
// Detail by camera distance (tier.*): full (all layers) for the nearest tier.full_n within tier.full_km;
// card + wall cloud for the nearest tier.card_n within tier.card_km; beyond that no objects (map only).
// The life-cycle timeline keeps running in every tier. Particle caps in tornado.pss may be shared by all
// instances, so a budget hands the nearest tornado its full amount and scales the others into what is left.
// Every tunable number comes from art/tornado.cfg via Tune(), reloaded live.
#include "tornadoxp.h"

#include "XPLMCamera.h"
#include "XPLMGraphics.h"
#include "XPLMInstance.h"
#include "XPLMScenery.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace tx {

static constexpr float kPi = 3.14159265f;
static const float kEfWindMs[6] = {33.5f, 43.8f, 55.0f, 67.0f, 82.0f, 98.0f};
static const char* kEfMph[6] = {"65-85 mph", "86-110 mph", "111-135 mph", "136-165 mph", "166-200 mph", "200+ mph"};

// Built-in defaults per shape; art/tornado.cfg overrides any of them as "<shape>.<key> value".
struct ShapeDefault { const char* key; float rope, cone, wedge; };
static const ShapeDefault kShapeDefaults[] = {
    {"rb", 9, 40, 380},        {"rt", 40, 210, 620},      {"p", 2.6f, 1.45f, 1.25f},
    {"flare", 140, 240, 320},  {"lean", 260, 180, 40},    {"sway", 90, 45, 12},
    {"rope", 38, 6, 0},        {"bulge", .16f, .06f, .03f}, {"grow", .05f, .12f, .10f},
    {"alpha", .55f, .45f, .4f}, {"dust_size", 22, 60, 120},
};

static std::string Lower(const char* s) {
    std::string r(s);
    for (auto& c : r) c = char(std::tolower(static_cast<unsigned char>(c)));
    return r;
}
static float ShapeValFor(Shape s, const char* key) {
    for (auto& d : kShapeDefaults)
        if (std::string(d.key) == key) {
            float def = s == Rope ? d.rope : s == Cone ? d.cone : d.wedge;
            return Tune(Lower(ShapeName(s)) + "." + key, def);
        }
    return 0;
}
static float Ease(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3 - 2 * x);
}

// Transition between shapes. The shape numbers blend continuously; the card steps through baked in-between
// stages (impostor_<key>), each swap hidden by a brief thickening of the 3-D particle funnel.
struct Morph { bool active = false; Shape from = Rope, to = Cone; float t = 0, dur = 60; };
// Life cycle. Birth: the funnel (as a rope) lowers from the base to the ground, a tapering particle tip leading
// it, the dust whirl spinning up before it connects. Death: a cone or wedge first shrinks to a rope, the rope
// stretches, tilts and writhes (rope-out), then lifts off the ground and retreats into the base.
enum class LifeMode { None, Birth, Death, Gone };
struct LifeState { LifeMode mode = LifeMode::None; int phase = 0; float t = 0; };
// Baked stages between neighbouring shapes, from the smaller to the bigger shape; a transition the other way
// runs the same list backwards. Rope <-> wedge has none.
constexpr int kMorphStages = 5;
static const char* const kRopeConeStages[kMorphStages] = {"rope", "ropecone1", "ropecone2", "ropecone3", "cone"};
static const char* const kConeWedgeStages[kMorphStages] = {"cone", "conewedge1", "conewedge2", "conewedge3", "wedge"};

struct ImpInfo { int frames = 0, cols = 0, rows = 0, cw = 0, ch = 0, aw = 0, ah = 0; float halfW = 0, height = 0, loopDeg = 120; };
// Particle wall cloud ring (BuildWallLayout)
struct WallRing { float r, y, size, alpha, light, dark, scud, alive, jit, vjit, life, speed; };
constexpr int kWallEmitters = 12;  // per wall_ring.obj (gen_art.py)

// Particle types of tornado.pss (gen_art.py gen_pss, in order) and their MAX_PARTICLES (pcap.<name> overrides).
enum PType { kPFunnel, kPDust, kPChunks, kPFunnelDirt, kPWall, kPAnvil, kPWallDark, kPScud, kPWisp, kPTypes };
static const char* kPName[kPTypes] = {"funnel", "dust", "chunks", "funnel_dirty", "wallcloud", "anvil", "wallcloud_dark", "scud", "wisp"};
static const float kPCapDef[kPTypes] = {30000, 4000, 6000, 15000, 16000, 4000, 16000, 8000, 20000};
enum PGroup { kGFunnel, kGWall, kGDebris, kGroups };
static const std::vector<int> kGroupTypes[kGroups] = {{kPFunnel, kPFunnelDirt, kPWisp}, {kPWall, kPWallDark, kPScud}, {kPDust, kPChunks}};
static const char* kGroupName[kGroups] = {"funnel", "wall cloud", "dust"};

enum class Tier { None = 0, Card = 1, Full = 2 };
static const char* TierName(Tier t) { return t == Tier::Full ? "full" : t == Tier::Card ? "card" : "off"; }

static bool ReadImpInfo(const fs::path& file, ImpInfo& info) {
    std::ifstream in(file);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string k;
        float v;
        if (!(ls >> k >> v)) continue;
        if (k == "frames") info.frames = int(v);
        else if (k == "cols") info.cols = int(v);
        else if (k == "rows") info.rows = int(v);
        else if (k == "cell_w") info.cw = int(v);
        else if (k == "cell_h") info.ch = int(v);
        else if (k == "atlas_w") info.aw = int(v);
        else if (k == "atlas_h") info.ah = int(v);
        else if (k == "half_width_m") info.halfW = v;
        else if (k == "height_m") info.height = v;
        else if (k == "loop_deg") info.loopDeg = v;
    }
    return info.frames > 0 && info.cols > 0 && info.cw > 0 && info.ch > 0 && info.aw > 0 && info.ah > 0 &&
           info.halfW > 0 && info.height > 0;
}

// ---------------------------------------------------------------- shared card objects
// One OBJ per (stage, segments, width scale, height, overlap, trim, cutoff), loaded once and shared by every
// tornado that wants it. Unused ones are unloaded after tier.card_keep_s.
struct CardObj {
    std::string key, stage, file;
    ImpInfo info;
    int K = 32;
    int serial = 0;
    XPLMObjectRef obj = nullptr;
    bool loading = false, failed = false;
    float idleS = 0;
};
static std::vector<std::unique_ptr<CardObj>> sCards;
static int sCardSerial = 0;
static std::map<std::string, ImpInfo> sBakes;  // stage -> bake info (frames 0 = no bake)
static std::set<std::string> sNoBakeLogged;

static const ImpInfo* BakeInfo(const std::string& stage) {
    auto it = sBakes.find(stage);
    if (it == sBakes.end()) {
        ImpInfo info;
        if (!ReadImpInfo(fs::path(ArtLiveDir()) / ("impostor_" + stage + ".txt"), info)) info = ImpInfo{};
        it = sBakes.emplace(stage, info).first;
    }
    return it->second.frames > 0 ? &it->second : nullptr;
}
static CardObj* FindCard(const std::string& key) {
    for (auto& c : sCards)
        if (c->key == key) return c.get();
    return nullptr;
}

// One OBJ: K strip segments x frames quads. Each segment is moved sideways and tilted (instance datarefs) so
// the strip follows the bent centreline; ANIM_show picks the frame.
// sx: width scale; cardH: strip height (m); ov: segment overlap; topM: wall-cloud trim height (m, <0 none).
static bool WriteImpObj(const fs::path& file, const std::string& stage, const ImpInfo& imp, int K, float sx,
                        float cardH, float ov, float topM, float cutoff) {
    const int F = imp.frames;
    const float hk = cardH / K, halfW = imp.halfW * sx;
    // With the particle wall cloud the strip can stop a little inside it (wallp.funnel_trim)
    int Kw = K;
    float topF = 1.0f;  // cut, as a fraction of the strip height (exact: the last segment is shortened)
    if (topM >= 0) {
        topF = std::clamp(topM / cardH, 0.05f, 1.0f);
        Kw = std::clamp(int(std::ceil(topM / hk)), 1, K);
    }
    std::ostringstream vt;
    int nv = 0;
    std::vector<int> idx;
    for (int k = 0; k < Kw; ++k) {
        // overlap both ways, so the wedge-shaped gaps a bend opens on either side get covered
        const float fk = float(k) / K;
        float f0 = std::max(0.0f, float(k - ov) / K), f1 = std::min({1.0f, float(k + 1 + ov) / K, topF});
        float h0 = (f0 - fk) * cardH, h1 = (f1 - fk) * cardH;  // relative to the segment's pivot
        for (int fr = 0; fr < F; ++fr) {
            int ox = (fr % imp.cols) * imp.cw, oy = (fr / imp.cols) * imp.ch;
            float u0 = (ox + 0.5f) / imp.aw, u1 = (ox + imp.cw - 0.5f) / imp.aw;
            // PNG rows run top-down; X-Plane's v runs bottom-up
            float v0 = 1.0f - (oy + (1.0f - f0) * imp.ch) / imp.ah;
            float v1 = 1.0f - (oy + (1.0f - f1) * imp.ch) / imp.ah;
            char b[256];
            std::snprintf(b, sizeof b,
                          "VT %.2f %.2f 0 0 0 1 %.6f %.6f\nVT %.2f %.2f 0 0 0 1 %.6f %.6f\n"
                          "VT %.2f %.2f 0 0 0 1 %.6f %.6f\nVT %.2f %.2f 0 0 0 1 %.6f %.6f\n",
                          -halfW, h0, u0, v0, halfW, h0, u1, v0, halfW, h1, u1, v1, -halfW, h1, u0, v1);
            vt << b;
            idx.insert(idx.end(), {nv, nv + 1, nv + 2, nv, nv + 2, nv + 3});
            nv += 4;
        }
    }
    std::ofstream f(file);
    if (!f) return false;
    f << "I\n800\nOBJ\n\nTEXTURE impostor_" << stage << ".png\nTEXTURE_NORMAL impostor_" << stage
      << "_nml.png\nGLOBAL_no_shadow\nPOINT_COUNTS " << nv << " 0 0 " << idx.size() << "\n"
      << vt.str();
    size_t i = 0;
    for (; i + 10 <= idx.size(); i += 10) {
        f << "IDX10";
        for (int j = 0; j < 10; ++j) f << ' ' << idx[i + j];
        f << '\n';
    }
    for (; i < idx.size(); ++i) f << "IDX " << idx[i] << '\n';
    // Drawn out to imp.lod_m (the Storm camera sits 60 km out; X-Plane's own default distance for an object
    // this size is unknown). Solid (alpha-tested), never blended: blended pixels hide X-Plane's clouds behind.
    char head[96];
    std::snprintf(head, sizeof head, "ATTR_LOD 0 %.0f\nATTR_no_cull\nATTR_no_blend %.2f\n",
                  std::max(1000.0f, Tune("imp.lod_m", 150000)), cutoff);
    f << head;
    int tri = 0;
    for (int k = 0; k < Kw; ++k) {
        float y = k * hk;
        f << "ANIM_begin\nANIM_trans -5000 " << y << " 0 5000 " << y << " 0 -5000 5000 tornadoxp/imp/x" << k
          << "\nANIM_rotate 0 0 1 -90 90 -90 90 tornadoxp/imp/a" << k << "\n";
        // tornadoxp/imp/reach (fraction of the strip, from the bottom): segments wholly below it are hidden -
        // the funnel lowering to the ground (birth) and lifting off it (death). Last in the list, so it wins.
        char reachHide[96];
        std::snprintf(reachHide, sizeof reachHide, "ANIM_hide %.5f 1000 tornadoxp/imp/reach\n", float(k + 1) / K);
        for (int fr = 0; fr < F; ++fr) {
            f << "ANIM_begin\nANIM_hide -1 100000 tornadoxp/imp/frame\nANIM_show " << fr - 0.5f << ' ' << fr + 0.5f
              << " tornadoxp/imp/frame\n" << reachHide << "TRIS " << tri << " 6\nANIM_end\n";
            tri += 6;
        }
        f << "ANIM_end\n";
    }
    return bool(f);
}

static void CardLoadedCb(XPLMObjectRef obj, void* ref);

static CardObj* MakeCard(const std::string& key, const std::string& stage, const ImpInfo& info, int K, float sx,
                         float cardH, float ov, float topM, float cutoff) {
    auto c = std::make_unique<CardObj>();
    c->key = key;
    c->stage = stage;
    c->info = info;
    c->K = K;
    c->serial = ++sCardSerial;
    c->file = (fs::path(ArtLiveDir()) / ("impostor_c" + std::to_string(c->serial) + ".obj")).string();
    if (!WriteImpObj(c->file, stage, info, K, sx, cardH, ov, topM, cutoff)) {
        Log("Impostor: could not write " + c->file);
        return nullptr;
    }
    c->loading = true;
    XPLMLoadObjectAsync(ArtRelPath(c->file).c_str(), CardLoadedCb, reinterpret_cast<void*>(intptr_t(c->serial)));
    sCards.push_back(std::move(c));
    return sCards.back().get();
}

static void UnloadCards() {
    std::error_code ec;
    for (auto& c : sCards) {
        if (c->obj) XPLMUnloadObject(c->obj);  // loads still in flight are unloaded as they arrive
        fs::remove(c->file, ec);
    }
    sCards.clear();
    sBakes.clear();
    sNoBakeLogged.clear();
}

bool WallParticlesWanted() { return Tune("wallp.enabled", 1) > 0.5f; }

static void SetInstance(XPLMInstanceRef inst, float x, float y, float z, float heading, const float* d) {
    XPLMDrawInfo_t di{};
    di.structSize = sizeof di;
    di.x = x;
    di.y = y;
    di.z = z;
    di.heading = heading;
    XPLMInstanceSetPosition(inst, &di, d);
}

// ---------------------------------------------------------------- one tornado
struct Twister {
    int id = 0;
    std::string label;  // "S3" (feed) or "preview"
    Shape shape = Cone;
    int ef = 3, seed = 7;
    Morph morph;
    LifeState life;
    float tipH = 0;      // height of the funnel's tip above the ground (m); 0 = touching
    float dustMul = 1;   // dust / debris amount
    float leanMul = 1, swayMul = 1, ropeMul = 1;  // rope-out contortion
    float partLife = 0;  // life-cycle particle funnel strength (0..1), over the card or alone
    bool cardOffLife = false;  // card hidden: the particle funnel alone draws the tornado
    float gap = 0;       // how much of the funnel is broken into gaps (rope-out sections)
    float morphVeil = 0;  // particle thickening around a card swap
    // placement
    double lat = 0, lon = 0, elev = 0;
    double bx = 0, by = 0, bz = 0;
    // Tornado base relative to the storm centre (local metres, x east, z south). The funnel leans from its base
    // up to the wall cloud over the storm centre.
    float offX = 0, offZ = 0;
    // tier and instances
    Tier tier = Tier::None;
    float tierHold = 0;
    float camDist = 0;  // m, horizontal, camera to base
    std::vector<XPLMInstanceRef> rings, walls;
    XPLMInstanceRef debris = nullptr;
    std::vector<WallRing> wallRings;
    // card
    bool cardDirty = true;  // shape changed: rebuild the card
    ImpInfo imp;            // bake of the card drawn now
    int impK = 32;          // strip segments of the card drawn now
    std::string impKey;     // bake stage last asked for
    std::string cardKey;    // card object drawn now
    std::string wantKey;    // card object wanted (may still be loading)
    XPLMInstanceRef impInst = nullptr;
    bool impActive = false;  // a bake exists for this stage: the card draws it (else particles alone)
    bool cardHidden = false;
    // animation
    float time = 0, spinDeg = 0, bandSpin = 0, wallPDeg = 0;
    // wall cloud strength 0..1, scaling its puff emission: storms.cpp turns it on only for a storm with a
    // tornado warning (or a tornado still down); off, no new puffs form and the wall thins out as the old ones
    // live out their life. The preview tornado keeps it on.
    float wallMul = 1, wallTarget = 1;
    // derived parameters
    float P_rb = 0, P_rt = 0, P_p = 1, P_flare = 0, P_bulge = 0, P_sway = 0, P_rope = 0, P_seed = 0, P_omega = 1;
    float P_leanX = 0, P_leanZ = 0, P_alpha = 0, P_dustSize = 0, P_f = 1, P_H = 950;
    float P_leanX0 = 0, P_leanZ0 = 0;  // lean before the rope-out stretch (the wall cloud stays on this)
    // particle budget
    float budget[kGroups] = {1, 1, 1};
    float demand[kPTypes] = {};
    // power flash (flash.obj): a burst of pulses near the base; level drives the spill-light steps and the glow
    struct Pulse { float t0, dur, peak; };
    XPLMInstanceRef flashInst = nullptr;
    std::vector<XPLMInstanceRef> flashLights;  // spill-light steps: at the flash when lit, far underground when not
    std::vector<Pulse> pulses;
    float flashT = 0;               // s since the burst started
    float flashX = 0, flashZ = 0;   // where it happens, from the base (local m, x east, z south)
    std::mt19937 flashRng{12345u};
    // road crossings (roads.cpp): the base's path since the last check; cooldown after a flash
    bool roadHave = false;
    double roadLat = 0, roadLon = 0;
    float roadCheckT = 0, flashCool = 0;

    void Say(const std::string& m) const { Log("Tornado " + label + ": " + m); }

    float ShapeVal(const char* key) const {
        if (morph.active) {
            const float a = ShapeValFor(morph.from, key), b = ShapeValFor(morph.to, key);
            return a + (b - a) * std::clamp(morph.t, 0.0f, 1.0f);
        }
        return ShapeValFor(shape, key);
    }
    std::string ImpKey() const {  // which bake the card uses now
        if (morph.active) {
            const bool up = morph.to > morph.from;  // rope < cone < wedge
            const Shape lo = up ? morph.from : morph.to;
            const char* const* list = lo == Rope ? kRopeConeStages : kConeWedgeStages;
            const float pos = up ? morph.t : 1.0f - morph.t;  // position along the small -> big list
            int k = std::clamp(int(std::lround(pos * (kMorphStages - 1))), 0, kMorphStages - 1);
            return list[k];
        }
        return Lower(ShapeName(shape));
    }
    // Funnel radius profile, y = 0 (ground) .. 1 (cloud base). Static per seed so card and particles agree.
    float ProfileR(float y) const {
        float s = std::clamp((y - 0.78f) / 0.22f, 0.0f, 1.0f);
        s = s * s * (3 - 2 * s);
        float r = P_rb + (P_rt - P_rb) * std::pow(std::max(y, 0.0f), P_p) + P_flare * s * s;
        r *= 1.0f + P_bulge * std::sin(y * 11.0f + P_seed * 3.1f) + P_bulge * 0.6f * std::sin(y * 23.0f + P_seed);
        return std::max(r, 1.0f);
    }
    void CenterAt(float y, float t, float& cx, float& cz) const {
        float s = std::sin(kPi * y);
        cx = P_leanX * y + P_sway * s * std::sin(t * 0.21f + P_seed + y * 2.3f) +
             P_rope * s * std::sin(y * 9.0f - t * 0.9f + P_seed);
        cz = P_leanZ * y + P_sway * s * std::cos(t * 0.17f + P_seed * 1.7f + y * 1.9f) +
             P_rope * s * std::cos(y * 7.0f - t * 0.7f + P_seed * 2.0f);
        cx -= offX * y;  // top over the storm centre
        cz -= offZ * y;
    }

    // Derived numbers from shape / EF / seed (cheap; run every frame during a transition).
    void ComputeParams() {
        const int e = std::clamp(ef, 0, 5);
        P_H = Tune("cloud_base", 950);
        P_f = 1.0f + ShapeVal("grow") * (e - 2.5f) * 2.0f;
        P_rb = ShapeVal("rb") * P_f;
        P_rt = ShapeVal("rt") * P_f;
        P_flare = ShapeVal("flare") * P_f;
        P_p = ShapeVal("p");
        P_bulge = ShapeVal("bulge");
        std::mt19937 rng(static_cast<unsigned>(seed) * 9973u + 1u);
        std::uniform_real_distribution<float> U(0.0f, 1.0f);
        float leanAng = kPi + 0.35f + (U(rng) - 0.5f) * 0.9f;  // top trails to the west-north-west
        float lean = ShapeVal("lean");
        P_leanX = std::cos(leanAng) * lean;
        P_leanZ = std::sin(leanAng) * lean;
        P_seed = U(rng) * 10.0f;
        P_sway = ShapeVal("sway") * (0.7f + 0.6f * U(rng));
        P_rope = ShapeVal("rope") * (0.7f + 0.6f * U(rng));
        float rMid = P_rb + (P_rt - P_rb) * std::pow(0.4f, P_p);
        P_omega = std::clamp(kEfWindMs[e] * Tune("spin_factor", 0.5f) / rMid, 0.25f, 2.6f);
        P_alpha = ShapeVal("alpha");
        P_dustSize = ShapeVal("dust_size") * P_f;
        // life cycle: the wall cloud stays on the un-contorted lean; rope-out stretches, tilts and twists the funnel
        P_leanX0 = P_leanX;
        P_leanZ0 = P_leanZ;
        P_leanX *= leanMul;
        P_leanZ *= leanMul;
        P_sway *= swayMul;
        P_rope *= ropeMul;
    }
    void ParamsChanged() {
        ComputeParams();
        cardDirty = true;
    }

    // ---- card
    void DropCard() {
        if (impInst) XPLMDestroyInstance(impInst);
        impInst = nullptr;
        cardKey.clear();
        wantKey.clear();
    }
    void UseCard(const CardObj& c) {
        if (impInst) XPLMDestroyInstance(impInst);
        impInst = XPLMCreateInstance(c.obj, const_cast<const char**>(kImpDrefs));
        imp = c.info;
        impK = c.K;
        cardKey = c.key;
    }
    // Pick the card for the current shape (or transition stage) if its bake exists. keepOld: the old card keeps
    // drawing until the new one arrives (transition swaps, no blank frames).
    void RequestCard(bool keepOld) {
        if (!keepOld) {
            DropCard();
            impActive = false;
        }
        if (tier < Tier::Card || ArtLiveDir().empty() || Tune("imp.enabled", 1) < 0.5f) return;
        const std::string stage = ImpKey();
        impKey = stage;  // don't retry every frame
        const ImpInfo* info = BakeInfo(stage);
        if (!info) {
            if (sNoBakeLogged.insert(stage).second)
                Log("Impostor: no bake for " + stage + (keepOld ? ", keeping the current card" : ", the particle funnel draws it alone"));
            return;
        }
        // everything the OBJ bakes in, rounded so tornadoes that match share one object
        const int K = std::clamp(int(Tune(stage + ".imp_segments", 32)), 4, kImpSegments);
        const float sx = std::round(P_f * Tune("imp.width", 1.0f) * 100.0f) / 100.0f;
        const float cardH = std::max(10.0f, std::round(info->height * P_H / 950.0f));
        // overlap: how far each segment reaches into its neighbours (the thin rope takes more: rope-out bends it hard)
        const float ov = Tune(stage + ".imp_overlap", Tune("imp.overlap", 0.5f));
        const float topM = (WallParticlesWanted() && Tune("wallp.funnel_trim", 0) > 0.5f)
                               ? std::round(P_H - Tune("wallp.lower", 320) + Tune("wallp.funnel_into", 150))
                               : -1.0f;
        const float cutoff = Tune("imp.cutoff", 0.45f);
        char kb[200];
        std::snprintf(kb, sizeof kb, "%s|%d|%.2f|%.0f|%.3f|%.0f|%.2f|%.0f", stage.c_str(), K, sx, cardH, ov, topM, cutoff,
                      Tune("imp.lod_m", 150000));
        CardObj* c = FindCard(kb);
        if (!c) c = MakeCard(kb, stage, *info, K, sx, cardH, ov, topM, cutoff);
        if (!c) {
            if (!impInst) impActive = false;
            return;
        }
        impActive = true;
        wantKey = kb;
        if (c->obj) UseCard(*c);
    }

    // ---- particle wall cloud
    // Shaped like the volumetric look-dev (tools/look/tornado_look.cpp vwall): a rounded lowering whose underside
    // dips toward the middle and whose sides flare up into the X-Plane deck, with ragged scud below. Each ring of
    // 12 emitters (wall_ring.obj) sits at one radius and height; it mixes a light and a dark puff (clean/dirt
    // slots) - dark low and inside, lighter outside and higher, so X-Plane's own lighting does the rest.
    void BuildWallLayout() {
        wallRings.clear();
        const float R = Tune("wallp.radius", 1000), lower = Tune("wallp.lower", 320), rimUp = Tune("wallp.rim_up", 110);
        const float top = Tune("wallp.top", -40), puff = std::max(20.0f, Tune("wallp.puff", 280));
        const float cov = Tune("wallp.coverage", 4.0f), alpha = Tune("wallp.alpha", 0.9f);
        const float lifeS = std::max(2.0f, Tune("wallp.life", 20));
        // Puffs fly straight (X-Plane particles have no orbit), so give each ring the speed of a solid turn.
        const float omega = Tune("wallp.rpm", 0.2f) * 2.0f * kPi / 60.0f;
        const float yc = P_H - lower, yr = yc + rimUp, yt = P_H + top;
        auto under = [&](float f) { return yc + rimUp * f * f; };
        auto sideR = [&](float y) {
            float t = std::clamp((y - yr) / std::max(1.0f, yt - yr), 0.0f, 1.0f);
            return R * (0.92f + 0.08f * std::sqrt(t)) * (1.0f + 0.12f * t * t);
        };
        auto add = [&](float r, float y, float size, float light, bool scud, float a, float c, float lf, float vj) {
            const float spd = omega * r * (scud ? 0.8f : 1.0f);
            WallRing w{};
            w.r = r;
            w.y = y;
            w.size = size;
            w.alpha = a;
            w.light = scud ? 0.0f : light;
            w.dark = scud ? 0.0f : 1.0f - light;
            w.scud = scud ? 1.0f : 0.0f;
            w.alive = c * std::max(2.0f, 2.0f * kPi * r / size) * 2.0f;  // ~two layers of puffs around the ring
            w.jit = size * 0.6f;
            w.vjit = vj;
            w.life = lf;
            w.speed = spd;
            wallRings.push_back(w);
        };
        // underside: two layers of big dark puffs; the lower one's bottoms make the base, dipping to the middle
        for (float f : {0.12f, 0.38f, 0.6f, 0.8f})
            add(R * f, under(f) + 0.3f * puff, puff * 1.2f, 0.15f, false, alpha, cov, lifeS, 25);
        for (float f : {0.25f, 0.55f, 0.78f})
            add(R * f, under(f) + 0.85f * puff, puff * 1.2f, 0.1f, false, alpha, cov * 0.7f, lifeS, 40);
        // rounded rim
        add(R * 0.97f, yr + 0.25f * puff, puff, 0.3f, false, alpha, cov, lifeS, 30);
        // sides, lighter as they rise toward the base; the top ring is fainter so it melts into the base's colour
        const float dy = std::max(20.0f, Tune("wallp.step", 75));
        const bool interior = Tune("wallp.interior", 1) > 0.5f;
        for (float y = yr + dy; y <= yt + 1.0f; y += dy) {
            float t = (y - yr) / std::max(1.0f, yt - yr);
            float a = alpha * (y > yt - dy + 1.0f ? 0.7f : 1.0f);
            add(sideR(y) - 0.3f * puff, y, puff, 0.35f + 0.55f * t, false, a, cov, lifeS, dy * 0.5f);
            if (interior) add(sideR(y) * 0.6f, y, puff * 1.3f, 0.2f + 0.3f * t, false, a, cov * 0.5f, lifeS, dy * 0.6f);
        }
        // scud: ragged puffs under the base that rise, grow and dissolve
        if (Tune("wallp.scud", 1) > 0.5f) {
            const float sp = Tune("wallp.scud_puff", 120), sa = Tune("wallp.scud_alpha", 0.5f);
            const float sc = Tune("wallp.scud_coverage", 1.0f), sl = std::max(2.0f, Tune("wallp.scud_life", 20));
            for (int k = 0; k < 4; ++k) {
                float f = 0.35f + 0.21f * k;
                add(R * f, under(f) - 50 - 20 * k, sp, 0, true, sa, sc, sl, 40);
            }
        }
    }

    // ---- instances (by tier)
    void DestroyParticles(bool ringsToo, bool wallsToo, bool debrisToo) {
        if (ringsToo) {
            for (auto i : rings) XPLMDestroyInstance(i);
            rings.clear();
        }
        if (wallsToo) {
            for (auto i : walls) XPLMDestroyInstance(i);
            walls.clear();
            wallRings.clear();
        }
        if (debrisToo && debris) {
            XPLMDestroyInstance(debris);
            debris = nullptr;
        }
    }
    void DestroyFlash() {
        if (flashInst) XPLMDestroyInstance(flashInst);
        flashInst = nullptr;
        for (auto i : flashLights) XPLMDestroyInstance(i);
        flashLights.clear();
    }
    void DestroyInstances() {
        DestroyParticles(true, true, true);
        DestroyFlash();
        DropCard();
        impActive = false;
        cardDirty = true;
        tier = Tier::None;
    }
    // full: rings + wall + debris + card; card: wall + card (+ debris with tier.card_debris); none: nothing
    void ApplyTier(Tier want) {
        const bool full = want == Tier::Full, card = want >= Tier::Card;
        const bool wantDebris = full || (card && Tune("tier.card_debris", 0) > 0.5f);
        const bool wantWalls = card && WallParticlesWanted();
        DestroyParticles(!full, !wantWalls, !wantDebris);
        auto funnel = static_cast<XPLMObjectRef>(ArtFunnelObj());
        auto debrisObj = static_cast<XPLMObjectRef>(ArtDebrisObj());
        auto wall = static_cast<XPLMObjectRef>(ArtWallObj());
        if (full && rings.empty() && funnel) {
            const int n = std::clamp(int(Tune("funnel.rings", 40)), 4, 120);
            for (int k = 0; k < n; ++k) rings.push_back(XPLMCreateInstance(funnel, kInstanceDrefs));
        }
        if (wantWalls && walls.empty() && wall) {
            BuildWallLayout();
            for (size_t k = 0; k < wallRings.size(); ++k) walls.push_back(XPLMCreateInstance(wall, kInstanceDrefs));
        }
        if (wantDebris && !debris && debrisObj) debris = XPLMCreateInstance(debrisObj, kInstanceDrefs);
        auto flashObj = static_cast<XPLMObjectRef>(ArtFlashObj());
        if (card && !flashInst && flashObj) flashInst = XPLMCreateInstance(flashObj, kFlashDrefs);
        auto lightObj = static_cast<XPLMObjectRef>(ArtFlashLightObj());
        if (card && flashLights.empty() && lightObj && Tune("flash.lights", 1) > 0.5f) {
            static const char* kNoDrefs[] = {nullptr};
            const int n = std::clamp(int(Tune("flash.light_steps", 4)), 1, 16);
            for (int k = 0; k < n; ++k) flashLights.push_back(XPLMCreateInstance(lightObj, kNoDrefs));
        }
        if (!card) DestroyFlash();
        if (!card) {
            DropCard();
            impActive = false;
        } else if (tier < Tier::Card) {
            cardDirty = true;
        }
        tier = want;
    }
    void Rebuild() {  // after an art reload
        const Tier w = tier;
        DestroyInstances();
        ApplyTier(w);
    }

    // ---- life cycle
    void LifeReset() {
        life = LifeState{};
        tipH = 0.0f;
        dustMul = 1.0f;
        leanMul = swayMul = ropeMul = 1.0f;
        partLife = 0.0f;
        cardOffLife = false;
        gap = 0.0f;
    }
    void StartTransitionInternal(Shape from, Shape to) {
        if (std::abs(int(to) - int(from)) != 1) {  // only neighbours (rope <-> cone, cone <-> wedge)
            Say(std::string("no transition animation from ") + ShapeName(from) + " to " + ShapeName(to));
            return;
        }
        morph.active = true;
        morph.from = from;
        morph.to = to;
        morph.t = 0.0f;
        morph.dur = std::max(5.0f, Tune("morph.seconds", 60));
        if (shape != from) {  // start from the 'from' shape
            shape = from;
            ParamsChanged();
        }
        Say(std::string("transition ") + ShapeName(from) + " -> " + ShapeName(to) + " over " +
            std::to_string(int(morph.dur)) + " s");
    }
    // Per frame: run the birth / death timeline (stage lengths in tornado.cfg, life.*). Spin pause pauses it.
    void LifeUpdate(float dt) {
        if (life.mode == LifeMode::None || life.mode == LifeMode::Gone) return;
        if (!gState.spinPaused) life.t += dt;
        const float top = P_H * 1.1f;  // tip this high = funnel wholly inside the cloud base
        // Birth and rope-out are drawn by the particle funnel alone (full tier; the card with its reach cut in
        // the card tier); the card only takes over / hands over in between, each swap hidden under particles.
        if (life.mode == LifeMode::Birth) {
            if (life.phase == 0) {  // lowering from the base; the dust whirl starts before it connects
                const float T = std::max(1.0f, Tune("life.descent_s", 40));
                tipH = top * (1.0f - Ease(life.t / T));
                dustMul = Ease((Tune("life.dust_start", 0.55f) * P_H - tipH) / std::max(1.0f, Tune("life.dust_start", 0.55f) * P_H));
                cardOffLife = true;
                partLife = 1.0f;
                gap = 0.0f;
                if (life.t >= T) { life.phase = 1; life.t = 0; Say("touchdown"); }
            } else if (life.phase == 1) {  // touchdown: dust settles at full strength, still particles only
                tipH = 0.0f;
                dustMul = std::max(dustMul, Ease(life.t / 3.0f));
                if (life.t >= 3.0f) { life.phase = 2; life.t = 0; }
            } else {  // hand over: the card appears behind the dense particles, then the particles fade out
                const float T = std::max(0.5f, Tune("life.handoff_s", 6));
                cardOffLife = false;
                partLife = 1.0f - Ease(life.t / T);
                dustMul = 1.0f;
                if (life.t >= T) LifeReset();
            }
        } else if (life.mode == LifeMode::Death) {
            if (life.phase == 0) {  // a cone or wedge shrinks to a rope first, one transition at a time
                if (!morph.active) {
                    if (shape == Rope) { life.phase = 1; life.t = 0; }
                    else StartTransitionInternal(shape, Shape(int(shape) - 1));
                }
            } else if (life.phase == 1) {  // take over: particles thicken over the card, then the card goes
                const float T = std::max(0.5f, Tune("life.handoff_s", 6));
                partLife = Ease(life.t / T);
                if (life.t >= T) {
                    cardOffLife = true;
                    life.phase = 2;
                    life.t = 0;
                    Say("roping out");
                }
            } else if (life.phase == 2) {  // rope-out: stretch, tilt and writhe, break into sections, dust thins
                const float T = std::max(1.0f, Tune("life.ropeout_s", 40)), x = Ease(life.t / T);
                leanMul = 1.0f + (Tune("life.ropeout_lean", 2.2f) - 1.0f) * x;
                swayMul = 1.0f + (Tune("life.ropeout_sway", 2.5f) - 1.0f) * x;
                ropeMul = 1.0f + (Tune("life.ropeout_twist", 1.5f) - 1.0f) * x;
                gap = Tune("life.gaps", 0.5f) * x;
                dustMul = 1.0f - 0.6f * x;
                ComputeParams();
                if (life.t >= T) { life.phase = 3; life.t = 0; Say("lifting"); }
            } else {  // lift: the broken rope retreats from the ground into the base
                const float T = std::max(1.0f, Tune("life.lift_s", 25));
                tipH = top * Ease(life.t / T);
                gap = Tune("life.gaps", 0.5f) + 0.15f * Ease(life.t / T);
                dustMul = 0.4f * (1.0f - Ease(life.t / (0.4f * T)));
                if (life.t >= T) {
                    life.mode = LifeMode::Gone;
                    tipH = 1e6f;
                    dustMul = 0.0f;
                    partLife = 0.0f;
                    Say("has lifted");
                }
            }
        }
    }
    void StartBirth() {
        morph.active = false;
        LifeReset();
        life.mode = LifeMode::Birth;
        tipH = P_H * 1.1f;
        dustMul = 0.0f;
        cardOffLife = true;
        partLife = 1.0f;
        if (shape != Rope) {  // a tornado is born as a rope
            shape = Rope;
            ParamsChanged();
        } else {
            ComputeParams();
        }
        Say("birth - the funnel lowers to the ground");
    }
    void StartDeath() {
        if (life.mode == LifeMode::Gone) return;
        morph.active = false;
        LifeReset();
        ComputeParams();
        life.mode = LifeMode::Death;
        Say("death - shrinking to a rope, then roping out");
    }
    void SetGone() {  // lifted: nothing on the ground (the wall cloud stays)
        morph.active = false;
        LifeReset();
        life.mode = LifeMode::Gone;
        tipH = 1e6f;
        dustMul = 0.0f;
        partLife = 0.0f;
        cardOffLife = true;
    }
    float DeathProgress() const {
        if (life.mode == LifeMode::Gone) return 1.0f;
        if (life.mode != LifeMode::Death) return 0.0f;
        if (life.phase == 2) return 0.7f * Ease(life.t / std::max(1.0f, Tune("life.ropeout_s", 40)));
        if (life.phase == 3) return 0.7f + 0.3f * Ease(life.t / std::max(1.0f, Tune("life.lift_s", 25)));
        return 0.0f;
    }

    // ---- power flash: 2-5 pulses of random length and strength with short dark gaps; sometimes the last one is a
    // long arcing glow. Happens a little off the funnel's centre, on the ground.
    // atRoad: placed by the caller (px, pz = local metres from the base, x east, z south), else a random spot
    // around the funnel. Returns false if there is nothing to draw it with.
    bool StartFlash(bool atRoad = false, float px = 0, float pz = 0) {
        if (Tune("flash.enabled", 1) < 0.5f) return false;
        if (!flashInst) {
            if (!atRoad) Say("power flash: no flash object (3-D tier off, or flash.obj missing)");
            return false;
        }
        std::uniform_real_distribution<float> U(0.0f, 1.0f);
        const int nMin = std::max(1, int(Tune("flash.pulses_min", 2))), nMax = std::max(nMin, int(Tune("flash.pulses_max", 5)));
        const int n = nMin + std::min(nMax - nMin, int(U(flashRng) * (nMax - nMin + 1)));
        const float pMin = Tune("flash.pulse_min_s", 0.06f), pMax = Tune("flash.pulse_max_s", 0.35f);
        const float gapMax = Tune("flash.gap_max_s", 0.45f);
        pulses.clear();
        flashT = 0.0f;
        float t = 0.0f;
        for (int i = 0; i < n; ++i) {
            const float u = U(flashRng);
            Pulse p{t, pMin + (pMax - pMin) * u * u, 0.35f + 0.65f * U(flashRng)};
            if (i == n - 1 && U(flashRng) < Tune("flash.long_chance", 0.4f)) {
                p.dur *= 2.5f + 1.5f * U(flashRng);
                p.peak = 1.0f;
            }
            if (i == 0) p.peak = std::max(p.peak, 0.8f);  // it starts with a bang
            pulses.push_back(p);
            t += p.dur + 0.03f + gapMax * U(flashRng);
        }
        // whole burst (start of the first pulse to the end of the last) at most flash.max_s: squeeze it in proportion
        const float end = pulses.back().t0 + pulses.back().dur, maxS = Tune("flash.max_s", 0.5f);
        if (maxS > 0.0f && end > maxS) {
            const float k = maxS / end;
            for (Pulse& p : pulses) {
                p.t0 *= k;
                p.dur *= k;
            }
        }
        t = pulses.back().t0 + pulses.back().dur;
        if (atRoad) {
            flashX = px;
            flashZ = pz;
        } else {
            const float a = 2.0f * kPi * U(flashRng);
            const float r = P_rb + Tune("flash.offset_m", 60) * U(flashRng);
            flashX = std::cos(a) * r;
            flashZ = std::sin(a) * r;
        }
        char b[140];
        std::snprintf(b, sizeof b, "power flash%s: %d pulses over %.2f s, %.0f m from the centre", atRoad ? " (road)" : "",
                      n, t, std::hypot(flashX, flashZ));
        Say(b);
        return true;
    }

    // Every flash.road_check_s: did the base cross a road since the last check? flash.road_chance of a flash where
    // the funnel's edge meets the road, then flash.cooldown_s without one. Only while the funnel touches the ground.
    void RoadCheck(float dt) {
        flashCool = std::max(0.0f, flashCool - dt);
        const bool down = life.mode != LifeMode::Gone && tipH <= 1.0f;
        if (!down || Tune("flash.roads", 1) < 0.5f) {
            roadHave = false;
            return;
        }
        if (!roadHave) {
            roadHave = true;
            roadLat = lat;
            roadLon = lon;
            roadCheckT = 0;
            return;
        }
        roadCheckT += dt;
        if (roadCheckT < Tune("flash.road_check_s", 0.25f)) return;
        roadCheckT = 0;
        const double kx = 111320.0 * std::cos(lat * kPi / 180.0), ky = 110540.0;
        const double moved = std::hypot((lon - roadLon) * kx, (lat - roadLat) * ky);
        if (moved < 0.5) return;  // hasn't moved: keep the old start point
        const double fromLat = roadLat, fromLon = roadLon;
        roadLat = lat;
        roadLon = lon;
        if (moved > 500.0) return;  // a jump (snap, new position): not a path
        double cLat, cLon;
        float dE, dN;
        int sub;
        if (!RoadsCrossing(fromLat, fromLon, lat, lon, cLat, cLon, dE, dN, sub)) return;
        std::uniform_real_distribution<float> U(0.0f, 1.0f);
        if (flashCool > 0.0f) return;
        if (U(flashRng) >= Tune("flash.road_chance", 0.5f)) {
            char b[80];
            std::snprintf(b, sizeof b, "crossed a road (type %d), no flash this time", sub);
            Say(b);
            return;
        }
        // where the funnel's edge meets the road, on either side
        const float side = U(flashRng) < 0.5f ? -1.0f : 1.0f;
        const float along = side * (P_rb + Tune("flash.offset_m", 60) * U(flashRng));
        const float cx = float((cLon - lon) * kx), cn = float((cLat - lat) * ky);
        if (StartFlash(true, cx + dE * along, -(cn + dN * along))) flashCool = Tune("flash.cooldown_s", 5);
    }
    float FlashLevel() const {
        const float decay = std::max(0.01f, Tune("flash.decay_s", 0.12f));
        float lv = 0.0f;
        for (const Pulse& p : pulses) {
            if (flashT < p.t0) continue;
            const float u = flashT - p.t0;
            // lit: a fast flicker around the peak (arcing); then a quick fade
            const float v = u < p.dur ? p.peak * (0.8f + 0.2f * std::sin(u * 70.0f + p.t0 * 13.0f))
                                      : p.peak * std::exp(-(u - p.dur) / decay);
            lv = std::max(lv, v);
        }
        return lv;
    }
    void FlashStep(float dt) {
        if (pulses.empty()) return;
        flashT += dt;
        const Pulse& last = pulses.back();
        if (flashT > last.t0 + last.dur + 6.0f * Tune("flash.decay_s", 0.12f)) pulses.clear();
    }
    void DrawFlash() {
        if (!flashInst) return;
        const float lv = pulses.empty() ? 0.0f : FlashLevel();
        const float sMin = Tune("flash.size_min", 0.5f);
        float d[2];
        d[0] = lv > 0.02f ? Tune("flash.glow_rate", 150) * lv : 0.0f;            // glow particles per second
        d[1] = Tune("flash.glow_size", 150) * (sMin + (1.0f - sMin) * lv);       // glow puff size (m)
        SetInstance(flashInst, float(bx + flashX), float(by), float(bz + flashZ), 0.0f, d);
        // spill light: step k lit from level (k + 0.5) / n; unlit steps wait far underground (X-Plane ignores
        // ANIM_show on lights in instanced objects)
        const int n = int(flashLights.size());
        for (int k = 0; k < n; ++k) {
            const bool lit = lv >= (k + 0.5f) / n;
            SetInstance(flashLights[k], float(bx + flashX), float(lit ? by : by - 20000.0), float(bz + flashZ), 0.0f,
                        d);  // (no datarefs: the data is not read)
        }
    }

    // ---- per frame, every tier: transition, life cycle, spin timers
    void Step(float dt) {
        FlashStep(dt);
        morphVeil = 0.0f;
        if (morph.active) {
            if (!gState.spinPaused) morph.t += dt / std::max(1.0f, morph.dur);
            if (morph.t >= 1.0f) {
                morph.active = false;
                shape = morph.to;
                Say(std::string("now a ") + ShapeName(morph.to));
            }
            ComputeParams();
            if (morph.active) {
                // seconds to the nearest card swap (swaps sit halfway between stages)
                float toSwap = 1e9f;  // ('near' is a Windows macro)
                for (int k = 0; k < kMorphStages - 1; ++k)
                    toSwap = std::min(toSwap, std::fabs(morph.t - (k + 0.5f) / (kMorphStages - 1)) * morph.dur);
                const float v0 = Tune("morph.veil_full_s", 1.5f), v1 = Tune("morph.veil_s", 6.0f);
                float x = std::clamp((v1 - toSwap) / std::max(0.1f, v1 - v0), 0.0f, 1.0f);
                morphVeil = Tune("morph.veil", 1.0f) * x * x * (3 - 2 * x);
            }
        }
        LifeUpdate(dt);
        {
            const float rate = dt / std::max(1.0f, Tune("wallp.fade_s", 15));
            wallMul = wallTarget > wallMul ? std::min(wallTarget, wallMul + rate) : std::max(wallTarget, wallMul - rate);
        }
        if (!gState.spinPaused) {
            time += dt;
            spinDeg -= P_omega * dt * 57.29578f;  // emitter rings: heading, negative = counter-clockwise
            bandSpin = std::fmod(bandSpin + P_omega * dt * 57.29578f, 360.0f);  // ANIM_rotate: positive = counter-clockwise
            if (spinDeg < -360.0f) spinDeg += 360.0f;
            wallPDeg = std::fmod(wallPDeg - Tune("wallp.rpm", 0.2f) * 6.0f * dt, 360.0f);  // same sense as the funnel rings
        }
    }

    // ---- card requests (tier card and up): shape changes, transition stage swaps
    void Cards() {
        if (tier < Tier::Card) return;
        if (cardDirty) {
            cardDirty = false;
            RequestCard(false);
        } else if (impActive && ImpKey() != impKey) {
            RequestCard(true);
        }
    }

    // ---- per frame: place the instances
    void Draw(const XPLMCameraPosition_t& cam) {
        for (float& d : demand) d = 0.0f;
        if (tier == Tier::None) return;
        const bool full = tier == Tier::Full;
        // --- close range: the camera-facing card looks flat up close, so near the funnel it is swapped for the
        // 3-D particle funnel. Distance is from the funnel's wall at camera height (fair for every shape).
        float lodNear = 0.0f;  // 0 = card only, 1 = particle funnel fully in
        if (impActive && full) {
            const float yc = std::clamp(float(cam.y - by) / P_H, 0.0f, 1.0f);
            float ax, az;
            CenterAt(yc, time, ax, az);
            const float dx = float(cam.x - (bx + ax)), dz = float(cam.z - (bz + az));
            // per shape, measured from the funnel's axis like the preview panel's "km out" (user, 2026-12-01)
            const std::string sh = Lower(ShapeName(shape));
            const float defNear = shape == Rope ? 200.0f : shape == Cone ? 400.0f : 700.0f;
            const float dist = std::sqrt(dx * dx + dz * dz);
            const float lnear = Tune(sh + ".lod_near", defNear);
            const float lfar = lnear + Tune("lod.fade", 300), lback = lnear + Tune("lod.slack", 100);
            lodNear = std::clamp((lfar - dist) / std::max(1.0f, lfar - lnear), 0.0f, 1.0f);
            // By default the card stays up behind the particles (user, 2026-12-01), except the rope, too thin to
            // need it: particle funnel only up close (user, 2026-12-01)
            if (Tune(sh + ".lod_hide_card", shape == Rope ? 1.0f : Tune("lod.hide_card", 0)) < 0.5f) cardHidden = false;
            else if (dist < lnear) cardHidden = true;
            else if (dist > lback) cardHidden = false;
        } else {
            cardHidden = false;
        }
        // particles alone draw birth / rope-out only where there are particle rings (full tier); in the card tier
        // the card draws it, cut below the funnel's tip
        const bool particlesAlone = cardOffLife && full && !rings.empty();

        // --- volumetric impostor: face the camera, bend with the centreline, pick the spin frame
        if (impInst) {
            const float dx = float(cam.x - bx), dz = float(cam.z - bz);
            const float hdg = std::atan2(dx, -dz) * 57.29578f - 180.0f;  // the strip's front (+Z) faces the camera
            const float ch = std::cos(hdg / 57.29578f), shh = std::sin(hdg / 57.29578f);
            // dataref layout is fixed for the maximum: frame, x0..x63, a0..a63, reach; only the first K are used
            const int K = impK;
            float data[2 + 2 * kImpSegments] = {};
            const float loop = std::max(1.0f, imp.loopDeg);
            const float phase = std::fmod(bandSpin, loop) / loop;
            data[0] = float(int(phase * imp.frames) % std::max(1, imp.frames));
            const float cardH = imp.height * P_H / 950.0f, hk = cardH / K, aSign = Tune("imp.tilt_sign", 1);
            float lat_[kImpSegments + 1];
            for (int k = 0; k <= K; ++k) {
                float cx, cz;
                CenterAt(std::min(1.0f, float(k) / K * cardH / P_H), time, cx, cz);
                lat_[k] = cx * ch + cz * shh;  // sideways offset as the camera sees it
            }
            // Cap the slope between neighbours (a rigid segment tilted past ~45 deg no longer reaches the next one).
            // Soft (tanh), and BEFORE the smoothing, which then rounds every corner off.
            {
                const float maxStep = std::max(1.0f, Tune("imp.max_slope", 1.0f) * hk);
                float prevRaw = lat_[0];
                for (int k = 1; k <= K; ++k) {
                    const float raw = lat_[k];
                    lat_[k] = lat_[k - 1] + maxStep * std::tanh((raw - prevRaw) / maxStep);
                    prevRaw = raw;
                }
            }
            // Soften the joints: neighbour-averaging passes spread each bend over several segments.
            const int passes = std::clamp(int(Tune("imp.smooth", 3)), 0, 20);
            for (int p = 0; p < passes; ++p) {
                float prev = lat_[0];
                for (int k = 1; k < K; ++k) {
                    const float cur = lat_[k];
                    lat_[k] = 0.25f * prev + 0.5f * cur + 0.25f * lat_[k + 1];
                    prev = cur;
                }
            }
            for (int k = 0; k < K; ++k) {
                data[1 + k] = lat_[k];
                data[1 + kImpSegments + k] = -aSign * std::atan((lat_[k + 1] - lat_[k]) / hk) * 57.29578f;
            }
            // life cycle: hide the strip below the funnel's tip (height above ground -> fraction of the sunk strip)
            // (the OBJ hides a segment for reach in [its top fraction, 1000]: anything above 1000 would show it all
            // again - a lifted / not-yet tornado, tipH 1e6, showed a whole funnel at card distance, 2026-12-05)
            data[1 + 2 * kImpSegments] =
                life.mode == LifeMode::None ? 0.0f
                : life.mode == LifeMode::Gone || particlesAlone ? 999.0f  // nothing, or particles alone (birth, rope-out, lift)
                : std::clamp((tipH + Tune("imp.sink", 40)) / cardH, 0.0f, 999.0f);
            XPLMDrawInfo_t di{};
            di.structSize = sizeof di;
            di.x = float(bx);
            // sunk a little: the bake fades the funnel's bottom out, and underground the terrain hides that
            di.y = float(by) - Tune("imp.sink", 40) + (gState.showFunnel && !cardHidden ? 0.0f : -100000.0f);
            di.z = float(bz);
            di.heading = hdg;
            XPLMInstanceSetPosition(impInst, &di, data);
        }

        // --- particle rings
        const int nRings = static_cast<int>(rings.size());
        if (nRings > 0) {
            const float dy = P_H / nRings;
            const float plife = std::clamp(Tune("funnel.life_per_omega", 1.0f) / P_omega, Tune("funnel.life_min", 1.5f),
                                           Tune("funnel.life_max", 5.0f));
            const float puffR = Tune("funnel.puff_r", 0.75f), puffDy = Tune("funnel.puff_dy", 0.9f);
            const float minSize = Tune("funnel.min_size", 6), maxSize = Tune("funnel.max_size", 350);
            const float coverage = Tune("funnel.coverage", 8.0f), wallK = Tune("funnel.wall", 0.95f);
            const float jit = Tune("funnel.jitter", 0.06f), dirtTop = Tune("funnel.dirt_top", 0.3f);
            for (int k = 0; k < nRings; ++k) {
                float y = (k + 0.5f) / nRings;
                float r = ProfileR(y);
                // life cycle: nothing below the funnel's tip; just around it a tapering particle tip
                int tip = 0;  // 0 normal, 1 tip band (full, tapered), -1 below the tip (off)
                if (life.mode != LifeMode::None) {
                    const float ym = y * P_H, tipLen = Tune("life.tip_len", 70), tipUp = Tune("life.tip_up", 35);
                    if (ym < tipH - tipLen) tip = -1;
                    else if (ym < tipH + tipUp) {
                        tip = 1;
                        r *= 0.2f + 0.8f * std::clamp((ym - (tipH - tipLen)) / tipLen, 0.0f, 1.0f);
                    }
                }
                float cx, cz;
                CenterAt(y, time, cx, cz);
                // life-cycle look (birth, rope-out): wispy, the top split into strands twisting up into the base,
                // and - as it dies - gaps opening and drifting along it so it breaks into sections
                float wisp = 0.0f, keep = 1.0f;
                const bool lifeLook = life.mode != LifeMode::None && partLife > 0.0f && tip >= 0;
                if (lifeLook) {
                    wisp = std::clamp(Tune("life.wisp", 0.6f), 0.0f, 1.0f);
                    const float ys = Tune("life.strand_start", 0.7f);
                    if (y > ys) {
                        const int nStr = std::clamp(int(Tune("life.strands", 3)), 1, 6);
                        const float s = (y - ys) / std::max(0.05f, 1.0f - ys);
                        const float spread = Tune("life.strand_spread", 1.2f) * r * s;
                        const float a = 2.0f * kPi * float(k % nStr) / nStr +
                                        y * P_H / std::max(10.0f, Tune("life.strand_twist_m", 140)) + time * 0.25f;
                        cx += std::cos(a) * spread;
                        cz += std::sin(a) * spread;
                        r *= 1.0f - (1.0f - Tune("life.strand_r", 0.35f)) * s;  // the strands thin as they rise
                    }
                    if (gap > 0.0f) {
                        const float g = 0.5f + 0.35f * std::sin(2.0f * kPi * y * 3.1f - time * 0.7f + P_seed) +
                                        0.15f * std::sin(2.0f * kPi * y * 7.3f + time * 1.3f);
                        const float x = std::clamp((g - (gap - 0.06f)) / 0.12f, 0.0f, 1.0f);
                        keep = x * x * (3 - 2 * x);
                    }
                }
                float size = std::clamp(std::max(puffR * r, puffDy * dy), minSize, maxSize);
                float alive = std::max(6.0f, coverage * 2.0f * kPi * r * dy / (size * size * 0.6f));
                float alpha = P_alpha;
                if (y > 0.85f) alpha *= 1.0f - 0.7f * (y - 0.85f) / 0.15f;
                float dirt = std::clamp(1.0f - y / std::max(dirtTop, 0.01f), 0.0f, 1.0f);
                InstanceData d{};
                d.radius = r * wallK;
                // close-range particle funnel, faded in by distance - or by a transition's card swap
                float pf = std::max(lodNear, morphVeil);
                if (life.mode != LifeMode::None) pf = tip < 0 ? 0.0f : std::max({pf, partLife, tip > 0 ? 1.0f : 0.0f});
                if (impActive) alpha *= Tune("lod.alpha", 1.0f) * pf;
                // per emitter: funnel_ring.obj has 8
                const float aliveNow = gState.showFunnel && (!impActive || pf > 0.0f) ? keep * alive : 0.0f;
                d.emit = budget[kGFunnel] * aliveNow / plife / 8.0f;
                // orbital speed, capped so a puff sweeps no more than its intended arc in one life
                d.speed = std::min({P_omega * r, Tune("funnel.life_per_omega", 0.6f) * r / plife, 120.0f});
                d.jitter = r * jit + 1.0f;
                d.vjitter = dy * 0.6f;
                d.size = size;
                d.alpha = alpha;
                d.life = plife;
                d.clean = (1.0f - wisp) * (1.0f - dirt);
                d.dirt = (1.0f - wisp) * dirt;
                d.scud = wisp;  // the funnel emitter's third puff: soft wisps that shed and drift
                demand[kPFunnel] += aliveNow * d.clean;
                demand[kPFunnelDirt] += aliveNow * d.dirt;
                demand[kPWisp] += aliveNow * d.scud;
                SetInstance(rings[k], float(bx + cx), float(by + y * P_H), float(bz + cz), spinDeg + k * 37.0f,
                            reinterpret_cast<const float*>(&d));
            }
        }

        // --- particle wall cloud: lowered, slowly turning rings of puffs under the cloud base
        const int W = int(walls.size());
        if (W > 0 && W == int(wallRings.size())) {
            const float cut = std::clamp((P_H - Tune("wallp.lower", 320)) / P_H, 0.0f, 1.0f);
            // on the funnel's plain lean (no sway, no rope-out stretch): the wall cloud doesn't wander
            // over the storm centre (the tornado itself wanders around under it)
            const float cx = P_leanX0 * cut - offX, cz = P_leanZ0 * cut - offZ;
            for (int i = 0; i < W; ++i) {
                const WallRing& w = wallRings[i];
                InstanceData d{};
                d.radius = w.r;
                d.emit = budget[kGWall] * w.alive / w.life / kWallEmitters * wallMul;
                d.speed = w.speed;
                d.jitter = w.jit;
                d.vjitter = w.vjit;
                d.size = w.size;
                d.alpha = w.alpha;
                d.life = w.life;
                d.clean = w.light;
                d.dirt = w.dark;
                d.scud = w.scud;
                demand[kPWall] += w.alive * w.light * wallMul;
                demand[kPWallDark] += w.alive * w.dark * wallMul;
                demand[kPScud] += w.alive * w.scud * wallMul;
                SetInstance(walls[i], float(bx + cx), float(by + w.y), float(bz + cz), wallPDeg + i * 29.0f,
                            reinterpret_cast<const float*>(&d));
            }
        }

        // --- debris skirt
        if (debris) {
            const int e = std::clamp(ef, 0, 5);
            // A skirt hugging the funnel's base: its near half covers the card's straight bottom edge and its round
            // shape gives the base a 3-D footprint. Puffs grow with the funnel.
            float size = std::max(P_dustSize * Tune("debris.size_mul", 0.6f), P_rb * Tune("debris.size_per_rb", 0.5f));
            InstanceData d{};
            d.radius = P_rb * Tune("debris.radius_mul", 1.1f) + 10.0f;
            const bool debrisOn = gState.showDebris && (!impActive || Tune("imp.debris_particles", 1) > 0.5f);
            // Just enough puffs to cover the ring a few layers deep. Stronger tornadoes kick up more.
            const float dlife = Tune("debris.life", 6.0f) + Tune("debris.life_per_ef", 0.8f) * e;
            const float around = std::max(8.0f, 2.0f * kPi * d.radius / std::max(1.0f, size));
            const float alive = Tune("debris.coverage", 6.0f) * around * 3.0f * (0.5f + 0.2f * e);
            const float aliveNow = debrisOn ? dustMul * alive : 0.0f;
            d.emit = budget[kGDebris] * aliveNow / std::max(1.0f, dlife) / 8.0f;  // per emitter (8 per ring)
            d.speed = kEfWindMs[e] * Tune("debris.speed_mul", 0.35f);
            d.jitter = P_rb * Tune("debris.jitter_mul", 0.2f) + 5.0f;
            d.vjitter = size * 0.3f;
            d.size = size;
            d.alpha = Tune("debris.alpha", 0.5f);
            d.life = dlife;
            d.clean = 1.0f;
            d.dirt = 0.0f;
            demand[kPDust] += aliveNow;
            demand[kPChunks] += aliveNow * 0.3f;  // chunks: emit_frac 0.3 (gen_art.py)
            SetInstance(debris, float(bx), float(by + size * Tune("debris.lift", 0.25f)), float(bz), spinDeg,
                        reinterpret_cast<const float*>(&d));
        }

        // --- power flash
        DrawFlash();
    }

    std::string Describe() const {
        const int e = std::clamp(ef, 0, 5);
        char buf[220];
        if (life.mode == LifeMode::Gone)
            std::snprintf(buf, sizeof buf, "Tornado has lifted (Touchdown starts a new one)");
        else if (life.mode == LifeMode::Birth)
            std::snprintf(buf, sizeof buf, "Birth: funnel tip %.0f m above the ground", std::max(0.0f, tipH));
        else if (life.mode == LifeMode::Death && life.phase <= 1)
            std::snprintf(buf, sizeof buf, "Death: shrinking to a rope");
        else if (life.mode == LifeMode::Death && life.phase == 2)
            std::snprintf(buf, sizeof buf, "Death: roping out, %.0f s", life.t);
        else if (life.mode == LifeMode::Death)
            std::snprintf(buf, sizeof buf, "Death: lifting, funnel tip %.0f m above the ground", tipH);
        else if (morph.active)
            std::snprintf(buf, sizeof buf, "%s -> %s %d%%, EF%d, %.0f m wide at ground, %.1f rpm", ShapeName(morph.from),
                          ShapeName(morph.to), int(morph.t * 100), e, 2 * P_rb, P_omega * 60.0f / (2 * kPi));
        else
            std::snprintf(buf, sizeof buf, "%s EF%d (%s), %.0f m wide at ground, %.1f rpm, seed %d", ShapeName(shape), e,
                          kEfMph[e], 2 * P_rb, P_omega * 60.0f / (2 * kPi), seed);
        std::string s = buf;
        s += std::string(", 3-D ") + TierName(tier);
        return s;
    }
};

// ---------------------------------------------------------------- the set of tornadoes
static std::vector<std::unique_ptr<Twister>> sTw;
static int sNextTw = 1;
static int sSel = -1;  // the selected tornado: preview window, cameras, manual movement
// settings for the next manual preview tornado (the preview window's last picks)
static Shape sNewShape = Cone;
static int sNewEf = 3, sNewSeed = 7;
static float sBudgetLogT = 0;

static Twister* Get(int id) {
    for (auto& t : sTw)
        if (t->id == id) return t.get();
    return nullptr;
}
static Twister* Sel() { return Get(sSel); }

static void CardLoadedCb(XPLMObjectRef obj, void* ref) {
    const int serial = int(reinterpret_cast<intptr_t>(ref));
    CardObj* c = nullptr;
    for (auto& k : sCards)
        if (k->serial == serial && k->loading) c = k.get();
    if (!c) {  // dropped meanwhile (art reload, tornadoes removed)
        if (obj) XPLMUnloadObject(obj);
        return;
    }
    c->loading = false;
    if (!obj) {
        c->failed = true;
        Log("Impostor: card object failed to load (" + c->stage + ")");
        return;
    }
    c->obj = obj;
    for (auto& t : sTw)
        if (t->wantKey == c->key && t->tier >= Tier::Card) t->UseCard(*c);
}

int TwCreate(double lat, double lon, double groundElevM, Shape shape, int ef, int seed, const std::string& label) {
    auto t = std::make_unique<Twister>();
    t->id = sNextTw++;
    t->label = label;
    t->shape = shape;
    t->ef = std::clamp(ef, 0, 5);
    t->seed = seed;
    t->flashRng.seed(static_cast<unsigned>(t->id) * 7919u + static_cast<unsigned>(seed));
    t->lat = lat;
    t->lon = lon;
    t->elev = groundElevM;
    t->ComputeParams();
    XPLMWorldToLocal(lat, lon, groundElevM, &t->bx, &t->by, &t->bz);
    sTw.push_back(std::move(t));
    char buf[200];
    std::snprintf(buf, sizeof buf, "Tornado %s placed at %.5f, %.5f (ground %.0f m), %s EF%d, seed %d", label.c_str(), lat,
                  lon, groundElevM, ShapeName(shape), ef, seed);
    Log(buf);
    return sTw.back()->id;  // instances come with its tier (next TornadoUpdate)
}

void TwRemove(int id) {
    for (size_t i = 0; i < sTw.size(); ++i)
        if (sTw[i]->id == id) {
            sTw[i]->DestroyInstances();
            sTw.erase(sTw.begin() + i);
            break;
        }
    if (sSel == id) sSel = -1;
    if (sTw.empty()) UnloadCards();
}

void TornadoRemoveAll() {
    for (auto& t : sTw) t->DestroyInstances();
    sTw.clear();
    sSel = -1;
    UnloadCards();
}

bool  TwExists(int id) { return Get(id) != nullptr; }
// 0..1: how much of the funnel reaches the ground now (0 lifted / not yet down, 1 touching), following its descent
// and lift-off. Lets roar and winds follow whatever funnel is drawn, including one made by hand in the Debug window.
float TwGroundK(int id) {
    const Twister* t = Get(id);
    if (!t || t->life.mode == LifeMode::Gone) return 0.0f;
    return std::clamp(1.0f - t->tipH / std::max(1.0f, t->P_H), 0.0f, 1.0f);
}
void  TornadoSelect(int id) { sSel = Get(id) ? id : -1; }
int   TornadoSelected() { return sSel; }
Shape TwShape(int id) { Twister* t = Get(id); return t ? t->shape : Rope; }
int   TwEf(int id) { Twister* t = Get(id); return t ? t->ef : 0; }
void  TwSetEf(int id, int ef) {
    if (Twister* t = Get(id)) {
        t->ef = std::clamp(ef, 0, 5);
        t->ParamsChanged();
    }
}
void TwStartTransition(int id, Shape from, Shape to) {
    if (Twister* t = Get(id)) {
        t->LifeReset();  // a manual transition ends any life-cycle stage
        t->StartTransitionInternal(from, to);
    }
}
bool TwInTransition(int id) { Twister* t = Get(id); return t && t->morph.active; }
void TwStartBirth(int id) { if (Twister* t = Get(id)) t->StartBirth(); }
void TwStartDeath(int id) { if (Twister* t = Get(id)) t->StartDeath(); }
void TwSetGone(int id) { if (Twister* t = Get(id)) t->SetGone(); }
void TwSetWall(int id, bool on, bool now) {
    if (Twister* t = Get(id)) {
        t->wallTarget = on ? 1.0f : 0.0f;
        if (now) t->wallMul = t->wallTarget;
    }
}
void TwFlash(int id) { if (Twister* t = Get(id)) t->StartFlash(); }
bool TwLifeBusy(int id) { Twister* t = Get(id); return t && t->life.mode != LifeMode::None; }
void TwMoveTo(int id, double lat, double lon, double groundElevM, float offE, float offN) {
    if (Twister* t = Get(id)) {
        t->lat = lat;
        t->lon = lon;
        t->elev = groundElevM;
        t->offX = offE;
        t->offZ = -offN;
    }
}
const char* TwTierName(int id) { Twister* t = Get(id); return t ? TierName(t->tier) : "none"; }
bool TornadoCardsLoading() {
    for (auto& c : sCards)
        if (c->loading) return true;
    return false;
}

void TornadoTierCounts(int& full, int& card, int& off) {
    full = card = off = 0;
    for (auto& t : sTw) (t->tier == Tier::Full ? full : t->tier == Tier::Card ? card : off)++;
}

// ---- the selected tornado (preview window, cameras, manual movement)
void TornadoPlaceAt(double lat, double lon, double groundElevM) {  // the manual preview tornado (only one)
    TornadoRemoveAll();
    sSel = TwCreate(lat, lon, groundElevM, sNewShape, sNewEf, sNewSeed, "preview");
}
bool TornadoExists() { return Sel() != nullptr; }
Shape TornadoShape() { Twister* t = Sel(); return t ? t->shape : sNewShape; }
int TornadoEf() { Twister* t = Sel(); return t ? t->ef : sNewEf; }
void TornadoSetShape(Shape s) {  // a manual shape pick ends transitions and life-cycle stages
    sNewShape = s;
    if (Twister* t = Sel()) {
        t->morph.active = false;
        t->LifeReset();
        t->shape = s;
        t->ParamsChanged();
    }
}
void TornadoSetEf(int ef) {
    sNewEf = std::clamp(ef, 0, 5);
    if (Twister* t = Sel()) {
        t->ef = sNewEf;
        t->ParamsChanged();
    }
}
void TornadoNewVariation() {
    Twister* t = Sel();
    const int cur = t ? t->seed : sNewSeed;
    const int next = 1 + (cur * 7919 + 13) % 9999;
    if (t) {
        t->seed = next;
        t->ParamsChanged();
    }
    if (!t || t->label == "preview") sNewSeed = next;
}
void TornadoStartTransition(Shape from, Shape to) { TwStartTransition(sSel, from, to); }
bool TornadoInTransition() { return TwInTransition(sSel); }
void TornadoCancelTransition() {
    if (Twister* t = Sel()) {
        t->morph.active = false;
        t->LifeReset();
    }
}
float TornadoTransitionProgress() { Twister* t = Sel(); return t && t->morph.active ? t->morph.t : 0.0f; }
void TornadoStartBirth() { TwStartBirth(sSel); }
void TornadoFlash() {
    if (Sel()) TwFlash(sSel);
    else Log("Power flash: no tornado selected");
}
void TornadoStartDeath() { TwStartDeath(sSel); }
void TornadoSetGone() { TwSetGone(sSel); }
bool TornadoLifeBusy() { return TwLifeBusy(sSel); }
void TornadoMoveTo(double lat, double lon, double groundElevM, float offE, float offN) {
    TwMoveTo(sSel, lat, lon, groundElevM, offE, offN);
}
float TornadoDeathProgress() { Twister* t = Sel(); return t ? t->DeathProgress() : 0.0f; }
void TornadoBaseLocal(double& x, double& y, double& z) {
    Twister* t = Sel();
    if (!t) { x = y = z = 0; return; }
    XPLMWorldToLocal(t->lat, t->lon, t->elev, &x, &y, &z);
}
void TornadoStormLocal(double& x, double& y, double& z) {
    TornadoBaseLocal(x, y, z);
    if (Twister* t = Sel()) {
        x -= t->offX;
        z -= t->offZ;
    }
}
void TornadoTargetLocal(double& x, double& y, double& z) {
    TornadoBaseLocal(x, y, z);
    if (Twister* t = Sel()) {
        x += t->P_leanX * 0.4f;
        y += t->P_H * 0.4f;
        z += t->P_leanZ * 0.4f;
    }
}
float TornadoSizeHint() { Twister* t = Sel(); return t ? t->P_rt + t->P_flare : 300.0f; }
void TornadoGeo(double& lat, double& lon, double& elev) {
    Twister* t = Sel();
    lat = t ? t->lat : 0;
    lon = t ? t->lon : 0;
    elev = t ? t->elev : 0;
}
std::string TornadoDescribe() {
    Twister* t = Sel();
    return t ? t->Describe() : "No tornado placed";
}

// ---- art reload, tuning reload
void TornadoArtUnloading() {  // instances and card objects go before the art objects do
    for (auto& t : sTw) {
        const Tier w = t->tier;
        t->DestroyInstances();
        t->tier = w;  // remembered: TornadoArtLoaded rebuilds this tier
    }
    UnloadCards();
}
void TornadoArtLoaded() {
    for (auto& t : sTw) {
        t->ComputeParams();
        t->Rebuild();
    }
}
// A new aircraft or flight while the storms carry on (Settings > Aircraft changes): X-Plane resets its particle
// emitters when a flight loads, so the instances it already had stop emitting (no debris, particle funnel or
// wall cloud; the card still draws). Rebuild every tornado's instances at its tier a few frames after the load.
// Life cycle, shape and age are kept.
static int sFlightRebuildIn = 0;  // frames until the rebuild (0 = none waiting)
void TornadoFlightReloaded() { sFlightRebuildIn = 3; }
void TornadoParamsChanged() {  // tuning reloaded: every tornado's numbers and card
    for (auto& t : sTw) t->ParamsChanged();
}

float TornadoGroundWidthM(Shape s, int ef) {
    ef = std::clamp(ef, 0, 5);
    const float f = 1.0f + ShapeValFor(s, "grow") * (ef - 2.5f) * 2.0f;
    return 2.0f * ShapeValFor(s, "rb") * f;
}

// ---------------------------------------------------------------- tiers, budget, per frame
// Detail by camera distance: the nearest tier.full_n within tier.full_km get everything, the nearest tier.card_n
// within tier.card_km the card and wall cloud, the rest nothing. 10% hysteresis on the distances, and a tornado
// keeps its tier at least tier.hold_s.
static void UpdateTiers(float dt, std::vector<Twister*>& order) {
    const float fullM = Tune("tier.full_km", 15) * 1000.0f, cardM = Tune("tier.card_km", 100) * 1000.0f;
    const int fullN = int(Tune("tier.full_n", 3)), cardN = int(Tune("tier.card_n", 8));
    int nFull = 0, nCard = 0;
    for (Twister* t : order) {
        Tier want = Tier::None;
        if (nFull < fullN && nCard < cardN && t->camDist < fullM * (t->tier == Tier::Full ? 1.1f : 1.0f))
            want = Tier::Full;
        else if (nCard < cardN && t->camDist < cardM * (t->tier >= Tier::Card ? 1.1f : 1.0f))
            want = Tier::Card;
        t->tierHold -= dt;
        if (want != t->tier && (t->tierHold <= 0 || t->tier == Tier::None)) {
            char b[120];
            std::snprintf(b, sizeof b, "3-D %s -> %s (camera %.1f km)", TierName(t->tier), TierName(want), t->camDist / 1000.0f);
            t->Say(b);
            t->ApplyTier(want);
            t->tierHold = Tune("tier.hold_s", 3);
        }
        if (t->tier == Tier::Full) ++nFull;
        if (t->tier >= Tier::Card) ++nCard;
    }
}

// Particle caps (MAX_PARTICLES in tornado.pss) may be shared by every instance of the particle system. The nearest
// tornado always gets its full amount (as before, X-Plane caps it if it asks too much); the others share what is
// left, each group (funnel, wall cloud, dust) scaled so no type goes over tier.particle_fill of its cap.
static void Budget(float dt, const std::vector<Twister*>& order) {
    const bool on = Tune("tier.particle_budget", 1) > 0.5f;
    float left[kPTypes], total[kPTypes] = {};
    for (int p = 0; p < kPTypes; ++p) left[p] = Tune(std::string("pcap.") + kPName[p], kPCapDef[p]) * Tune("tier.particle_fill", 0.9f);
    bool cut = false;  // a group newly cut this frame
    for (size_t i = 0; i < order.size(); ++i) {
        Twister* t = order[i];
        for (int g = 0; g < kGroups; ++g) {
            float s = 1.0f;
            if (on && i > 0)
                for (int p : kGroupTypes[g])
                    if (t->demand[p] > 1.0f) s = std::min(s, std::max(0.0f, left[p]) / t->demand[p]);
            s = std::clamp(s, 0.0f, 1.0f);
            if (s < 0.98f && t->budget[g] >= 0.98f) cut = true;
            t->budget[g] = s;
            for (int p : kGroupTypes[g]) {
                left[p] -= t->demand[p] * s;
                total[p] += t->demand[p] * s;
            }
        }
    }
    // a line now and then while the budget cuts something (or a type runs close to its cap)
    sBudgetLogT -= dt;
    bool busy = false;
    for (int p = 0; p < kPTypes; ++p)
        if (total[p] > 0.8f * Tune(std::string("pcap.") + kPName[p], kPCapDef[p])) busy = true;
    for (auto* t : order)
        for (int g = 0; g < kGroups; ++g)
            if (t->budget[g] < 0.98f) busy = true;
    if ((busy || cut) && sBudgetLogT <= 0) {
        sBudgetLogT = 30;
        std::string m = "Particles (alive, of cap):";
        for (int p = 0; p < kPTypes; ++p)
            if (total[p] > 1.0f) {
                char b[64];
                std::snprintf(b, sizeof b, " %s %.0f/%.0f", kPName[p], total[p], Tune(std::string("pcap.") + kPName[p], kPCapDef[p]));
                m += b;
            }
        for (auto* t : order)
            for (int g = 0; g < kGroups; ++g)
                if (t->budget[g] < 0.98f) {
                    char b[64];
                    std::snprintf(b, sizeof b, "; %s %s x%.2f", t->label.c_str(), kGroupName[g], t->budget[g]);
                    m += b;
                }
        Log(m);
    }
}

// Unused card objects are unloaded after tier.card_keep_s (a transition steps through five, and a tornado
// that drops a tier and comes back finds its card still loaded).
static void CardsGc(float dt) {
    std::error_code ec;
    for (size_t i = 0; i < sCards.size();) {
        CardObj& c = *sCards[i];
        bool used = false;
        for (auto& t : sTw)
            if (t->cardKey == c.key || t->wantKey == c.key) used = true;
        c.idleS = used || c.loading ? 0.0f : c.idleS + dt;
        if (c.idleS > Tune("tier.card_keep_s", 30)) {
            if (c.obj) XPLMUnloadObject(c.obj);
            fs::remove(c.file, ec);
            sCards.erase(sCards.begin() + i);
        } else {
            ++i;
        }
    }
}

void TornadoUpdate(float dt) {
    if (sFlightRebuildIn > 0 && --sFlightRebuildIn == 0 && !sTw.empty()) {
        for (auto& t : sTw) t->Rebuild();
        Log("Tornadoes: " + std::to_string(sTw.size()) + " rebuilt after the new aircraft / flight (particles)");
    }
    if (sTw.empty()) return;
    XPLMCameraPosition_t cam{};
    XPLMReadCameraPosition(&cam);
    std::vector<Twister*> order;
    for (auto& t : sTw) {
        t->Step(dt);
        t->RoadCheck(dt);
        XPLMWorldToLocal(t->lat, t->lon, t->elev, &t->bx, &t->by, &t->bz);
        t->camDist = float(std::hypot(cam.x - t->bx, cam.z - t->bz));
        order.push_back(t.get());
    }
    std::sort(order.begin(), order.end(), [](const Twister* a, const Twister* b) { return a->camDist < b->camDist; });
    UpdateTiers(dt, order);
    for (Twister* t : order) {
        t->Cards();
        t->Draw(cam);
    }
    Budget(dt, order);
    CardsGc(dt);
}

}  // namespace tx

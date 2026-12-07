// TornadoXP - the tornado brain. See brain.h and docs/PLAN_brain.md.
//
// Per tornado warning: does it make a tornado, when, how strong at its peak, how long. Numbers (all live-tunable
// through brain.* in tornado.cfg):
//  * chance (radar-indicated warnings): realistic 2% 20%, 5% 25%, 10% 30%, 15% 35%, 30%+ 45%; boosted 2% 20%, 5% 40%,
//    10% 60%, 15% 70%, 30% 80%, 45%+ 100%; max 100% (every warning; cyclic re-rolls x brain.cycle_mul per cycle).
//    Outside every area / no outlook: the 2% value. Tagged warnings always.
//  * delay: observed 0; others uniform 0..brain.delay_max_min (8).
//  * peak EF: realistic = EF climatology (2007-2025: EF0 ~50%, EF1 ~35%, EF2 ~10%, EF3 ~4%, EF4 ~0.9%, EF5 ~0.1%)
//    with every step up weighted by (1 + brain.ef_shift * strength)^EF, strength from the tornado % (0 at 2% .. 3 at
//    45%+) plus the CIG level; boosted and max = 20/30/25/15/8/2. Floors: considerable or PDS EF2, catastrophic or emergency EF3.
//  * life: Brooks 2004 path length (Weibull shape / mean km per F-scale) over the storm's speed, at least
//    brain.life_min_ef<N> (EF0-1 5, EF2-3 10, EF4-5 20 min: time to grow to its shape) and at most brain.life_max_min 90.
#include "brain.h"
#include "tornadoxp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

namespace tx {

void (*gBrainTap)(const BrainIn&, const BrainOut&) = nullptr;

namespace {
unsigned Fnv(const std::string& s, unsigned seed) {
    unsigned h = 2166136261u ^ seed * 16777619u;
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return h;
}
// tornado % -> index 0..5 (2, 5, 10, 15, 30, 45+); below 2% (or no outlook) counts as 2%
int ProbIndex(float p) {
    static const float k[6] = {0.02f, 0.05f, 0.10f, 0.15f, 0.30f, 0.45f};
    int i = 0;
    for (int j = 0; j < 6; ++j)
        if (p + 1e-4f >= k[j]) i = j;
    return i;
}
}  // namespace

const char* BrainModeName(int mode) {
    return mode == kBrainHistorical ? "historical" : mode == kBrainMax ? "max" : mode == kBrainBoosted ? "boosted" : "realistic";
}

bool BrainTagged(const std::string& tornadoTag, const std::string& damageTag, bool pds, bool emergency) {
    return tornadoTag == "OBSERVED" || damageTag == "CONSIDERABLE" || damageTag == "CATASTROPHIC" || pds || emergency;
}

BrainOut BrainDecide(const BrainIn& in, int mode, unsigned seed) {
    BrainOut o;
    std::mt19937 rng(Fnv(in.key, seed));
    std::uniform_real_distribution<float> U(0.0f, 1.0f);
    // fixed order of draws: roll, delay, EF, life (an upgrade re-decides with the same numbers)
    const float uRoll = U(rng), uDelay = U(rng), uEf = U(rng), uLife = std::max(1e-6f, U(rng));
    const int pi = ProbIndex(in.haveOutlook ? in.prob : 0.0f);
    static const float kReal[6] = {0.20f, 0.25f, 0.30f, 0.35f, 0.45f, 0.45f};
    static const float kBoost[6] = {0.20f, 0.40f, 0.60f, 0.70f, 0.80f, 1.00f};
    static const char* kKey[6] = {"02", "05", "10", "15", "30", "45"};
    if (mode == kBrainMax)
        o.chance = in.chanceMul;  // 1 for every warning; cyclic re-rolls keep their falling odds
    else
        o.chance = Tune(std::string(mode == kBrainBoosted ? "brain.boost_" : "brain.real_") + kKey[pi],
                        (mode == kBrainBoosted ? kBoost : kReal)[pi]) * in.chanceMul;
    o.roll = uRoll;
    o.tagged = BrainTagged(in.tornadoTag, in.damageTag, in.pds, in.emergency);
    o.tornado = o.tagged || uRoll < o.chance || (mode == kBrainMax && in.chanceMul >= 1.0f);
    o.delayS = in.tornadoTag == "OBSERVED" ? 0.0f : uDelay * Tune("brain.delay_max_min", 8) * 60.0f;

    // peak EF
    float w[6];
    if (mode == kBrainBoosted || mode == kBrainMax) {
        const float f[6] = {20, 30, 25, 15, 8, 2};
        std::copy(f, f + 6, w);
    } else {
        const float clim[6] = {0.50f, 0.35f, 0.10f, 0.04f, 0.009f, 0.001f};
        static const float kStrength[6] = {0.0f, 0.5f, 1.0f, 1.5f, 2.5f, 3.0f};
        const float strength = kStrength[pi] + float(in.cig);
        const float step = 1.0f + Tune("brain.ef_shift", 0.35f) * strength;
        for (int k = 0; k < 6; ++k) w[k] = clim[k] * std::pow(step, float(k));
    }
    int floor = 0;
    if (in.damageTag == "CONSIDERABLE" || in.pds) floor = 2;
    if (in.damageTag == "CATASTROPHIC" || in.emergency) floor = 3;
    float sum = 0;
    for (int k = floor; k < 6; ++k) sum += w[k];
    float acc = 0;
    o.peakEf = 5;
    for (int k = floor; k < 6; ++k) {
        acc += w[k] / sum;
        if (uEf < acc) {
            o.peakEf = k;
            break;
        }
    }

    // life: Weibull path length (Brooks 2004, F0..F5), mean = lambda * Gamma(1 + 1/a)
    static const float kA[6] = {0.65f, 0.62f, 0.64f, 0.83f, 1.01f, 1.20f};
    static const float kMean[6] = {1.4f, 4.7f, 10.7f, 22.5f, 43.6f, 54.6f};
    const float a = kA[o.peakEf], lambda = kMean[o.peakEf] / std::tgamma(1.0f + 1.0f / a);
    o.pathKm = lambda * std::pow(-std::log(uLife), 1.0f / a);
    const float kmPerMin = std::max(10.0f, in.speedKt) * 1.852f / 60.0f;
    // minimum by strength (user 2026-12-04): long enough to touch down, grow to its shape and rope out
    static const float kMinDef[6] = {5, 5, 10, 10, 20, 20};
    const float minMin = Tune("brain.life_min_ef" + std::to_string(o.peakEf), kMinDef[o.peakEf]);
    o.lifeS = std::clamp(o.pathKm / kmPerMin, minMin, std::max(minMin, Tune("brain.life_max_min", 90))) * 60.0f;
    if (gBrainTap) gBrainTap(in, o);
    return o;
}

std::string BrainOut::Describe() const {
    char b[200];
    if (!tornado) {
        std::snprintf(b, sizeof b, "roll %.2f >= %.2f -> no tornado", roll, chance);
    } else {
        std::snprintf(b, sizeof b, "%s -> tornado in %.1f min, peak EF%d (hidden), life %.0f min (path %.1f km)",
                      tagged ? "tagged: always" : ("roll " + std::to_string(roll).substr(0, 4) + " < " +
                                                   std::to_string(chance).substr(0, 4)).c_str(),
                      delayS / 60.0f, peakEf, lifeS / 60.0f, pathKm);
    }
    return b;
}

}  // namespace tx

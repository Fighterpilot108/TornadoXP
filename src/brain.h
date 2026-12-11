// TornadoXP - the tornado brain (docs/PLAN_brain.md, Phase 2). Pure logic, no X-Plane calls: the plugin
// (storms.cpp) and the offline harness both use it.
#pragma once
#include <string>

namespace tx {

struct BrainIn {
    std::string key;           // warning key (office.TO.W.event.year): seeds the dice, so a replay repeats
    std::string tornadoTag;    // "RADAR INDICATED" / "OBSERVED"
    std::string damageTag;     // "" / "CONSIDERABLE" / "CATASTROPHIC"
    bool  pds = false, emergency = false;
    bool  haveOutlook = false; // an outlook is in force
    float prob = 0;            // SPC tornado probability at the storm (0 outside every area)
    int   cig = 0;             // CIG level at the storm
    float speedKt = 30;        // storm speed (tornado path length -> lifetime)
    float chanceMul = 1;       // cyclic re-rolls: brain.cycle_mul per earlier cycle
};

struct BrainOut {
    bool  tornado = false;
    bool  tagged = false;      // observed / considerable / catastrophic / PDS / emergency: always a tornado
    float chance = 0, roll = 0;
    float delayS = 0;          // after the warning's issue (0 when observed)
    int   peakEf = 0;
    float lifeS = 0;           // touchdown to the end of its life (rope-out starts then)
    float pathKm = 0;
    std::string Describe() const;
};

// dice modes (live mode, the user's choice; brain.mode): 0 realistic, 1 boosted, 2 max; seed: brain.seed (0 = default dice)
// max: every warning makes a tornado (cyclic re-rolls keep their brain.cycle_mul odds), EF mix as boosted
// historical (not a choice, user 2026-12-10): scenarios always let their surveyed damage paths (damage.json) make the
// tornadoes, not the dice (storms.cpp); what the paths do not cover (Debug warnings, a scenario without paths) rolls
// as realistic. brain.scenario_dice 1 (testing) rolls brain.mode's dice in scenarios instead.
enum { kBrainRealistic = 0, kBrainBoosted = 1, kBrainMax = 2, kBrainHistorical = 3, kBrainModes = 4 };
const char* BrainModeName(int mode);
BrainOut BrainDecide(const BrainIn& in, int mode, unsigned seed);
bool BrainTagged(const std::string& tornadoTag, const std::string& damageTag, bool pds, bool emergency);
// Test hook: called with every decision (the offline harness records them for its statistics). Null in the plugin.
extern void (*gBrainTap)(const BrainIn& in, const BrainOut& out);

}  // namespace tx

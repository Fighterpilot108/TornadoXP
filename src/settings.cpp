// TornadoXP - the user's settings (Radar Station > Settings): loaded at plugin start, applied at once on every change
// and saved to X-Plane's preferences folder (Output/preferences/TornadoXP.json), so a plugin reinstall keeps them.
#include "brain.h"
#include "json.h"
#include "tornadoxp.h"

#include "XPLMPlanes.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <cstdio>
#include <vector>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace tx {

UserSettings gSettings;

namespace {
fs::path PrefsFile() {
    char buf[2048] = {};
    XPLMGetPrefsPath(buf);  // a file inside X-Plane's preferences folder
    return fs::u8path(buf).parent_path() / "TornadoXP.json";
}

struct Field {
    const char* key;
    int* i;
    bool* b;
};
std::vector<Field> Fields(UserSettings& s) {
    return {{"brain_mode", &s.brainMode, nullptr},       {"radio_on", nullptr, &s.radioOn},
            {"radio_range_nm", &s.radioRangeNm, nullptr}, {"radio_volume", &s.radioVol, nullptr},
            {"live_range_nm", &s.liveRangeNm, nullptr},   {"window_mode", &s.windowMode, nullptr},
            {"master_volume", &s.masterVol, nullptr},     {"sirens_on", nullptr, &s.sirensOn},
            {"siren_volume", &s.sirenVol, nullptr},       {"roar_on", nullptr, &s.roarOn},
            {"roar_volume", &s.roarVol, nullptr},         {"winds_on", nullptr, &s.windsOn},
            {"wind_strength", &s.windStrength, nullptr},  {"keep_on_reload", nullptr, &s.keepOnReload},
            {"mark_tornadoes", nullptr, &s.markTornadoes},
            {"scen_show_radar", nullptr, &s.scenShowRadar},
            {"dark_mode", nullptr, &s.dark},              {"show_radar", nullptr, &s.showRadar},
            {"show_counties", nullptr, &s.showCounties},  {"show_warnings", nullptr, &s.showWarnings},
            {"show_towns", nullptr, &s.showTowns},        {"show_rings", nullptr, &s.showRings},
            {"show_cancelled", nullptr, &s.showCancelled},
            {"range_index", &s.rangeIdx, nullptr},        {"disclaimer_ack", &s.ackVersion, nullptr},
            {"setup_done", nullptr, &s.setupDone}};
}
}  // namespace

void SettingsLoad() {
    std::ifstream f(PrefsFile(), std::ios::binary);
    if (!f) {
        Log("Settings: none saved yet, using the defaults (" + PrefsFile().u8string() + ")");
        return;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string text = ss.str();
    JVal j;
    if (!JParser(text).Parse(j)) {
        Log("Settings: " + PrefsFile().u8string() + " is not valid JSON, using the defaults");
        return;
    }
    for (const Field& fd : Fields(gSettings)) {
        const JVal& v = j[fd.key];
        if (v.isNull()) continue;
        if (fd.i) *fd.i = int(v.num(*fd.i));
        if (fd.b) *fd.b = v.type == JVal::Bool ? v.b : v.num(*fd.b ? 1 : 0) != 0;
    }
    Log("Settings: loaded " + PrefsFile().u8string());
}

void SettingsSave() {
    const fs::path p = PrefsFile();
    std::string out = "{\n";
    const std::vector<Field> fs_ = Fields(gSettings);
    for (size_t k = 0; k < fs_.size(); ++k) {
        out += "  \"" + std::string(fs_[k].key) + "\": ";
        out += fs_[k].i ? std::to_string(*fs_[k].i) : (*fs_[k].b ? "true" : "false");
        out += k + 1 < fs_.size() ? ",\n" : "\n";
    }
    out += "}\n";
    const fs::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(out.data(), std::streamsize(out.size()))) {
            Log("Settings: could not write " + tmp.u8string());
            return;
        }
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) Log("Settings: could not save " + p.u8string() + " (" + ec.message() + ")");
}

// Push the settings to the parts they control. Volumes and the wind strength are read where they are used.
void SettingsApply() {
    UserSettings& s = gSettings;
    // live mode's dice: realistic, boosted or max. Historical is no longer a choice (scenarios always use it, user
    // 2026-12-10): a saved historical (3) or anything else out of range becomes realistic.
    if (s.brainMode < kBrainRealistic || s.brainMode > kBrainMax) s.brainMode = kBrainRealistic;
    s.rangeIdx = std::clamp(s.rangeIdx, 0, 3);
    s.windowMode = std::clamp(s.windowMode, 0, 2);
    for (int* v : {&s.radioVol, &s.masterVol, &s.sirenVol, &s.roarVol}) *v = std::clamp(*v, 0, 100);
    s.windStrength = std::clamp(s.windStrength, 0, 300);
    gState.brainMode = s.brainMode;
    if (RadioOn() != s.radioOn) RadioSetOn(s.radioOn);
    RadioUseSettingsRange();
    if (SirensOn() != s.sirensOn) SirensSetOn(s.sirensOn);
    if (RoarOn() != s.roarOn) RoarSetOn(s.roarOn);
    if (FlightOn() != s.windsOn) FlightSetOn(s.windsOn);
}

}  // namespace tx

// TornadoXP - art loading with live reload.
//
// Editable art lives in <plugin>/art/ (written by tools/gen_art.py).
// Every (re)load copies it to a fresh <plugin>/art_live/<n>/ folder so X-Plane
// never serves a cached copy of an object, particle system or texture.
// Objects load with XPLMLoadObjectAsync, so a (re)load never stalls the sim: the old art stays
// up until every new object has arrived, then the two are swapped in one go.
#include "tornadoxp.h"

#include "XPLMDataAccess.h"
#include "XPLMScenery.h"

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace tx {

const char* kInstanceDrefs[] = {
    "tornadoxp/ring/radius", "tornadoxp/ring/emit",  "tornadoxp/ring/speed",
    "tornadoxp/ring/jitter", "tornadoxp/ring/vjitter", "tornadoxp/ring/size",
    "tornadoxp/ring/alpha",  "tornadoxp/ring/life",  "tornadoxp/ring/clean",
    "tornadoxp/ring/dirt",   "tornadoxp/ring/scud", nullptr};
// Power flash (flash.obj): glow particles per second, glow puff size (m). (Its spill lights are flash_light.obj
// instances, moved by the plugin: X-Plane ignores ANIM_show on lights in instanced objects.)
const char* kFlashDrefs[] = {"tornadoxp/flash/glow", "tornadoxp/flash/size", nullptr};

// Volumetric impostor: frame index, then the strip's sideways offset and tilt per segment.
static std::vector<std::string> MakeImpNames() {
    std::vector<std::string> n{"tornadoxp/imp/frame"};
    for (int k = 0; k < kImpSegments; ++k) n.push_back("tornadoxp/imp/x" + std::to_string(k));
    for (int k = 0; k < kImpSegments; ++k) n.push_back("tornadoxp/imp/a" + std::to_string(k));
    n.push_back("tornadoxp/imp/reach");  // life cycle: strip hidden below this fraction
    return n;
}
static const std::vector<std::string> sImpNames = MakeImpNames();
static const std::vector<const char*> sImpPtrs = [] {
    std::vector<const char*> p;
    for (auto& s : sImpNames) p.push_back(s.c_str());
    p.push_back(nullptr);
    return p;
}();
const char* const* kImpDrefs = sImpPtrs.data();

static std::map<std::string, float> sTune;
float Tune(const std::string& key, float def) {
    auto it = sTune.find(key);
    return it == sTune.end() ? def : it->second;
}
void SetTune(const std::string& key, float v) { sTune[key] = v; }
static void LoadTuning(const fs::path& file) {
    std::ifstream in(file);
    if (!in) return;
    sTune.clear();
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string key;
        float v;
        if (ls >> key >> v) sTune[key] = v;
    }
    Log("Tuning: " + std::to_string(sTune.size()) + " values from " + file.filename().string());
}

static std::vector<XPLMDataRef> sDrefs;
static XPLMObjectRef sFunnel = nullptr, sDebris = nullptr, sWall = nullptr, sFlash = nullptr, sFlashLight = nullptr;
static int sGeneration = 0;
static std::string sLiveDir;
// The load in flight (generation sGeneration): objects arrive one by one through LoadedCb.
enum { kFunnel, kDebris, kWall, kFlash, kFlashLight, kObjCount };
static const char* kObjFiles[kObjCount] = {"funnel_ring.obj", "debris_ring.obj", "wall_ring.obj", "flash.obj",
                                           "flash_light.obj"};
static XPLMObjectRef sPending[kObjCount] = {};
static int sPendingLeft = 0;
static std::string sPendingDir;
static bool sShuttingDown = false;
static std::string sStatus = "Art not loaded";
static std::map<std::string, fs::file_time_type> sStamps;
static float sPollTimer = 0;
static bool sLoadedOnce = false;  // art loads lazily on first preview, never during sim startup

static float DummyGet(void*) { return 0.0f; }

static std::string Clock() {
    std::time_t t = std::time(nullptr);
    char buf[16];
    std::strftime(buf, sizeof buf, "%H:%M:%S", std::localtime(&t));
    return buf;
}

static std::map<std::string, fs::file_time_type> ScanArt() {
    std::map<std::string, fs::file_time_type> m;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(fs::path(gPluginDir) / "art", ec))
        if (e.is_regular_file()) m[e.path().filename().string()] = e.last_write_time(ec);
    return m;
}

static std::string RelToSystem(const fs::path& p) {
    std::error_code ec;
    fs::path rel = fs::relative(p, fs::path(gSystemDir), ec);
    return (ec || rel.empty() ? p : rel).generic_string();
}

static void Unload() {
    if (sFunnel) XPLMUnloadObject(sFunnel);
    if (sDebris) XPLMUnloadObject(sDebris);
    if (sWall) XPLMUnloadObject(sWall);
    if (sFlash) XPLMUnloadObject(sFlash);
    if (sFlashLight) XPLMUnloadObject(sFlashLight);
    sFunnel = sDebris = sWall = sFlash = sFlashLight = nullptr;
}

static void DropPending() {
    for (auto& o : sPending) {
        if (o) XPLMUnloadObject(o);
        o = nullptr;
    }
    sPendingLeft = 0;
}

// All objects of the current load have arrived: swap them in.
static void FinishLoad() {
    std::error_code ec;
    if (!sPending[kFunnel] || !sPending[kDebris] || !sPending[kWall]) {
        sStatus = std::string("Load failed (") + (sPending[kFunnel] ? "" : "funnel ") +
                  (sPending[kDebris] ? "" : "debris ") + (sPending[kWall] ? "" : "wall ") + ") - see Log.txt";
        Log(sStatus);
        DropPending();
        fs::remove_all(sPendingDir, ec);
        return;
    }
    // Instances (and the tornadoes' card objects, which use the old live folder's textures) go before the
    // objects do.
    TornadoArtUnloading();
    Unload();
    sFunnel = sPending[kFunnel];
    sDebris = sPending[kDebris];
    sWall = sPending[kWall];
    sFlash = sPending[kFlash];  // optional: no flash object, no flashes
    sFlashLight = sPending[kFlashLight];
    for (auto& o : sPending) o = nullptr;
    const std::string oldLive = sLiveDir;
    sLiveDir = sPendingDir;
    LoadTuning(fs::path(sLiveDir) / "tornado.cfg");
    if (!oldLive.empty() && oldLive != sLiveDir) fs::remove_all(oldLive, ec);  // best effort
    sStatus = "Art v" + std::to_string(sGeneration) + " loaded " + Clock();
    Log(sStatus);
    TornadoArtLoaded();
    PreviewArtReloaded();
}

// Called by X-Plane on the main thread, a few frames after XPLMLoadObjectAsync.
static void LoadedCb(XPLMObjectRef obj, void* ref) {
    const intptr_t tag = reinterpret_cast<intptr_t>(ref);
    const int gen = int(tag / 16), slot = int(tag % 16);
    if (sShuttingDown || gen != sGeneration || slot < 0 || slot >= kObjCount || sPendingLeft <= 0) {
        if (obj) XPLMUnloadObject(obj);  // a superseded load: not wanted any more
        return;
    }
    if (!obj) Log(std::string("Could not load ") + kObjFiles[slot]);
    sPending[slot] = obj;
    if (--sPendingLeft == 0) FinishLoad();
}

bool ArtReload() {
    std::error_code ec;
    fs::path src = fs::path(gPluginDir) / "art";
    if (!fs::exists(src / "funnel_ring.obj")) {
        sStatus = "Missing art/funnel_ring.obj - run tools/gen_art.py";
        Log(sStatus);
        return false;
    }
    // A load still in flight is superseded: its objects are dropped as they arrive.
    DropPending();
    if (!sPendingDir.empty() && sPendingDir != sLiveDir) fs::remove_all(sPendingDir, ec);
    ++sGeneration;
    fs::path live = fs::path(gPluginDir) / "art_live" / std::to_string(sGeneration);
    fs::remove_all(live, ec);
    fs::create_directories(live, ec);
    fs::copy(src, live, fs::copy_options::overwrite_existing | fs::copy_options::recursive, ec);
    if (ec) {
        sStatus = "Could not copy art: " + ec.message();
        Log(sStatus);
        return false;
    }
    sPendingDir = live.string();
    sStamps = ScanArt();
    sLoadedOnce = true;
    sPendingLeft = kObjCount;
    sStatus = "Art v" + std::to_string(sGeneration) + " loading...";
    for (int i = 0; i < kObjCount; ++i) {
        const std::string rel = RelToSystem(live / kObjFiles[i]);
        Log("Loading (async) " + rel);
        XPLMLoadObjectAsync(rel.c_str(), LoadedCb, reinterpret_cast<void*>(intptr_t(sGeneration) * 16 + i));
    }
    return true;
}

bool ArtInit() {
    sShuttingDown = false;
    // Custom datarefs used by our objects must exist before the objects load.
    for (const char* const* list : {static_cast<const char* const*>(kInstanceDrefs), kImpDrefs,
                                    static_cast<const char* const*>(kFlashDrefs)})
        for (int i = 0; list[i]; ++i)
            sDrefs.push_back(XPLMRegisterDataAccessor(list[i], xplmType_Float, 0, nullptr, nullptr, DummyGet,
                                                      nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                                      nullptr, nullptr, nullptr, nullptr, nullptr));
    std::error_code ec;
    fs::remove_all(fs::path(gPluginDir) / "art_live", ec);  // leftovers from last session
    sStatus = "Art loads when you start the preview";
    return true;
}

// Starts the first load if needed. True unless art is missing; objects may still be on their way,
// and the tornado's instances appear when they arrive (FinishLoad).
bool ArtEnsureLoaded() { return sLoadedOnce ? true : ArtReload(); }

void ArtShutdown() {
    sShuttingDown = true;  // loads still in flight are unloaded as they arrive
    DropPending();
    Unload();
    for (auto d : sDrefs) XPLMUnregisterDataAccessor(d);
    sDrefs.clear();
    std::error_code ec;
    fs::remove_all(fs::path(gPluginDir) / "art_live", ec);
    // Forget everything about the loaded art, so a later re-enable (Plugin Admin) loads it afresh
    // instead of pointing at the folder we just deleted.
    sLoadedOnce = false;
    sLiveDir.clear();
    sPendingDir.clear();
    sStamps.clear();
    sPollTimer = 0;
    sStatus = "Art loads when you start the preview";
}

void ArtPoll(float dt) {
    if (!sLoadedOnce) return;
    sPollTimer += dt;
    if (sPollTimer < 1.0f) return;
    sPollTimer = 0;
    auto now = ScanArt();
    if (!now.empty() && now != sStamps && sPendingLeft == 0) {
        Log("Art changed on disk, reloading");
        ArtReload();
    }
}

std::string ArtStatus() { return sStatus; }
void* ArtFunnelObj() { return sFunnel; }
void* ArtDebrisObj() { return sDebris; }
void* ArtWallObj() { return sWall; }
void* ArtFlashObj() { return sFlash; }
void* ArtFlashLightObj() { return sFlashLight; }
std::string ArtLiveDir() { return sLiveDir; }
bool ArtLoading() { return sPendingLeft > 0; }
std::string ArtRelPath(const std::string& p) { return RelToSystem(fs::path(p)); }

}  // namespace tx

// TornadoXP live feed helper - NOAA MRMS radar from AWS Open Data (noaa-mrms-pds).
// Every product: list the scans newer than the last one handled (or --backfill-min), download each .grib2.gz,
// crop it to the box (src/radar.cpp, the same code as tornadoxp_radar crop) into radar/<short>/<stamp>.png,
// prune frames older than --keep-h, write radar/index.json. Same as livefeed.py Live.radar().
#include "live.h"
#include "radar.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace live {

namespace {
const char* kS3 = "https://noaa-mrms-pds.s3.amazonaws.com";
const char* kUa = "TornadoXP-livefeed (flight-sim weather add-on)";

// short name -> MRMS product (radarscen.py PRODUCTS, same order)
const std::pair<const char*, const char*> kProducts[] = {
    {"refl", "MergedReflectivityQCComposite_00.50"},
    {"echotop", "EchoTop_18_00.50"},
    {"precipflag", "PrecipFlag_00.00"},
    {"mesh", "MESH_00.50"},
    {"azshear", "MergedAzShear_0-2kmAGL_00.50"},
};

// scan time from "..._YYYYMMDD-HHMMSS.grib2.gz"
bool ScanTime(const std::string& key, double& t) {
    const std::string tail = ".grib2.gz";
    if (key.size() < tail.size() + 16 || key.compare(key.size() - tail.size(), tail.size(), tail) != 0) return false;
    const size_t p = key.size() - tail.size() - 15;
    if (key[p - 1] != '_') return false;
    return ParseStamp(key.substr(p, 15), t);
}

std::string XmlText(const std::string& s) {  // the few entities S3 may use
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { o += s[i]; continue; }
        static const std::pair<const char*, char> ent[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
        bool done = false;
        for (const auto& e : ent)
            if (s.compare(i, std::strlen(e.first), e.first) == 0) { o += e.second; i += std::strlen(e.first) - 1; done = true; break; }
        if (!done) o += '&';
    }
    return o;
}

// S3 ListObjectsV2: keys under prefix after `after` (at most 200)
bool S3After(const std::string& prefix, const std::string& after, std::vector<std::string>& keys, std::string& err) {
    HttpOpts ho;
    ho.userAgent = kUa;
    std::string xml;
    const std::string url = std::string(kS3) + "/?" +
                            UrlEncode({{"list-type", "2"}, {"prefix", prefix}, {"start-after", after}, {"max-keys", "200"}});
    if (!HttpGet(url, ho, xml, err)) return false;
    if (xml.find("<ListBucketResult") == std::string::npos) {
        err = "S3 listing: unexpected answer";
        return false;
    }
    for (size_t p = xml.find("<Contents>"); p != std::string::npos; p = xml.find("<Contents>", p + 1)) {
        const size_t e = xml.find("</Contents>", p);
        if (e == std::string::npos) break;
        const size_t k0 = xml.find("<Key>", p), k1 = xml.find("</Key>", p);
        if (k0 == std::string::npos || k1 == std::string::npos || k1 > e) continue;
        keys.push_back(XmlText(xml.substr(k0 + 5, k1 - k0 - 5)));
    }
    return true;
}

RadarProd& ProdFor(RadarState& st, const char* shortName, const char* mrms) {
    for (RadarProd& p : st.prod)
        if (p.shortName == shortName) return p;
    st.prod.emplace_back();
    st.prod.back().shortName = shortName;
    st.prod.back().mrms = mrms;
    return st.prod.back();
}

void RemoveQuiet(const fs::path& p) {
    std::error_code ec;
    fs::remove(p, ec);
}

bool WriteIndex(const std::string& out, const Box& box, const RadarState& st, std::string& err) {
    JVal idx = JObj();
    JSet(idx, "source", JStr("NOAA MRMS, live (AWS Open Data, noaa-mrms-pds)"));
    JSet(idx, "live", JBool(true));
    JVal b = JArr();
    for (double v : {box.latS, box.latN, box.lonW, box.lonE}) b.a.push_back(JNum(v));
    JSet(idx, "box", b);
    JSet(idx, "updated", JStr(Iso(NowUnix())));
    JSet(idx, "note", JStr("value = byte * scale + offset; byte 0 = nothing / no data. Rows north to south."));
    JVal prods = JObj();
    for (const RadarProd& p : st.prod) {
        if (!p.haveGrid) continue;
        JVal o = JObj();
        JSet(o, "mrms", JStr(p.mrms));
        JVal enc = JObj();
        JSet(enc, "scale", JNum(p.scale));
        JSet(enc, "offset", JNum(p.offset));
        JSet(enc, "unit", JStr(p.unit));
        JSet(o, "encoding", enc);
        JVal g = JObj();
        JSet(g, "nx", JNum(p.nx));
        JSet(g, "ny", JNum(p.ny));
        JSet(g, "lat_n", JNum(p.latN));
        JSet(g, "lon_w", JNum(p.lonW));
        JSet(g, "dlat", JNum(p.dLat));
        JSet(g, "dlon", JNum(p.dLon));
        JSet(o, "grid", g);
        JVal fr = JArr();
        for (const RadarFrame& f : p.frames) {
            JVal x = JObj();
            JSet(x, "t", JStr(f.t));
            JSet(x, "file", JStr(f.file));
            JSet(x, "max", JNum(f.max));
            fr.a.push_back(x);
        }
        JSet(o, "frames", fr);
        JSet(prods, p.shortName, o);
    }
    JSet(idx, "products", prods);
    return WriteAtomic((fs::u8path(out) / "radar" / "index.json").u8string(), JDump(idx), err);
}
}  // namespace

int RadarScans(const RadarState& st) {
    for (const RadarProd& p : st.prod)
        if (p.shortName == "refl") return int(p.frames.size());
    return 0;
}

// An old live folder for the same box: keep its frames whose PNG is still there and go on after its newest scans.
void RadarResume(const std::string& out, const Box& box, RadarState& st) {
    const fs::path rdir = fs::u8path(out) / "radar";
    std::string text;
    JVal old;
    bool same = false;
    if (ReadFile((rdir / "index.json").u8string(), text) && tx::JParser(text).Parse(old) && old["live"].truthy()) {
        const JVal& b = old["box"];
        same = b.size() == 4 && b[size_t(0)].num() == box.latS && b[size_t(1)].num() == box.latN &&
               b[size_t(2)].num() == box.lonW && b[size_t(3)].num() == box.lonE;
    }
    if (!same) {
        std::error_code ec;
        fs::remove_all(rdir, ec);
        // the warnings of the old area go, but not warnings/nwstext: the texts are a cache (never downloaded twice)
        fs::remove(fs::u8path(out) / "warnings" / "events.geojson", ec);
        fs::remove(fs::u8path(out) / "warnings" / "national.json", ec);
        char b[160];
        std::snprintf(b, sizeof b, "new live folder for box lat %.2f..%.2f lon %.2f..%.2f", box.latS, box.latN, box.lonW, box.lonE);
        Log(b);
        return;
    }
    for (const auto& kv : old["products"].o) {
        const JVal& p = kv.second;
        RadarProd rp;
        rp.shortName = kv.first;
        rp.mrms = p["mrms"].str();
        const JVal &g = p["grid"], &e = p["encoding"];
        if (!g.isNull()) {
            rp.haveGrid = true;
            rp.nx = int(g["nx"].num());
            rp.ny = int(g["ny"].num());
            rp.latN = g["lat_n"].num();
            rp.lonW = g["lon_w"].num();
            rp.dLat = g["dlat"].num();
            rp.dLon = g["dlon"].num();
            rp.scale = e["scale"].num();
            rp.offset = e["offset"].num();
            rp.unit = e["unit"].str();
        }
        for (const JVal& f : p["frames"].a) {
            RadarFrame fr{f["t"].str(), f["file"].str(), f["max"].num()};
            if (fs::exists(rdir / fs::u8path(fr.file))) rp.frames.push_back(fr);
        }
        double t;
        if (!rp.frames.empty() && ParseIso(rp.frames.back().t, t)) {
            rp.lastKey = "CONUS/" + rp.mrms + "/" + DayStr(t) + "/MRMS_" + rp.mrms + "_" + Stamp(t) + ".grib2.gz";
            if (rp.shortName == "refl") st.lastScan = t;  // status.json shows the radar's age right away after a restart
        }
        st.prod.push_back(rp);
    }
    // the plugin waits for a fresh index.json at start: write the kept scans now (older than keepH left out, as
    // RadarStep prunes them), so the radar shows at once even when the first S3 listing fails
    const double cutOld = NowUnix() - st.keepH * 3600.0;
    for (RadarProd& p : st.prod) {
        std::vector<RadarFrame> keep;
        for (const RadarFrame& f : p.frames) {
            double t;
            if (ParseIso(f.t, t) && t < cutOld) RemoveQuiet(rdir / fs::u8path(f.file));
            else keep.push_back(f);
        }
        p.frames.swap(keep);
    }
    std::string werr;
    if (WriteIndex(out, box, st, werr)) st.dirty = false;
    else st.dirty = true, Log("radar/index.json: " + werr);  // again in the first round
    Log("resuming the live folder (same box): " + std::to_string(RadarScans(st)) + " reflectivity scans kept");
}

// The newest reflectivity scan as one nationwide frame (half resolution) for the Radar Station's display:
// radar/national/<stamp>.png + radar/national.json; only the newest three PNGs are kept.
void WriteNational(const fs::path& rdir, const std::vector<uint8_t>& gz, const std::string& mrms, double t) {
    std::error_code ec;
    fs::create_directories(rdir / "national", ec);
    const std::string name = Stamp(t) + ".png";
    tx::radar::CropInfo ci;
    std::string err;
    if (!tx::radar::NationalToPng(gz, mrms, 2, (rdir / "national" / name).u8string(), ci, err)) {
        Log("national radar " + name + ": " + err);
        return;
    }
    JVal j = JObj();
    JSet(j, "t", JStr(Iso(t)));
    JSet(j, "file", JStr("national/" + name));
    JSet(j, "nx", JNum(ci.nx));
    JSet(j, "ny", JNum(ci.ny));
    JSet(j, "lat_n", JNum(ci.latN));
    JSet(j, "lon_w", JNum(ci.lonW));
    JSet(j, "dlat", JNum(ci.dLat));
    JSet(j, "dlon", JNum(ci.dLon));
    JSet(j, "scale", JNum(ci.enc.scale));
    JSet(j, "offset", JNum(ci.enc.offset));
    if (!WriteAtomic((rdir / "national.json").u8string(), JDump(j), err)) Log("national.json: " + err);
    std::vector<fs::path> pngs;
    for (const auto& e : fs::directory_iterator(rdir / "national", ec))
        if (e.path().extension() == ".png") pngs.push_back(e.path());
    std::sort(pngs.begin(), pngs.end());
    for (size_t k = 0; k + 3 < pngs.size(); ++k) RemoveQuiet(pngs[k]);
}

// The nationwide display, from the newest reflectivity scan: its own step, run first in every round, so a fresh
// Go Live shows the whole country at once instead of after the local catch-up (~18 scans x 5 products, a minute)
// and the warning texts. The scan is kept for RadarStep (no second download).
std::map<std::string, std::string> sEarly;  // S3 key -> bytes fetched ahead
double sNatDone = 0;                         // newest scan written as the nationwide frame

bool NationalStep(const std::string& out, std::string& err) {
    const double now = NowUnix(), cut = now - 15 * 60.0;
    const fs::path rdir = fs::u8path(out) / "radar";
    const std::string mrms = "MergedReflectivityQCComposite_00.50";
    std::vector<std::string> keys;
    for (const std::string& day : std::set<std::string>{DayStr(cut), DayStr(now)}) {
        const std::string prefix = "CONUS/" + mrms + "/" + day + "/";
        if (!S3After(prefix, prefix + "MRMS_" + mrms + "_" + Stamp(std::max(cut, sNatDone)), keys, err)) return false;
    }
    std::string newest;
    double nt = 0;
    for (const std::string& key : keys) {
        double t;
        if (ScanTime(key, t) && t <= now && t > nt) nt = t, newest = key;
    }
    if (newest.empty() || nt <= sNatDone) return true;
    HttpOpts ho;
    ho.userAgent = kUa;
    std::string gz;
    if (!HttpGet(std::string(kS3) + "/" + newest, ho, gz, err)) return false;
    WriteNational(rdir, std::vector<uint8_t>(gz.begin(), gz.end()), mrms, nt);
    sNatDone = nt;
    sEarly.clear();  // only the newest is worth keeping
    sEarly[newest] = std::move(gz);
    return true;
}

bool RadarStep(const std::string& out, const Box& box, RadarState& st, std::string& err) {
    const double now = NowUnix(), cut = now - st.backfillMin * 60.0;
    const fs::path rdir = fs::u8path(out) / "radar";
    HttpOpts ho;
    ho.userAgent = kUa;
    bool ok = true;
    // list every product's new scans first, so the loading bar knows the whole job (a fresh Go Live: ~90 files)
    std::vector<std::vector<std::string>> allKeys;
    int total = 0, done = 0;
    for (const auto& pr : kProducts) {
        RadarProd& p = ProdFor(st, pr.first, pr.second);
        const std::string mrms = pr.second;
        std::vector<std::string> keys;
        for (const std::string& day : std::set<std::string>{DayStr(cut), DayStr(now)}) {
            const std::string prefix = "CONUS/" + mrms + "/" + day + "/";
            std::string after = prefix + "MRMS_" + mrms + "_" + Stamp(cut);
            if (p.lastKey > after) after = p.lastKey;
            if (!S3After(prefix, after, keys, err)) return false;
        }
        for (const std::string& key : keys) {
            double t;
            if (ScanTime(key, t) && t >= cut && t <= now) ++total;
        }
        allKeys.push_back(std::move(keys));
    }
    const bool show = total > 8;  // a catch-up, not the usual one new scan per product
    if (show) Progress(out, "radar", 0, total);
    size_t pi = 0;
    for (const auto& pr : kProducts) {
        RadarProd& p = ProdFor(st, pr.first, pr.second);
        const std::string mrms = pr.second;
        const std::vector<std::string>& keys = allKeys[pi++];
        std::error_code ec;
        fs::create_directories(rdir / pr.first, ec);
        for (const std::string& key : keys) {
            double t;
            if (!ScanTime(key, t) || t < cut || t > now) continue;  // > now: only in --now tests
            if (show) Progress(out, "radar", ++done, total);
            std::string gz;
            auto pre = sEarly.find(key);
            if (pre != sEarly.end()) {
                gz = std::move(pre->second);
                sEarly.erase(pre);
            } else if (!HttpGet(std::string(kS3) + "/" + key, ho, gz, err)) {
                ok = false;  // keep what we have; the index is written below, the rest next round
                break;
            }
            const std::string name = Stamp(t) + ".png";
            tx::radar::CropInfo ci;
            std::string cerr;
            const std::vector<uint8_t> bytes(gz.begin(), gz.end());
            if (!tx::radar::CropToPng(bytes, mrms, box.latS, box.latN, box.lonW, box.lonE,
                                      (rdir / pr.first / name).u8string(), ci, cerr)) {
                Log(std::string(pr.first) + " " + name + ": crop failed: " + cerr);
                p.lastKey = key;
                continue;
            }
            // numbers as the crop tool printed them (%.5f / %.4f / %g), so the index matches the Python feed's
            const int nx = ci.nx, ny = ci.ny;
            const double latN = RoundFmt(ci.latN, "%.5f"), lonW = RoundFmt(ci.lonW, "%.5f");
            const double dLat = RoundFmt(ci.dLat, "%.5f"), dLon = RoundFmt(ci.dLon, "%.5f");
            if (p.haveGrid && (p.nx != nx || p.ny != ny || p.latN != latN || p.lonW != lonW || p.dLat != dLat || p.dLon != dLon)) {
                for (const RadarFrame& f : p.frames) RemoveQuiet(rdir / fs::u8path(f.file));  // MRMS changed its grid
                p.frames.clear();
            }
            p.haveGrid = true;
            p.nx = nx;
            p.ny = ny;
            p.latN = latN;
            p.lonW = lonW;
            p.dLat = dLat;
            p.dLon = dLon;
            p.scale = RoundFmt(ci.enc.scale, "%g");
            p.offset = RoundFmt(ci.enc.offset, "%g");
            p.unit = ci.enc.unit;
            const double vmax = RoundFmt(ci.vmax, "%.4f");
            p.frames.push_back({Iso(t), std::string(pr.first) + "/" + name, vmax});
            p.lastKey = key;
            st.dirty = true;
            if (p.shortName == "refl") {
                st.lastScan = t;
                char b[96];
                std::snprintf(b, sizeof b, "radar %sZ  max %.0f dBZ  (%.1f min old)", Iso(t).substr(11, 8).c_str(), vmax,
                              (NowUnix() - t) / 60.0);
                Log(b);
            }
        }
        if (!ok) break;
    }
    if (show) Progress(out, "", total, total);
    // prune
    const double old = now - st.keepH * 3600.0;
    for (RadarProd& p : st.prod) {
        std::vector<RadarFrame> keep;
        for (const RadarFrame& f : p.frames) {
            double t;
            if (ParseIso(f.t, t) && t < old) {
                RemoveQuiet(rdir / fs::u8path(f.file));
                st.dirty = true;
            } else {
                keep.push_back(f);
            }
        }
        p.frames.swap(keep);
    }
    if (st.dirty || !fs::exists(rdir / "index.json")) {
        std::string werr;
        if (!WriteIndex(out, box, st, werr)) {
            if (err.empty()) err = werr;
            return false;
        }
        st.dirty = false;
    }
    return ok;
}

}  // namespace live

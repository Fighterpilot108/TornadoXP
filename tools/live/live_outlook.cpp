// TornadoXP live feed helper - SPC Day 1 TORNADO outlook areas from the IEM archive (no requests to SPC/NOAA).
// IEM returns every Day 1 issuance in a time window as a zipped shapefile; we keep CATEGORY TORNADO, DAY 1,
// grouped by PRODISS -> outlook.json. Same as tools/outlook.py (download / _dbf / _shp / parse / fetch_json).
#include "live.h"
#include "radar.h"  // InflateRaw (stb zlib)

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>

namespace fs = std::filesystem;

namespace live {

namespace {
const char* kUa = "TornadoXP (X-Plane plugin; SPC outlook areas via IEM, a few requests a day)";

uint16_t U16(const std::string& d, size_t p) { return uint16_t((unsigned char)d[p] | (unsigned char)d[p + 1] << 8); }
uint32_t U32(const std::string& d, size_t p) { return uint32_t(U16(d, p)) | uint32_t(U16(d, p + 2)) << 16; }
int32_t I32(const std::string& d, size_t p) { return int32_t(U32(d, p)); }
int32_t I32be(const std::string& d, size_t p) {
    return int32_t(uint32_t((unsigned char)d[p]) << 24 | uint32_t((unsigned char)d[p + 1]) << 16 |
                   uint32_t((unsigned char)d[p + 2]) << 8 | uint32_t((unsigned char)d[p + 3]));
}
double F64(const std::string& d, size_t p) {
    double v;
    std::memcpy(&v, d.data() + p, 8);
    return v;
}

// the files of a zip archive (stored or deflated), by name
bool Unzip(const std::string& z, std::map<std::string, std::string>& files, std::string& err) {
    if (z.size() < 22) { err = "outlook: not a zip"; return false; }
    size_t eocd = std::string::npos;
    for (size_t p = z.size() - 22 + 1; p-- > 0 && z.size() - p < 22 + 65536;)
        if (U32(z, p) == 0x06054b50) { eocd = p; break; }
    if (eocd == std::string::npos) { err = "outlook: zip end record missing"; return false; }
    const size_t n = U16(z, eocd + 10);
    size_t cd = U32(z, eocd + 16);
    for (size_t i = 0; i < n; ++i) {
        if (cd + 46 > z.size() || U32(z, cd) != 0x02014b50) { err = "outlook: bad zip directory"; return false; }
        const int method = U16(z, cd + 10);
        const size_t csize = U32(z, cd + 20), usize = U32(z, cd + 24);
        const size_t nl = U16(z, cd + 28), xl = U16(z, cd + 30), cl = U16(z, cd + 32);
        const size_t lho = U32(z, cd + 42);
        const std::string name = z.substr(cd + 46, nl);
        cd += 46 + nl + xl + cl;
        if (lho + 30 > z.size() || U32(z, lho) != 0x04034b50) { err = "outlook: bad zip entry"; return false; }
        const size_t data = lho + 30 + U16(z, lho + 26) + U16(z, lho + 28);
        if (data + csize > z.size()) { err = "outlook: zip entry cut short"; return false; }
        if (method == 0) {
            files[name] = z.substr(data, csize);
        } else if (method == 8) {
            std::vector<uint8_t> o;
            if (!tx::radar::InflateRaw(reinterpret_cast<const uint8_t*>(z.data() + data), csize, o) || o.size() != usize) {
                err = "outlook: could not unpack " + name;
                return false;
            }
            files[name] = std::string(o.begin(), o.end());
        }
    }
    return true;
}

std::string Strip(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;  // Python str.strip()
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

// .dbf: one map per record (latin-1 text, stripped)
bool Dbf(const std::string& d, std::vector<std::map<std::string, std::string>>& rows, std::string& err) {
    if (d.size() < 32) { err = "outlook: dbf too short"; return false; }
    const uint32_t n = U32(d, 4);
    const size_t hl = U16(d, 8), rl = U16(d, 10);
    std::vector<std::pair<std::string, size_t>> fields;
    for (size_t p = 32; p < d.size() && (unsigned char)d[p] != 0x0D; p += 32) {
        if (p + 17 > d.size()) { err = "outlook: dbf header cut short"; return false; }
        std::string name = d.substr(p, 11);
        name = name.substr(0, name.find('\0'));
        fields.emplace_back(name, (unsigned char)d[p + 16]);
    }
    size_t p = hl;
    for (uint32_t i = 0; i < n; ++i, p += rl) {
        if (p + rl > d.size()) { err = "outlook: dbf records cut short"; return false; }
        size_t o = p + 1;
        std::map<std::string, std::string> row;
        for (const auto& f : fields) {
            std::string v;
            for (size_t k = 0; k < f.second; ++k) {  // latin-1 -> UTF-8
                const unsigned char c = (unsigned char)d[o + k];
                if (c < 0x80) v += char(c);
                else { v += char(0xC0 | (c >> 6)); v += char(0x80 | (c & 0x3F)); }
            }
            row[f.first] = Strip(v);
            o += f.second;
        }
        rows.push_back(std::move(row));
    }
    return true;
}

// .shp polygon records -> rings per record ([lon, lat] rounded to 5 decimals); null shape -> isNull
bool Shp(const std::string& d, std::vector<JVal>& out, std::string& err) {
    size_t p = 100;
    while (p + 8 <= d.size()) {
        const size_t len = size_t(I32be(d, p + 4)) * 2;
        const size_t c = p + 8;
        p += 8 + len;
        if (c + 4 > d.size() || p > d.size()) { err = "outlook: shp record cut short"; return false; }
        const int type = I32(d, c);
        if (type == 0) { out.push_back(JNull()); continue; }
        if (type != 5 && type != 15 && type != 25) {
            err = "outlook: unexpected shape type " + std::to_string(type);
            return false;
        }
        const int nparts = I32(d, c + 36), npts = I32(d, c + 40);
        const size_t q = c + 44 + 4 * size_t(nparts);
        if (nparts < 0 || npts < 0 || q + 16 * size_t(npts) > d.size()) { err = "outlook: shp polygon cut short"; return false; }
        std::vector<int> parts;
        for (int k = 0; k < nparts; ++k) parts.push_back(I32(d, c + 44 + 4 * size_t(k)));
        parts.push_back(npts);
        JVal rings = JArr();
        for (int k = 0; k < nparts; ++k) {
            JVal ring = JArr();
            for (int i = parts[k]; i < parts[k + 1]; ++i) {
                JVal pt = JArr();
                pt.a.push_back(JNum(RoundFmt(F64(d, q + 16 * size_t(i)), "%.5f")));
                pt.a.push_back(JNum(RoundFmt(F64(d, q + 16 * size_t(i) + 8), "%.5f")));
                ring.a.push_back(pt);
            }
            rings.a.push_back(ring);
        }
        out.push_back(rings);
    }
    return true;
}

bool UnixStamp(const std::string& s, double& t) {  // YYYYMMDDHHMM (UTC)
    int y, mo, d, h, mi;
    if (s.size() != 12 || std::sscanf(s.c_str(), "%4d%2d%2d%2d%2d", &y, &mo, &d, &h, &mi) != 5) return false;
    t = UnixFromFields(y, mo, d, h, mi, 0);
    return true;
}

std::string IsoMin(double t) { return Iso(t).substr(0, 16) + "Z"; }  // 2026-04-17T00:00Z
std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
}  // namespace

bool OutlookFetch(double start, double end, JVal& doc, std::string& err) {
    const std::string url = "https://mesonet.agron.iastate.edu/cgi-bin/request/gis/outlooks.py?d=1&type=C&sts=" +
                            IsoMin(start) + "&ets=" + IsoMin(end);
    HttpOpts ho;
    ho.userAgent = kUa;
    ho.timeoutS = 60;
    ho.tries = 3;
    ho.retryBaseS = 5;
    std::string zbytes;
    if (!HttpGet(url, ho, zbytes, err)) return false;
    std::map<std::string, std::string> files;
    if (!Unzip(zbytes, files, err)) return false;
    const std::string *shp = nullptr, *dbf = nullptr;
    for (const auto& kv : files) {
        const std::string n = Lower(kv.first);
        if (!shp && n.size() > 4 && n.compare(n.size() - 4, 4, ".shp") == 0) shp = &kv.second;
        if (!dbf && n.size() > 4 && n.compare(n.size() - 4, 4, ".dbf") == 0) dbf = &kv.second;
    }
    if (!shp || !dbf) { err = "outlook: zip has no .shp / .dbf"; return false; }
    std::vector<std::map<std::string, std::string>> rows;
    std::vector<JVal> shapes;
    if (!Dbf(*dbf, rows, err) || !Shp(*shp, shapes, err)) return false;
    if (rows.size() != shapes.size()) {
        err = "outlook: shapefile has " + std::to_string(rows.size()) + " records but " + std::to_string(shapes.size()) + " shapes";
        return false;
    }
    std::vector<std::pair<std::string, JVal>> iss;  // PRODISS -> issuance, first-seen order
    for (size_t i = 0; i < rows.size(); ++i) {
        auto& row = rows[i];
        const std::string day = row.count("DAY") ? row["DAY"] : "";
        if (shapes[i].isNull() || row["CATEGORY"] != "TORNADO" || (day != "1" && day != "1.0")) continue;
        const std::string key = row["PRODISS"];
        auto it = std::find_if(iss.begin(), iss.end(), [&](const auto& kv) { return kv.first == key; });
        if (it == iss.end()) {
            double prodiss, issue, expire;
            if (!UnixStamp(row["PRODISS"], prodiss) || !UnixStamp(row["ISSUE"], issue) || !UnixStamp(row["EXPIRE"], expire)) {
                err = "outlook: bad time in record " + std::to_string(i);
                return false;
            }
            const std::string cyc = row.count("CYCLE") ? row["CYCLE"] : "";
            JVal o = JObj();
            JSet(o, "prodiss", JNum(prodiss));
            JSet(o, "issue", JNum(issue));
            JSet(o, "expire", JNum(expire));
            JSet(o, "cycle", JNum(double(int(cyc.empty() ? -1.0 : std::strtod(cyc.c_str(), nullptr)))));
            JSet(o, "areas", JArr());
            iss.emplace_back(key, o);
            it = iss.end() - 1;
        }
        JVal area = JObj();
        JSet(area, "threshold", JStr(row["THRESHOLD"]));
        JSet(area, "rings", shapes[i]);
        it->second.o.back().second.a.push_back(area);  // "areas" is the last key
    }
    std::stable_sort(iss.begin(), iss.end(),
                     [](const auto& a, const auto& b) { return a.second["prodiss"].num() < b.second["prodiss"].num(); });
    doc = JObj();
    JSet(doc, "source", JStr("SPC Day 1 tornado outlook via Iowa Environmental Mesonet (IEM) archive"));
    JSet(doc, "generated_at", JStr(Iso(WallUnix())));
    JVal win = JArr();
    win.a.push_back(JStr(IsoMin(start)));
    win.a.push_back(JStr(IsoMin(end)));
    JSet(doc, "window", win);
    JVal list = JArr();
    for (auto& kv : iss) list.a.push_back(kv.second);
    JSet(doc, "issuances", list);
    return true;
}

bool OutlookStep(const std::string& out, std::string& err) {
    const double end = NowUnix();
    JVal doc;
    if (!OutlookFetch(end - 30 * 3600.0, end, doc, err)) return false;
    if (!WriteAtomic((fs::u8path(out) / "outlook.json").u8string(), JDump(doc), err)) return false;
    Log("outlook: " + std::to_string(doc["issuances"].size()) + " issuances (SPC day 1 tornado areas via IEM)");
    return true;
}

}  // namespace live

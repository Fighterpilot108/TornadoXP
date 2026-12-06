// TornadoXP - road network from X-Plane DSF scenery tiles. See dsfroads.h.
// Format: developer.x-plane.com/article/dsf-file-format-specification (little-endian atoms: uint32 id, uint32 length
// including the 8-byte header; 16-byte MD5 footer).
#include "dsfroads.h"

extern "C" {
#include "7z.h"
#include "7zAlloc.h"
#include "7zCrc.h"
#include "Alloc.h"
}

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace tx {

// ---------------------------------------------------------------- 7z (in memory)
namespace {
struct MemIn {
    ISeekInStream vt;  // first member: the SDK hands us back a pointer to it
    const unsigned char* data;
    size_t size, pos;
};
SRes MemRead(ISeekInStreamPtr p, void* buf, size_t* size) {
    MemIn* m = (MemIn*)(void*)p;
    size_t n = std::min(*size, m->size - m->pos);
    std::memcpy(buf, m->data + m->pos, n);
    m->pos += n;
    *size = n;
    return SZ_OK;
}
SRes MemSeek(ISeekInStreamPtr p, Int64* pos, ESzSeek origin) {
    MemIn* m = (MemIn*)(void*)p;
    Int64 base = origin == SZ_SEEK_SET ? 0 : origin == SZ_SEEK_CUR ? Int64(m->pos) : Int64(m->size);
    Int64 np = base + *pos;
    if (np < 0 || np > Int64(m->size)) return SZ_ERROR_PARAM;
    m->pos = size_t(np);
    *pos = np;
    return SZ_OK;
}

bool Un7z(const std::vector<unsigned char>& arc, std::vector<unsigned char>& out, std::string& err) {
    static bool crcInit = false;
    if (!crcInit) {
        CrcGenerateTable();
        crcInit = true;
    }
    MemIn in{};
    in.vt.Read = MemRead;
    in.vt.Seek = MemSeek;
    in.data = arc.data();
    in.size = arc.size();
    CLookToRead2 look{};
    LookToRead2_CreateVTable(&look, False);
    const size_t kBuf = size_t(1) << 18;
    look.buf = (Byte*)ISzAlloc_Alloc(&g_Alloc, kBuf);
    look.bufSize = kBuf;
    look.realStream = &in.vt;
    LookToRead2_INIT(&look)
    CSzArEx db;
    SzArEx_Init(&db);
    SRes res = SzArEx_Open(&db, &look.vt, &g_Alloc, &g_Alloc);
    bool ok = false;
    if (res != SZ_OK) {
        err = "7z open failed (" + std::to_string(res) + ")";
    } else {
        for (UInt32 i = 0; i < db.NumFiles && !ok; ++i) {
            if (SzArEx_IsDir(&db, i)) continue;
            UInt32 blockIndex = 0xFFFFFFFF;
            Byte* outBuf = nullptr;
            size_t outBufSize = 0, offset = 0, processed = 0;
            res = SzArEx_Extract(&db, &look.vt, i, &blockIndex, &outBuf, &outBufSize, &offset, &processed, &g_Alloc,
                                 &g_Alloc);
            if (res == SZ_OK) {
                out.assign(outBuf + offset, outBuf + offset + processed);
                ok = true;
            } else {
                err = "7z extract failed (" + std::to_string(res) + ")";
            }
            ISzAlloc_Free(&g_Alloc, outBuf);
        }
        if (!ok && err.empty()) err = "7z archive is empty";
    }
    SzArEx_Free(&db, &g_Alloc);
    ISzAlloc_Free(&g_Alloc, look.buf);
    return ok;
}

// ---------------------------------------------------------------- DSF atoms
constexpr uint32_t Id(const char* s) {  // 'GEOD' as the uint32 written little-endian
    return (uint32_t(uint8_t(s[0])) << 24) | (uint32_t(uint8_t(s[1])) << 16) | (uint32_t(uint8_t(s[2])) << 8) |
           uint32_t(uint8_t(s[3]));
}
uint32_t U32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
uint16_t U16(const unsigned char* p) { return uint16_t(p[0] | (p[1] << 8)); }
float F32(const unsigned char* p) {
    float f;
    std::memcpy(&f, p, 4);
    return f;
}

struct Atom {
    uint32_t id;
    const unsigned char* data;  // payload
    size_t size;
};
std::vector<Atom> Atoms(const unsigned char* p, size_t n) {
    std::vector<Atom> v;
    size_t i = 0;
    while (i + 8 <= n) {
        const uint32_t id = U32(p + i), len = U32(p + i + 8 - 4);
        if (len < 8 || i + len > n) break;
        v.push_back({id, p + i + 8, len - 8});
        i += len;
    }
    return v;
}
std::vector<std::string> Strings(const Atom& a) {
    std::vector<std::string> v;
    size_t i = 0;
    while (i < a.size) {
        const char* s = reinterpret_cast<const char*>(a.data + i);
        size_t l = strnlen(s, a.size - i);
        v.emplace_back(s, l);
        i += l + 1;
    }
    if (!v.empty() && v.back().empty()) v.pop_back();
    return v;
}

// A 32-bit point pool, decoded and scaled: planes x count doubles (plane-major).
struct Pool32 {
    uint32_t count = 0;
    int planes = 0;
    std::vector<double> v;
    double At(uint32_t i, int plane) const { return v[size_t(plane) * count + i]; }
};
bool DecodePool32(const Atom& a, Pool32& out) {
    if (a.size < 5) return false;
    const unsigned char* p = a.data;
    const unsigned char* end = a.data + a.size;
    out.count = U32(p);
    out.planes = p[4];
    p += 5;
    std::vector<uint32_t> raw(size_t(out.count) * out.planes);
    for (int pl = 0; pl < out.planes; ++pl) {
        if (p >= end) return false;
        const int enc = *p++;
        uint32_t* dst = raw.data() + size_t(pl) * out.count;
        uint32_t i = 0;
        if (enc & 2) {  // RLE
            while (i < out.count) {
                if (p >= end) return false;
                const int code = *p++, n = code & 0x7F;
                if (code & 0x80) {
                    if (p + 4 > end) return false;
                    const uint32_t val = U32(p);
                    p += 4;
                    for (int k = 0; k < n && i < out.count; ++k) dst[i++] = val;
                } else {
                    if (p + 4 * size_t(n) > end) return false;
                    for (int k = 0; k < n && i < out.count; ++k, p += 4) dst[i++] = U32(p);
                }
            }
        } else {
            if (p + 4 * size_t(out.count) > end) return false;
            for (; i < out.count; ++i, p += 4) dst[i] = U32(p);
        }
        if (enc & 1)  // differenced: running sum (wraps)
            for (uint32_t k = 1; k < out.count; ++k) dst[k] += dst[k - 1];
    }
    out.v.assign(raw.begin(), raw.end());
    return true;
}
void ScalePool(const Atom& sc, Pool32& p) {
    for (int pl = 0; pl < p.planes && size_t(pl) * 8 + 8 <= sc.size; ++pl) {
        const double mul = F32(sc.data + pl * 8), off = F32(sc.data + pl * 8 + 4);
        double* d = p.v.data() + size_t(pl) * p.count;
        // value = raw / 4294967295 * multiplier + offset (a multiplier of 0 means the plane is unscaled)
        if (mul != 0.0)
            for (uint32_t i = 0; i < p.count; ++i) d[i] = d[i] / 4294967295.0 * mul + off;
    }
}
}  // namespace

bool ReadDsfRoads(const std::string& path, DsfRoads& out, std::string& err) {
    out = DsfRoads{};
    std::vector<unsigned char> file;
    {
        std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
        if (!f) {
            err = "cannot open " + path;
            return false;
        }
        file.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    std::vector<unsigned char> dsf;
    if (file.size() >= 6 && std::memcmp(file.data(), "7z\xBC\xAF\x27\x1C", 6) == 0) {
        if (!Un7z(file, dsf, err)) return false;
    } else {
        dsf.swap(file);
    }
    if (dsf.size() < 12 + 16 || std::memcmp(dsf.data(), "XPLNEDSF", 8) != 0) {
        err = "not a DSF";
        return false;
    }
    const auto top = Atoms(dsf.data() + 12, dsf.size() - 12 - 16);
    std::vector<Pool32> pools;
    std::vector<Atom> scales;
    const Atom* cmds = nullptr;
    for (const Atom& a : top) {
        if (a.id == Id("HEAD")) {
            for (const Atom& s : Atoms(a.data, a.size))
                if (s.id == Id("PROP")) {
                    auto kv = Strings(s);
                    for (size_t i = 0; i + 1 < kv.size(); i += 2) {
                        const double v = std::atof(kv[i + 1].c_str());
                        if (kv[i] == "sim/west") out.west = v;
                        else if (kv[i] == "sim/east") out.east = v;
                        else if (kv[i] == "sim/south") out.south = v;
                        else if (kv[i] == "sim/north") out.north = v;
                    }
                }
        } else if (a.id == Id("DEFN")) {
            for (const Atom& s : Atoms(a.data, a.size))
                if (s.id == Id("NETW")) out.netDefs = Strings(s);
        } else if (a.id == Id("GEOD")) {
            for (const Atom& s : Atoms(a.data, a.size)) {
                if (s.id == Id("PO32")) {
                    Pool32 p;
                    if (!DecodePool32(s, p)) {
                        err = "bad PO32 pool";
                        return false;
                    }
                    pools.push_back(std::move(p));
                } else if (s.id == Id("SC32")) {
                    scales.push_back(s);
                }
            }
        } else if (a.id == Id("CMDS")) {
            cmds = &a;
        }
    }
    for (size_t i = 0; i < pools.size() && i < scales.size(); ++i) ScalePool(scales[i], pools[i]);
    for (size_t i = 0; i < pools.size(); ++i) {
        const Pool32& pl = pools[i];
        std::string s = "PO32 " + std::to_string(i) + ": " + std::to_string(pl.count) + " points, " +
                        std::to_string(pl.planes) + " planes";
        for (int k = 0; k < pl.planes && pl.count; ++k) {
            double lo = pl.At(0, k), hi = lo;
            for (uint32_t j = 0; j < pl.count; ++j) {
                lo = std::min(lo, pl.At(j, k));
                hi = std::max(hi, pl.At(j, k));
            }
            char b[64];
            std::snprintf(b, sizeof b, " [%.4f..%.4f]", lo, hi);
            s += b;
        }
        out.diag.push_back(s);
    }
    if (!cmds) {
        err = "no CMDS atom";
        return false;
    }

    // ---- commands
    const unsigned char* p = cmds->data;
    const unsigned char* end = cmds->data + cmds->size;
    uint32_t poolIdx = 0, junctionOff = 0, def = 0, subtype = 0;
    auto chain = [&](const std::vector<uint32_t>& idx) {
        if (poolIdx >= pools.size()) return;
        const Pool32& pl = pools[poolIdx];
        if (pl.planes < 2) return;
        for (size_t k = 1; k < idx.size(); ++k) {
            const uint32_t a = idx[k - 1], b = idx[k];
            if (a >= pl.count || b >= pl.count) continue;
            out.segs.push_back({pl.At(a, 0), pl.At(a, 1), pl.At(b, 0), pl.At(b, 1), int(def), int(subtype)});
        }
    };
    auto need = [&](size_t n) { return p + n <= end; };
    std::vector<uint32_t> idx;
    while (p < end) {
        const int c = *p++;
        switch (c) {
            case 1: if (!need(2)) goto bad; poolIdx = U16(p); p += 2; break;
            case 2: if (!need(4)) goto bad; junctionOff = U32(p); p += 4; break;
            case 3: if (!need(1)) goto bad; def = *p; p += 1; break;
            case 4: if (!need(2)) goto bad; def = U16(p); p += 2; break;
            case 5: if (!need(4)) goto bad; def = U32(p); p += 4; break;
            case 6: if (!need(1)) goto bad; subtype = *p; p += 1; break;
            case 7: p += 2; break;
            case 8: p += 4; break;
            case 9: {
                if (!need(1)) goto bad;
                const int n = *p++;
                if (!need(2 * size_t(n))) goto bad;
                idx.clear();
                for (int k = 0; k < n; ++k, p += 2) idx.push_back(junctionOff + U16(p));
                chain(idx);
                break;
            }
            case 10: {
                if (!need(4)) goto bad;
                const uint32_t a = junctionOff + U16(p), b = junctionOff + U16(p + 2);
                p += 4;
                idx.clear();
                for (uint32_t k = a; k < b; ++k) idx.push_back(k);
                chain(idx);
                break;
            }
            case 11: {
                if (!need(1)) goto bad;
                const int n = *p++;
                if (!need(4 * size_t(n))) goto bad;
                idx.clear();
                for (int k = 0; k < n; ++k, p += 4) idx.push_back(U32(p));
                chain(idx);
                break;
            }
            case 12: { if (!need(3)) goto bad; const int n = p[2]; p += 3 + 2 * size_t(n); break; }
            case 13: p += 6; break;
            case 14: {
                if (!need(3)) goto bad;
                const int w = p[2];
                p += 3;
                for (int k = 0; k < w; ++k) {
                    if (!need(1)) goto bad;
                    const int n = *p++;
                    p += 2 * size_t(n);
                }
                break;
            }
            case 15: { if (!need(3)) goto bad; const int n = p[2]; p += 3 + 2 * (size_t(n) + 1); break; }
            case 16: break;
            case 17: p += 1; break;
            case 18: p += 9; break;
            case 23: case 26: case 29: { if (!need(1)) goto bad; const int n = *p++; p += 2 * size_t(n); break; }
            case 24: case 27: case 30: { if (!need(1)) goto bad; const int n = *p++; p += 4 * size_t(n); break; }
            case 25: case 28: case 31: p += 4; break;
            case 32: { if (!need(1)) goto bad; const int n = *p++; p += n; break; }
            case 33: { if (!need(2)) goto bad; const int n = U16(p); p += 2 + n; break; }
            case 34: { if (!need(4)) goto bad; const uint32_t n = U32(p); p += 4 + size_t(n); break; }
            default:
                err = "unknown DSF command " + std::to_string(c) + " at byte " + std::to_string(p - 1 - cmds->data);
                return !out.segs.empty();
        }
    }
    out.typeSource = "SET_ROAD_SUBTYPE8";
    return true;
bad:
    err = "truncated DSF command stream";
    return !out.segs.empty();
}

}  // namespace tx

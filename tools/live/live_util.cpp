// TornadoXP live feed helper - clock, log, files, url, json output.
#include "live.h"

#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace live {

// ------------------------------------------------------------------ clock
double gClockOffset = 0;
double gClockFixed = 0;
std::string gTestIemDownFile;

double WallUnix() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(system_clock::now().time_since_epoch()).count();
}
double NowUnix() { return gClockFixed > 0 ? gClockFixed : WallUnix() + gClockOffset; }

static std::tm Gm(double t) {
    const std::time_t s = std::time_t(std::floor(t));
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &s);
#else
    gmtime_r(&s, &tm);
#endif
    return tm;
}
static std::string Fmt(double t, const char* f) {
    const std::tm tm = Gm(t);
    char b[64];
    std::strftime(b, sizeof b, f, &tm);
    return b;
}
std::string Iso(double t) { return Fmt(t, "%Y-%m-%dT%H:%M:%SZ"); }
std::string Stamp(double t) { return Fmt(t, "%Y%m%d-%H%M%S"); }
std::string DayStr(double t) { return Fmt(t, "%Y%m%d"); }

double UnixFromFields(int y, int mo, int d, int h, int mi, int s) {
    // days from civil (Howard Hinnant), no time zone involved
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = unsigned((153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = (long long)era * 146097 + (long long)doe - 719468;
    return double(days * 86400LL + h * 3600LL + mi * 60LL + s);
}
double DayStart(double t) { return std::floor(t / 86400.0) * 86400.0; }

bool ParseIso(const std::string& s, double& t) {
    int y, mo, d, h, mi, sec;
    char z = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%c", &y, &mo, &d, &h, &mi, &sec, &z) != 7 || z != 'Z') return false;
    t = UnixFromFields(y, mo, d, h, mi, sec);
    return true;
}
bool ParseStamp(const std::string& s, double& t) {
    int y, mo, d, h, mi, sec;
    if (s.size() != 15 || std::sscanf(s.c_str(), "%4d%2d%2d-%2d%2d%2d", &y, &mo, &d, &h, &mi, &sec) != 6) return false;
    t = UnixFromFields(y, mo, d, h, mi, sec);
    return true;
}

void SleepS(double s) {
    if (s > 0) std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<long long>(s * 1000)));
}

// ------------------------------------------------------------------ log
static std::string sLogPath;
static std::mutex sLogMu;

void LogInit(const std::string& path) { sLogPath = path; }

void Log(const std::string& msg) {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char ts[32];
    std::strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S ", &tm);
    const std::string line = ts + msg;
    std::lock_guard<std::mutex> lk(sLogMu);
    std::cout << line << std::endl;
    if (!sLogPath.empty()) {
        std::ofstream f(fs::u8path(sLogPath), std::ios::app | std::ios::binary);
        if (f) f << line << "\n";
    }
}

// ------------------------------------------------------------------ files
bool ReadFile(const std::string& path, std::string& out) {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool WriteFileRaw(const std::string& path, const std::string& data) {
    std::ofstream f(fs::u8path(path), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), std::streamsize(data.size()));
    return bool(f);
}

bool WriteAtomic(const std::string& path, const std::string& data, std::string& err) {
    const std::string tmp = path + ".tmp";
    if (!WriteFileRaw(tmp, data)) {
        err = "could not write " + tmp;
        return false;
    }
    // Windows refuses to replace a file another program has open (the plugin reads these every few seconds):
    // wait for it instead of failing (2026-12-03: the likely cause of the Python feed stopping after ~45 min)
    for (int k = 0; k < 40; ++k) {
#ifdef _WIN32
        if (MoveFileExW(fs::u8path(tmp).wstring().c_str(), fs::u8path(path).wstring().c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
#else
        if (std::rename(tmp.c_str(), path.c_str()) == 0) return true;
#endif
        SleepS(0.05);
    }
    err = "could not replace " + path + " (still in use after 2 s)";
    return false;
}

// ------------------------------------------------------------------ url
std::string QuotePlus(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
            c == '-' || c == '~')
            o += char(c);
        else if (c == ' ')
            o += '+';
        else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        }
    }
    return o;
}

std::string UrlEncode(const std::vector<std::pair<std::string, std::string>>& q) {
    std::string o;
    for (const auto& kv : q) {
        if (!o.empty()) o += '&';
        o += QuotePlus(kv.first) + "=" + QuotePlus(kv.second);
    }
    return o;
}

// ------------------------------------------------------------------ json output
JVal JStr(const std::string& s) { JVal v; v.type = JVal::Str; v.s = s; return v; }
JVal JNum(double d) { JVal v; v.type = JVal::Num; v.n = d; return v; }
JVal JBool(bool b) { JVal v; v.type = JVal::Bool; v.b = b; return v; }
JVal JNull() { return JVal{}; }
JVal JArr() { JVal v; v.type = JVal::Arr; return v; }
JVal JObj() { JVal v; v.type = JVal::Obj; return v; }
void JSet(JVal& obj, const std::string& key, JVal v) { obj.o.emplace_back(key, std::move(v)); }

double RoundFmt(double v, const char* fmt) {
    char b[64];
    std::snprintf(b, sizeof b, fmt, v);
    return std::strtod(b, nullptr);
}

static void DumpStr(const std::string& s, std::string& o) {
    o += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else {
                    o += char(c);  // UTF-8 passes through
                }
        }
    }
    o += '"';
}

static void DumpVal(const JVal& v, std::string& o) {
    switch (v.type) {
        case JVal::Null: o += "null"; break;
        case JVal::Bool: o += v.b ? "true" : "false"; break;
        case JVal::Num: {
            if (!std::isfinite(v.n)) { o += "null"; break; }
            char b[32];
            auto r = std::to_chars(b, b + sizeof b, v.n);  // shortest round-trip, like Python's repr
            o.append(b, r.ptr);
            break;
        }
        case JVal::Str: DumpStr(v.s, o); break;
        case JVal::Arr:
            o += '[';
            for (size_t i = 0; i < v.a.size(); ++i) {
                if (i) o += ',';
                DumpVal(v.a[i], o);
            }
            o += ']';
            break;
        case JVal::Obj:
            o += '{';
            for (size_t i = 0; i < v.o.size(); ++i) {
                if (i) o += ',';
                DumpStr(v.o[i].first, o);
                o += ':';
                DumpVal(v.o[i].second, o);
            }
            o += '}';
            break;
    }
}

std::string JDump(const JVal& v) {
    std::string o;
    DumpVal(v, o);
    return o;
}

void Progress(const std::string& out, const std::string& stage, int done, int total) {
    static double last = 0;
    static std::string lastStage;
    const double w = WallUnix();
    if (stage == lastStage && done < total && w - last < 0.3) return;  // rate limit (first, last and stage changes go out)
    last = w, lastStage = stage;
    char b[160];
    std::snprintf(b, sizeof b, "{\"stage\":\"%s\",\"done\":%d,\"total\":%d,\"wall\":%.1f}", stage.c_str(), done, total, w);
    std::string err;
    WriteAtomic((fs::u8path(out) / "progress.json").u8string(), b, err);
}

}  // namespace live

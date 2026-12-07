// TornadoXP live feed helper - HTTPS GET.
// Windows: WinHTTP (part of Windows; Windows certificate store and proxy settings). Linux: libcurl, loaded at run
// time (libcurl.so.4 is on practically every desktop Linux); without it the feed reports an error, no crash.
#include "live.h"

#include <cstdio>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#else
#include <dlfcn.h>
#endif

namespace live {

namespace {

#ifdef _WIN32
std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string WinErr(const char* what) {
    char b[96];
    std::snprintf(b, sizeof b, "%s failed (error %lu)", what, GetLastError());
    return b;
}

struct H {
    HINTERNET h = nullptr;
    ~H() { if (h) WinHttpCloseHandle(h); }
};

bool GetOnce(const std::string& url, const HttpOpts& o, std::string& body, std::string& err) {
    const std::wstring wurl = Widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[4096];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    uc.dwExtraInfoLength = 1;  // ask for the query too (pointer into wurl)
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { err = WinErr("bad url: WinHttpCrackUrl"); return false; }
    std::wstring object(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength) object.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);

    H ses, con, req;
    ses.h = WinHttpOpen(Widen(o.userAgent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses.h)  // automatic proxy needs Windows 8.1+; fall back to the default settings
        ses.h = WinHttpOpen(Widen(o.userAgent).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses.h) { err = WinErr("WinHttpOpen"); return false; }
    const int ms = o.timeoutS * 1000;
    WinHttpSetTimeouts(ses.h, ms, ms, ms, ms);
    con.h = WinHttpConnect(ses.h, std::wstring(uc.lpszHostName, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    if (!con.h) { err = WinErr("WinHttpConnect"); return false; }
    req.h = WinHttpOpenRequest(con.h, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                               uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req.h) { err = WinErr("WinHttpOpenRequest"); return false; }
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        err = WinErr("connection: WinHttpSendRequest");
        return false;
    }
    if (!WinHttpReceiveResponse(req.h, nullptr)) { err = WinErr("no response: WinHttpReceiveResponse"); return false; }
    DWORD status = 0, len = sizeof status;
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &len, WINHTTP_NO_HEADER_INDEX);
    body.clear();
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail)) { err = WinErr("download: WinHttpQueryDataAvailable"); return false; }
        if (avail == 0) break;
        const size_t at = body.size();
        body.resize(at + avail);
        DWORD got = 0;
        if (!WinHttpReadData(req.h, body.data() + at, avail, &got)) { err = WinErr("download: WinHttpReadData"); return false; }
        body.resize(at + got);
    }
    if (status != 200) {
        char b[64];
        std::snprintf(b, sizeof b, "HTTP Error %lu", status);
        err = b;
        return false;
    }
    return true;
}

#else  // Linux: libcurl through dlopen (no headers or link-time dependency)

using CURL = void;
typedef CURL* (*FnInit)();
typedef int (*FnSetopt)(CURL*, int, ...);
typedef int (*FnPerform)(CURL*);
typedef void (*FnCleanup)(CURL*);
typedef int (*FnGetinfo)(CURL*, int, ...);
typedef const char* (*FnStrerror)(int);
typedef int (*FnGlobalInit)(long);

struct Curl {
    bool tried = false, ok = false;
    FnInit init = nullptr;
    FnSetopt setopt = nullptr;
    FnPerform perform = nullptr;
    FnCleanup cleanup = nullptr;
    FnGetinfo getinfo = nullptr;
    FnStrerror strerror = nullptr;
    bool Load() {
        if (tried) return ok;
        tried = true;
        void* lib = nullptr;
        for (const char* n : {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"})
            if ((lib = dlopen(n, RTLD_NOW))) break;
        if (!lib) return false;
        auto gi = reinterpret_cast<FnGlobalInit>(dlsym(lib, "curl_global_init"));
        init = reinterpret_cast<FnInit>(dlsym(lib, "curl_easy_init"));
        setopt = reinterpret_cast<FnSetopt>(dlsym(lib, "curl_easy_setopt"));
        perform = reinterpret_cast<FnPerform>(dlsym(lib, "curl_easy_perform"));
        cleanup = reinterpret_cast<FnCleanup>(dlsym(lib, "curl_easy_cleanup"));
        getinfo = reinterpret_cast<FnGetinfo>(dlsym(lib, "curl_easy_getinfo"));
        strerror = reinterpret_cast<FnStrerror>(dlsym(lib, "curl_easy_strerror"));
        ok = gi && init && setopt && perform && cleanup && getinfo && strerror;
        if (ok) gi(3L);  // CURL_GLOBAL_ALL
        return ok;
    }
} sCurl;

// option / info numbers from curl.h (stable ABI)
enum : int {
    kOptWriteData = 10001, kOptUrl = 10002, kOptUserAgent = 10018, kOptWriteFunction = 20011,
    kOptLowSpeedLimit = 19, kOptLowSpeedTime = 20, kOptFollow = 52, kOptConnectTimeout = 78, kOptNoSignal = 99,
    kInfoResponseCode = 0x200000 + 2
};

size_t OnData(char* p, size_t sz, size_t n, void* ud) {
    static_cast<std::string*>(ud)->append(p, sz * n);
    return sz * n;
}

bool GetOnce(const std::string& url, const HttpOpts& o, std::string& body, std::string& err) {
    if (!sCurl.Load()) {
        err = "libcurl not found (install libcurl4)";
        return false;
    }
    CURL* c = sCurl.init();
    if (!c) { err = "curl_easy_init failed"; return false; }
    body.clear();
    sCurl.setopt(c, kOptUrl, url.c_str());
    sCurl.setopt(c, kOptUserAgent, o.userAgent.c_str());
    sCurl.setopt(c, kOptWriteFunction, &OnData);
    sCurl.setopt(c, kOptWriteData, static_cast<void*>(&body));
    sCurl.setopt(c, kOptFollow, 1L);
    sCurl.setopt(c, kOptNoSignal, 1L);
    sCurl.setopt(c, kOptConnectTimeout, long(o.timeoutS));
    sCurl.setopt(c, kOptLowSpeedLimit, 1L);  // like a socket timeout: give up after timeoutS without data
    sCurl.setopt(c, kOptLowSpeedTime, long(o.timeoutS));
    const int rc = sCurl.perform(c);
    long status = 0;
    sCurl.getinfo(c, kInfoResponseCode, &status);
    sCurl.cleanup(c);
    if (rc != 0) { err = sCurl.strerror(rc); return false; }
    if (status != 200) {
        char b[64];
        std::snprintf(b, sizeof b, "HTTP Error %ld", status);
        err = b;
        return false;
    }
    return true;
}
#endif

}  // namespace

bool HttpGet(const std::string& url, const HttpOpts& o, std::string& body, std::string& err) {
    for (int k = 0; k < o.tries; ++k) {
        err.clear();
        if (!gTestIemDownFile.empty() && url.find("mesonet.agron.iastate.edu") != std::string::npos) {
            if (FILE* f = std::fopen(gTestIemDownFile.c_str(), "rb")) {  // test: IEM "down", nothing sent
                std::fclose(f);
                err = "test: IEM blocked (--test-iem-down)";
                if (k == o.tries - 1) break;
                Log("  retry " + std::to_string(k + 1) + " after error: " + err);
                continue;
            }
        }
        if (GetOnce(url, o, body, err)) {
            SleepS(o.pauseAfterS);
            return true;
        }
        if (k == o.tries - 1) break;
        Log("  retry " + std::to_string(k + 1) + " after error: " + err);
        SleepS(o.retryBaseS * (k + 1));
    }
    return false;
}

}  // namespace live

// TornadoXP - starts / stops the live feed helper from the plugin (docs/PLAN_livefeed_cpp.md).
//
//   <plugin>/tools/tornadoxp_live(.exe)  "Go live": keeps <plugin>/live/ up to date with live MRMS radar (AWS) and
//                tornado warnings + SPC outlook from IEM (not the NWS warning system), around the aircraft.
// A separate program, so a network hang or crash in it can never stall X-Plane. It runs without a window; its
// state shows in the Debug window (live/status.json) and its log in live/livefeed.log. It stops by itself when
// X-Plane is gone (--parent-pid; on Windows also a kill-on-close job object). No Python anywhere.
#include "tornadoxp.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#if IBM
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace tx {

namespace {
#if IBM
const char* kExe = "tornadoxp_live.exe";
#else
const char* kExe = "tornadoxp_live";
#endif

struct Proc {
    const char* name;
    long exitCode = 0;  // of the last run that ended
#if IBM
    PROCESS_INFORMATION pi{};
    bool have = false;
    HANDLE job = nullptr;
#else
    pid_t pid = 0;
#endif

    bool Running() {
#if IBM
        if (!have) return false;
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) return true;
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        exitCode = long(code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        have = false;
        return false;
#else
        if (pid <= 0) return false;
        int st = 0;
        if (waitpid(pid, &st, WNOHANG) == 0) return true;
        exitCode = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        pid = 0;
        return false;
#endif
    }

    // <exe> <args...>, no window, working folder = the exe's
    bool Start(const fs::path& exe, std::vector<std::string> args) {
        if (Running()) return true;
        if (!fs::exists(exe)) {
            Log(std::string(name) + ": " + exe.u8string() + " is missing (reinstall TornadoXP)");
            return false;
        }
#if IBM
        args.push_back("--parent-pid");
        args.push_back(std::to_string(GetCurrentProcessId()));
        std::wstring cmd = L"\"" + exe.wstring() + L"\"";
        for (const std::string& a : args) cmd += L" \"" + fs::u8path(a).wstring() + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof si;
        if (!CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                            nullptr, exe.parent_path().wstring().c_str(), &si, &pi)) {
            char b[160];
            std::snprintf(b, sizeof b, ": could not start %s (error %lu)", kExe, GetLastError());
            Log(std::string(name) + b);
            return false;
        }
        // a job that kills the helper when X-Plane's handle to it closes (also when X-Plane crashes)
        if (!job) {
            job = CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
            li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (job && !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
                CloseHandle(job);
                job = nullptr;
            }
        }
        if (!job || !AssignProcessToJobObject(job, pi.hProcess))
            Log(std::string(name) + ": no job object (the helper still stops by itself when X-Plane ends)");
        ResumeThread(pi.hThread);
        have = true;
        return true;
#else
        args.push_back("--parent-pid");
        args.push_back(std::to_string(getpid()));
        std::vector<std::string> argv{exe.string()};
        argv.insert(argv.end(), args.begin(), args.end());
        const pid_t parent = getpid();
        pid = fork();
        if (pid == 0) {
            prctl(PR_SET_PDEATHSIG, SIGTERM);  // X-Plane gone -> the helper gets SIGTERM
            if (getppid() != parent) _exit(0);
            const int devnull = open("/dev/null", O_RDWR);  // no output into X-Plane's terminal; log is in live/
            if (devnull >= 0) {
                dup2(devnull, 0);
                dup2(devnull, 1);
                dup2(devnull, 2);
            }
            if (chdir(exe.parent_path().c_str()) != 0) {}
            std::vector<char*> c;
            for (std::string& a : argv) c.push_back(a.data());
            c.push_back(nullptr);
            execv(argv[0].c_str(), c.data());
            _exit(127);
        }
        if (pid < 0) {
            pid = 0;
            Log(std::string(name) + ": could not start " + kExe);
            return false;
        }
        return true;
#endif
    }

    void Stop() {
        if (!Running()) return;
#if IBM
        TerminateProcess(pi.hProcess, 0);  // safe: the helper replaces its files whole (write + rename)
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        have = false;
#else
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
        pid = 0;
#endif
        Log(std::string(name) + ": stopped");
    }
};

Proc sLiveFeed{"Live feed"};
// live mode wants the feed running: started by LiveFeedStart, cleared by LiveFeedStop
bool sLiveWanted = false;
double sLiveLat = 0, sLiveLon = 0;
float sLiveRetryT = 0;
int sLiveRestarts = 0;
}  // namespace

std::string LiveFeedDescribe() {
    if (sLiveFeed.Running()) return "Live feed helper: running (log in live\\livefeed.log)";
    if (sLiveWanted) return "Live feed helper: not running - restarting";
    return "Live feed helper: off (Go live starts it)";
}

bool LiveFeedRunning() { return sLiveFeed.Running(); }

bool LiveFeedStart(double lat, double lon) {
    sLiveFeed.Stop();  // a new start may be around a new point
    sLiveWanted = true;
    sLiveLat = lat;
    sLiveLon = lon;
    sLiveRetryT = 0;
    char la[32], lo[32], nm[32];
    std::snprintf(la, sizeof la, "%.3f", lat);
    std::snprintf(lo, sizeof lo, "%.3f", lon);
    std::snprintf(nm, sizeof nm, "%d", gSettings.liveRangeNm);  // Settings > Live feed
    const fs::path exe = fs::path(gPluginDir) / "tools" / kExe;
    if (!sLiveFeed.Start(exe, {"--lat", la, "--lon", lo, "--range-nm", nm, "--out", (fs::path(gPluginDir) / "live").u8string()}))
        return false;
    Log(std::string("Live feed: started the live feed helper around ") + la + ", " + lo);
    return true;
}

void LiveFeedStop() {
    sLiveWanted = false;
    sLiveFeed.Stop();
}

// Flight loop (live mode): the helper ended without being asked to: log it and start it again around the same
// point, at most every live.restart_s.
void LiveFeedEnsure(float dt) {
    if (!sLiveWanted || sLiveFeed.Running()) {
        sLiveRetryT = 0;
        return;
    }
    if (sLiveRetryT == 0) {
        char b[200];
        std::snprintf(b, sizeof b, "Live feed: the helper ended by itself (exit code %ld; details in live/livefeed.log), restarting",
                      sLiveFeed.exitCode);
        Log(b);
    }
    sLiveRetryT += dt;
    if (sLiveRetryT < (sLiveRestarts == 0 ? 1.0f : Tune("live.restart_s", 30))) return;
    ++sLiveRestarts;
    const double la = sLiveLat, lo = sLiveLon;
    if (!LiveFeedStart(la, lo)) sLiveRetryT = 0.01f;  // try again after live.restart_s
}

}  // namespace tx

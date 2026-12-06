// TornadoXP weather radio - test window: paste a tornado warning's text, Generate, Play.
// Uses the same nwr::Render the plugin will call later. Files go to <this exe's folder>\radio_out\.
#include "nwr_radio.h"

#include <windows.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <shellapi.h>

#include <algorithm>
#include <ctime>
#include <string>
#include <thread>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
enum {
    IDC_IN = 100, IDC_HEADER, IDC_RADIO, IDC_AUTOPLAY, IDC_VOICE, IDC_STATIC, IDC_RATE, IDC_GEN, IDC_PLAY, IDC_STOP,
    IDC_FOLDER, IDC_CLEAR, IDC_SCRIPT, IDC_STATUS, IDC_L_IN, IDC_L_VOICE, IDC_L_STATIC, IDC_L_RATE, IDC_L_SCRIPT
};
constexpr UINT WM_APP_DONE = WM_APP + 1;

struct Result {
    bool ok = false;
    std::string script, info, err;
    std::wstring file;
};

HWND gWnd, gIn, gScript, gStatus, gGen;
HFONT gFont, gMono;
std::wstring gOutDir, gLast;
bool gBusy = false;

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring ForEdit(const std::string& s) {  // "\n" -> "\r\n" for edit controls
    std::wstring w = Wide(s), r;
    for (wchar_t c : w) {
        if (c == L'\n') r += L'\r';
        r += c;
    }
    return r;
}
std::wstring GetText(HWND h) {
    std::wstring w(size_t(GetWindowTextLengthW(h)) + 1, L'\0');
    GetWindowTextW(h, w.data(), int(w.size()));
    w.resize(wcslen(w.c_str()));
    return w;
}
float GetNum(int id, float def) {
    const std::wstring w = GetText(GetDlgItem(gWnd, id));
    return w.empty() ? def : float(_wtof(w.c_str()));
}
void SetStatus(const std::wstring& s) { SetWindowTextW(gStatus, s.c_str()); }

HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
    HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, gWnd,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(gFont), TRUE);
    return h;
}

void Layout(int W, int H) {
    auto at = [](int id, int x, int y, int w, int h) { MoveWindow(GetDlgItem(gWnd, id), x, y, w, h, TRUE); };
    const int m = 10, inTop = 30, inBottom = std::max(inTop + 80, int(H * 0.45));
    at(IDC_L_IN, m, 10, W - 2 * m, 18);
    at(IDC_IN, m, inTop, W - 2 * m, inBottom - inTop);
    int y = inBottom + 10;
    at(IDC_HEADER, m, y, 260, 200);
    at(IDC_RADIO, m + 275, y + 2, 110, 22);
    at(IDC_AUTOPLAY, m + 395, y + 2, 130, 22);
    y += 32;
    at(IDC_L_VOICE, m, y + 3, 95, 20);
    at(IDC_VOICE, m + 95, y, 50, 24);
    at(IDC_L_STATIC, m + 160, y + 3, 95, 20);
    at(IDC_STATIC, m + 255, y, 50, 24);
    at(IDC_L_RATE, m + 320, y + 3, 170, 20);
    at(IDC_RATE, m + 490, y, 40, 24);
    y += 34;
    at(IDC_GEN, m, y, 120, 30);
    at(IDC_PLAY, m + 130, y, 90, 30);
    at(IDC_STOP, m + 230, y, 90, 30);
    at(IDC_FOLDER, m + 330, y, 110, 30);
    at(IDC_CLEAR, m + 450, y, 90, 30);
    y += 42;
    at(IDC_L_SCRIPT, m, y, W - 2 * m, 18);
    y += 20;
    at(IDC_SCRIPT, m, y, W - 2 * m, std::max(40, H - y - 62));
    at(IDC_STATUS, m, H - 54, W - 2 * m, 46);
}

void Generate() {
    if (gBusy) return;
    const std::string text = Narrow(GetText(gIn));
    if (text.find_first_not_of(" \r\n\t") == std::string::npos) {
        SetStatus(L"Paste a warning's text into the box first.");
        return;
    }
    nwr::Options opt;
    const LRESULT sel = SendMessageW(GetDlgItem(gWnd, IDC_HEADER), CB_GETCURSEL, 0, 0);
    opt.header = sel == 1 ? nwr::Header::SafePitch : sel == 2 ? nwr::Header::Off : nwr::Header::NearReal;
    opt.radioEffect = IsDlgButtonChecked(gWnd, IDC_RADIO) == BST_CHECKED;
    opt.voicePct = GetNum(IDC_VOICE, 35);
    opt.staticPct = GetNum(IDC_STATIC, 100);
    opt.speechRate = std::max(-10, std::min(10, int(GetNum(IDC_RATE, 1))));
    CreateDirectoryW(gOutDir.c_str(), nullptr);
    wchar_t name[64];
    const std::time_t t = std::time(nullptr);
    std::tm tmv{};
    localtime_s(&tmv, &t);
    wcsftime(name, 64, L"warning_%Y%m%d_%H%M%S.wav", &tmv);
    const std::wstring file = gOutDir + L"\\" + name;
    gBusy = true;
    EnableWindow(gGen, FALSE);
    PlaySoundW(nullptr, nullptr, 0);
    SetStatus(L"Generating...");
    std::thread([text, opt, file] {
        auto* r = new Result;
        r->file = file;
        r->ok = nwr::Render(text, file, opt, r->script, r->info, r->err);
        if (!r->ok && r->script.empty()) r->script = nwr::Script(text);
        PostMessageW(gWnd, WM_APP_DONE, 0, reinterpret_cast<LPARAM>(r));
    }).detach();
}

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            gWnd = h;
            Make(L"STATIC", L"Paste the tornado warning text here:", 0, IDC_L_IN);
            gIn = Make(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_TABSTOP, IDC_IN, WS_EX_CLIENTEDGE);
            SendMessageW(gIn, WM_SETFONT, reinterpret_cast<WPARAM>(gMono), TRUE);
            SendMessageW(gIn, EM_SETLIMITTEXT, 500000, 0);
            HWND cb = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, IDC_HEADER);
            SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Alert tones: near-real (3% below)"));
            SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Alert tones: safe pitch (15% below)"));
            SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Alert tones: off"));
            SendMessageW(cb, CB_SETCURSEL, 0, 0);
            Make(L"BUTTON", L"Radio effect", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_RADIO);
            CheckDlgButton(h, IDC_RADIO, BST_CHECKED);
            Make(L"BUTTON", L"Play when done", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_AUTOPLAY);
            CheckDlgButton(h, IDC_AUTOPLAY, BST_CHECKED);
            Make(L"STATIC", L"Voice volume %", 0, IDC_L_VOICE);
            Make(L"EDIT", L"35", ES_NUMBER | WS_TABSTOP, IDC_VOICE, WS_EX_CLIENTEDGE);
            Make(L"STATIC", L"Static level %", 0, IDC_L_STATIC);
            Make(L"EDIT", L"100", ES_NUMBER | WS_TABSTOP, IDC_STATIC, WS_EX_CLIENTEDGE);
            Make(L"STATIC", L"Speed (-10..10, 1 = 1.26x)", 0, IDC_L_RATE);
            Make(L"EDIT", L"1", WS_TABSTOP, IDC_RATE, WS_EX_CLIENTEDGE);
            gGen = Make(L"BUTTON", L"Generate", BS_DEFPUSHBUTTON | WS_TABSTOP, IDC_GEN);
            Make(L"BUTTON", L"Play", WS_TABSTOP, IDC_PLAY);
            Make(L"BUTTON", L"Stop", WS_TABSTOP, IDC_STOP);
            Make(L"BUTTON", L"Open folder", WS_TABSTOP, IDC_FOLDER);
            Make(L"BUTTON", L"Clear text", WS_TABSTOP, IDC_CLEAR);
            Make(L"STATIC", L"What the voice reads:", 0, IDC_L_SCRIPT);
            gScript = Make(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY, IDC_SCRIPT, WS_EX_CLIENTEDGE);
            gStatus = Make(L"STATIC", L"", SS_LEFT, IDC_STATUS);
            SetStatus(L"Files are saved in " + gOutDir + L". For playback in the sim only.");
            RECT rc;
            GetClientRect(h, &rc);
            Layout(rc.right, rc.bottom);
            return 0;
        }
        case WM_SIZE:
            Layout(LOWORD(lp), HIWORD(lp));
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {620, 560};
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_GEN: Generate(); break;
                case IDC_PLAY:
                    if (!gLast.empty()) PlaySoundW(gLast.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
                    break;
                case IDC_STOP: PlaySoundW(nullptr, nullptr, 0); break;
                case IDC_FOLDER:
                    CreateDirectoryW(gOutDir.c_str(), nullptr);
                    ShellExecuteW(nullptr, L"open", gOutDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                case IDC_CLEAR:
                    SetWindowTextW(gIn, L"");
                    SetFocus(gIn);
                    break;
            }
            return 0;
        case WM_APP_DONE: {
            Result* r = reinterpret_cast<Result*>(lp);
            gBusy = false;
            EnableWindow(gGen, TRUE);
            SetWindowTextW(gScript, ForEdit(r->script).c_str());
            if (r->ok) {
                gLast = r->file;
                SetStatus(L"Saved " + r->file + L"\r\n" + Wide(r->info));
                if (IsDlgButtonChecked(h, IDC_AUTOPLAY) == BST_CHECKED)
                    PlaySoundW(gLast.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
            } else {
                SetStatus(L"Error: " + Wide(r->err));
            }
            delete r;
            return 0;
        }
        case WM_DESTROY:
            PlaySoundW(nullptr, nullptr, 0);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    gOutDir = exe;
    gOutDir = gOutDir.substr(0, gOutDir.find_last_of(L"\\/")) + L"\\radio_out";
    gFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    gMono = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Consolas");
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"TornadoXPRadio";
    wc.hIcon = LoadIconW(nullptr, IDI_INFORMATION);
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"TornadoXP Weather Radio - text to voice", WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, 900, 820, nullptr, nullptr, inst, nullptr);
    ShowWindow(w, show);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (m.message == WM_KEYDOWN && m.wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {  // Ctrl+A in the text boxes
            wchar_t cls[16];
            GetClassNameW(m.hwnd, cls, 16);
            if (!lstrcmpiW(cls, L"Edit")) {
                SendMessageW(m.hwnd, EM_SETSEL, 0, -1);
                continue;
            }
        }
        if (!IsDialogMessageW(w, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    return 0;
}

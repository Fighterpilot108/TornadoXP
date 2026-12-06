// tornadoxp_radio_cli <warning.txt> <out.wav> [--header near|safe|off] [--no-radio] [--voice 35] [--static 100]
//                     [--rate 1] [--tone 8] [--fs 22050] [--no-eom] [--script-only]
// The weather radio pipeline without a window: what the plugin will do for each new warning.
#include "nwr_radio.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

int wmain(int argc, wchar_t** argv) {
    // test mode: tornadoxp_radio_cli --say "text" <out.wav> [--no-lexicon] - the bare voice, no script/header/effect
    if (argc >= 4 && std::wstring(argv[1]) == L"--say") {
        nwr::Options opt;
        if (argc >= 5 && std::wstring(argv[4]) == L"--no-lexicon") opt.lexicon = false;
        const std::wstring wt = argv[2];
        std::string text;
        for (wchar_t c : wt) text += char(c < 128 ? c : '?');
        std::vector<float> pcm;
        std::string err;
        if (!nwr::Speak(text, opt, pcm, err) || !nwr::WriteWav(argv[3], pcm, opt.sampleRate, err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        std::printf("%.2f s\n", pcm.size() / double(opt.sampleRate));
        return 0;
    }
    if (argc < 3) {
        std::fprintf(stderr, "usage: tornadoxp_radio_cli <warning.txt> <out.wav> [--header near|safe|off] [--no-radio] "
                             "[--voice 35] [--static 100] [--rate 1] [--tone 8] [--script-only]\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot read the text file\n");
        return 1;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    nwr::Options opt;
    bool scriptOnly = false;
    for (int i = 3; i < argc; ++i) {
        const std::wstring a = argv[i];
        const wchar_t* v = i + 1 < argc ? argv[i + 1] : L"";
        if (a == L"--no-radio") opt.radioEffect = false;
        else if (a == L"--script-only") scriptOnly = true;
        else if (a == L"--header") {
            opt.header = std::wstring(v) == L"off" ? nwr::Header::Off : std::wstring(v) == L"safe" ? nwr::Header::SafePitch : nwr::Header::NearReal;
            ++i;
        } else if (a == L"--voice") opt.voicePct = float(_wtof(v)), ++i;
        else if (a == L"--static") opt.staticPct = float(_wtof(v)), ++i;
        else if (a == L"--rate") opt.speechRate = _wtoi(v), ++i;
        else if (a == L"--tone") opt.toneSeconds = float(_wtof(v)), ++i;
        else if (a == L"--no-eom") opt.endOfMessage = false;
        else if (a == L"--fs") opt.sampleRate = _wtoi(v), ++i;  // e.g. 11025 for the replay page (radio band <= 3 kHz)
    }
    if (scriptOnly) {
        std::printf("%s\n", nwr::Script(ss.str()).c_str());
        return 0;
    }
    std::string script, info, err;
    if (!nwr::Render(ss.str(), argv[2], opt, script, info, err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("SCRIPT: %s\n\n%s\n", script.c_str(), info.c_str());
    return 0;
}

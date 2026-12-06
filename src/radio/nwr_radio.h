// TornadoXP weather radio - turns a tornado warning's text into a weather-radio style WAV file.
//
// No X-Plane calls, so the same code runs in the plugin (later: on a worker thread, fed each new warning's
// text from the feed, no human input) and in the tools (radio_gui.exe: paste text, generate, play;
// radio_cli.exe: file in, WAV out).
//
// What a file holds, in order:
//   - optional alert header: 3 sound-alike data bursts, then the 853 + 960 Hz two-tone for 8 s. The bursts
//     are deliberately NOT a SAME message (no 0xAB sync preamble, nothing within 6 of 32 bits of "ZCZC" or
//     "NNNN" at any bit offset, a few % below the real pitch): no decoder can read an alert from them. EAS
//     decoders act only on valid headers (47 CFR 11.33), never on the two-tone. Rendering refuses otherwise.
//     47 CFR 11.45 bars transmitting EAS codes, the attention signal or simulations of them outside real alerts:
//     these files are for local playback in the sim only.
//   - the warning read by a text-to-speech voice (Windows SAPI; default "Microsoft David Desktop"), with the
//     coded parts removed and times, states and codes spelled out (Script()).
//   - with the header: an end of message, 3 short sound-alike bursts (same preamble, a 4-letter body that is never
//     "NNNN": no N in the alphabet, >= 6 bits from it at any offset), so no decoder reads an end of message either.
//   - optional radio effect: 400-3000 Hz band, distortion + compression on the voice only, hiss and crackle.
// Sound settings default to the ones chosen by ear on 2026-12-03 (voicetest/ prototypes).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nwr {

enum class Header { Off, NearReal, SafePitch };

struct Options {
    Header header = Header::NearReal;   // NearReal: bursts 3% below real pitch; SafePitch: 15% (decoders read no bits)
    bool   radioEffect = true;
    int    speechRate = 1;              // SAPI rate -10..10; 1 = 1.26x the first test's pace
    float  voicePct = 35;               // voice loudness, % of the first test's level
    float  staticPct = 100;             // hiss + crackle, % of the chosen level
    float  toneSeconds = 8;             // two-tone length (real broadcasts: 8-25 s)
    bool   lexicon = true;              // fix the words the voice gets wrong (nwr_tts_win.cpp kLexicon)
    bool   endOfMessage = true;        // with a header: 3 sound-alike end-of-message bursts after the voice
    std::wstring voiceName = L"Microsoft David Desktop";  // falls back to any installed voice
    int    sampleRate = 22050;
    uint32_t seed = 1;                  // burst body + static pattern
};

// The warning product's text -> the words the voice reads.
std::string Script(const std::string& productText);

// Whole pipeline: script, speech, header, radio effect, WAV file. Blocking (a few seconds); call it off the
// main thread in the plugin. Initialises COM on the calling thread for the speech step.
bool Render(const std::string& productText, const std::wstring& outWav, const Options& opt, std::string& scriptOut,
            std::string& info, std::string& err);

// The same into memory (mono float, -1..1, at opt.sampleRate): the plugin plays it without a file.
bool RenderPcm(const std::string& productText, const Options& opt, std::vector<float>& pcm, std::string& scriptOut,
               std::string& info, std::string& err);

// Pieces (also used by Render)
bool Speak(const std::string& text, const Options& opt, std::vector<float>& pcm, std::string& err);  // Windows only
bool AlertHeader(const Options& opt, std::vector<float>& out, size_t& burstBegin, size_t& burstEnd, std::string& info,
                 std::string& err);
bool EndOfMessage(const Options& opt, std::vector<float>& out, std::string& info, std::string& err);
bool WriteWav(const std::wstring& path, const std::vector<float>& x, int fs, std::string& err);

}  // namespace nwr

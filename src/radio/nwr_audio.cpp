// TornadoXP weather radio - alert header, radio effect, static, WAV, and the whole Render pipeline
// (ports of voicetest/alert_fx.py and radio_fx.py; levels as chosen by ear on 2026-12-03).
#include "nwr_radio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

namespace nwr {

namespace {
constexpr double kPi = 3.14159265358979323846;
// reference levels (RMS, full scale = 1) measured on the approved test files
constexpr double kVoiceRef = 0.1466;   // speech at 100% (35% was chosen)
constexpr double kStaticRef = 0.0099;  // hiss + crackle as chosen ("2x static")
constexpr double kBurstRms = 0.124;    // alert bursts; the two-tone lands ~3 dB lower, as in a real broadcast
constexpr double kPadS = 0.6;          // radio carrier (static only) around the header and around the voice

// --- the real SAME signal, so we can stay away from it
constexpr double kRealMark = 2083.333, kRealSpace = 1562.5, kRealBaud = 520.833;
constexpr unsigned char kSync = 0xAB;      // SAME preamble byte
constexpr unsigned char kPreamble = 0xB5;  // ours: sounds alike, never the sync byte at any bit offset
const char* kLetters = "ABCDEFGHIJKLMOPQRSTUVWXY";  // no Z, no N: "ZCZC" / "NNNN" cannot be spelled
const char* kDigits = "0123456789";
const char* kLayout = "LLLL-LLL-LLL-DDDDDD-DDDDDD-DDDDDD+DDDD-DDDDDDD-LLLL/LLL-";  // shaped like a header, ~1.1 s

std::vector<int> Bits(const std::string& bytes) {  // LSB first, as SAME sends
    std::vector<int> b;
    for (unsigned char c : bytes)
        for (int k = 0; k < 8; ++k) b.push_back((c >> k) & 1);
    return b;
}
int MinDist(const std::vector<int>& s, const std::vector<int>& p) {  // closest approach at any bit offset
    int best = int(p.size());
    for (size_t i = 0; i + p.size() <= s.size(); ++i) {
        int d = 0;
        for (size_t k = 0; k < p.size(); ++k) d += s[i + k] != p[k];
        best = std::min(best, d);
    }
    return best;
}

// --- filters (2nd-order sections, direct form I)
struct Biquad {
    double b0, b1, b2, a1, a2;
};
Biquad Make(bool lowpass, double f, double fs, double q = 0.707) {
    const double w = 2 * kPi * f / fs, al = std::sin(w) / (2 * q), c = std::cos(w), a0 = 1 + al;
    const double b0 = lowpass ? (1 - c) / 2 : (1 + c) / 2, b1 = lowpass ? 1 - c : -(1 + c);
    return {b0 / a0, b1 / a0, b0 / a0, -2 * c / a0, (1 - al) / a0};
}
void Run(std::vector<float>& x, const Biquad& q) {
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (float& v : x) {
        const double o = q.b0 * v + q.b1 * x1 + q.b2 * x2 - q.a1 * y1 - q.a2 * y2;
        x2 = x1;
        x1 = v;
        y2 = y1;
        y1 = o;
        v = float(o);
    }
}
void Band(std::vector<float>& x, int fs, double lo = 400, double hi = 3000) {  // the radio's audio band
    Run(x, Make(false, lo, fs));
    Run(x, Make(false, lo, fs));
    Run(x, Make(true, hi, fs));
    Run(x, Make(true, hi, fs));
}
double Rms(const std::vector<float>& x, size_t a = 0, size_t b = SIZE_MAX) {
    b = std::min(b, x.size());
    double s = 0;
    for (size_t i = a; i < b; ++i) s += double(x[i]) * x[i];
    return b > a ? std::sqrt(s / double(b - a)) : 0;
}

// the voice through a small receiver: band, distortion, a fast compressor whose gain eases in and out
void RadioVoice(std::vector<float>& x, int fs) {
    Band(x, fs);
    const double drive = 6, release = 0.04, maxgain = 12;
    for (float& v : x) v = float(std::tanh(drive * v) / std::tanh(drive));
    const double att = std::exp(-1 / (0.003 * fs)), rel = std::exp(-1 / (release * fs)), gs = std::exp(-1 / (0.005 * fs));
    double env = 0, g = 1;
    for (float& v : x) {
        const double a = std::fabs(v);
        env = a > env ? att * env + (1 - att) * a : rel * env + (1 - rel) * a;
        double gate = std::clamp((env - 0.005) / 0.015, 0.0, 1.0);
        gate = gate * gate * (3 - 2 * gate);
        const double target = 1.0 + (std::min(maxgain, 0.35 / std::max(env, 1e-4)) - 1.0) * gate;
        g = gs * g + (1 - gs) * target;
        v = float(v * g);
    }
}

// hiss + crackle (short noise bursts, band-limited like everything else), scaled to an RMS
std::vector<float> Static(size_t n, int fs, double rms, uint32_t seed) {
    std::mt19937 rng(seed * 7919u + 17u);
    std::normal_distribution<double> gauss(0, 1);
    std::uniform_real_distribution<double> uni(0, 1);
    std::vector<float> hiss(n), ck(n, 0.0f);
    for (float& v : hiss) v = float(gauss(rng));
    Band(hiss, fs);
    double mx = 1e-9;
    for (float v : hiss) mx = std::max(mx, double(std::fabs(v)));
    for (float& v : hiss) v = float(v / mx * 3 * 0.024);
    const double rate = 6, amp = 0.14;  // crackles per second, size (relative to the hiss above)
    for (size_t i = 0; i < n; ++i) {
        if (uni(rng) < rate / fs) {
            const size_t len = size_t((0.002 + 0.013 * uni(rng)) * fs);
            const double a = (0.3 + 0.7 * uni(rng)) * amp;
            for (size_t k = 0; k < len && i + k < n; ++k)
                ck[i + k] += float(a * gauss(rng) * std::pow(1.0 - double(k) / len, 2));
            i += len;
        }
    }
    Band(ck, fs);
    for (size_t i = 0; i < n; ++i) hiss[i] += ck[i];
    const double r = Rms(hiss);
    if (r > 0)
        for (float& v : hiss) v = float(v * rms / r);
    return hiss;
}
// one FSK burst of the given bits, with 3 ms edges
void Burst(const std::vector<int>& bits, double mark, double space, double baud, int fs, std::vector<float>& out) {
    const size_t n = size_t(bits.size() * double(fs) / baud);
    double ph = 0;
    for (size_t i = 0; i < n; ++i) {
        ph += 2 * kPi * (bits[std::min(bits.size() - 1, size_t(i * baud / fs))] ? mark : space) / fs;
        const double edge = std::min({1.0, i / (0.003 * fs), (n - i) / (0.003 * fs)});
        out.push_back(float(0.45 * edge * std::sin(ph)));
    }
}

// preamble + a random body in kLetters/kDigits shaped by layout, at least 6 bits from "ZCZC" and "NNNN" everywhere
bool SafeBits(const char* layout, uint32_t seed, std::vector<int>& bits, std::string& body, std::string& err) {
    const std::vector<int> pre = Bits(std::string(16, char(kPreamble)));
    if (MinDist(pre, Bits(std::string(1, char(kSync)))) < 2) {
        err = "preamble too close to the SAME sync byte";
        return false;
    }
    const std::vector<int> zczc = Bits("ZCZC"), nnnn = Bits("NNNN");
    std::mt19937 rng(seed);
    bits.clear();
    for (int tryN = 0; tryN < 1000 && bits.empty(); ++tryN) {
        body.clear();
        for (const char* c = layout; *c; ++c) {
            if (*c == 'L') body += kLetters[std::uniform_int_distribution<int>(0, 23)(rng)];
            else if (*c == 'D') body += kDigits[std::uniform_int_distribution<int>(0, 9)(rng)];
            else body += *c;
        }
        std::vector<int> b = pre;
        const std::vector<int> bb = Bits(body);
        b.insert(b.end(), bb.begin(), bb.end());
        if (MinDist(b, zczc) >= 6 && MinDist(b, nnnn) >= 6) bits = b;
    }
    if (bits.empty()) {
        err = "no safe burst found";
        return false;
    }
    return true;
}
}  // namespace

// End of message: like a real one, 3 short data bursts 1 s apart and no tone - but sound-alike only: the same
// non-sync preamble and a 4-letter body that is never "NNNN" (no N in kLetters; >= 6 bits from it at any offset),
// so no decoder sees an end-of-message (or anything else) in it.
bool EndOfMessage(const Options& opt, std::vector<float>& out, std::string& info, std::string& err) {
    const int fs = opt.sampleRate;
    const double pitch = opt.header == Header::SafePitch ? 15.0 : 3.0;
    const double mark = kRealMark * (1 - pitch / 100), space = kRealSpace * (1 - pitch / 100), baud = kRealBaud;
    std::vector<int> bits;
    std::string body;
    if (!SafeBits("LLLL", opt.seed * 31u + 7u, bits, body, err)) {
        err = "end of message: " + err;
        return false;
    }
    out.clear();
    for (int k = 0; k < 3; ++k) {
        Burst(bits, mark, space, baud, fs, out);
        out.insert(out.end(), size_t(k < 2 ? fs : fs / 2), 0.0f);
    }
    char b[120];
    std::snprintf(b, sizeof b, "end of message: 3 bursts of %.2f s, body %s", bits.size() / baud, body.c_str());
    info = b;
    return true;
}

bool AlertHeader(const Options& opt, std::vector<float>& out, size_t& burstBegin, size_t& burstEnd, std::string& info,
                 std::string& err) {
    const int fs = opt.sampleRate;
    const double pitch = opt.header == Header::SafePitch ? 15.0 : 3.0;
    const double mark = kRealMark * (1 - pitch / 100), space = kRealSpace * (1 - pitch / 100), baud = kRealBaud;
    // CONTENT safety (always): preamble never the sync byte, body far from the start and end codes
    std::vector<int> bits;
    std::string body;
    if (!SafeBits(kLayout, opt.seed, bits, body, err)) {
        err = "alert header: " + err;
        return false;
    }
    // TONE safety: the two-tone (853 + 960 Hz) carries no data and EAS decoders do not act on it; keep clear of
    // the 1050 Hz NOAA Weather Radio alert tone, which tone-alert receivers do act on
    const double tones[2] = {853.0, 960.0};
    for (double t : tones)
        if (std::fabs(t - 1050.0) < 40) {
            err = "alert header: tone too close to 1050 Hz";
            return false;
        }
    out.clear();
    auto silence = [&](double s) { out.insert(out.end(), size_t(s * fs), 0.0f); };
    silence(0.5);
    for (int k = 0; k < 3; ++k) {  // the same burst 3 times, 1 s apart, like a real header
        if (k == 0) burstBegin = out.size();
        Burst(bits, mark, space, baud, fs, out);
        if (k == 0) burstEnd = out.size();
        silence(1.0);
    }
    const size_t n = size_t(opt.toneSeconds * fs);
    for (size_t i = 0; i < n; ++i) {
        const double edge = std::min({1.0, i / (0.01 * fs), (n - i) / (0.01 * fs)});
        out.push_back(float(0.217 * edge * (std::sin(2 * kPi * tones[0] * i / fs) + std::sin(2 * kPi * tones[1] * i / fs))));
    }
    char b[260];
    std::snprintf(b, sizeof b, "alert header: bursts %.1f / %.1f Hz (%.0f%% below real), %.2f s each, preamble 0x%02X, body %s; "
                  "two-tone 853 + 960 Hz %.0f s", mark, space, pitch, bits.size() / baud, kPreamble, body.c_str(), opt.toneSeconds);
    info = b;
    return true;
}

bool WriteWav(const std::wstring& path, const std::vector<float>& x, int fs, std::string& err) {
#ifdef _WIN32
    FILE* f = _wfopen(path.c_str(), L"wb");
#else
    FILE* f = std::fopen(std::string(path.begin(), path.end()).c_str(), "wb");
#endif
    if (!f) {
        err = "cannot write the WAV file";
        return false;
    }
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    const uint32_t data = uint32_t(x.size() * 2);
    std::fwrite("RIFF", 1, 4, f);
    u32(36 + data);
    std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16);
    u16(1);
    u16(1);
    u32(uint32_t(fs));
    u32(uint32_t(fs * 2));
    u16(2);
    u16(16);
    std::fwrite("data", 1, 4, f);
    u32(data);
    std::vector<int16_t> pcm(x.size());
    for (size_t i = 0; i < x.size(); ++i) pcm[i] = int16_t(std::lround(std::clamp(double(x[i]), -1.0, 1.0) * 32767));
    std::fwrite(pcm.data(), 2, pcm.size(), f);
    const bool ok = std::fclose(f) == 0;
    if (!ok) err = "error writing the WAV file";
    return ok;
}

bool Render(const std::string& productText, const std::wstring& outWav, const Options& opt, std::string& scriptOut,
            std::string& info, std::string& err) {
    std::vector<float> all;
    return RenderPcm(productText, opt, all, scriptOut, info, err) && WriteWav(outWav, all, opt.sampleRate, err);
}

bool RenderPcm(const std::string& productText, const Options& opt, std::vector<float>& all, std::string& scriptOut,
               std::string& info, std::string& err) {
    const int fs = opt.sampleRate;
    scriptOut = Script(productText);
    if (scriptOut.size() < 10) {
        err = "no readable warning text found";
        return false;
    }
    std::vector<float> voice;
    if (!Speak(scriptOut, opt, voice, err)) return false;
    const size_t pad = size_t(kPadS * fs);
    // voice block: pad, voice (radio-processed), pad
    voice.insert(voice.begin(), pad, 0.0f);
    voice.insert(voice.end(), pad, 0.0f);
    if (opt.radioEffect) RadioVoice(voice, fs);
    {
        const double r = Rms(voice), want = kVoiceRef * opt.voicePct / 100.0;
        if (r > 0)
            for (float& v : voice) v = float(v * want / r);
    }
    all.clear();
    std::string hinfo;
    double burstGain = 1;
    if (opt.header != Header::Off) {
        std::vector<float> h;
        size_t b0 = 0, b1 = 0;
        if (!AlertHeader(opt, h, b0, b1, hinfo, err)) return false;
        h.insert(h.begin(), pad, 0.0f);
        h.insert(h.end(), pad, 0.0f);
        if (opt.radioEffect) Band(h, fs);  // clean: no distortion or compression on the tones (they turn harsh)
        const double r = Rms(h, pad + b0, pad + b1);
        if (r > 0) burstGain = kBurstRms / r;
        for (float& v : h) v = float(v * burstGain);
        all = std::move(h);
    }
    all.insert(all.end(), voice.begin(), voice.end());
    if (opt.header != Header::Off && opt.endOfMessage) {  // closes an alert that opened with a header
        std::vector<float> e;
        std::string einfo;
        if (!EndOfMessage(opt, e, einfo, err)) return false;
        e.insert(e.end(), pad, 0.0f);
        if (opt.radioEffect) Band(e, fs);
        for (float& v : e) v = float(v * burstGain);  // same level as the header's bursts
        all.insert(all.end(), e.begin(), e.end());
        hinfo += "\n" + einfo;
    }
    if (opt.radioEffect && opt.staticPct > 0) {
        const std::vector<float> st = Static(all.size(), fs, kStaticRef * opt.staticPct / 100.0, opt.seed);
        for (size_t i = 0; i < all.size(); ++i) all[i] += st[i];
    }
    for (float& v : all) v = float(0.95 * std::tanh(v / 0.95));  // soft limiter
    char b[200];
    std::snprintf(b, sizeof b, "%.1f s total (voice %.1f s), %d Hz; voice %.0f%%, static %.0f%%, speech rate %d%s",
                  all.size() / double(fs), (voice.size() - 2 * pad) / double(fs), fs, opt.voicePct,
                  opt.radioEffect ? opt.staticPct : 0.0f, opt.speechRate, opt.radioEffect ? ", radio effect" : "");
    info = b + (hinfo.empty() ? std::string() : "\n" + hinfo);
    return true;
}

}  // namespace nwr

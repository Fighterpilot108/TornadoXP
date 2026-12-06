// TornadoXP weather radio - text to speech through Windows SAPI 5 (the voices in Windows' Speech settings).
// Renders into memory (raw 16-bit mono PCM at Options::sampleRate), no audio device involved, so it works on a
// worker thread in the plugin. Linux: not available yet (a Piper voice would be the fallback there).
#include "nwr_radio.h"

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <sapi.h>
#endif
#include <cwctype>

namespace nwr {

#ifdef _WIN32
namespace {
template <class T>
struct Com {  // minimal COM pointer
    T* p = nullptr;
    ~Com() {
        if (p) p->Release();
    }
    T** operator&() { return &p; }
    T* operator->() { return p; }
    explicit operator bool() const { return p != nullptr; }
};

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

// Words the voices get wrong, in the SAPI 5 American English phone set (digit = stress on the vowel before it).
// "tornadic": David reads "tornad" + "ic" as two words.
struct Pron {
    const wchar_t* word;
    const wchar_t* sym;
};
const Pron kLexicon[] = {
    {L"tornadic", L"t ao r n ey 1 d ih k"},
};

bool WordChar(wchar_t c) { return iswalnum(c) != 0 || c == L'\''; }

// plain text -> SAPI XML: escaped, with <pron> on the lexicon's words (any case, whole words only)
std::wstring ToSapiXml(const std::wstring& t, bool lexicon) {
    std::wstring out;
    size_t i = 0;
    while (i < t.size()) {
        if (lexicon && WordChar(t[i]) && (i == 0 || !WordChar(t[i - 1]))) {
            size_t j = i;
            while (j < t.size() && WordChar(t[j])) ++j;
            std::wstring w = t.substr(i, j - i), lw = w;
            for (wchar_t& c : lw) c = wchar_t(towlower(c));
            const Pron* hit = nullptr;
            for (const Pron& p : kLexicon)
                if (lw == p.word) hit = &p;
            if (hit) {
                out += L"<pron sym=\"" + std::wstring(hit->sym) + L"\">" + w + L"</pron>";
                i = j;
                continue;
            }
        }
        switch (t[i]) {
            case L'&': out += L"&amp;"; break;
            case L'<': out += L"&lt;"; break;
            case L'>': out += L"&gt;"; break;
            default: out += t[i];
        }
        ++i;
    }
    return out;
}
}  // namespace

bool Speak(const std::string& text, const Options& opt, std::vector<float>& pcm, std::string& err) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(init);  // S_FALSE (already initialised) also needs the matching call
    bool ok = false;
    {
        Com<ISpVoice> voice;
        Com<ISpObjectTokenCategory> cat;
        Com<IEnumSpObjectTokens> tokens;
        Com<ISpObjectToken> token;
        Com<IStream> mem;
        Com<ISpStream> sp;
        if (FAILED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, reinterpret_cast<void**>(&voice)))) {
            err = "Windows speech (SAPI) is not available";
        } else {
            // the chosen voice, if installed (else Windows' default voice)
            if (SUCCEEDED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, IID_ISpObjectTokenCategory,
                                           reinterpret_cast<void**>(&cat))) &&
                SUCCEEDED(cat->SetId(SPCAT_VOICES, FALSE))) {
                const std::wstring req = L"Name=" + opt.voiceName;
                ULONG got = 0;
                if (SUCCEEDED(cat->EnumTokens(req.c_str(), nullptr, &tokens)) && tokens &&
                    tokens->Next(1, &token, &got) == S_OK && got == 1)
                    voice->SetVoice(token.p);
            }
            WAVEFORMATEX wfx{};
            wfx.wFormatTag = WAVE_FORMAT_PCM;
            wfx.nChannels = 1;
            wfx.nSamplesPerSec = DWORD(opt.sampleRate);
            wfx.wBitsPerSample = 16;
            wfx.nBlockAlign = 2;
            wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * 2;
            if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)) ||
                FAILED(CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_ALL, IID_ISpStream, reinterpret_cast<void**>(&sp))) ||
                FAILED(sp->SetBaseStream(mem.p, SPDFID_WaveFormatEx, &wfx)) || FAILED(voice->SetOutput(sp.p, TRUE))) {
                err = "could not set up the speech output";
            } else {
                voice->SetRate(long(opt.speechRate));
                const std::wstring w = ToSapiXml(Wide(text), opt.lexicon);
                if (FAILED(voice->Speak(w.c_str(), SPF_IS_XML, nullptr))) {  // synchronous
                    err = "speech failed";
                } else {
                    voice->SetOutput(nullptr, TRUE);
                    STATSTG st{};
                    HGLOBAL hg = nullptr;
                    if (SUCCEEDED(mem->Stat(&st, STATFLAG_NONAME)) && SUCCEEDED(GetHGlobalFromStream(mem.p, &hg))) {
                        const size_t n = size_t(st.cbSize.QuadPart / 2);
                        const int16_t* p = static_cast<const int16_t*>(GlobalLock(hg));
                        if (p) {
                            pcm.resize(n);
                            for (size_t i = 0; i < n; ++i) pcm[i] = p[i] / 32768.0f;
                            GlobalUnlock(hg);
                            ok = n > 0;
                            if (!ok) err = "the voice produced no audio";
                        }
                    }
                    if (!ok && err.empty()) err = "could not read the speech audio";
                }
            }
        }
    }
    if (uninit) CoUninitialize();
    return ok;
}
#else
bool Speak(const std::string&, const Options&, std::vector<float>&, std::string& err) {
    err = "text to speech is Windows-only for now";
    return false;
}
#endif

}  // namespace nwr

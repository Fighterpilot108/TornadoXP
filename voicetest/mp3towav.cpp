// mp3towav <in.mp3> <out.wav> - decode any audio file Windows can read (Media Foundation) to 16-bit PCM WAV,
// mono or stereo as in the source, at the source's sample rate. Test helper for the weather radio sound work.
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <cstdio>
#include <vector>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) { std::fwprintf(stderr, L"usage: mp3towav <in> <out.wav>\n"); return 2; }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    IMFSourceReader* r = nullptr;
    if (FAILED(MFCreateSourceReaderFromURL(argv[1], nullptr, &r))) { std::fwprintf(stderr, L"cannot open\n"); return 1; }
    IMFMediaType* want = nullptr;
    MFCreateMediaType(&want);
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, want);
    IMFMediaType* got = nullptr;
    r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &got);
    UINT32 ch = 0, rate = 0;
    got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
    got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    std::vector<BYTE> pcm;
    for (;;) {
        DWORD flags = 0;
        IMFSample* s = nullptr;
        if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &s))) break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) s->Release(); break; }
        if (!s) continue;
        IMFMediaBuffer* b = nullptr;
        s->ConvertToContiguousBuffer(&b);
        BYTE* p = nullptr;
        DWORD n = 0;
        b->Lock(&p, nullptr, &n);
        pcm.insert(pcm.end(), p, p + n);
        b->Unlock();
        b->Release();
        s->Release();
    }
    FILE* f = _wfopen(argv[2], L"wb");
    if (!f) return 1;
    const DWORD dataN = DWORD(pcm.size()), byteRate = rate * ch * 2;
    const WORD blockAlign = WORD(ch * 2), bits = 16, fmtTag = 1, chW = WORD(ch);
    const DWORD riffN = 36 + dataN, fmtN = 16;
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riffN, 4, 1, f); std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmtN, 4, 1, f); std::fwrite(&fmtTag, 2, 1, f); std::fwrite(&chW, 2, 1, f);
    std::fwrite(&rate, 4, 1, f); std::fwrite(&byteRate, 4, 1, f); std::fwrite(&blockAlign, 2, 1, f);
    std::fwrite(&bits, 2, 1, f); std::fwrite("data", 1, 4, f); std::fwrite(&dataN, 4, 1, f);
    std::fwrite(pcm.data(), 1, pcm.size(), f);
    std::fclose(f);
    std::printf("%u Hz, %u ch, %.2f s\n", rate, ch, pcm.size() / double(byteRate));
    return 0;
}

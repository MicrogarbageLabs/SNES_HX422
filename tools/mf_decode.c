/* ============================================================
 *  mf_decode.c -- any audio file Windows can play (MP3, AAC, WMA, WAV...)
 *  to a 44.1 kHz stereo 16-bit PCM WAV, through Media Foundation, the
 *  decoders built into Windows: nothing to install. Used by
 *  tools/music-wav.ps1.
 *
 *    mf_decode <in> <out.wav> [frames]     frames: keep only the first n
 *
 *  Prints the frames written and the source's own rate and channels.
 *  Media Foundation resamples and remixes to 44.1 kHz stereo when the
 *  source isn't. No trimming of the MP3's encoder delay: frame 0 is the
 *  decoder's first sample.
 *
 *  Build (MSYS2 mingw64):
 *    gcc -O2 -Wall -o build/mf_decode.exe tools/mf_decode.c -lmfplat -lmfreadwrite -lmfuuid -lole32
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#define RATE 44100

static void put32(FILE *f, uint32_t v) { fputc(v & 255, f); fputc((v >> 8) & 255, f); fputc((v >> 16) & 255, f); fputc(v >> 24, f); }
static void put16(FILE *f, uint32_t v) { fputc(v & 255, f); fputc((v >> 8) & 255, f); }

static void header(FILE *f, uint32_t frames) {
    uint32_t bytes = frames * 4;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); put32(f, 36 + bytes); fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 2); put32(f, RATE); put32(f, RATE * 4); put16(f, 4); put16(f, 16);
    fwrite("data", 1, 4, f); put32(f, bytes);
}

static void die(const char *what, HRESULT hr) {
    fprintf(stderr, "mf_decode: %s failed (0x%08lx)\n", what, (unsigned long)hr);
    exit(1);
}

int main(int argc, char **argv) {
    wchar_t win[MAX_PATH], wfull[MAX_PATH];
    IMFSourceReader *rd = NULL;
    IMFMediaType *mt = NULL, *got = NULL, *native = NULL;
    HRESULT hr;
    FILE *out;
    uint64_t limit = (uint64_t)-1, frames = 0;
    UINT32 srate = 0, sch = 0, orate = 0, och = 0, obits = 0;

    if (argc < 3) { fprintf(stderr, "usage: mf_decode <in> <out.wav> [frames]\n"); return 2; }
    if (argc > 3) limit = strtoull(argv[3], NULL, 10);
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, win, MAX_PATH);
    GetFullPathNameW(win, MAX_PATH, wfull, NULL);

    if (FAILED(hr = CoInitializeEx(NULL, COINIT_MULTITHREADED))) die("CoInitializeEx", hr);
    if (FAILED(hr = MFStartup(MF_VERSION, MFSTARTUP_FULL))) die("MFStartup", hr);
    if (FAILED(hr = MFCreateSourceReaderFromURL(wfull, NULL, &rd))) die("opening the input", hr);

    if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(rd, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &native))) {
        IMFMediaType_GetUINT32(native, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &srate);
        IMFMediaType_GetUINT32(native, &MF_MT_AUDIO_NUM_CHANNELS, &sch);
        IMFMediaType_Release(native);
    }

    if (FAILED(hr = MFCreateMediaType(&mt))) die("MFCreateMediaType", hr);
    IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(mt, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(mt, &MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE);
    IMFMediaType_SetUINT32(mt, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    IMFMediaType_SetUINT32(mt, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    IMFMediaType_SetUINT32(mt, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, RATE * 4);
    if (FAILED(hr = IMFSourceReader_SetCurrentMediaType(rd, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, mt)))
        die("asking for 44.1 kHz stereo 16-bit PCM", hr);
    if (FAILED(hr = IMFSourceReader_GetCurrentMediaType(rd, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &got))) die("GetCurrentMediaType", hr);
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &orate);
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_NUM_CHANNELS, &och);
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_BITS_PER_SAMPLE, &obits);
    if (orate != RATE || och != 2 || obits != 16) {
        fprintf(stderr, "mf_decode: Windows gives %u Hz, %u channels, %u bits, not 44,100 stereo 16-bit\n", orate, och, obits);
        return 1;
    }

    out = fopen(argv[2], "wb");
    if (!out) { fprintf(stderr, "mf_decode: can't write %s\n", argv[2]); return 1; }
    header(out, 0);
    while (frames < limit) {
        IMFSample *s = NULL;
        IMFMediaBuffer *b = NULL;
        DWORD flags = 0, len = 0;
        BYTE *p = NULL;
        if (FAILED(hr = IMFSourceReader_ReadSample(rd, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &s))) die("ReadSample", hr);
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) IMFSample_Release(s); break; }
        if (!s) continue;
        if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(s, &b)) && SUCCEEDED(IMFMediaBuffer_Lock(b, &p, NULL, &len))) {
            uint64_t n = len / 4;
            if (n > limit - frames) n = limit - frames;
            fwrite(p, 4, (size_t)n, out);
            frames += n;
            IMFMediaBuffer_Unlock(b);
        }
        if (b) IMFMediaBuffer_Release(b);
        IMFSample_Release(s);
    }
    header(out, (uint32_t)frames);
    fclose(out);
    printf("%llu frames (%.3f s) at 44,100 Hz stereo; the source %u Hz, %u channels\n",
           (unsigned long long)frames, frames / 44100.0, srate, sch);
    IMFMediaType_Release(got);
    IMFMediaType_Release(mt);
    IMFSourceReader_Release(rd);
    MFShutdown();
    CoUninitialize();
    return 0;
}

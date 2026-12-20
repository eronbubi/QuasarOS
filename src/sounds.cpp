// QuasarOS - short interface sounds in the Mac style, made in code (no recorded sounds):
// a soft "pop" when the volume changes, a camera shutter for screenshots and a "poof" when an
// icon is dragged out of the Dock. Played with waveOut on a worker thread, so they never cut off
// the assistant's voice (PlaySound) and never block the interface. Setting uiSounds=0: silent.
#include "common.h"
#include <mmsystem.h>
#include <thread>
#include <condition_variable>
#include <deque>
#pragma comment(lib, "winmm.lib")

namespace q {

namespace {

const int kRate = 44100;
const double kPi = 3.14159265358979;

std::mutex g_mx;
std::condition_variable g_cv;
std::deque<UiSound> g_queue;
bool g_worker = false;

// A small deterministic noise source (the same sound every time).
struct Noise {
    uint32_t s = 0x9E3779B9u;
    float next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (float)((double)s / 4294967295.0 * 2.0 - 1.0); }
};

std::vector<int16_t> Make(UiSound kind) {
    std::vector<float> buf;
    Noise nz;
    switch (kind) {
    case UiSound::Pop: {
        // A short wooden blip: a tone that drops a little in pitch and dies away quickly.
        int n = kRate * 70 / 1000;
        buf.resize(n);
        double ph = 0;
        for (int i = 0; i < n; ++i) {
            double t = (double)i / kRate;
            double f = 620 + 380 * std::exp(-t / 0.012);
            ph += 2 * kPi * f / kRate;
            double env = std::min(1.0, t / 0.0015) * std::exp(-t / 0.014);
            buf[i] = (float)(env * (0.8 * std::sin(ph) + 0.2 * std::sin(2 * ph)));
        }
        break;
    }
    case UiSound::Shutter: {
        // Two quick mechanical clicks (open, close): a filtered noise tick over a low knock.
        int n = kRate * 190 / 1000;
        buf.resize(n);
        double hpPrev = 0, hpOut = 0;
        for (int click = 0; click < 2; ++click) {
            int start = click == 0 ? 0 : kRate * 95 / 1000;
            double ph = 0;
            for (int i = start; i < n; ++i) {
                double t = (double)(i - start) / kRate;
                if (t > 0.06) break;
                double x = nz.next();
                hpOut = 0.92 * (hpOut + x - hpPrev);   // high-pass: a crisp tick
                hpPrev = x;
                ph += 2 * kPi * (click == 0 ? 190 : 150) / kRate;
                double tick = hpOut * std::exp(-t / 0.006);
                double knock = std::sin(ph) * std::exp(-t / 0.018) * 0.6;
                buf[i] += (float)((tick * 0.55 + knock) * (click == 0 ? 1.0 : 0.8));
            }
        }
        break;
    }
    case UiSound::Poof: {
        // A soft puff of air: low-passed noise that swells and fades.
        int n = kRate * 320 / 1000;
        buf.resize(n);
        double lp = 0;
        for (int i = 0; i < n; ++i) {
            double t = (double)i / kRate;
            double cut = 0.10 + 0.25 * std::exp(-t / 0.08);   // gets darker as it fades
            lp += cut * (nz.next() - lp);
            double env = std::min(1.0, t / 0.025) * std::exp(-t / 0.09);
            buf[i] = (float)(lp * env * 2.2);
        }
        break;
    }
    }
    float peak = 0.0001f;
    for (float v : buf) peak = std::max(peak, std::fabs(v));
    float gain = (kind == UiSound::Pop ? 0.30f : kind == UiSound::Shutter ? 0.45f : 0.35f) / peak;
    std::vector<int16_t> out(buf.size());
    for (size_t i = 0; i < buf.size(); ++i) {
        // Short fades at both ends: no clicks from the sound card.
        float edge = std::min(1.0f, std::min((float)i, (float)(buf.size() - 1 - i)) / 64.0f);
        out[i] = (int16_t)std::clamp(buf[i] * gain * edge * 32767.0f, -32767.0f, 32767.0f);
    }
    return out;
}

void Play(const std::vector<int16_t>& pcm) {
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 1;
    wf.nSamplesPerSec = kRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 2;
    wf.nAvgBytesPerSec = kRate * 2;
    HWAVEOUT wo = nullptr;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return;
    WAVEHDR hdr{};
    hdr.lpData = (LPSTR)pcm.data();
    hdr.dwBufferLength = (DWORD)(pcm.size() * 2);
    if (waveOutPrepareHeader(wo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
        if (waveOutWrite(wo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            for (int i = 0; i < 200 && !(hdr.dwFlags & WHDR_DONE); ++i) Sleep(5);
        }
        waveOutReset(wo);
        waveOutUnprepareHeader(wo, &hdr, sizeof(hdr));
    }
    waveOutClose(wo);
}

void Worker() {
    SetThreadDescription(GetCurrentThread(), L"QuasarOS sounds");
    std::vector<int16_t> cache[3];
    for (;;) {
        UiSound s;
        {
            std::unique_lock<std::mutex> l(g_mx);
            g_cv.wait(l, [] { return !g_queue.empty(); });
            s = g_queue.front();
            g_queue.pop_front();
        }
        auto& c = cache[(int)s];
        if (c.empty()) c = Make(s);
        Play(c);
    }
}

} // namespace

// Offscreen tests: writes a sound as a WAV file.
bool SaveUiSoundWav(UiSound s, const std::wstring& path) {
    auto pcm = Make(s);
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    uint32_t data = (uint32_t)(pcm.size() * 2), riff = 36 + data, fmtLen = 16, rate = kRate, bps = kRate * 2;
    uint16_t pcmTag = 1, ch = 1, align = 2, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmtLen, 4, 1, f);
    fwrite(&pcmTag, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&bps, 4, 1, f);
    fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(pcm.data(), 2, pcm.size(), f);
    fclose(f);
    return true;
}

void PlayUiSound(UiSound s) {
    if (g.headless || !SettingI(L"uiSounds", 1)) return;
    std::lock_guard<std::mutex> l(g_mx);
    if (g_queue.size() > 3) return;   // key repeat: no backlog of pops
    g_queue.push_back(s);
    if (!g_worker) {
        g_worker = true;
        std::thread(Worker).detach();
    }
    g_cv.notify_one();
}

} // namespace q

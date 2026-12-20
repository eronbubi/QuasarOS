// QuasarOS - speech input for the Quasar assistant (see ear.h).
#include "ear.h"
#include <mmsystem.h>
#include <thread>
#include <atomic>
#pragma comment(lib, "winmm.lib")

namespace q::ear {

namespace {

const int kRate = 16000;
const int kChunk = kRate / 20;               // 50 ms per buffer
const double kMaxSeconds = 15.0;             // longest question
const double kSilenceEnd = 0.9;              // pause after speech that ends the recording
const double kNoSpeechGiveUp = 6.0;          // nobody spoke

std::atomic<bool> g_listening{false}, g_busy{false}, g_finish{false}, g_cancel{false};
std::atomic<float> g_level{0};

std::wstring Dir() {
    KeyFile k;
    k.load(g.dataDir + L"\\settings.ini");
    std::wstring d = k.get(L"whisperDir", L"");
    if (!d.empty() && GetFileAttributesW((d + L"\\whisper-cli.exe").c_str()) != INVALID_FILE_ATTRIBUTES) return d;
    return g.dataDir + L"\\whisper";
}
std::wstring Exe() { return Dir() + L"\\whisper-cli.exe"; }
std::wstring Model() { return Dir() + L"\\ggml-small-q5_1.bin"; }
bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool WriteWav(const std::wstring& path, const std::vector<int16_t>& pcm) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    uint32_t data = (uint32_t)(pcm.size() * 2), riff = 36 + data, fmtLen = 16, rate = kRate, bps = kRate * 2;
    uint16_t tag = 1, ch = 1, align = 2, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmtLen, 4, 1, f);
    fwrite(&tag, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&bps, 4, 1, f);
    fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(pcm.data(), 2, pcm.size(), f);
    fclose(f);
    return true;
}

// whisper-cli prints the text; markers like [BLANK_AUDIO] or (Musik) are not speech.
std::wstring Clean(const std::wstring& s) {
    std::wstring r;
    int depth = 0;
    for (wchar_t c : s) {
        if (c == L'[' || c == L'(') { ++depth; continue; }
        if ((c == L']' || c == L')') && depth > 0) { --depth; continue; }
        if (depth == 0) r += c == L'\n' || c == L'\r' ? L' ' : c;
    }
    size_t a = r.find_first_not_of(L" \t"), b = r.find_last_not_of(L" \t");
    if (a == std::wstring::npos) return L"";
    r = r.substr(a, b - a + 1);
    std::wstring out;
    for (wchar_t c : r)
        if (!(c == L' ' && !out.empty() && out.back() == L' ')) out += c;
    return out;
}

bool Transcribe(const std::wstring& wav, std::wstring& text) {
    text.clear();
    if (!Exists(Exe()) || !Exists(Model())) return false;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    int threads = std::clamp((int)si.dwNumberOfProcessors / 2, 2, 8);
    std::wstring cmd = L"\"" + Exe() + L"\" -m \"" + Model() + L"\" -f \"" + wav + L"\" -l auto -nt -np -t " + std::to_wstring(threads);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW st{sizeof(st)};
    st.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    st.wShowWindow = SW_HIDE;
    st.hStdOutput = wr;
    st.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    st.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring dir = Dir();
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &st, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return false; }
    std::string out;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(rd);
    int len = MultiByteToWideChar(CP_UTF8, 0, out.data(), (int)out.size(), nullptr, 0);
    std::wstring w(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, out.data(), (int)out.size(), w.data(), len);
    text = Clean(w);
    if (code != 0) Log(L"ear: whisper-cli exit %u", code);
    return code == 0;
}

void Run(std::function<void(const std::wstring&)> done) {
    SetThreadDescription(GetCurrentThread(), L"QuasarOS ear");
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 1;
    wf.nSamplesPerSec = kRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 2;
    wf.nAvgBytesPerSec = kRate * 2;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEIN wi = nullptr;
    std::vector<int16_t> pcm;
    std::wstring text;
    // The microphone in 16 kHz mono (Windows converts from the device's own format).
    if (waveInOpen(&wi, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) == MMSYSERR_NOERROR) {
        const int nb = 4;
        std::vector<std::vector<int16_t>> bufs(nb, std::vector<int16_t>(kChunk));
        WAVEHDR hdr[nb]{};
        for (int i = 0; i < nb; ++i) {
            hdr[i].lpData = (LPSTR)bufs[i].data();
            hdr[i].dwBufferLength = kChunk * 2;
            waveInPrepareHeader(wi, &hdr[i], sizeof(WAVEHDR));
            waveInAddBuffer(wi, &hdr[i], sizeof(WAVEHDR));
        }
        waveInStart(wi);
        double noise = -1, start = NowSeconds(), lastVoice = 0;
        bool spoke = false;
        int next = 0;
        while (!g_cancel && !g_finish) {
            WaitForSingleObject(ev, 200);
            while (hdr[next].dwFlags & WHDR_DONE) {
                WAVEHDR& h = hdr[next];
                int n = (int)h.dwBytesRecorded / 2;
                double sum = 0;
                for (int i = 0; i < n; ++i) { double v = bufs[next][i] / 32768.0; sum += v * v; pcm.push_back(bufs[next][i]); }
                double rms = n ? std::sqrt(sum / n) : 0;
                double db = 20 * std::log10(rms + 1e-9);
                g_level = (float)std::clamp((db + 55) / 40, 0.0, 1.0);
                // Speech: clearly above the room's noise (measured in the first moments).
                double now = NowSeconds();
                if (noise < 0) noise = db;
                else if (!spoke) noise = std::min(db, noise * 0.9 + db * 0.1);
                if (db > std::max(noise + 12, -48.0)) { spoke = true; lastVoice = now; }
                h.dwFlags &= ~WHDR_DONE;
                waveInAddBuffer(wi, &h, sizeof(WAVEHDR));
                next = (next + 1) % nb;
                if (spoke && now - lastVoice > kSilenceEnd) g_finish = true;
                if (!spoke && now - start > kNoSpeechGiveUp) g_cancel = true;
                if (now - start > kMaxSeconds) g_finish = true;
            }
        }
        waveInStop(wi);
        waveInReset(wi);
        for (int i = 0; i < nb; ++i) waveInUnprepareHeader(wi, &hdr[i], sizeof(WAVEHDR));
        waveInClose(wi);
    } else {
        Log(L"ear: no microphone");
    }
    CloseHandle(ev);
    g_listening = false;
    g_level = 0;
    if (!g_cancel && pcm.size() > kRate / 3) {
        g_busy = true;
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        std::wstring wav = std::wstring(tmp) + L"quasar_ear.wav";
        double t0 = NowSeconds();
        if (WriteWav(wav, pcm) && Transcribe(wav, text))
            Log(L"ear: %.1f s of speech understood in %.2f s", pcm.size() / (double)kRate, NowSeconds() - t0);
        DeleteFileW(wav.c_str());   // the recording does not stay on the disk
    }
    g_busy = false;
    PostToMain([done, text] { done(text); });
}

} // namespace

int g_fake = 0;
bool Available() { return g_fake > 0 || (Exists(Exe()) && Exists(Model())); }
bool Listening() { return g_fake == 2 || g_listening; }
bool Busy() { return g_fake == 2 || g_listening || g_busy; }
float Level() { return g_fake == 2 ? 0.6f : (float)g_level; }
void TestFake(int state) { g_fake = state; }

void Start(std::function<void(const std::wstring& text)> done) {
    if (Busy() || !Available()) return;
    g_finish = false;
    g_cancel = false;
    g_listening = true;
    std::thread(Run, std::move(done)).detach();   // ends by itself (pause, release, cancel)
}

void Finish() { g_finish = true; }
void Cancel() { g_cancel = true; }

bool TranscribeFile(const std::wstring& wav, std::wstring& text, double& seconds) {
    double t0 = NowSeconds();
    bool ok = Transcribe(wav, text);
    seconds = NowSeconds() - t0;
    return ok;
}

} // namespace q::ear

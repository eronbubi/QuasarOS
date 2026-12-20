// QuasarOS - the voice of the Quasar assistant (see voice.h).
#include "voice.h"
#include "ai.h"
#include <mmsystem.h>
#include <thread>
#include <mutex>
#include <deque>
#pragma comment(lib, "winmm.lib")

namespace q {

// ---- Settings and setup ---------------------------------------------------------------------
bool VoiceWanted() { return SettingI(L"aiVoice", 1) != 0; }

static bool FileThere(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// Worker script: next to the exe (release), or in res\voice of the source tree (dev builds).
static std::wstring WorkerScript() {
    for (const wchar_t* rel : {L"\\voice\\quasar_tts.py", L"\\..\\res\\voice\\quasar_tts.py", L"\\..\\..\\res\\voice\\quasar_tts.py"}) {
        std::wstring p = g.exeDir + rel;
        if (FileThere(p)) {
            wchar_t full[MAX_PATH * 2];
            if (GetFullPathNameW(p.c_str(), MAX_PATH * 2, full, nullptr)) return full;
            return p;
        }
    }
    return L"";
}

std::wstring VoicePython() {
    std::wstring p = SettingS(L"voicePython");
    if (!p.empty() && FileThere(p)) return p;
    // The environment "Set up voice" in the README creates.
    for (const std::wstring& c : {g.dataDir + L"\\voice-env\\Scripts\\python.exe"}) {
        if (FileThere(c)) return c;
    }
    wchar_t la[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH)) {
        std::wstring c = std::wstring(la) + L"\\QuasarOS\\voice-env\\Scripts\\python.exe";
        if (FileThere(c)) return c;
    }
    return L"";
}

static bool QwenAvailable() { return !VoicePython().empty() && !WorkerScript().empty(); }

// Piper (fast voice on the processor): piper.exe and voices\*.onnx in data\piper (setup) or next to the exe.
static std::wstring PiperDir() {
    std::wstring s = SettingS(L"piperDir");
    for (const std::wstring& d : {s, g.dataDir + L"\\piper", g.exeDir + L"\\piper"})
        if (!d.empty() && FileThere(d + L"\\piper.exe")) return d;
    return L"";
}

// Language name (as AiDetectLanguage writes it) to the locale prefix of Piper voice files.
static const wchar_t* PiperPrefix(const std::wstring& lang) {
    static const std::pair<const wchar_t*, const wchar_t*> map[] = {
        {L"English", L"en_"}, {L"German", L"de_"}, {L"French", L"fr_"}, {L"Spanish", L"es_"}, {L"Italian", L"it_"},
        {L"Portuguese", L"pt_"}, {L"Russian", L"ru_"}, {L"Chinese", L"zh_"}, {L"Hindi", L"hi_"}, {L"Arabic", L"ar_"}};
    for (auto& m : map) if (lang == m.first) return m.second;
    return nullptr;
}

// The voice file for a language, or "" when none is installed.
static std::wstring PiperVoice(const std::wstring& lang) {
    std::wstring dir = PiperDir();
    const wchar_t* pre = PiperPrefix(lang);
    if (dir.empty() || !pre) return L"";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\voices\\" + pre + L"*.onnx").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    std::wstring best = dir + L"\\voices\\" + fd.cFileName;
    FindClose(h);
    return best;
}

static bool PiperAvailable() { return !PiperVoice(L"German").empty() || !PiperVoice(L"English").empty(); }

// "qwen" (natural, graphics card) or "piper" (fast, processor). The setting wins when that engine is there.
static std::wstring Engine() {
    std::wstring e = SettingS(L"voiceEngine");
    if (e == L"piper" && PiperAvailable()) return L"piper";
    if (e == L"qwen" && QwenAvailable()) return L"qwen";
    return QwenAvailable() ? L"qwen" : PiperAvailable() ? L"piper" : L"";
}

bool VoiceAvailable() { return QwenAvailable() || PiperAvailable(); }
bool VoiceFastAvailable() { return PiperAvailable(); }
bool VoiceNaturalAvailable() { return QwenAvailable(); }
std::wstring VoiceEngine() { return Engine(); }

// Qwen3-TTS knows these languages (names as AiDetectLanguage writes them).
static bool QwenSpeaks(const std::wstring& lang) {
    for (const wchar_t* l : {L"English", L"German", L"Chinese", L"Japanese", L"Korean", L"Russian", L"French",
                             L"Spanish", L"Italian", L"Portuguese"})
        if (lang == l) return true;
    return false;
}

// Which worker speaks this language: the chosen engine, else the other one when it can.
// "qwen", "piper:<voice file>" or "" (no voice for this language).
static std::wstring KindFor(const std::wstring& lang) {
    std::wstring e = Engine(), v = PiperVoice(lang);
    bool qwen = QwenAvailable() && QwenSpeaks(lang);
    if (e == L"piper") return !v.empty() ? L"piper:" + v : qwen ? L"qwen" : L"";
    if (e == L"qwen") return qwen ? L"qwen" : !v.empty() ? L"piper:" + v : L"";
    return L"";
}

static bool Supported(const std::wstring& lang) { return !KindFor(lang).empty(); }

// ---- Worker process ---------------------------------------------------------------------------
enum class WState { Off, Starting, Ready, Failed };
struct Item {
    int id = 0;
    std::wstring text, file;
    bool ready = false, failed = false, external = false;   // external: VoiceRenderToFile, not played
    double seconds = 0;
    std::function<void(bool, double)> done;
};

static WState g_state = WState::Off;
static std::wstring g_error;
static HANDLE g_proc = nullptr, g_in = nullptr, g_job = nullptr;
static std::thread g_reader;
static int g_nextId = 1;
static std::deque<Item> g_queue;           // spoken items in order
static std::vector<Item> g_external;       // render-to-file items
static std::vector<std::string> g_unsent;  // requests waiting for the worker to be ready
static double g_lastUse = 0;
static UINT_PTR g_timer = 0;
static std::wstring g_workerKind;          // "qwen" or "piper:<voice file>" of the running worker
static int g_gen = 0;                      // counts worker starts; messages of an old worker are ignored

// Playback
static std::vector<uint8_t> g_wav;          // the WAV that plays now (must live while it plays)
static std::vector<float> g_env;            // loudness every 20 ms
static double g_playStart = 0, g_playLen = 0;
static bool g_playing = false;

static void Tick();

static void EnsureTimer() {
    if (!g_timer && g.mainWnd) g_timer = SetTimer(g.mainWnd, 0x51A1, 40, [](HWND, UINT, UINT_PTR, DWORD) { Tick(); });
}

static std::string JsonStr(const std::wstring& w) {
    std::string u = WideToUtf8(w), out = "\"";
    for (unsigned char c : u) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", c); out += b; }
        else out += (char)c;
    }
    return out + "\"";
}

// Tiny readers for the worker's one-line JSON answers.
static bool JHas(const std::string& s, const char* key, const char* val) {
    std::string k = std::string("\"") + key + "\": " + val;
    return s.find(k) != std::string::npos;
}
static double JNum(const std::string& s, const char* key) {
    std::string k = std::string("\"") + key + "\": ";
    size_t p = s.find(k);
    return p == std::string::npos ? -1 : atof(s.c_str() + p + k.size());
}
static std::string JText(const std::string& s, const char* key) {
    std::string k = std::string("\"") + key + "\": \"";
    size_t p = s.find(k);
    if (p == std::string::npos) return "";
    p += k.size();
    std::string out;
    for (; p < s.size() && s[p] != '"'; ++p) {
        if (s[p] == '\\' && p + 1 < s.size()) ++p;
        out += s[p];
    }
    return out;
}

static void WriteLine(const std::string& line) {
    if (!g_in) return;
    std::string l = line + "\n";
    DWORD n = 0;
    WriteFile(g_in, l.data(), (DWORD)l.size(), &n, nullptr);
}

static void OnWorkerLine(const std::string& line);
static bool LoadWav(const std::wstring& path, std::vector<uint8_t>& data, std::vector<float>& env, double& seconds);

// now: kill the worker and wait for the reader (QuasarOS exits). Otherwise the worker only gets
// its stdin closed and ends by itself; the reader thread notices and cleans up (no waiting on the
// UI thread).
static void StopWorker(bool now) {
    g_unsent.clear();
    if (g_in) { CloseHandle(g_in); g_in = nullptr; }
    if (!now) { g_state = WState::Off; return; }
    if (g_proc) { TerminateProcess(g_proc, 0); CloseHandle(g_proc); g_proc = nullptr; }
    if (g_reader.joinable()) g_reader.join();
    g_state = WState::Off;
}

// Starts the worker: the Qwen3-TTS Python worker, or piper.exe for one voice ("piper:<file>").
static bool StartWorker(const std::wstring& kind) {
    bool piper = kind.rfind(L"piper:", 0) == 0;
    std::wstring py = VoicePython(), script = WorkerScript(), voice = piper ? kind.substr(6) : L"", dir = PiperDir();
    if (piper ? (dir.empty() || voice.empty()) : (py.empty() || script.empty())) {
        g_state = WState::Failed;
        g_error = piper ? T(L"Piper oder die Stimme fehlt", L"Piper or the voice is missing")
                 : py.empty() ? T(L"Kein Python mit qwen-tts gefunden", L"No Python with qwen-tts found")
                              : T(L"voice\\quasar_tts.py fehlt", L"voice\\quasar_tts.py is missing");
        return false;
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr;
    if (!CreatePipe(&inR, &inW, &sa, 0) || !CreatePipe(&outR, &outW, &sa, 0)) return false;
    SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    // Environment: the model (optional setting) and UTF-8 pipes.
    std::wstring env;
    {
        LPWCH cur = GetEnvironmentStringsW();
        for (LPWCH p = cur; *p; p += wcslen(p) + 1) env += std::wstring(p) + L'\0';
        FreeEnvironmentStringsW(cur);
    }
    std::wstring model = SettingS(L"voiceModel");
    if (!model.empty()) env += L"QUASAR_TTS_MODEL=" + model + L'\0';
    env += std::wstring(L"PYTHONIOENCODING=utf-8") + L'\0';
    env += std::wstring(L"PYTHONUNBUFFERED=1") + L'\0';
    env += L'\0';
    std::wstring exe = piper ? dir + L"\\piper.exe" : py;
    // Piper: lines of JSON in, the path of each finished WAV out; -q keeps the log quiet.
    std::wstring cmd = piper ? L"\"" + exe + L"\" -q --json-input -m \"" + voice + L"\""
                             : L"\"" + py + L"\" -u \"" + script + L"\"";
    STARTUPINFOW si{sizeof(si)};
    // Qwen: a hidden console instead of none: the packages start helpers through cmd.exe (a check
    // for "sox"), which would open a visible console window of their own and take the focus.
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = inR;
    si.hStdOutput = outW;
    si.hStdError = outW;   // errors end up as unparsed lines in the log
    PROCESS_INFORMATION pi{};
    DWORD flags = (piper ? CREATE_NO_WINDOW : CREATE_NEW_CONSOLE) | CREATE_UNICODE_ENVIRONMENT | BELOW_NORMAL_PRIORITY_CLASS;
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags, env.data(), piper ? dir.c_str() : nullptr, &si, &pi);
    CloseHandle(inR);
    CloseHandle(outW);
    if (!ok) {
        CloseHandle(inW);
        CloseHandle(outR);
        g_state = WState::Failed;
        g_error = L"CreateProcess " + std::to_wstring(GetLastError());
        Log(L"voice: worker start failed (%s)", g_error.c_str());
        return false;
    }
    // The worker dies with QuasarOS.
    if (!g_job) {
        g_job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &li, sizeof(li));
    }
    AssignProcessToJobObject(g_job, pi.hProcess);
    CloseHandle(pi.hThread);
    g_proc = pi.hProcess;
    g_in = inW;
    g_workerKind = kind;
    int gen = ++g_gen;
    // Piper prints nothing when its model is loaded; lines wait in the pipe until it reads them.
    g_state = piper ? WState::Ready : WState::Starting;
    g_error.clear();
    Log(L"voice: worker started (%s)", piper ? voice.c_str() : py.c_str());
    g_reader = std::thread([outR, gen] {
        SetThreadDescription(GetCurrentThread(), L"QuasarOS voice");
        std::string buf;
        char chunk[4096];
        DWORD n = 0;
        while (ReadFile(outR, chunk, sizeof(chunk), &n, nullptr) && n > 0) {
            buf.append(chunk, n);
            size_t e;
            while ((e = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, e);
                buf.erase(0, e + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty()) PostToMain([line, gen] { if (gen == g_gen) OnWorkerLine(line); });
            }
        }
        CloseHandle(outR);
        PostToMain([gen] {
            if (gen != g_gen) return;   // replaced by a newer worker, which owns the handles now
            Log(L"voice: worker ended");
            if (g_state == WState::Starting && g_error.empty()) g_error = T(L"Sprachmodell startet nicht", L"Voice model does not start");
            if (g_state == WState::Starting) g_state = WState::Failed;
            else if (g_state == WState::Ready) g_state = WState::Off;
            for (auto& it : g_queue) if (!it.ready) it.failed = true;
            for (auto& it : g_external) if (it.done) { auto d = it.done; it.done = nullptr; d(false, 0); }
            g_external.clear();
            if (g_in) { CloseHandle(g_in); g_in = nullptr; }
            if (g_proc) { CloseHandle(g_proc); g_proc = nullptr; }
            if (g_reader.joinable()) g_reader.join();   // the thread has finished (this is its last message)
        });
    });
    return true;
}

// One request for several sentences: the worker generates them together.
static void Send(const std::vector<const Item*>& items, const std::wstring& language) {
    if (items.empty()) return;
    if (g_workerKind.rfind(L"piper:", 0) == 0) {
        for (auto* it : items) {
            std::string l = "{\"text\": " + JsonStr(it->text) + ", \"output_file\": " + JsonStr(it->file) + "}";
            if (g_state == WState::Ready) WriteLine(l);
            else g_unsent.push_back(l);
        }
        return;
    }
    std::wstring speaker = SettingS(L"voiceSpeaker", L"Ryan");
    std::string line = "{\"language\": " + JsonStr(language) + ", \"speaker\": " + JsonStr(speaker) + ", \"instruct\": " +
                       JsonStr(L"Calm, warm and clear, like a friendly assistant.") + ", \"items\": [";
    for (size_t i = 0; i < items.size(); ++i)
        line += std::string(i ? ", " : "") + "{\"id\": " + std::to_string(items[i]->id) + ", \"text\": " + JsonStr(items[i]->text) +
                ", \"out\": " + JsonStr(items[i]->file) + "}";
    line += "]}";
    if (g_state == WState::Ready) WriteLine(line);
    else g_unsent.push_back(line);
}

// The worker for this language: Qwen3-TTS speaks all its languages in one process; Piper loads one
// voice per process, so another language restarts it (about a second).
static bool EnsureWorker(const std::wstring& lang) {
    if (Engine().empty()) { g_error = T(L"Keine Stimme eingerichtet", L"No voice set up"); return false; }
    std::wstring kind = KindFor(lang);
    if (kind.empty()) { g_error = T(L"Keine Stimme für diese Sprache", L"No voice for this language"); return false; }
    bool alive = g_proc && WaitForSingleObject(g_proc, 0) == WAIT_TIMEOUT;
    if ((g_state == WState::Ready || g_state == WState::Starting) && alive && kind == g_workerKind) return true;
    if (alive && kind != g_workerKind) {
        Log(L"voice: switching worker to %s", kind.c_str());
        for (auto& it : g_queue) if (!it.ready) it.failed = true;   // lines of the old worker are dropped
        StopWorker(true);
    }
    if (g_proc && !g_in) return false;   // an idle worker is still ending; the next answer starts a new one
    if (g_reader.joinable()) g_reader.join();
    if (g_proc) { CloseHandle(g_proc); g_proc = nullptr; }
    return StartWorker(kind);
}

// ---- WAV playback -------------------------------------------------------------------------------
static bool LoadWav(const std::wstring& path, std::vector<uint8_t>& data, std::vector<float>& env, double& seconds) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    data.resize((size_t)sz.QuadPart);
    DWORD rd = 0;
    BOOL ok = ReadFile(f, data.data(), (DWORD)data.size(), &rd, nullptr);
    CloseHandle(f);
    if (!ok || rd < 44 || memcmp(data.data(), "RIFF", 4) || memcmp(data.data() + 8, "WAVE", 4)) return false;
    // Find fmt and data chunks.
    uint16_t fmt = 0, ch = 1, bits = 16;
    uint32_t rate = 24000;
    const uint8_t* pcm = nullptr;
    size_t pcmLen = 0;
    for (size_t p = 12; p + 8 <= data.size();) {
        uint32_t len = *(const uint32_t*)(data.data() + p + 4);
        if (!memcmp(data.data() + p, "fmt ", 4) && len >= 16) {
            fmt = *(const uint16_t*)(data.data() + p + 8);
            ch = *(const uint16_t*)(data.data() + p + 10);
            rate = *(const uint32_t*)(data.data() + p + 12);
            bits = *(const uint16_t*)(data.data() + p + 22);
        } else if (!memcmp(data.data() + p, "data", 4)) {
            pcm = data.data() + p + 8;
            pcmLen = std::min<size_t>(len, data.size() - p - 8);
        }
        p += 8 + len + (len & 1);
    }
    if (!pcm || fmt != 1 || bits != 16 || ch == 0 || rate == 0) return false;
    size_t frames = pcmLen / (2 * ch);
    seconds = (double)frames / rate;
    // Loudness every 20 ms (RMS of the first channel), scaled so speech fills 0..1.
    size_t win = std::max<size_t>(1, rate / 50);
    env.clear();
    const int16_t* s = (const int16_t*)pcm;
    for (size_t i = 0; i < frames; i += win) {
        double acc = 0;
        size_t n = std::min(win, frames - i);
        for (size_t k = 0; k < n; ++k) { double v = s[(i + k) * ch] / 32768.0; acc += v * v; }
        env.push_back((float)std::min(1.0, std::sqrt(acc / n) * 5.0));
    }
    return true;
}

static void PlayNext() {
    while (!g_queue.empty() && g_queue.front().failed) g_queue.pop_front();
    if (g_queue.empty() || !g_queue.front().ready) return;
    Item it = g_queue.front();
    g_queue.pop_front();
    std::vector<uint8_t> data;
    std::vector<float> env;
    double secs = 0;
    if (!LoadWav(it.file, data, env, secs)) { Log(L"voice: cannot read %s", it.file.c_str()); DeleteFileW(it.file.c_str()); return; }
    DeleteFileW(it.file.c_str());
    PlaySoundW(nullptr, nullptr, 0);   // the old buffer is free after this
    g_wav.swap(data);
    g_env.swap(env);
    g_playStart = NowSeconds();
    g_playLen = secs;
    g_playing = true;
    BOOL played = PlaySoundW((LPCWSTR)g_wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    float loud = 0;
    for (float e : g_env) loud = std::max(loud, e);
    Log(L"voice: playing %.1f s, loudness %.2f%s", secs, loud, played ? L"" : L" (PlaySound failed)");
}

static void Tick() {
    double now = NowSeconds();
    if (g_playing && now >= g_playStart + g_playLen + 0.06) {
        g_playing = false;
        g_env.clear();
    }
    if (!g_playing) PlayNext();
    bool busy = g_playing || !g_queue.empty() || !g_external.empty();
    if (busy) g_lastUse = now;
    // Free the graphics memory after a few quiet minutes.
    if (!busy && g_proc && g_in && now - g_lastUse > 300) {
        Log(L"voice: worker idle, stopping");
        StopWorker(false);
    }
    if (!busy && !g_proc && g_timer) {
        KillTimer(g.mainWnd, g_timer);
        g_timer = 0;
    }
}

static void OnWorkerLine(const std::string& line) {
    if (line[0] != '{') {
        // Piper: the path of a finished WAV.
        std::wstring path = Utf8ToWide(line);
        auto same = [&](const std::wstring& f) { return !f.empty() && _wcsicmp(f.c_str(), path.c_str()) == 0; };
        for (auto it = g_external.begin(); it != g_external.end(); ++it)
            if (same(it->file)) {
                std::vector<uint8_t> d; std::vector<float> env; double secs = 0;
                bool ok = LoadWav(it->file, d, env, secs);
                auto done = it->done;
                g_external.erase(it);
                if (done) done(ok, secs);
                return;
            }
        for (auto& it : g_queue)
            if (same(it.file)) { it.ready = true; EnsureTimer(); return; }
        if (path.size() > 4 && _wcsicmp(path.c_str() + path.size() - 4, L".wav") == 0 && path.find(L"\\voice\\") != std::wstring::npos) {
            DeleteFileW(path.c_str());   // a line that was stopped
            return;
        }
        Log(L"voice: %s", path.substr(0, 300).c_str());
        return;
    }
    if (JHas(line, "ready", "true")) {
        g_state = WState::Ready;
        Log(L"voice: ready (%s, %s)", Utf8ToWide(JText(line, "device")).c_str(), Utf8ToWide(JText(line, "model")).c_str());
        for (auto& l : g_unsent) WriteLine(l);
        g_unsent.clear();
        return;
    }
    if (JHas(line, "ready", "false")) {
        g_state = WState::Failed;
        g_error = Utf8ToWide(JText(line, "error"));
        Log(L"voice: worker failed: %s", g_error.c_str());
        for (auto& it : g_queue) it.failed = true;
        for (auto& it : g_external) if (it.done) it.done(false, 0);
        g_external.clear();
        return;
    }
    int id = (int)JNum(line, "id");
    bool ok = JHas(line, "ok", "true");
    double secs = JNum(line, "seconds");
    if (!ok) Log(L"voice: line %d failed: %s", id, Utf8ToWide(JText(line, "error")).c_str());
    for (auto it = g_external.begin(); it != g_external.end(); ++it)
        if (it->id == id) {
            auto d = it->done;
            g_external.erase(it);
            if (d) d(ok, secs);
            return;
        }
    for (auto& it : g_queue)
        if (it.id == id) {
            it.ready = ok;
            it.failed = !ok;
            it.seconds = secs;
            EnsureTimer();
            return;
        }
    // An answer for a line that was stopped: its file is not needed.
    if (ok) DeleteFileW((g.dataDir + L"\\voice\\" + std::to_wstring(id) + L".wav").c_str());
}

// ---- Text --------------------------------------------------------------------------------------
// Markdown marks, links, emojis and symbols are not read out (the voice model rambles on them).
static bool Symbol(wchar_t c) {
    return (c >= 0xD800 && c <= 0xDFFF) ||        // emojis and other characters outside the BMP
           (c >= 0x2190 && c <= 0x2BFF) ||        // arrows, technical symbols, box drawing, dingbats
           c == 0x200D || c == 0xFE0F || c == 0xFE0E || c == 0x20E3 || c == 0x00A9 || c == 0x00AE || c == 0x2122;
}

static std::wstring Speakable(const std::wstring& in) {
    std::wstring s;
    for (size_t i = 0; i < in.size(); ++i) {
        wchar_t c = in[i];
        if (Symbol(c)) { s += L' '; continue; }
        if (c == L'*' || c == L'#' || c == L'`' || c == L'_' || c == L'|' || c == L'>' || c == L'[' || c == L']') continue;
        if ((in.compare(i, 7, L"http://") == 0 || in.compare(i, 8, L"https://") == 0)) {
            while (i < in.size() && !iswspace(in[i])) ++i;
            s += L"link ";
            continue;
        }
        s += iswspace(c) ? L' ' : c;
    }
    std::wstring out;
    for (wchar_t c : s) if (!(c == L' ' && (out.empty() || out.back() == L' '))) out += c;
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

static std::vector<std::wstring> Sentences(const std::wstring& t) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (size_t i = 0; i < t.size(); ++i) {
        cur += t[i];
        bool end = (t[i] == L'.' || t[i] == L'!' || t[i] == L'?' || t[i] == L'\u3002' || t[i] == L'\uFF01' || t[i] == L'\uFF1F') &&
                   (i + 1 >= t.size() || t[i + 1] == L' ');
        // Long sentences are cut at a comma so the first sound comes quickly.
        if (end || (cur.size() > 220 && (t[i] == L',' || t[i] == L';')) || cur.size() > 320) {
            std::wstring s = AiTrim(cur);
            if (!s.empty()) out.push_back(s);
            cur.clear();
        }
    }
    std::wstring s = AiTrim(cur);
    if (!s.empty()) out.push_back(s);
    return out;
}

// ---- API ---------------------------------------------------------------------------------------
void VoiceSpeak(const std::wstring& text, const std::wstring& language) {
    if (!VoiceWanted() || g.headless) return;
    std::wstring lang = language.empty() ? L"English" : language;
    if (!Supported(lang)) { Log(L"voice: no %s voice (%s)", lang.c_str(), Engine().c_str()); return; }
    if (SettingS(L"voiceLastLang") != lang) SetSettingS(L"voiceLastLang", lang);
    std::wstring t = Speakable(text);
    if (t.empty()) return;
    if (!EnsureWorker(lang)) { Log(L"voice: not available (%s)", g_error.c_str()); return; }
    CreateDirectoryW((g.dataDir + L"\\voice").c_str(), nullptr);
    auto parts = Sentences(t);
    if (parts.size() > 10) parts.resize(10);   // long answers: the first sentences only
    size_t first = g_queue.size();
    for (auto& s : parts) {
        Item it;
        it.id = g_nextId++;
        it.text = s;
        it.file = g.dataDir + L"\\voice\\" + std::to_wstring(it.id) + L".wav";
        g_queue.push_back(it);
    }
    // The first sentence goes alone so the first sound comes quickly; the rest is made as one
    // batch while it plays (a batch is faster per sentence, but waits for its longest line).
    std::vector<const Item*> batch;
    if (g_queue.size() > first) Send({&g_queue[first]}, lang);
    for (size_t i = first + 1; i < g_queue.size(); ++i) batch.push_back(&g_queue[i]);
    if (!batch.empty()) Send(batch, lang);
    g_lastUse = NowSeconds();
    EnsureTimer();
}

void VoiceStop() {
    for (auto& it : g_queue) it.failed = true;   // answers for them are dropped
    g_queue.clear();
    if (g_playing) PlaySoundW(nullptr, nullptr, 0);
    g_playing = false;
    g_env.clear();
}

bool VoiceSpeaking() { return g_playing || !g_queue.empty(); }

void VoicePlayFile(const std::wstring& wav) {
    // Plays a copy (PlayNext deletes the file once it is loaded).
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring copy = std::wstring(tmp) + L"quasaros-voice-test.wav";
    if (!CopyFileW(wav.c_str(), copy.c_str(), FALSE)) { Log(L"voice: cannot copy %s", wav.c_str()); return; }
    Item it;
    it.id = g_nextId++;
    it.file = copy;
    it.ready = true;
    g_queue.push_back(it);
    EnsureTimer();
}

void VoicePrepare() {
    if (!VoiceWanted() || g.headless || !VoiceAvailable()) return;
    // Loads the voice of the language of the last answer (else of the interface). With Piper chosen,
    // a Piper voice is loaded even when that language would need Qwen3-TTS: loading Qwen3-TTS takes
    // seconds and gigabytes of graphics memory just in case.
    std::wstring lang = SettingS(L"voiceLastLang");
    if (lang.empty())
        lang = g.lang == Lang::de ? L"German" : g.lang == Lang::ru ? L"Russian" : g.lang == Lang::zh ? L"Chinese"
             : g.lang == Lang::hi ? L"Hindi" : g.lang == Lang::ar ? L"Arabic" : L"English";
    if (Engine() == L"piper" && PiperVoice(lang).empty())
        lang = !PiperVoice(L"German").empty() ? L"German" : L"English";
    if (EnsureWorker(lang)) { g_lastUse = NowSeconds(); EnsureTimer(); }
}

float VoiceLevel() {
    if (!g_playing || g_env.empty()) return 0;
    size_t i = (size_t)((NowSeconds() - g_playStart) / 0.02);
    return i < g_env.size() ? g_env[i] : 0.0f;
}

void VoiceShutdown() {
    VoiceStop();
    StopWorker(true);
}

std::wstring VoiceStatusText() {
    if (!VoiceAvailable()) return T(L"Nicht eingerichtet", L"Not set up");
    if (Engine() == L"piper" && g_state != WState::Failed) return T(L"Bereit (schnelle Stimme)", L"Ready (fast voice)");
    switch (g_state) {
    case WState::Starting: return T(L"Lädt das Sprachmodell …", L"Loading the voice model…");
    case WState::Ready: return T(L"Bereit", L"Ready");
    case WState::Failed: return std::wstring(T(L"Fehler: ", L"Error: ")) + g_error.substr(0, 80);
    default: return T(L"Bereit (startet beim ersten Satz)", L"Ready (starts with the first answer)");
    }
}

void VoiceRenderToFile(const std::wstring& text, const std::wstring& language, const std::wstring& wav,
                       std::function<void(bool ok, double seconds)> done) {
    if (!EnsureWorker(language.empty() ? L"English" : language)) { if (done) done(false, 0); return; }
    Item it;
    it.id = g_nextId++;
    it.text = Speakable(text);
    it.file = wav;
    it.external = true;
    it.done = done;
    g_external.push_back(it);
    Send({&g_external.back()}, language.empty() ? L"English" : language);
    EnsureTimer();
}

} // namespace q

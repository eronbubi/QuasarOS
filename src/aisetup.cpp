// QuasarOS - sets up Quasar Intelligence after installing (first start of a new version) or from
// Settings: Ollama, the Quasar-1.0 model and the voice (Qwen3-TTS; the small 0.6B model when the
// PC has little memory). A card at the top right asks once and shows the progress; the work is
// done by Ollama (model download) and by voice\setup-ai.ps1 (Ollama install, Python environment).
#include "aisetup.h"
#include "ai.h"
#include "ear.h"
#include "voice.h"
#include "shell.h"
#include "update.h"
#include <dxgi.h>

namespace q {

// ---- What this PC gets --------------------------------------------------------------------------
AiSetupPlan AiSetupMakePlan() {
    AiSetupPlan p;
    MEMORYSTATUSEX ms{sizeof(ms)};
    if (GlobalMemoryStatusEx(&ms)) p.ramMB = (int)(ms.ullTotalPhys / (1024 * 1024));
    ComPtr<IDXGIFactory1> f;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i, a.Reset()) {
            DXGI_ADAPTER_DESC1 d{};
            a->GetDesc1(&d);
            if (d.VendorId == 0x10DE) {   // NVIDIA: PyTorch with CUDA
                p.nvidia = true;
                p.vramMB = std::max(p.vramMB, (int)(d.DedicatedVideoMemory / (1024 * 1024)));
            }
        }
    }
    // The big voice needs a graphics card with room next to games and Ollama; otherwise the small one.
    p.bigVoice = p.nvidia && p.vramMB >= 6000 && p.ramMB >= 15000;
    p.ttsModel = p.bigVoice ? L"Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice" : L"Qwen/Qwen3-TTS-12Hz-0.6B-CustomVoice";
    // Qwen3-TTS on the processor is far too slow: without a fitting graphics card only Piper.
    p.voiceOk = p.nvidia && p.vramMB >= 4000 && p.ramMB >= 11000;
    AiStatus st = AiGetStatus();
    p.needOllama = !st.running;
    p.needModel = !st.running || !st.hasModel;
    p.needVoice = p.voiceOk && !VoiceNaturalAvailable();
    p.needPiper = !VoiceFastAvailable();
    p.needWhisper = !ear::Available();
    p.downloadMB = (p.needOllama ? 1100 : 0) + (p.needModel ? 800 : 0) + (p.needPiper ? 200 : 0) + (p.needWhisper ? 190 : 0) +
                   (p.needVoice ? 3300 + (p.bigVoice ? 4500 : 2500) : 0);
    return p;
}

std::wstring AiSetupPlanText(const AiSetupPlan& p) {
    wchar_t b[240];
    swprintf_s(b, L"RAM %d MB, %s %d MB, voice %s%s, fast voice Piper%s, speech input%s", p.ramMB, p.nvidia ? L"NVIDIA" : L"no NVIDIA GPU", p.vramMB,
              p.voiceOk ? p.ttsModel.c_str() : L"Piper only (no fitting graphics card)", p.voiceOk && !p.needVoice ? L" (already there)" : L"",
              p.needPiper ? L"" : L" (already there)", p.needWhisper ? L"" : L" (already there)");
    return b;
}

// ---- Card ------------------------------------------------------------------------------------------
namespace {
enum class Step { Ask, Ollama, Model, Piper, Whisper, Voice, Done, Failed };

class SetupCard : public Layer {
public:
    Spring appear;
    AiSetupPlan plan;
    Step step = Step::Ask;
    float progress = 0;      // 0..1 of the current step
    std::wstring status, error;
    int hoverBtn = -1;       // 0 primary, 1 secondary
    D2D1_RECT_F card{}, btnMain{}, btnOther{};
    HANDLE proc = nullptr;
    std::wstring statusFile;
    double doneAt = 0;

    bool init() {
        if (!create(L"QuasarOS Intelligence Setup", false)) return false;
        appear.stiffness = 420; appear.damping = 28;
        return true;
    }

    void open() {
        float W = S(390), H = S(150), m = S(24);
        RECT mon = g.monitor;
        setBounds((int)(mon.right - W - 2 * m - S(4)), (int)(mon.top + S(30)), (int)(W + 2 * m), (int)(H + 2 * m));
        card = D2D1::RectF(m, m, m + W, m + H);
        btnMain = D2D1::RectF(card.right - S(16) - S(110), card.bottom - S(16) - S(30), card.right - S(16), card.bottom - S(16));
        btnOther = D2D1::RectF(btnMain.left - S(10) - S(96), btnMain.top, btnMain.left - S(10), btnMain.bottom);
        setHitRegion({{card, S(20)}});
        if (std::find(shell.layers.begin(), shell.layers.end(), (Layer*)this) == shell.layers.end()) shell.add(this);
        appear.snap(0);
        appear.target = 1;
        show(true);
        SetTimer(hwnd, 1, 500, nullptr);
    }
    void close() {
        KillTimer(hwnd, 1);
        show(false);
    }

    bool running() const { return step == Step::Ollama || step == Step::Model || step == Step::Piper || step == Step::Whisper || step == Step::Voice; }

    // ---- steps ----
    void start() {
        plan = AiSetupMakePlan();
        Log(L"ai setup: %s", AiSetupPlanText(plan).c_str());
        error.clear();
        if (plan.needOllama) runOllama();
        else afterOllama();
    }

    bool runScript(const wchar_t* part) {
        std::wstring script;
        for (const wchar_t* rel : {L"\\voice\\setup-ai.ps1", L"\\..\\res\\voice\\setup-ai.ps1", L"\\..\\..\\res\\voice\\setup-ai.ps1"})
            if (GetFileAttributesW((g.exeDir + rel).c_str()) != INVALID_FILE_ATTRIBUTES) { script = g.exeDir + rel; break; }
        if (script.empty()) { fail(T(L"voice\\setup-ai.ps1 fehlt", L"voice\\setup-ai.ps1 is missing")); return false; }
        statusFile = g.dataDir + L"\\aisetup-status.txt";
        DeleteFileW(statusFile.c_str());
        std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + script + L"\" -Part " + part +
                           L" -EnvDir \"" + g.dataDir + L"\\voice-env\" -PiperDir \"" + g.dataDir + L"\\piper\" -WhisperDir \"" + g.dataDir + L"\\whisper\" -TtsModel " + plan.ttsModel + L" -Torch " +
                           (plan.nvidia ? L"cu128" : L"cpu") + L" -Status \"" + statusFile + L"\"";
        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;   // a hidden console: pip and uv start helpers that would open their own
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                            nullptr, &si, &pi)) {
            fail(L"CreateProcess " + std::to_wstring(GetLastError()));
            return false;
        }
        CloseHandle(pi.hThread);
        proc = pi.hProcess;
        Log(L"ai setup: running %s", part);
        return true;
    }

    // Reads "<percent>|<text>" from the status file. Returns the percent (-1 failed, -2 nothing yet).
    int readStatus(std::wstring& text) {
        HANDLE f = CreateFileW(statusFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return -2;
        char buf[1024] = {};
        DWORD n = 0;
        ReadFile(f, buf, sizeof(buf) - 1, &n, nullptr);
        CloseHandle(f);
        std::string s(buf, n);
        if (s.size() >= 3 && (unsigned char)s[0] == 0xEF) s = s.substr(3);   // UTF-8 BOM
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        size_t bar = s.find('|');
        if (bar == std::string::npos) return -2;
        text = Utf8ToWide(s.substr(bar + 1));
        return atoi(s.c_str());
    }

    void runOllama() {
        step = Step::Ollama;
        status = T(L"Ollama wird eingerichtet …", L"Setting up Ollama…");
        progress = 0;
        runScript(L"ollama");
        invalidate();
    }
    void afterOllama() {
        AiRefreshStatus([this] {
            AiStatus st = AiGetStatus();
            if (!st.running) { fail(T(L"Ollama antwortet nicht.", L"Ollama does not answer.")); return; }
            if (!st.hasModel) runModel();
            else afterModel();
        });
    }
    void runModel() {
        step = Step::Model;
        status = T(L"Quasar-1.0 wird geladen …", L"Downloading Quasar-1.0…");
        progress = 0;
        AiPullModel([this] { invalidate(); });
        invalidate();
    }
    void afterModel() {
        if (plan.needPiper) runPiper();
        else afterPiper();
    }
    void runPiper() {
        step = Step::Piper;
        status = T(L"Schnelle Stimme wird geladen …", L"Downloading the fast voice…");
        progress = 0;
        runScript(L"piper");
        invalidate();
    }
    void afterPiper() {
        if (plan.needWhisper) runWhisper();
        else afterWhisper();
    }
    void runWhisper() {
        step = Step::Whisper;
        status = T(L"Spracheingabe wird geladen …", L"Downloading speech input…");
        progress = 0;
        runScript(L"whisper");
        invalidate();
    }
    void afterWhisper() {
        if (plan.needVoice) runVoice();
        else finish();
    }
    void runVoice() {
        step = Step::Voice;
        status = T(L"Stimme wird eingerichtet …", L"Setting up the voice…");
        progress = 0;
        runScript(L"voice");
        invalidate();
    }
    void finish() {
        step = Step::Done;
        progress = 1;
        if (plan.voiceOk && plan.needVoice && !plan.bigVoice) SetSettingS(L"voiceModel", plan.ttsModel);
        if (!plan.voiceOk && SettingS(L"voiceEngine").empty()) SetSettingS(L"voiceEngine", L"piper");
        SetSettingI(L"aiSetupDone", 1);
        status = T(L"Quasar Intelligence ist bereit. Drücke zweimal Strg.", L"Quasar Intelligence is ready. Press Ctrl twice.");
        doneAt = NowSeconds();
        Log(L"ai setup: done");
        invalidate();
    }
    void fail(const std::wstring& e) {
        step = Step::Failed;
        error = e;
        status = std::wstring(T(L"Einrichten fehlgeschlagen: ", L"Setup failed: ")) + e;
        Log(L"ai setup: failed: %s", e.c_str());
        invalidate();
    }

    void poll() {
        if (step == Step::Model) {
            float p = AiPullProgress();
            if (p >= 0) progress = p;
            if (!AiPulling()) {
                AiStatus st = AiGetStatus();
                if (st.hasModel || p >= 1.0f) afterModel();
                else if (!AiPullText().empty() && p < 0) fail(AiPullText());
            }
            invalidate();
            return;
        }
        if ((step == Step::Ollama || step == Step::Piper || step == Step::Whisper || step == Step::Voice) && proc) {
            std::wstring text;
            int pct = readStatus(text);
            if (pct >= 0) { progress = pct / 100.0f; if (!text.empty()) status = text; }
            if (WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) {
                DWORD code = 1;
                GetExitCodeProcess(proc, &code);
                CloseHandle(proc);
                proc = nullptr;
                if (code != 0 || pct < 0) { fail(pct == -1 && !text.empty() ? text : L"exit " + std::to_wstring(code)); return; }
                if (step == Step::Ollama) afterOllama();
                else if (step == Step::Piper) afterPiper();
                else if (step == Step::Whisper) afterWhisper();
                else finish();
            }
            invalidate();
        }
        if (step == Step::Done && NowSeconds() - doneAt > 8) close();
    }

    // ---- Layer ----
    bool animating() const override { return !appear.settled(); }
    void update(float dt) override { appear.step(dt); }
    float appearScale() const override { return 0.9f + 0.1f * appear.x; }
    D2D1_POINT_2F appearPivot() const override { return D2D1::Point2F(card.right, card.top); }
    void glassShapes(std::vector<GlassShape>& out) override {
        GlassShape s;
        s.rect = card;
        s.radius = S(20);
        s.opacity = std::clamp(appear.x, 0.0f, 1.0f);
        s.regular = true;
        s.tintBoost = 0.30f;
        s.frostScale = 1.3f;
        out.push_back(s);
    }
    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.93f * a) : Rgba(0, 0, 0, 0.88f * a);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.6f * a) : Rgba(0, 0, 0, 0.55f * a);
        float l = card.left + S(18), r = card.right - S(18);
        AiDrawLogo(dc, l + S(11), card.top + S(26), S(11), NowSeconds(), running() ? 0.5f : 0.0f, a);
        DrawText(dc, L"Quasar Intelligence", Font(S(15), Weight::Semibold), D2D1::RectF(l + S(30), card.top + S(15), r, card.top + S(37)), label);
        std::wstring body = status;
        if (step == Step::Ask) {
            wchar_t b[64];
            swprintf_s(b, L"%.1f GB", plan.downloadMB / 1024.0);
            bool speechOnly = plan.needWhisper && !plan.needOllama && !plan.needModel && !plan.needPiper && !plan.needVoice;
            body = std::wstring(speechOnly ? T(L"Neu: Mit Quasar sprechen. Spracheingabe einrichten? Lädt etwa ", L"New: talk to Quasar. Set up speech input? Downloads about ")
                                           : T(L"Assistent, Schreibwerkzeuge und Stimme einrichten? Lädt etwa ", L"Set up the assistant, Writing Tools and the voice? Downloads about ")) +
                   b + T(L". Alles läuft auf diesem PC.", L". Everything runs on this PC.");
        }
        dc->PushAxisAlignedClip(D2D1::RectF(l, card.top + S(44), r, card.top + S(96)), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        AiDrawWrapped(dc, body, AiWrapFont(S(13)), D2D1::RectF(l, card.top + S(44), r, card.top + S(140)), sub);
        dc->PopAxisAlignedClip();
        if (running()) {
            D2D1_RECT_F bar = D2D1::RectF(l, card.bottom - S(30), r, card.bottom - S(24));
            dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(3), S(3)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.15f * a) : Rgba(0, 0, 0, 0.1f * a)));
            float p = std::clamp(progress, 0.0f, 1.0f);
            if (p > 0.005f) {
                D2D1_RECT_F fill = bar;
                fill.right = bar.left + (bar.right - bar.left) * p;
                dc->FillRoundedRectangle(D2D1::RoundedRect(fill, S(3), S(3)), Brush(dc, D2D1::ColorF(0xB0203F, a)));
            }
            return;
        }
        auto button = [&](const D2D1_RECT_F& b, const std::wstring& text, bool primary, bool hot) {
            float rad = (b.bottom - b.top) / 2;
            D2D1_COLOR_F fill = primary ? D2D1::ColorF(hot ? 0xC02848 : 0xA3203F, a)
                                        : (g.dark ? Rgba(1, 1, 1, (hot ? 0.22f : 0.14f) * a) : Rgba(0, 0, 0, (hot ? 0.12f : 0.07f) * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect(b, rad, rad), Brush(dc, fill));
            DrawText(dc, text, Font(S(13), Weight::Semibold, true), b, primary ? Rgba(1, 1, 1, a) : label);
        };
        if (step == Step::Ask) {
            button(btnOther, T(L"Später", L"Later"), false, hoverBtn == 1);
            button(btnMain, T(L"Einrichten", L"Set up"), true, hoverBtn == 0);
        } else if (step == Step::Failed) {
            button(btnOther, T(L"Schliessen", L"Close"), false, hoverBtn == 1);
            button(btnMain, T(L"Nochmal", L"Try again"), true, hoverBtn == 0);
        } else {
            button(btnMain, T(L"OK", L"OK"), true, hoverBtn == 0);
        }
    }
    int btnAt(float x, float y) const {
        if (running()) return -1;
        if (PtIn(btnMain, x, y)) return 0;
        if (step != Step::Done && PtIn(btnOther, x, y)) return 1;
        return -1;
    }
    void onMouseMove(float x, float y) override {
        int b = btnAt(x, y);
        if (b != hoverBtn) { hoverBtn = b; invalidate(); }
    }
    void onMouseLeave() override { hoverBtn = -1; invalidate(); }
    void onMouseUp(float x, float y, int button) override {
        if (button != 0) return;
        int b = btnAt(x, y);
        if (b == 0) {
            if (step == Step::Done) close();
            else { SetSettingI(L"aiSpeechAsked", 1); start(); }
        } else if (b == 1) {
            if (step == Step::Ask) { SetSettingI(L"aiSetupLater", 1); SetSettingI(L"aiSpeechAsked", 1); }   // asked once; Settings can start it later
            close();
        }
        invalidate();
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) { handled = true; poll(); }
        return 0;
    }
};

SetupCard* g_setup = nullptr;
SetupCard* Card() {
    if (!g_setup) {
        g_setup = new SetupCard();
        if (!g_setup->init()) { delete g_setup; g_setup = nullptr; }
    }
    return g_setup;
}
} // namespace

void AiSetupMaybeOffer() {
    if (g.testMode || !AiEnabled()) return;
    // Set up before 2.1: speech input is new, so it is offered once on its own.
    if (SettingI(L"aiSetupDone", 0) && !SettingI(L"aiSpeechAsked", 0) && !ear::Available()) {
        AiRefreshStatus([] {
            AiSetupPlan p = AiSetupMakePlan();
            if (!p.needWhisper || p.needOllama || p.needModel) return;
            auto* c = Card();
            if (!c) return;
            c->plan = p;
            c->step = Step::Ask;
            c->open();
        });
        return;
    }
    if (SettingI(L"aiSetupDone", 0) || SettingI(L"aiSetupLater", 0)) return;
    // Ask after Ollama was checked once (the plan depends on it).
    AiRefreshStatus([] {
        AiSetupPlan p = AiSetupMakePlan();
        Log(L"ai setup: %s", AiSetupPlanText(p).c_str());
        if (!p.needOllama && !p.needModel && !p.needVoice && !p.needPiper && !p.needWhisper) { SetSettingI(L"aiSetupDone", 1); return; }   // all there already
        auto* c = Card();
        if (!c) return;
        c->plan = p;
        c->step = Step::Ask;
        c->open();
    });
}

void AiSetupStart() {
    AiRefreshStatus([] {
        auto* c = Card();
        if (!c || c->running()) return;
        c->open();
        c->start();
    });
}

bool AiSetupRunning() { return g_setup && g_setup->running(); }

void HeadlessAiSetupCard() {
    auto* c = Card();
    if (!c) return;
    c->plan = AiSetupMakePlan();
    c->step = Step::Ask;
    c->open();
    Log(L"headless: ai setup plan: %s", AiSetupPlanText(c->plan).c_str());
}

} // namespace q

// QuasarOS - developer scenarios for Quasar Intelligence.
// Nothing here shows a window, takes the focus or sends key presses, so it can run while the PC is
// in use. Actions of the assistant are only written to the log.
//
// QuasarOS.exe --ai-demo <scenario> ["text"] [--ai-option x]   (results in the log)
//   rules | keytest | lang | status | pull | bench
//   summarize "<text>"          AiSummarize
//   replace "<text>"            Writing Tools end to end with a hidden text field: real clipboard
//                               save/restore, WM_COPY, action, Replace with WM_PASTE, read back.
//                               Runs only if nobody used the PC for 10 minutes (clipboard).
//
// Offscreen pictures: QuasarOS.exe --headless "<script>" <outdir> [background.png] with these
// commands (see headless.cpp):
//   writing <text>              Writing Tools panel with this text as the selection
//   writing-run <action>        proofread|rewrite|friendly|professional|concise|summary|keypoints|
//                               list|table|custom:<instruction>
//   assistant <question>        assistant (in the island), asks the question
//   assistant-open | assistant-close   opens / closes it like the orb in the menu bar
//   ai-wait <seconds>           runs until every AI request is done (then a few frames)
//   voice-render <file.wav>|<language>|<text>   Qwen3-TTS into a file (nothing is played)
//   voice-play <file.wav>                       plays a WAV through the normal voice playback
// Spotlight: "spotlight; type <question>; key 9; ai-wait 30; shot s.png" (Tab asks Quasar).
#include "ear.h"
#include "ai.h"
#include "shell.h"
#include "voice.h"
#include <thread>

namespace q {

void AiWritingToolsOpenText(const std::wstring& text, HWND target, RECT anchor);
void AiWritingToolsRun(const std::wstring& action);
void AiWritingToolsFor(HWND fg);
extern HWND g_wtDirect;
void AiAssistantAsk(const std::wstring& text);
void AiAssistantClose();
std::wstring AiRuleDebug(const std::wstring& text);
std::wstring AiModelCommandDebug(const std::wstring& reply, const std::wstring& user);

static void QuitSoon(int ms) {
    std::thread([ms] {
        Sleep(ms);
        PostMessageW(g.mainWnd, WM_Q_QUIT, 0, 0);
    }).detach();
}

static void After(int ms, std::function<void()> f) {
    std::thread([ms, f] {
        Sleep(ms);
        PostToMain(f);
    }).detach();
}

static std::wstring ClipText() {
    std::wstring r;
    for (int i = 0; i < 50 && !OpenClipboard(nullptr); ++i) Sleep(10);
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
        if (auto* p = (const wchar_t*)GlobalLock(h)) { r = p; GlobalUnlock(h); }
    CloseClipboard();
    return r;
}

static DWORD IdleSeconds() {
    LASTINPUTINFO li{sizeof(li)};
    GetLastInputInfo(&li);
    return (GetTickCount() - li.dwTime) / 1000;
}

// Developer runs: write the address of a crash to the log (module + offset, look it up in a map file).
static LONG WINAPI CrashLog(EXCEPTION_POINTERS* ep) {
    void* addr = ep->ExceptionRecord->ExceptionAddress;
    HMODULE mod = nullptr;
    wchar_t name[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &mod) && mod)
        GetModuleFileNameW(mod, name, MAX_PATH);
    Log(L"CRASH 0x%08X at %s+0x%llX", ep->ExceptionRecord->ExceptionCode, PathFindFileNameW(name),
        (unsigned long long)((uint8_t*)addr - (uint8_t*)mod));
    return EXCEPTION_CONTINUE_SEARCH;
}

bool AiDemoStart(const std::wstring& sc, const std::wstring& text, const std::wstring& opt) {
    g_aiDryRun = true;
    g.headless = true;   // no layer ever appears on screen, nothing takes the focus
    SetUnhandledExceptionFilter(CrashLog);
    Log(L"ai demo: %s \"%s\" option=%s model=%s", sc.c_str(), text.c_str(), opt.c_str(), AiModel().c_str());
    if (sc == L"summarize") {
        AiSummarize(text, [](std::wstring s) {
            Log(L"ai demo summary: %s", s.empty() ? L"(none)" : s.c_str());
            QuitSoon(100);
        });
        return true;
    }
    if (sc == L"status") {
        AiRefreshStatus([] {
            AiStatus s = AiGetStatus();
            Log(L"ai demo status: running=%d version=%s hasModel=%d models=%d", s.running, s.version.c_str(), s.hasModel, (int)s.models.size());
            QuitSoon(100);
        });
        return true;
    }
    if (sc == L"pull") {
        AiPullModel([] {
            Log(L"ai demo pull: %s %.2f pulling=%d", AiPullText().c_str(), AiPullProgress(), AiPulling());
            if (!AiPulling() && AiGetStatus().checked) QuitSoon(300);
        });
        return true;
    }
    if (sc == L"rules") {
        const wchar_t* cases[] = {
            L"Öffne bitte den Rechner", L"open notepad", L"starte spotify", L"mach spotify auf", L"mach mir einen witz",
            L"zeig mir ein bild von einer katze", L"set a timer for 10 minutes", L"Timer 5 Minuten für Tee",
            L"stell einen timer auf eine halbe stunde", L"timer 1 stunde 30 minuten", L"countdown 90s",
            L"mach den dunkelmodus an", L"switch to light mode", L"Schalte auf hellen Modus", L"turn off the light",
            L"warum ist der himmel dunkel?", L"Lautstärke auf 30", L"turn the volume down to 20", L"mach lauter",
            L"leiser bitte", L"mute", L"Ton aus", L"Wie hoch ist der Mount Everest?", L"what is 15% of 80?",
            L"öffne die einstellungen", L"open files",
        };
        for (auto c : cases) Log(L"ai rules: %-40s -> %s", c, AiRuleDebug(c).c_str());
        const wchar_t* model[][2] = {
            {L"[open: Spotify]", L"kannst du spotify aufmachen"},
            {L"[open: Settings] -> [dark]", L"mach den dunkelmodus an"},
            {L"[timer: 100 | Tee]", L"set a timer for 10 minutes"},
            {L"Der Everest ist 8848 m hoch. [open: Maps]", L"wie hoch ist der everest"},
            {L"[volume: 20]", L"stell die musik leiser"},
        };
        for (auto& c : model) Log(L"ai model cmd: %-30s | %-30s -> %s", c[0], c[1], AiModelCommandDebug(c[0], c[1]).c_str());
        QuitSoon(100);
        return true;
    }
    if (sc == L"keytest") {
        struct Ev { int kind; DWORD t; };   // 1 ctrl down, 2 ctrl up, 3 other key
        auto run = [](const wchar_t* name, std::vector<Ev> evs, bool expect) {
            CtrlTapDetector d;
            bool fired = false;
            for (auto& e : evs) {
                if (e.kind == 3) d.onOther();
                else if (d.onCtrl(e.kind == 1, e.t)) fired = true;
            }
            Log(L"ai keytest: %-34s fired=%d expected=%d %s", name, fired, expect, fired == expect ? L"ok" : L"FAIL");
        };
        run(L"double tap", {{1, 1000}, {2, 1080}, {1, 1200}, {2, 1260}}, true);
        run(L"double tap with repeat", {{1, 1000}, {1, 1030}, {2, 1080}, {1, 1250}}, true);
        run(L"too slow", {{1, 1000}, {2, 1080}, {1, 1500}}, false);
        run(L"ctrl+c in between", {{1, 1000}, {3, 1040}, {2, 1080}, {1, 1200}}, false);
        run(L"key between taps", {{1, 1000}, {2, 1080}, {3, 1120}, {1, 1200}}, false);
        run(L"long hold first", {{1, 1000}, {2, 1400}, {1, 1450}}, false);
        run(L"triple tap fires once", {{1, 1000}, {2, 1050}, {1, 1150}, {2, 1200}, {1, 1300}}, true);
        QuitSoon(100);
        return true;
    }
    if (sc == L"lang") {
        const wchar_t* cases[] = {L"Hallo, wie geht es dir heute?", L"Hello, how are you today?", L"Bonjour, comment ça va ?",
                                  L"Hola, ¿cómo estás?", L"Привет, как дела?", L"你好，你今天怎么样？", L"नमस्ते, आप कैसे हैं?",
                                  L"مرحبا كيف حالك", L"Ciao, come stai oggi?", L"ok", L"Das Meeting ist morgen um 10."};
        for (auto c : cases) Log(L"ai lang: %s -> %s", c, AiDetectLanguage(c).c_str());
        QuitSoon(100);
        return true;
    }
    if (sc == L"bench") {
        auto ask = std::make_shared<std::function<void(int)>>();
        *ask = [ask](int i) {
            if (i >= 3) { QuitSoon(100); return; }
            std::vector<AiMessage> msg = {{L"user", L"Write four sentences about the moon."}};
            AiChatOptions o;
            o.maxTokens = 200;
            double t0 = NowSeconds();
            AiChat(msg, o, nullptr, [ask, i, t0](const std::wstring& t, const std::wstring& err) {
                Log(L"ai bench %d: %.2f s, %d chars %s", i, NowSeconds() - t0, (int)t.size(), err.c_str());
                (*ask)(i + 1);
            });
        };
        (*ask)(0);
        return true;
    }
    if (sc == L"replace") {
        // Uses the real clipboard (saved and restored): only when nobody used the PC for 10 minutes.
        if (IdleSeconds() < 600) {
            Log(L"ai demo replace: skipped, the PC is in use (idle %u s)", IdleSeconds());
            QuitSoon(100);
            return true;
        }
        // Hidden window with a text field: never shown, gets WM_COPY / WM_PASTE.
        HWND host = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"QuasarOS AI hidden test", WS_POPUP, 0, 0, 400, 200, nullptr, nullptr, g.inst, nullptr);
        HWND edit = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | ES_MULTILINE, 0, 0, 400, 200, host, nullptr, g.inst, nullptr);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        g_wtDirect = edit;
        std::wstring before = ClipText();
        g_wtDemo.autoAction = opt.empty() ? L"proofread" : opt;
        g_wtDemo.autoReplace = true;
        g_wtDemo.afterReplace = [edit, host, before](bool ok) {
            std::wstring after(16384, L'\0');
            LRESULT n = SendMessageW(edit, WM_GETTEXT, after.size(), (LPARAM)after.data());
            after.resize((size_t)std::max<LRESULT>(0, n));
            Log(L"ai demo replace: pasted=%d text now: %s", ok, after.c_str());
            Log(L"ai demo replace: clipboard restored: %s", ClipText() == before ? L"yes" : L"NO");
            DestroyWindow(host);
            QuitSoon(300);
        };
        After(300, [host] { AiWritingToolsFor(host); });
        return true;
    }
    Log(L"ai demo: unknown scenario %s", sc.c_str());
    return false;
}

// ---- Offscreen test script commands (--headless) -------------------------------------------------

bool AiHeadlessCommand(const std::wstring& op, const std::wstring& rest, int& fails) {
    static const wchar_t* ops[] = {L"writing", L"writing-run", L"assistant", L"assistant-open", L"assistant-close", L"ai-wait", L"voice-render", L"voice-play", L"ear-fake", L"ear-file"};
    if (std::find_if(std::begin(ops), std::end(ops), [&](const wchar_t* o) { return op == o; }) == std::end(ops)) return false;
    g_aiDryRun = true;   // headless tests never open apps or change Windows settings
    RECT m = g.monitor;
    int cx = (m.left + m.right) / 2, cy = (m.top + m.bottom) / 2;
    if (op == L"writing") {
        RECT anchor{cx - Si(180), cy - Si(240), cx - Si(179), cy - Si(220)};
        AiWritingToolsOpenText(rest, nullptr, anchor);
    }
    else if (op == L"writing-run") AiWritingToolsRun(rest);
    else if (op == L"assistant") AiAssistantAsk(rest);
    else if (op == L"assistant-open") AiAssistantToggleFromMenu();
    else if (op == L"assistant-close") AiAssistantClose();
    else if (op == L"ear-fake") ear::TestFake(_wtoi(rest.c_str()));
    else if (op == L"ear-file") {   // ear-file <16 kHz wav>: speech to text with whisper.cpp
        std::wstring text;
        double secs = 0;
        bool ok = ear::TranscribeFile(rest, text, secs);
        Log(L"headless: ear-file %s in %.2f s: %s", ok ? L"ok" : L"FAILED", secs, text.c_str());
        if (!ok) ++fails;
    }
    else if (op == L"voice-render") {
        // voice-render <file.wav>|<language>|<text>: Qwen3-TTS into a file, nothing is played.
        size_t a = rest.find(L'|'), b = a == std::wstring::npos ? a : rest.find(L'|', a + 1);
        if (b == std::wstring::npos) { Log(L"headless: voice-render needs <file>|<language>|<text>"); ++fails; return true; }
        std::wstring file = rest.substr(0, a), lang = rest.substr(a + 1, b - a - 1), text = rest.substr(b + 1);
        bool finished = false, good = false;
        double secs = 0, t0 = NowSeconds();
        VoiceRenderToFile(text, lang, file, [&](bool ok, double s) { finished = true; good = ok; secs = s; });
        while (!finished && NowSeconds() - t0 < 240) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            Sleep(20);
        }
        if (!good) ++fails;
        Log(L"headless: voice-render %s, %.2f s of audio after %.1f s (%s)", good ? L"ok" : L"FAILED", secs, NowSeconds() - t0, VoiceStatusText().c_str());
    }
    else if (op == L"voice-play") {
        // voice-play <file.wav>: plays the file through the normal voice playback, waits until done.
        VoicePlayFile(rest);
        double t0 = NowSeconds();
        while (NowSeconds() - t0 < 1 || (VoiceSpeaking() && NowSeconds() - t0 < 60)) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            Sleep(20);
        }
        Log(L"headless: voice-play done after %.1f s", NowSeconds() - t0);
    }
    else if (op == L"ai-wait") {
        double maxS = rest.empty() ? 30.0 : _wtof(rest.c_str());
        double t0 = NowSeconds(), idleSince = -1;
        for (;;) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            auto copy = shell.layers;
            for (Layer* l : copy) l->update(1.0f / 60.0f);
            double now = NowSeconds();
            if (AiBusyCount() == 0) { if (idleSince < 0) idleSince = now; }
            else idleSince = -1;
            if (idleSince >= 0 && now - idleSince > 0.5) break;   // a few frames for the springs
            if (now - t0 > maxS) {
                if (AiBusyCount() > 0) { Log(L"headless: ai-wait timed out after %.0f s", maxS); ++fails; }
                break;
            }
            Sleep(16);
        }
        Log(L"headless: ai-wait %.1f s", NowSeconds() - t0);
    }
    return true;
}

} // namespace q

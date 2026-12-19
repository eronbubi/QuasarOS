// QuasarOS - developer scenarios for Quasar Intelligence (--ai-demo <scenario> "<text>").
// They start graphics, capture and only the AI layers: no shell, no system changes, no
// single-instance mutex, so they run next to a normal QuasarOS. Combine with
// --snapshot <png> --snapshot-delay <s> --exit-after-snapshot to look at the result.
//   glow [fade]                 edge glow (+ click-through check, fade = switch off after 3 s)
//   writing "<text>"            Writing Tools panel with this text as the selection
//                               --ai-option proofread|rewrite|...|custom:<instruction> runs an action
//   assistant "<question>"      assistant panel, asks the question (actions are only logged)
//   spotlight "<query>"         Spotlight with the query typed; --ai-option tab|enter asks Quasar
//   replace "<text>"            headless end-to-end: hidden text field, real clipboard save/restore,
//                               WM_COPY, action, Replace with WM_PASTE, read back
//   replace-live "<text>"       the same with a visible test window and real Ctrl+C / Ctrl+V
//                               (only runs when nobody used the PC for 5 minutes)
// All scenarios except replace-live are headless: the layers are drawn in memory only, the
// snapshot composites them over the captured screen, nothing appears on screen.
//   summarize "<text>"          AiSummarize, result in the log
//   status | pull | rules | keytest | lang | bench
#include "ai.h"
#include "shell.h"
#include "capture.h"
#include "snapshot.h"
#include <thread>

namespace q {

void AiWritingToolsOpenText(const std::wstring& text, HWND target, RECT anchor);
void AiWritingToolsFor(HWND fg);
extern HWND g_wtDirect;
void AiAssistantAsk(const std::wstring& text);
std::wstring AiRuleDebug(const std::wstring& text);
std::wstring AiModelCommandDebug(const std::wstring& reply, const std::wstring& user);
HWND GlowWindow();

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

static int g_glowKey;

// Headless snapshot: the captured screen with every AI layer that is "shown" in memory on top.
bool AiHeadlessSnapshot(const std::wstring& path) {
    std::vector<uint8_t> img;
    int W = 0, H = 0;
    if (!capture.readback(img, W, H)) { Log(L"headless snapshot: no capture"); return false; }
    RECT desk = capture.desktopRect();
    for (Layer* l : shell.layers) {
        if (!l->visible()) continue;
        std::vector<uint8_t> px;
        if (!RenderLayerPixels(l, px)) continue;
        int ox = l->x - desk.left, oy = l->y - desk.top;
        for (int y = 0; y < l->h; ++y) {
            int dy = oy + y;
            if (dy < 0 || dy >= H) continue;
            for (int x = 0; x < l->w; ++x) {
                int dx = ox + x;
                if (dx < 0 || dx >= W) continue;
                const uint8_t* s = px.data() + ((size_t)y * l->w + x) * 4;
                uint8_t* d = img.data() + ((size_t)dy * W + dx) * 4;
                float a = s[3] / 255.0f;
                for (int c = 0; c < 3; ++c) d[c] = (uint8_t)std::clamp(s[c] + d[c] * (1.0f - a), 0.0f, 255.0f);
            }
        }
    }
    for (size_t i = 3; i < img.size(); i += 4) img[i] = 255;
    return SavePng(path, img.data(), W, H, W * 4);
}

static DWORD IdleSeconds() {
    LASTINPUTINFO li{sizeof(li)};
    GetLastInputInfo(&li);
    return (GetTickCount() - li.dwTime) / 1000;
}

// Developer runs: write the address of a crash to the log (module + offset, look it up in the map file).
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
    g_aiHeadless = sc != L"replace-live";
    SetUnhandledExceptionFilter(CrashLog);
    Log(L"ai demo: %s \"%s\" option=%s model=%s", sc.c_str(), text.c_str(), opt.c_str(), AiModel().c_str());
    RECT m = g.monitor;
    int cx = (m.left + m.right) / 2, cy = (m.top + m.bottom) / 2;

    if (sc == L"glow") {
        GlowSet(&g_glowKey, true);
        After(1500, [m] {
            HWND gw = GlowWindow();
            POINT edge{m.left + Si(4), (m.top + m.bottom) / 2};
            HWND under = WindowFromPoint(edge);
            Log(L"ai demo glow: window=%p under-edge=%p -> %s", gw, under, (gw && under != gw) ? L"click-through ok" : L"NOT click-through");
            LONG ex = gw ? GetWindowLongW(gw, GWL_EXSTYLE) : 0;
            Log(L"ai demo glow: visible=%d exstyle=%08X", gw ? IsWindowVisible(gw) : 0, ex);
            if (!g.excludeFromCapture && gw) {
                // On-screen check (with --no-exclude only): average colour of a thin strip at the left edge.
                HDC sdc = GetDC(nullptr);
                long r = 0, gg = 0, b = 0, n = 0;
                for (int y = m.top + 100; y < m.bottom - 100; y += 37)
                    for (int x = m.left; x < m.left + Si(6); ++x) {
                        COLORREF c = GetPixel(sdc, x, y);
                        r += GetRValue(c); gg += GetGValue(c); b += GetBValue(c); ++n;
                    }
                ReleaseDC(nullptr, sdc);
                if (n) Log(L"ai demo glow: screen edge average rgb %ld %ld %ld", r / n, gg / n, b / n);
            }
        });
        if (opt == L"fade" || text == L"fade") {
            After(3000, [] { GlowSet(&g_glowKey, false); });
            After(5500, [] {
                HWND gw = GlowWindow();
                Log(L"ai demo glow: after fade visible=%d", gw ? IsWindowVisible(gw) : -1);
            });
        }
        return true;
    }
    if (sc == L"writing") {
        g_wtDemo.autoAction = opt;
        RECT anchor{cx - Si(180), cy - Si(260), cx - Si(179), cy - Si(240)};
        After(200, [text, anchor] { AiWritingToolsOpenText(text, nullptr, anchor); });
        return true;
    }
    if (sc == L"assistant") {
        After(300, [text] { AiAssistantAsk(text.empty() ? std::wstring(L"Hallo! Wer bist du?") : text); });
        return true;
    }
    if (sc == L"spotlight") {
        After(200, [] { ToggleSpotlight(); });
        After(700, [text, opt] {
            HWND sp = FindWindowW(L"QuasarOSLayer", L"QuasarOS Spotlight");
            if (!sp) { Log(L"ai demo spotlight: window not found"); return; }
            for (wchar_t c : text) SendMessageW(sp, WM_CHAR, c, 0);
            if (opt == L"tab") SendMessageW(sp, WM_KEYDOWN, VK_TAB, 0);
            if (opt == L"enter") SendMessageW(sp, WM_KEYDOWN, VK_RETURN, 0);
        });
        return true;
    }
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
    if (sc == L"replace-live") {
        if (IdleSeconds() < 300) {
            Log(L"ai demo replace-live: skipped, the PC is in use (idle %u s)", IdleSeconds());
            QuitSoon(100);
            return true;
        }
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --ai-testpad \"" + text + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            Log(L"ai demo replace: testpad did not start %u", GetLastError());
            QuitSoon(100);
            return true;
        }
        CloseHandle(pi.hThread);
        DWORD padPid = pi.dwProcessId;
        HANDLE padProc = pi.hProcess;
        std::wstring action = opt.empty() ? L"proofread" : opt;
        std::thread([padPid, padProc, action] {
            HWND pad = nullptr;
            for (int i = 0; i < 100 && !pad; ++i) {
                Sleep(50);
                HWND h = FindWindowW(L"QuasarOSTestpad", nullptr);
                DWORD pid = 0;
                if (h) GetWindowThreadProcessId(h, &pid);
                if (h && pid == padPid) pad = h;
            }
            if (!pad) { Log(L"ai demo replace: testpad window not found"); QuitSoon(100); return; }
            std::wstring before = ClipText();
            PostToMain([pad, padProc, action, before] {
                apps::ForceForeground(pad);
                g_wtDemo.autoAction = action;
                g_wtDemo.autoReplace = true;
                g_wtDemo.afterReplace = [pad, padProc, before](bool ok) {
                    std::thread([pad, padProc, before, ok] {
                        Sleep(1200);
                        HWND edit = FindWindowExW(pad, nullptr, L"EDIT", nullptr);
                        std::wstring after(16384, L'\0');
                        LRESULT n = edit ? SendMessageW(edit, WM_GETTEXT, after.size(), (LPARAM)after.data()) : 0;
                        after.resize((size_t)std::max<LRESULT>(0, n));
                        Log(L"ai demo replace: pasted=%d testpad now: %s", ok, after.c_str());
                        std::wstring clip = ClipText();
                        Log(L"ai demo replace: clipboard restored: %s", clip == before ? L"yes" : L"NO");
                        PostMessageW(pad, WM_CLOSE, 0, 0);
                        WaitForSingleObject(padProc, 3000);
                        CloseHandle(padProc);
                        PostMessageW(g.mainWnd, WM_Q_QUIT, 0, 0);
                    }).detach();
                };
                After(500, [pad] {
                    Log(L"ai demo replace: foreground is testpad: %s", GetForegroundWindow() == pad ? L"yes" : L"no");
                    AiWritingTools();   // the real Ctrl+Alt+W path
                });
            });
        }).detach();
        return true;
    }
    Log(L"ai demo: unknown scenario %s", sc.c_str());
    return false;
}

// ---- Test window: a plain text field in its own process ---------------------------------------
static LRESULT CALLBACK PadProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: {
        HWND e = FindWindowExW(h, nullptr, L"EDIT", nullptr);
        if (e) MoveWindow(e, 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
        return 0;
    }
    case WM_SETFOCUS: {
        HWND e = FindWindowExW(h, nullptr, L"EDIT", nullptr);
        if (e) SetFocus(e);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int AiTestpadMain(const std::wstring& text) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = PadProc;
    wc.hInstance = g.inst;
    wc.lpszClassName = L"QuasarOSTestpad";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);
    RECT m = g.monitor;
    int W = Si(560), H = Si(260);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"QuasarOS AI Testpad", WS_OVERLAPPEDWINDOW, m.left + Si(120), m.top + Si(160), W, H,
                             nullptr, nullptr, g.inst, nullptr);
    HWND e = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_NOHIDESEL, 0, 0, W, H,
                             w, nullptr, g.inst, nullptr);
    HFONT f = CreateFontW(-Si(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(e, WM_SETFONT, (WPARAM)f, TRUE);
    ShowWindow(w, SW_SHOW);
    SetForegroundWindow(w);
    SetFocus(e);
    SendMessageW(e, EM_SETSEL, 0, -1);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

} // namespace q
